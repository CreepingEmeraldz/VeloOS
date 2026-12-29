package com.idk.companion.service

import android.annotation.SuppressLint
import android.bluetooth.BluetoothDevice
import android.bluetooth.BluetoothGatt
import android.bluetooth.BluetoothGattCallback
import android.bluetooth.BluetoothGattCharacteristic
import android.bluetooth.BluetoothGattDescriptor
import android.bluetooth.BluetoothProfile
import android.bluetooth.BluetoothStatusCodes
import android.content.Context
import android.os.Build
import android.os.SystemClock
import com.idk.companion.protocol.PacketLogBus
import com.idk.companion.protocol.Wp2LinkCodec
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.CoroutineExceptionHandler
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.cancel
import kotlinx.coroutines.channels.Channel
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import kotlinx.coroutines.withTimeoutOrNull
import java.util.UUID
import java.util.concurrent.atomic.AtomicBoolean

/**
 * One connection to the watch, from connectGatt to its end; a new connection is a new WatchLink, so nothing of an old one
 * can answer for it.
 *
 * The watch keeps only four messages each way. It answers every message with a status, so [send] waits for that answer
 * and sends again when the watch had no room; and it speaks only after a frame from the phone, so [poll] pings it.
 */
@SuppressLint("MissingPermission") // the service checks before it makes one; a permission taken back ends in close()
class WatchLink(
    private val ctx: Context,
    private val device: BluetoothDevice,
    private val cachedSecret: String?,
    private val listener: Listener
) : BluetoothGattCallback() {
    interface Listener {
        fun onSecret(hex: String)

        /** Connected, and the watch answers. */
        fun onReady(link: WatchLink)

        /** The watch's messages in the order it sent them, one at a time: the next waits until this returns. */
        suspend fun onMessage(link: WatchLink, data: ByteArray)

        /** Once, however it ended. */
        fun onClosed(link: WatchLink, why: String)
    }

    private val scope = CoroutineScope(
        SupervisorJob() + Dispatchers.IO + CoroutineExceptionHandler { _, e ->
            PacketLogBus.log("BLE", "${e.javaClass.simpleName}: ${e.message}")
            close("Connection error")
        }
    )
    private val closed = AtomicBoolean(false)
    private val gattLock = Mutex() // Android runs one GATT operation at a time and drops a second
    private val askLock = Mutex() // one frame at a time waits for its answer
    private val messages = Channel<ByteArray>(Channel.UNLIMITED)
    private val parser = Wp2LinkCodec.FrameParser()
    private val shell = StringBuilder()

    private val connected = CompletableDeferred<Unit>()
    private val discovered = CompletableDeferred<Boolean>()
    private val mtuDone = CompletableDeferred<Unit>()

    @Volatile private var gatt: BluetoothGatt? = null
    @Volatile private var opDone: CompletableDeferred<Boolean>? = null
    @Volatile private var secret: CompletableDeferred<String>? = null
    @Volatile private var waiting: Pair<Int, CompletableDeferred<ByteArray>>? = null
    @Volatile private var cmdW: BluetoothGattCharacteristic? = null
    @Volatile private var key: ByteArray? = null
    @Volatile private var mtu = 23
    @Volatile private var fastUntil = 0L
    @Volatile private var busyUntil = 0L

    @Volatile var ready = false
        private set
    val address: String get() = device.address

    /** patient: no time limit; Android connects when the watch comes back, at little cost. */
    fun open(patient: Boolean) {
        val g = device.connectGatt(ctx, patient, this, BluetoothDevice.TRANSPORT_LE)
        if (g == null) return close("Bluetooth is off")
        gatt = g
        if (closed.get()) { // it ended before connectGatt returned
            runCatching { g.close() }
            return
        }
        scope.launch {
            if (patient) connected.await()
            else if (withTimeoutOrNull(CONNECT_MS) { connected.await() } == null) return@launch close("Watch not found")
            setUp(g)
        }
    }

    fun close(why: String) {
        if (!closed.compareAndSet(false, true)) return
        ready = false
        val g = gatt
        gatt = null
        runCatching { g?.disconnect() }
        runCatching { g?.close() }
        messages.close()
        listener.onClosed(this, why)
        scope.cancel()
    }

    /** The watch is polled fast for a while: a clip, an install or a wallpaper is on its way. */
    fun hurry(ms: Long) {
        fastUntil = maxOf(fastUntil, SystemClock.elapsedRealtime() + ms)
        runCatching { gatt?.requestConnectionPriority(BluetoothGatt.CONNECTION_PRIORITY_HIGH) }
        scope.launch {
            delay(ms + 100)
            if (fastUntil != 0L && SystemClock.elapsedRealtime() >= fastUntil) calm()
        }
    }

    fun calm() {
        fastUntil = 0L
        runCatching { gatt?.requestConnectionPriority(BluetoothGatt.CONNECTION_PRIORITY_BALANCED) }
    }

    /** True once the watch has it in its inbox. */
    suspend fun send(payload: ByteArray, waitMs: Long = 10_000L): Boolean {
        val k = key ?: return false
        val frame = Wp2LinkCodec.buildMsgFrame(payload, k)
        val until = SystemClock.elapsedRealtime() + waitMs
        var pause = 20L
        while (!closed.get()) {
            val status = ask(frame, Wp2LinkCodec.MSG_REPLY, 2_000L)?.firstOrNull()?.toInt()?.and(0xFF)
            when (status) {
                Wp2LinkCodec.ST_OK -> return true
                null, Wp2LinkCodec.ST_FULL, Wp2LinkCodec.ST_PAUSED, Wp2LinkCodec.ST_BUSY -> Unit
                else -> {
                    PacketLogBus.log("TX-ERR", "The watch refused a message (status $status)")
                    return false
                }
            }
            if (SystemClock.elapsedRealtime() + pause > until) break
            delay(pause)
            pause = minOf(pause * 2, 250L)
        }
        return false
    }

    // ----- setting up -----

    private suspend fun setUp(g: BluetoothGatt) {
        if (g.requestMtu(247)) withTimeoutOrNull(5_000L) { mtuDone.await() }
        if (!g.discoverServices() || withTimeoutOrNull(15_000L) { discovered.await() } != true) {
            return close("The watch's services didn't come")
        }
        val shellW = find(g, Wp2LinkCodec.SHELL_W)
        val notify = listOf(Wp2LinkCodec.CMD_N, Wp2LinkCodec.SHELL_N, Wp2LinkCodec.DATA_N).map { find(g, it) }
        cmdW = find(g, Wp2LinkCodec.CMD_W)
        if (cmdW == null || shellW == null || notify.any { it == null }) return close("This isn't a CMF watch")
        for (ch in notify) if (!subscribe(g, ch!!)) return close("The watch didn't open its channels")
        delay(600)

        val hex = readSecret(shellW) ?: cachedSecret?.also { PacketLogBus.log("BLE", "Using the saved pairing key") }
        if (hex == null || hex.length != 32) return close("Key exchange failed")
        key = runCatching { Wp2LinkCodec.hexToBytes(hex) }.getOrNull() ?: return close("Key exchange failed")
        listener.onSecret(hex)

        val state = ping() ?: ping() ?: return close("The watch didn't answer")
        if (state.getOrNull(1)?.toInt()?.and(0xFF) == 0xFF) PacketLogBus.log("BLE", "figOS isn't running on the watch yet")
        PacketLogBus.log("BLE", "Session ready (MTU $mtu)")
        scope.launch {
            for (m in messages) {
                try {
                    listener.onMessage(this@WatchLink, m)
                } catch (e: CancellationException) {
                    throw e
                } catch (e: Exception) { // one bad message doesn't end the connection
                    PacketLogBus.log("RX-ERR", "${e.javaClass.simpleName}: ${e.message}")
                }
            }
        }
        scope.launch { poll() }
        ready = true
        listener.onReady(this)
    }

    private suspend fun readSecret(shellW: BluetoothGattCharacteristic): String? {
        repeat(3) {
            val d = CompletableDeferred<String>()
            synchronized(shell) { shell.setLength(0) }
            secret = d
            write(shellW, "AT GETSECRET\r\n".toByteArray(Charsets.US_ASCII), true)
            withTimeoutOrNull(3_000L) { d.await() }?.let { return it }
        }
        return null
    }

    private fun find(g: BluetoothGatt, uuid: UUID) = g.services.firstNotNullOfOrNull { it.getCharacteristic(uuid) }

    private suspend fun subscribe(g: BluetoothGatt, ch: BluetoothGattCharacteristic): Boolean {
        g.setCharacteristicNotification(ch, true)
        val cccd = ch.getDescriptor(Wp2LinkCodec.CCCD) ?: return true
        return operation(4_000L) {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                g.writeDescriptor(cccd, BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE) == BluetoothStatusCodes.SUCCESS
            } else {
                @Suppress("DEPRECATION")
                cccd.value = BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE
                @Suppress("DEPRECATION")
                g.writeDescriptor(cccd)
            }
        }
    }

    // ----- frames -----

    private suspend fun poll() {
        var missed = 0
        while (!closed.get()) {
            missed = if (ping() != null) 0 else missed + 1
            if (missed == 5) return close("The watch stopped answering")
            val now = SystemClock.elapsedRealtime()
            delay(if (now < fastUntil) FAST_MS else if (now < busyUntil) BUSY_MS else IDLE_MS)
        }
    }

    private suspend fun ping(): ByteArray? =
        key?.let { ask(Wp2LinkCodec.buildPingFrame(it), Wp2LinkCodec.PING_REPLY, 2_000L) }

    private suspend fun ask(frame: ByteArray, reply: Int, timeoutMs: Long): ByteArray? = askLock.withLock {
        val d = CompletableDeferred<ByteArray>()
        waiting = reply to d
        try {
            if (write(cmdW ?: return@withLock null, frame, false)) withTimeoutOrNull(timeoutMs) { d.await() } else null
        } finally {
            waiting = null
        }
    }

    private suspend fun write(ch: BluetoothGattCharacteristic, data: ByteArray, withResponse: Boolean): Boolean {
        val g = gatt ?: return false
        val type = if (withResponse || data.size > mtu - 3) BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT
        else BluetoothGattCharacteristic.WRITE_TYPE_NO_RESPONSE
        return operation(3_000L) {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                g.writeCharacteristic(ch, data, type) == BluetoothStatusCodes.SUCCESS
            } else {
                @Suppress("DEPRECATION")
                ch.writeType = type
                @Suppress("DEPRECATION")
                ch.value = data
                @Suppress("DEPRECATION")
                g.writeCharacteristic(ch)
            }
        }
    }

    /** Starts a GATT operation, again while Android is still busy with another, and waits until it is done. */
    private suspend fun operation(timeoutMs: Long, start: () -> Boolean): Boolean = gattLock.withLock {
        repeat(40) {
            if (closed.get()) return@withLock false
            val d = CompletableDeferred<Boolean>()
            opDone = d
            val started = try {
                start()
            } catch (e: SecurityException) {
                close("Bluetooth permission was taken back")
                false
            }
            if (started) return@withLock withTimeoutOrNull(timeoutMs) { d.await() } ?: false
            delay(15)
        }
        false
    }

    // ----- Android's callbacks (its own threads) -----

    override fun onConnectionStateChange(g: BluetoothGatt, status: Int, newState: Int) {
        if (newState == BluetoothProfile.STATE_CONNECTED && status == BluetoothGatt.GATT_SUCCESS) connected.complete(Unit)
        else if (newState == BluetoothProfile.STATE_DISCONNECTED) {
            PacketLogBus.log("BLE", "Disconnected (status $status)")
            if (gatt == null) runCatching { g.close() }
            close("Disconnected")
        }
    }

    override fun onMtuChanged(g: BluetoothGatt, value: Int, status: Int) {
        if (status == BluetoothGatt.GATT_SUCCESS) mtu = value
        mtuDone.complete(Unit)
    }

    override fun onServicesDiscovered(g: BluetoothGatt, status: Int) {
        discovered.complete(status == BluetoothGatt.GATT_SUCCESS)
    }

    override fun onDescriptorWrite(g: BluetoothGatt, d: BluetoothGattDescriptor, status: Int) {
        opDone?.complete(status == BluetoothGatt.GATT_SUCCESS)
    }

    override fun onCharacteristicWrite(g: BluetoothGatt, ch: BluetoothGattCharacteristic, status: Int) {
        opDone?.complete(status == BluetoothGatt.GATT_SUCCESS)
    }

    @Deprecated("Deprecated in Java")
    @Suppress("DEPRECATION")
    override fun onCharacteristicChanged(g: BluetoothGatt, ch: BluetoothGattCharacteristic) {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.TIRAMISU) heard(ch.uuid, ch.value?.copyOf() ?: return)
    }

    override fun onCharacteristicChanged(g: BluetoothGatt, ch: BluetoothGattCharacteristic, value: ByteArray) {
        heard(ch.uuid, value)
    }

    private fun heard(uuid: UUID, value: ByteArray) {
        if (closed.get()) return
        if (uuid == Wp2LinkCodec.SHELL_N) {
            val said = synchronized(shell) {
                if (shell.length > 4096) shell.setLength(0)
                shell.append(String(value, Charsets.UTF_8)).toString()
            }
            SECRET.find(said)?.let { secret?.complete(it.groupValues[1]) }
            return
        }
        val k = key ?: return
        if (uuid != Wp2LinkCodec.CMD_N) return
        for (fr in parser.feed(value)) {
            if (fr.c1 != Wp2LinkCodec.SYSTEM) continue // the maker's app shares the link
            if (fr.c2 == Wp2LinkCodec.STUB_EVENT) {
                val ev = runCatching { Wp2LinkCodec.parseEvent(k, fr.body) }.getOrNull() ?: continue
                busyUntil = SystemClock.elapsedRealtime() + STAY_BUSY_MS
                messages.trySend(ev.data)
            } else {
                val w = waiting
                if (w == null || w.first != fr.c2) continue
                val body = runCatching { Wp2LinkCodec.decrypt(k, fr.body) }.getOrNull() ?: continue
                w.second.complete(body)
            }
        }
    }

    private companion object {
        const val CONNECT_MS = 20_000L
        const val FAST_MS = 10L // (each ping also waits for its answer)
        const val BUSY_MS = 200L // for STAY_BUSY_MS after the watch said something: a finger is on it
        const val IDLE_MS = 1_000L // else once a second: every ping wakes the watch and costs its battery
        const val STAY_BUSY_MS = 20_000L
        val SECRET = Regex("GETSECRET:([0-9a-fA-F]{32}),OK")
    }
}
