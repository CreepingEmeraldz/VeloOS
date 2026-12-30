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
import com.idk.companion.protocol.OtaProtocol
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
import java.io.RandomAccessFile
import java.security.SecureRandom
import java.util.UUID
import java.util.concurrent.atomic.AtomicBoolean

/**
 * One connection to the watch, from connectGatt to its end; a new connection is a new WatchLink, so nothing of an old one
 * can answer for it.
 *
 * The watch keeps only four messages each way. It answers every message with a status, so [send] waits for that answer
 * and sends again when the watch had no room. What it has to say it sends at once while there is room in its radio's
 * buffer, and what is left after the phone's next frame: so [poll] pings it, fast while something long is coming, and
 * rarely at rest, when all it does is see that the watch is still there. The radio follows: every connection event wakes
 * the watch, 20 to 30 a second at Android's balanced setting, a few at its low power one.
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
    private val stir = Channel<Unit>(Channel.CONFLATED) // something began: the poll's pause ends
    private val parser = Wp2LinkCodec.FrameParser()
    private val shell = StringBuilder()

    private val connected = CompletableDeferred<Unit>()
    private val discovered = CompletableDeferred<Boolean>()
    private val mtuDone = CompletableDeferred<Unit>()

    @Volatile private var gatt: BluetoothGatt? = null
    @Volatile private var opDone: CompletableDeferred<Boolean>? = null
    @Volatile private var secret: CompletableDeferred<String>? = null
    private class Waiting(val reply: Int, val said: List<CompletableDeferred<ByteArray>>)
    @Volatile private var waiting: Waiting? = null
    @Volatile private var window = 3 // of the watch's four places; 1 once it lost count
    @Volatile private var updater: Channel<Wp2LinkCodec.Frame>? = null // the watch's own updater talks: its frames
    private val updaterParser = Wp2LinkCodec.FrameParser()
    @Volatile private var cmdW: BluetoothGattCharacteristic? = null
    @Volatile private var key: ByteArray? = null
    @Volatile private var mtu = 23
    @Volatile private var fastUntil = 0L
    @Volatile private var busyUntil = 0L
    private var radio = BluetoothGatt.CONNECTION_PRIORITY_BALANCED // what Android starts with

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
        updater?.close()
        listener.onClosed(this, why)
        scope.cancel()
    }

    /** The watch is polled fast for a while: a clip, an install or a wallpaper is on its way. */
    fun hurry(ms: Long) {
        fastUntil = maxOf(fastUntil, SystemClock.elapsedRealtime() + ms)
        stir.trySend(Unit)
        pace()
        scope.launch {
            delay(ms + 100)
            if (fastUntil != 0L && SystemClock.elapsedRealtime() >= fastUntil) calm()
        }
    }

    fun calm() {
        fastUntil = 0L
        pace()
    }

    /** The radio as quick as what goes on needs; the poll's pause that goes with it. */
    @Synchronized
    private fun pace(): Long {
        val now = SystemClock.elapsedRealtime()
        val (want, pause) = when {
            now < fastUntil -> BluetoothGatt.CONNECTION_PRIORITY_HIGH to FAST_MS
            now < busyUntil -> BluetoothGatt.CONNECTION_PRIORITY_BALANCED to BUSY_MS
            else -> BluetoothGatt.CONNECTION_PRIORITY_LOW_POWER to IDLE_MS
        }
        if (want != radio && runCatching { gatt?.requestConnectionPriority(want) }.getOrNull() == true) radio = want
        return pause
    }

    /** True once the watch has it in its inbox. */
    suspend fun send(payload: ByteArray, waitMs: Long = 10_000L): Boolean {
        val k = key ?: return false
        if (updater != null) return false // figOS waits while the watch's updater works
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

    /**
     * Messages whose order doesn't matter (a picture's parts), a few on their way at once: three or four times as fast as
     * one by one. True once the watch has them all.
     */
    suspend fun sendMany(payloads: List<ByteArray>): Boolean {
        val k = key ?: return false
        var at = 0
        while (at < payloads.size) {
            if (closed.get() || updater != null) return false
            val some = payloads.subList(at, minOf(at + window, payloads.size))
            at += some.size
            if (some.size == 1) { if (!send(some[0])) return false; continue }
            val said = askAll(some.map { Wp2LinkCodec.buildMsgFrame(it, k) })
            if (said.any { it == null }) window = 1 // (which one it answered isn't known: those go again, a second copy does no harm)
            val again = if (said.any { it == null }) some else some.filterIndexed { i, _ -> said[i]?.firstOrNull()?.toInt()?.and(0xFF) != Wp2LinkCodec.ST_OK }
            if (again.isNotEmpty()) delay(20)
            for (m in again) if (!send(m)) return false
        }
        return true
    }

    private suspend fun askAll(frames: List<ByteArray>): List<ByteArray?> = askLock.withLock {
        val cmd = cmdW ?: return@withLock frames.map { null }
        val w = Waiting(Wp2LinkCodec.MSG_REPLY, frames.map { CompletableDeferred<ByteArray>() })
        waiting = w
        try {
            val sent = frames.map { write(cmd, it, false) }
            if (sent.all { it }) withTimeoutOrNull(2_000L) { w.said.forEach { it.await() } }
            w.said.map { @OptIn(kotlinx.coroutines.ExperimentalCoroutinesApi::class) if (it.isCompleted) it.getCompleted() else null }
        } finally {
            waiting = null
        }
    }

    // ----- a new firmware: the watch's own updater (OtaProtocol) -----

    class UpdateException(message: String) : Exception(message)

    /**
     * Hands the watch an image. Returns once it has all it asked for and installs it: it restarts, and this connection
     * ends. Nothing else is said to it meanwhile. An UpdateException: it didn't take it, and why.
     */
    suspend fun update(image: RandomAccessFile, onProgress: suspend (Int) -> Unit) = askLock.withLock {
        val g = gatt ?: throw UpdateException("not connected")
        val secret = key ?: throw UpdateException("not connected")
        val toUpdater = find(g, OtaProtocol.OTA_W)
        val fromUpdater = find(g, OtaProtocol.OTA_N)
        val cmd = cmdW
        if (toUpdater == null || fromUpdater == null || cmd == null) throw UpdateException("this watch has no updater")
        if (mtu < OtaProtocol.MTU_MIN) throw UpdateException("this phone's Bluetooth packets are too small ($mtu)")
        val frames = Channel<Wp2LinkCodec.Frame>(Channel.UNLIMITED)
        updaterParser.reset()
        updater = frames
        fastUntil = SystemClock.elapsedRealtime() + UPDATE_MS
        pace()
        try {
            if (!subscribe(g, fromUpdater)) throw UpdateException("the updater didn't open")
            val k = session(cmd, frames, secret)
            if (reply(cmd, frames, OtaProtocol.BEGIN, OtaProtocol.ONE, OtaProtocol.BEGIN_REPLY, k)?.firstOrNull() != ONE_OK) {
                throw UpdateException("the updater said no")
            }
            if (reply(toUpdater, frames, OtaProtocol.VERSION, OtaProtocol.NEW_VERSION, OtaProtocol.VERSION_REPLY, k)?.firstOrNull() != ONE_OK) {
                throw UpdateException("the updater didn't start")
            }
            serve(cmd, toUpdater, frames, image, k, onProgress)
        } finally {
            updater = null
            calm()
        }
        PacketLogBus.log("BLE", "The watch has the new firmware")
    }

    private suspend fun serve(
        cmd: BluetoothGattCharacteristic, to: BluetoothGattCharacteristic, frames: Channel<Wp2LinkCodec.Frame>,
        image: RandomAccessFile, k: ByteArray, onProgress: suspend (Int) -> Unit
    ) {
        val size = image.length()
        var sent = 0L
        var pct = -1
        while (true) {
            val f = withTimeoutOrNull(UPDATER_SILENT_MS) { frames.receiveCatching().getOrNull() }
                ?: throw UpdateException(if (closed.get()) "the connection was lost" else "the watch stopped asking")
            val body = runCatching { Wp2LinkCodec.decrypt(k, f.body) }.getOrNull() ?: continue
            if (f.c2 == OtaProtocol.WHOLE && body.firstOrNull() != ONE_OK) throw UpdateException("the watch found the image damaged")
            val want = if (f.c2 == OtaProtocol.WANT) OtaProtocol.parseWant(body) else null
            if (f.c2 == OtaProtocol.WHOLE || want?.length == 0) { // either may come first: the watch waits for this one
                if (!write(cmd, Wp2LinkCodec.buildFrame(Wp2LinkCodec.SYSTEM, OtaProtocol.END, OtaProtocol.ONE, k), false)) {
                    throw UpdateException("the last word didn't reach the watch")
                }
                PacketLogBus.log("BLE", "Update: ${sent / 1024} of ${size / 1024} KB were new")
                onProgress(100)
                withTimeoutOrNull(RESTART_MS) { while (!closed.get()) delay(200) }
                return
            }
            if (want == null) continue
            if (want.offset + want.length > size) throw UpdateException("the watch asked past the image's end")
            val count = OtaProtocol.pieces(want.length)
            for (i in 0 until count) {
                val data = ByteArray(minOf(OtaProtocol.PIECE, want.length - i * OtaProtocol.PIECE))
                image.seek(want.offset + i * OtaProtocol.PIECE)
                image.readFully(data)
                if (!write(to, OtaProtocol.part(count, i + 1, data), false)) throw UpdateException("the connection was lost")
            }
            sent += want.length
            val now = ((want.offset + want.length) * 100 / size).toInt().coerceIn(0, 99) // (it skips what it has already)
            if (now > pct) { pct = now; onProgress(now) }
        }
    }

    /** A session with the stock firmware: its key. The watch answers a first BIND only once its own question is open. */
    private suspend fun session(cmd: BluetoothGattCharacteristic, frames: Channel<Wp2LinkCodec.Frame>, secret: ByteArray): ByteArray {
        repeat(3) {
            val mine = ByteArray(16).also { SecureRandom().nextBytes(it) }
            val said = raw(cmd, frames, OtaProtocol.PAIR, OtaProtocol.pairRequest(mine, secret), OtaProtocol.PAIR_REPLY, null, 6_000L)
                ?: return@repeat
            val auth = OtaProtocol.authKey(mine, said, secret) ?: throw UpdateException("the watch has another pairing key")
            reply(cmd, frames, OtaProtocol.BIND, OtaProtocol.PHONE, OtaProtocol.BIND_REPLY, auth, 2_000L)
                ?: reply(cmd, frames, OtaProtocol.BIND, OtaProtocol.PHONE, OtaProtocol.BIND_REPLY, auth) ?: return@repeat
            val nonce = reply(cmd, frames, OtaProtocol.NONCE, OtaProtocol.ONE, OtaProtocol.NONCE_REPLY, auth) ?: return@repeat
            if (nonce.size < 16) return@repeat
            val k = OtaProtocol.sessionKey(nonce, auth)
            reply(cmd, frames, OtaProtocol.CONFIRM, OtaProtocol.ONE, OtaProtocol.CONFIRM_REPLY, k) ?: return@repeat
            return k
        }
        throw UpdateException("the watch didn't open its updater")
    }

    private suspend fun reply(
        to: BluetoothGattCharacteristic, frames: Channel<Wp2LinkCodec.Frame>, c2: Int, payload: ByteArray, expect: Int,
        k: ByteArray, waitMs: Long = 8_000L
    ): ByteArray? = raw(to, frames, c2, payload, expect, k, waitMs)?.let { runCatching { Wp2LinkCodec.decrypt(k, it) }.getOrNull() }

    private suspend fun raw(
        to: BluetoothGattCharacteristic, frames: Channel<Wp2LinkCodec.Frame>, c2: Int, payload: ByteArray, expect: Int,
        k: ByteArray?, waitMs: Long
    ): ByteArray? {
        if (!write(to, Wp2LinkCodec.buildFrame(Wp2LinkCodec.SYSTEM, c2, payload, k), false)) return null
        return withTimeoutOrNull(waitMs) {
            var body: ByteArray? = null
            while (body == null) {
                val f = frames.receiveCatching().getOrNull() ?: break
                if (f.c2 == expect) body = f.body
            }
            body
        }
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
            val pause = pace()
            withTimeoutOrNull(pause) { stir.receive() } // (or as soon as the pace changes)
        }
    }

    private suspend fun ping(): ByteArray? =
        key?.let { ask(Wp2LinkCodec.buildPingFrame(it), Wp2LinkCodec.PING_REPLY, 2_000L) }

    private suspend fun ask(frame: ByteArray, reply: Int, timeoutMs: Long): ByteArray? = askLock.withLock {
        val d = CompletableDeferred<ByteArray>()
        waiting = Waiting(reply, listOf(d))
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
        if (uuid == OtaProtocol.OTA_N) {
            val u = updater ?: return
            for (fr in updaterParser.feed(value)) u.trySend(fr)
            return
        }
        if (uuid != Wp2LinkCodec.CMD_N) return
        for (fr in parser.feed(value)) {
            if (fr.c1 != Wp2LinkCodec.SYSTEM) continue // the maker's app shares the link
            val u = updater
            if (u != null && fr.c2 != Wp2LinkCodec.STUB_EVENT) u.trySend(fr)
            else if (fr.c2 == Wp2LinkCodec.STUB_EVENT) {
                val ev = runCatching { Wp2LinkCodec.parseEvent(k, fr.body) }.getOrNull() ?: continue
                val rested = busyUntil < SystemClock.elapsedRealtime()
                busyUntil = SystemClock.elapsedRealtime() + STAY_BUSY_MS
                if (rested) stir.trySend(Unit)
                messages.trySend(ev.data)
            } else {
                val w = waiting
                if (w == null || w.reply != fr.c2) continue
                val body = runCatching { Wp2LinkCodec.decrypt(k, fr.body) }.getOrNull() ?: continue
                w.said.firstOrNull { !it.isCompleted }?.complete(body) // (the watch answers in the order it was asked)
            }
        }
    }

    private companion object {
        const val CONNECT_MS = 20_000L
        const val FAST_MS = 10L // (each ping also waits for its answer)
        const val BUSY_MS = 200L // for STAY_BUSY_MS after the watch said something: a finger is on it
        const val IDLE_MS = 15_000L // else only to see that it's there: every ping wakes the watch and costs its battery
        const val STAY_BUSY_MS = 10_000L
        const val UPDATE_MS = 30 * 60_000L
        const val UPDATER_SILENT_MS = 90_000L // it may be erasing its flash
        const val RESTART_MS = 20_000L
        const val ONE_OK: Byte = 1
        val SECRET = Regex("GETSECRET:([0-9a-fA-F]{32}),OK")
    }
}
