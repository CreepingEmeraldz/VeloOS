package com.idk.companion.service

import android.annotation.SuppressLint
import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.Service
import android.bluetooth.BluetoothAdapter
import android.bluetooth.BluetoothDevice
import android.bluetooth.BluetoothGatt
import android.bluetooth.BluetoothGattCallback
import android.bluetooth.BluetoothGattCharacteristic
import android.bluetooth.BluetoothGattDescriptor
import android.bluetooth.BluetoothManager
import android.bluetooth.BluetoothProfile
import android.bluetooth.le.ScanCallback
import android.bluetooth.le.ScanResult
import android.content.ActivityNotFoundException
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.os.Build
import android.os.IBinder
import androidx.core.app.NotificationCompat
import com.idk.companion.protocol.ConnectionState
import com.idk.companion.protocol.ImaAdpcmDecoder
import com.idk.companion.protocol.PacketLogBus
import com.idk.companion.protocol.R1Protocol
import com.idk.companion.protocol.Wp2LinkCodec
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.cancel
import kotlinx.coroutines.delay
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import kotlinx.coroutines.withTimeoutOrNull
import java.io.ByteArrayOutputStream
import java.io.File
import java.util.Locale

class BleWatchService : Service() {
    companion object {
        const val ACTION_CONNECT = "com.idk.companion.ACTION_CONNECT"
        const val ACTION_DISCONNECT = "com.idk.companion.ACTION_DISCONNECT"
        const val ACTION_SYNC_FAVS = "com.idk.companion.ACTION_SYNC_FAVS"
        const val ACTION_PUSH_MEDIA = "com.idk.companion.ACTION_PUSH_MEDIA"
        const val ACTION_TEST_GEMINI = "com.idk.companion.ACTION_TEST_GEMINI"
        private const val CH_ID = "idk_companion_ble"
        private const val NOTIF_ID = 1001
        private const val PREFS = "idk_companion_prefs"
        private const val KEY_MAC = "watch_mac"
        private const val KEY_SECRET = "watch_secret"
        const val KEY_AUTO_RECONNECT = "auto_reconnect"

        @Volatile
        var instance: BleWatchService? = null
            private set
    }

    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.IO)
    private val txMutex = Mutex()
    private val parser = Wp2LinkCodec.FrameParser()
    private val shellBuf = StringBuilder()

    private var gatt: BluetoothGatt? = null
    private var cmdW: BluetoothGattCharacteristic? = null
    private var shellW: BluetoothGattCharacteristic? = null
    private var sessionKey: ByteArray? = null
    private var mtuSize = 23

    private var servicesReady: CompletableDeferred<Boolean>? = null
    private var descWriteDone: CompletableDeferred<Boolean>? = null
    private var secretReply: CompletableDeferred<String>? = null

    private var loopJob: Job? = null
    private var scanJob: Job? = null
    private var reconnectJob: Job? = null
    private var voiceBoostUntil = 0L

    private data class VoiceAsm(val noteKey: Long, var rate: Int, val buf: ByteArrayOutputStream = ByteArrayOutputStream())
    private var voiceAsm: VoiceAsm? = null

    override fun onCreate() {
        super.onCreate()
        instance = this
        createNotificationChannel()
        startAsForeground("Ready to connect")
    }

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        when (intent?.action) {
            ACTION_CONNECT -> {
                reconnectJob?.cancel()
                startScanOrConnect()
            }
            ACTION_DISCONNECT -> {
                reconnectJob?.cancel()
                closeGatt()
                PacketLogBus.setState(ConnectionState.DISCONNECTED, "Disconnected")
                PacketLogBus.log("BLE", "Disconnected by user")
            }
            ACTION_SYNC_FAVS -> scope.launch { DialerBridge.syncFavorites(this@BleWatchService) }
            ACTION_PUSH_MEDIA -> scope.launch { MediaBridge.pushAll(this@BleWatchService) }
            ACTION_TEST_GEMINI -> scope.launch { launchPhoneAssistant() }
            else -> {
                if (autoReconnectEnabled() && PacketLogBus.state.value == ConnectionState.DISCONNECTED) {
                    startScanOrConnect()
                }
            }
        }
        return START_STICKY
    }

    override fun onDestroy() {
        instance = null
        reconnectJob?.cancel()
        scanJob?.cancel()
        loopJob?.cancel()
        closeGatt()
        scope.cancel()
        super.onDestroy()
    }

    private fun autoReconnectEnabled(): Boolean =
        getSharedPreferences(PREFS, Context.MODE_PRIVATE).getBoolean(KEY_AUTO_RECONNECT, true)

    private fun createNotificationChannel() {
        val mgr = getSystemService(NotificationManager::class.java)
        val ch = NotificationChannel(CH_ID, "IDK Companion BLE", NotificationManager.IMPORTANCE_LOW)
        ch.description = "Maintains CMF Watch Pro 2 R1 link"
        mgr.createNotificationChannel(ch)
    }

    private fun buildNotification(text: String): Notification =
        NotificationCompat.Builder(this, CH_ID)
            .setSmallIcon(android.R.drawable.stat_sys_data_bluetooth)
            .setContentTitle("IDK Companion")
            .setContentText(text)
            .setOngoing(true)
            .build()

    private fun startAsForeground(text: String) {
        val notif = buildNotification(text)
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            startForeground(NOTIF_ID, notif, ServiceInfo.FOREGROUND_SERVICE_TYPE_CONNECTED_DEVICE)
        } else {
            startForeground(NOTIF_ID, notif)
        }
    }

    private fun updateNotification(text: String) {
        getSystemService(NotificationManager::class.java).notify(NOTIF_ID, buildNotification(text))
    }

    @SuppressLint("MissingPermission")
    private fun startScanOrConnect() {
        val btMgr = getSystemService(BluetoothManager::class.java)
        val adapter: BluetoothAdapter? = btMgr?.adapter
        if (adapter == null || !adapter.isEnabled) {
            PacketLogBus.setState(ConnectionState.DISCONNECTED, "Bluetooth is off")
            PacketLogBus.log("BLE", "Bluetooth adapter unavailable or off")
            return
        }

        val savedMac = getSharedPreferences(PREFS, Context.MODE_PRIVATE).getString(KEY_MAC, null)
        if (!savedMac.isNullOrBlank()) {
            try {
                val dev = adapter.getRemoteDevice(savedMac)
                PacketLogBus.log("BLE", "Connecting saved watch $savedMac")
                connectDevice(dev)
                return
            } catch (_: IllegalArgumentException) {
                // Fall through to scan
            }
        }

        val scanner = adapter.bluetoothLeScanner ?: run {
            PacketLogBus.log("BLE", "BLE scanner unavailable")
            return
        }
        scanJob?.cancel()
        PacketLogBus.setState(ConnectionState.SCANNING, "Scanning for CMF Watch Pro 2...")
        PacketLogBus.log("BLE", "Scanning for CMF Watch Pro 2")
        updateNotification("Scanning...")

        val cb = object : ScanCallback() {
            override fun onScanResult(callbackType: Int, result: ScanResult) {
                val name = result.device.name ?: result.scanRecord?.deviceName ?: ""
                if (name.lowercase(Locale.US).contains("cmf")) {
                    scanner.stopScan(this)
                    scanJob?.cancel()
                    getSharedPreferences(PREFS, Context.MODE_PRIVATE).edit()
                        .putString(KEY_MAC, result.device.address)
                        .apply()
                    PacketLogBus.log("BLE", "Found $name (${result.device.address})")
                    connectDevice(result.device)
                }
            }

            override fun onScanFailed(errorCode: Int) {
                PacketLogBus.setState(ConnectionState.DISCONNECTED, "Scan failed ($errorCode)")
                PacketLogBus.log("BLE", "Scan failed code=$errorCode")
                scheduleReconnect()
            }
        }

        try {
            scanner.startScan(cb)
        } catch (sec: SecurityException) {
            PacketLogBus.setState(ConnectionState.DISCONNECTED, "Bluetooth permission missing")
            PacketLogBus.log("BLE", "Missing scan permission: ${sec.message}")
            return
        }

        scanJob = scope.launch {
            delay(15_000)
            runCatching { scanner.stopScan(cb) }
            if (PacketLogBus.state.value == ConnectionState.SCANNING) {
                PacketLogBus.setState(ConnectionState.DISCONNECTED, "Watch not found")
                PacketLogBus.log("BLE", "Scan timeout")
                scheduleReconnect()
            }
        }
    }

    @SuppressLint("MissingPermission")
    private fun connectDevice(device: BluetoothDevice) {
        closeGatt()
        parser.reset()
        shellBuf.setLength(0)
        PacketLogBus.setState(ConnectionState.CONNECTING, "Connecting ${device.address}...")
        updateNotification("Connecting...")

        servicesReady = CompletableDeferred()
        gatt = try {
            device.connectGatt(this, false, gattCallback, BluetoothDevice.TRANSPORT_LE)
        } catch (sec: SecurityException) {
            PacketLogBus.setState(ConnectionState.DISCONNECTED, "Connect permission missing")
            PacketLogBus.log("BLE", "Missing connect permission: ${sec.message}")
            null
        }
    }

    private fun closeGatt() {
        loopJob?.cancel()
        loopJob = null
        val old = gatt
        gatt = null
        cmdW = null
        shellW = null
        runCatching {
            @SuppressLint("MissingPermission")
            old?.disconnect()
        }
        runCatching {
            @SuppressLint("MissingPermission")
            old?.close()
        }
    }

    private fun scheduleReconnect(delayMs: Long = 5_000L) {
        if (!autoReconnectEnabled()) return
        reconnectJob?.cancel()
        reconnectJob = scope.launch {
            PacketLogBus.log("BLE", "Reconnecting in ${delayMs / 1000}s...")
            delay(delayMs)
            if (PacketLogBus.state.value == ConnectionState.DISCONNECTED && autoReconnectEnabled()) {
                startScanOrConnect()
            }
        }
    }

    private val gattCallback = object : BluetoothGattCallback() {
        @SuppressLint("MissingPermission")
        override fun onConnectionStateChange(g: BluetoothGatt, status: Int, newState: Int) {
            if (newState == BluetoothProfile.STATE_CONNECTED) {
                PacketLogBus.log("BLE", "Connected (status=$status), requesting MTU 247")
                g.requestMtu(247)
            } else if (newState == BluetoothProfile.STATE_DISCONNECTED) {
                PacketLogBus.setState(ConnectionState.DISCONNECTED, "Disconnected")
                PacketLogBus.log("BLE", "Disconnected (status=$status)")
                updateNotification("Disconnected")
                servicesReady?.complete(false)
                loopJob?.cancel()
                closeGatt()
                scheduleReconnect()
            }
        }

        @SuppressLint("MissingPermission")
        override fun onMtuChanged(g: BluetoothGatt, mtu: Int, status: Int) {
            mtuSize = mtu
            PacketLogBus.log("BLE", "MTU=$mtu (status=$status), discovering services")
            g.discoverServices()
        }

        override fun onServicesDiscovered(g: BluetoothGatt, status: Int) {
            if (status == BluetoothGatt.GATT_SUCCESS) {
                servicesReady?.complete(true)
                scope.launch { setupChannel(g) }
            } else {
                PacketLogBus.log("BLE", "Service discovery failed: $status")
                servicesReady?.complete(false)
            }
        }

        override fun onDescriptorWrite(g: BluetoothGatt, descriptor: BluetoothGattDescriptor, status: Int) {
            descWriteDone?.complete(status == BluetoothGatt.GATT_SUCCESS)
        }

        @Deprecated("Deprecated in Java")
        override fun onCharacteristicChanged(g: BluetoothGatt, characteristic: BluetoothGattCharacteristic) {
            handleNotify(characteristic, characteristic.value ?: return)
        }

        override fun onCharacteristicChanged(g: BluetoothGatt, characteristic: BluetoothGattCharacteristic, value: ByteArray) {
            handleNotify(characteristic, value)
        }
    }

    private fun findChar(g: BluetoothGatt, uuid: java.util.UUID): BluetoothGattCharacteristic? {
        for (svc in g.services) {
            val ch = svc.getCharacteristic(uuid)
            if (ch != null) return ch
        }
        return null
    }

    @SuppressLint("MissingPermission")
    private suspend fun subscribeChar(g: BluetoothGatt, ch: BluetoothGattCharacteristic?): Boolean {
        if (ch == null) return false
        g.setCharacteristicNotification(ch, true)
        val cccd = ch.getDescriptor(Wp2LinkCodec.CCCD) ?: return true
        descWriteDone = CompletableDeferred()
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            g.writeDescriptor(cccd, BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE)
        } else {
            @Suppress("DEPRECATION")
            cccd.value = BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE
            @Suppress("DEPRECATION")
            g.writeDescriptor(cccd)
        }
        return withTimeoutOrNull(4_000L) { descWriteDone?.await() } ?: false
    }

    @SuppressLint("MissingPermission")
    private suspend fun writeRaw(ch: BluetoothGattCharacteristic?, data: ByteArray, withResponse: Boolean = false) {
        val g = gatt ?: return
        if (ch == null) return
        val needResp = withResponse || data.size > (mtuSize - 3)
        val writeType = if (needResp) BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT else BluetoothGattCharacteristic.WRITE_TYPE_NO_RESPONSE
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            g.writeCharacteristic(ch, data, writeType)
        } else {
            @Suppress("DEPRECATION")
            ch.writeType = writeType
            @Suppress("DEPRECATION")
            ch.value = data
            @Suppress("DEPRECATION")
            g.writeCharacteristic(ch)
        }
    }

    private suspend fun setupChannel(g: BluetoothGatt) {
        cmdW = findChar(g, Wp2LinkCodec.CMD_W)
        shellW = findChar(g, Wp2LinkCodec.SHELL_W)
        val cmdN = findChar(g, Wp2LinkCodec.CMD_N)
        val shellN = findChar(g, Wp2LinkCodec.SHELL_N)
        val dataN = findChar(g, Wp2LinkCodec.DATA_N)

        if (cmdW == null || cmdN == null || shellW == null || shellN == null || dataN == null) {
            PacketLogBus.log("BLE", "Missing required CMF GATT characteristics")
            closeGatt()
            PacketLogBus.setState(ConnectionState.DISCONNECTED, "Unsupported GATT profile")
            return
        }

        // Exact order from link.py: CMD_N, SHELL_N, DATA_N (marks phone ready), then 600 ms settle
        subscribeChar(g, cmdN)
        subscribeChar(g, shellN)
        subscribeChar(g, dataN)
        delay(600)

        var secretHex: String? = null
        for (attempt in 1..3) {
            secretReply = CompletableDeferred()
            shellBuf.setLength(0)
            writeRaw(shellW, "AT GETSECRET\r\n".toByteArray(Charsets.US_ASCII), withResponse = true)
            val reply = withTimeoutOrNull(4_000L) { secretReply?.await() }
            if (!reply.isNullOrBlank()) {
                secretHex = reply
                break
            }
            PacketLogBus.log("BLE", "GETSECRET attempt $attempt timed out")
        }

        if (secretHex == null) {
            secretHex = getSharedPreferences(PREFS, Context.MODE_PRIVATE).getString(KEY_SECRET, null)
            if (secretHex != null) PacketLogBus.log("BLE", "Reusing cached pairing secret")
        } else {
            getSharedPreferences(PREFS, Context.MODE_PRIVATE).edit().putString(KEY_SECRET, secretHex).apply()
        }

        if (secretHex == null || secretHex.length != 32) {
            PacketLogBus.log("BLE", "Failed to read 32-hex GETSECRET")
            closeGatt()
            PacketLogBus.setState(ConnectionState.DISCONNECTED, "Key exchange failed")
            return
        }

        sessionKey = Wp2LinkCodec.hexToBytes(secretHex)
        val label = runCatching { g.device.address }.getOrDefault("Connected")
        PacketLogBus.setState(ConnectionState.CONNECTED, "Connected · $label")
        PacketLogBus.log("BLE", "K-session ready (MTU=$mtuSize)")
        updateNotification("Connected to CMF Watch Pro 2")

        // Send initial time/timezone sync (R1T) + initial Favorites & Media push
        sendR1(R1Protocol.buildR1T(), "R1T sync")
        DialerBridge.syncFavorites(this)
        MediaBridge.pushAll(this)

        loopJob?.cancel()
        loopJob = scope.launch {
            while (isActive && gatt != null) {
                val key = sessionKey ?: break
                txMutex.withLock {
                    writeRaw(cmdW, Wp2LinkCodec.buildPingFrame(key), withResponse = false)
                }
                val period = if (System.currentTimeMillis() < voiceBoostUntil) 40L else 250L
                delay(period)
            }
        }
    }

    suspend fun sendR1(payload: ByteArray, label: String? = null): Boolean {
        val key = sessionKey ?: return false
        if (gatt == null || cmdW == null) return false
        return try {
            val frame = Wp2LinkCodec.buildMsgFrame(payload, key)
            txMutex.withLock {
                writeRaw(cmdW, frame, withResponse = false)
            }
            if (label != null) PacketLogBus.log("TX", label)
            true
        } catch (e: Exception) {
            PacketLogBus.log("TX-ERR", "${e.message}")
            false
        }
    }

    private fun handleNotify(ch: BluetoothGattCharacteristic, value: ByteArray) {
        when (ch.uuid) {
            Wp2LinkCodec.SHELL_N -> {
                val s = value.toString(Charsets.UTF_8)
                shellBuf.append(s)
                val full = shellBuf.toString()
                val match = Regex("GETSECRET:([0-9a-fA-F]{32}),OK").find(full)
                if (match != null) {
                    secretReply?.complete(match.groupValues[1])
                }
            }
            Wp2LinkCodec.CMD_N -> {
                val key = sessionKey ?: return
                val frames = parser.feed(value)
                for (fr in frames) {
                    if (fr.c1 == Wp2LinkCodec.SYSTEM && fr.c2 == Wp2LinkCodec.STUB_EVENT) {
                        val ev = runCatching { Wp2LinkCodec.parseEvent(key, fr.body) }.getOrNull() ?: continue
                        scope.launch { handleWatchR1(ev.data) }
                    }
                }
            }
        }
    }

    private suspend fun handleWatchR1(data: ByteArray) {
        if (data.size < 3 || data[0] != 'R'.code.toByte() || data[1] != '1'.code.toByte()) return
        when (data[2].toInt().toChar()) {
            'R' -> {
                val r = R1Protocol.parseR1R(data) ?: return
                PacketLogBus.log("RX R1R", "key=0x%08x text=\"%s\"".format(r.noteKey, r.text))
                val status = WatchNotificationListener.sendReply(r.noteKey, r.text)
                sendR1(R1Protocol.buildR1RAck(r.noteKey, status), "R1R ACK status=$status")
            }
            'V' -> {
                val v = R1Protocol.parseR1V(data) ?: return
                voiceBoostUntil = System.currentTimeMillis() + 5_000L
                if (v.isStart || voiceAsm == null || voiceAsm?.noteKey != v.noteKey) {
                    voiceAsm = VoiceAsm(v.noteKey, v.rate)
                    PacketLogBus.log("RX R1V", "start key=0x%08x rate=%d".format(v.noteKey, v.rate))
                }
                voiceAsm?.buf?.write(v.adpcm)
                if (v.isEnd) {
                    val asm = voiceAsm ?: return
                    voiceAsm = null
                    val adpcm = asm.buf.toByteArray()
                    val pcm = ImaAdpcmDecoder.decodeToPcm16(adpcm)
                    val outFile = File(filesDir, "voice_${"%08x".format(asm.noteKey)}_${System.currentTimeMillis()}.wav")
                    val ok = runCatching { ImaAdpcmDecoder.writeWav(pcm, asm.rate, outFile) }.isSuccess
                    if (ok) {
                        PacketLogBus.setLastVoiceWav(outFile)
                        PacketLogBus.log("RX R1V", "saved ${outFile.name} (${pcm.size} samples, ${adpcm.size} B ADPCM)")
                    } else {
                        PacketLogBus.log("RX R1V", "failed writing WAV")
                    }
                    sendR1(R1Protocol.buildR1VAck(asm.noteKey, if (ok) 1 else 0), "R1V ACK ok=$ok")
                }
            }
            'G' -> {
                val flags = R1Protocol.parseR1G(data) ?: return
                PacketLogBus.log("RX R1G", "flags=$flags -> launch Gemini / Voice Assistant")
                val ok = launchPhoneAssistant()
                sendR1(R1Protocol.buildR1GAck(if (ok) 1 else 0), "R1G ACK ok=$ok")
            }
            'M' -> {
                val m = R1Protocol.parseR1M(data) ?: return
                PacketLogBus.log("RX R1M", "cmd=${m.cmd} arg=${m.arg}")
                MediaBridge.handleCommand(this, m.cmd, m.arg)
            }
            'D' -> {
                when (val d = R1Protocol.parseR1D(data)) {
                    is R1Protocol.R1DRequest.Dial -> {
                        PacketLogBus.log("RX R1D", "dial=${d.number}")
                        DialerBridge.placeCall(this, d.number)
                    }
                    is R1Protocol.R1DRequest.SyncFavorites -> {
                        PacketLogBus.log("RX R1D", "sync favorites requested")
                        DialerBridge.syncFavorites(this)
                    }
                    null -> Unit
                }
            }
            'Q' -> {
                val prompt = if (data.size > 5) data.copyOfRange(5, data.size).toString(Charsets.UTF_8) else ""
                PacketLogBus.log("RX R1Q", "prompt=\"$prompt\" (connect AI bridge)")
            }
        }
    }

    private fun launchPhoneAssistant(): Boolean {
        val voiceIntent = Intent(Intent.ACTION_VOICE_COMMAND).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
        return try {
            startActivity(voiceIntent)
            PacketLogBus.log("GEMINI", "Launched ACTION_VOICE_COMMAND")
            true
        } catch (_: ActivityNotFoundException) {
            try {
                startActivity(Intent(Intent.ACTION_ASSIST).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK))
                PacketLogBus.log("GEMINI", "Launched ACTION_ASSIST fallback")
                true
            } catch (e: Exception) {
                PacketLogBus.log("GEMINI", "Launch failed: ${e.message}")
                false
            }
        }
    }
}
