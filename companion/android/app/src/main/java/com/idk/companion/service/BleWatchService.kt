package com.idk.companion.service

import android.Manifest
import android.annotation.SuppressLint
import android.app.KeyguardManager
import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.bluetooth.BluetoothAdapter
import android.bluetooth.BluetoothDevice
import android.bluetooth.BluetoothGatt
import android.bluetooth.BluetoothGattCallback
import android.bluetooth.BluetoothGattCharacteristic
import android.bluetooth.BluetoothGattDescriptor
import android.bluetooth.BluetoothManager
import android.bluetooth.BluetoothProfile
import android.bluetooth.le.BluetoothLeScanner
import android.bluetooth.le.ScanCallback
import android.bluetooth.le.ScanResult
import android.bluetooth.le.ScanSettings
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.content.pm.ServiceInfo
import android.os.Build
import android.os.IBinder
import android.os.PowerManager
import android.provider.Settings
import androidx.core.app.NotificationCompat
import androidx.core.content.ContextCompat
import com.idk.companion.protocol.ConnectionState
import com.idk.companion.protocol.DiscoveredWatch
import com.idk.companion.protocol.FigLinkBridge
import com.idk.companion.protocol.ImaAdpcmDecoder
import com.idk.companion.protocol.InstalledWasmApp
import com.idk.companion.protocol.PacketLogBus
import com.idk.companion.protocol.PendingAppRequest
import com.idk.companion.protocol.R1Protocol
import com.idk.companion.protocol.VoiceTranscriber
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
import java.util.UUID

class BleWatchService : Service() {
    companion object {
        const val ACTION_CONNECT = "com.idk.companion.ACTION_CONNECT"
        const val ACTION_CONNECT_MAC = "com.idk.companion.ACTION_CONNECT_MAC"
        const val ACTION_SCAN_ONLY = "com.idk.companion.ACTION_SCAN_ONLY"
        const val EXTRA_MAC = "extra_mac"
        const val ACTION_DISCONNECT = "com.idk.companion.ACTION_DISCONNECT"
        const val ACTION_SYNC_FAVS = "com.idk.companion.ACTION_SYNC_FAVS"
        const val ACTION_PUSH_MEDIA = "com.idk.companion.ACTION_PUSH_MEDIA"
        const val ACTION_TEST_GEMINI = "com.idk.companion.ACTION_TEST_GEMINI"
        const val ACTION_REFRESH_HEALTH = "com.idk.companion.ACTION_REFRESH_HEALTH"
        const val ACTION_REFRESH_APPS = "com.idk.companion.ACTION_REFRESH_APPS"
        const val ACTION_CLEAR_WALLPAPER = "com.idk.companion.ACTION_CLEAR_WALLPAPER"

        private const val CH_ID = "idk_companion_ble"
        private const val CH_URGENT_ID = "idk_companion_urgent"
        private const val NOTIF_ID = 1001
        private const val GEMINI_NOTIF_ID = 1002
        private const val PERM_NOTIF_ID = 1003

        const val PREFS_NAME = "idk_companion_prefs"
        private const val KEY_MAC = "watch_mac"
        private const val KEY_SECRET = "watch_secret"
        const val KEY_AUTO_RECONNECT = "auto_reconnect"
        const val KEY_GEMINI_API_KEY = "gemini_api_key"
        const val KEY_STORE_URL = "store_base_url"
        const val KEY_SOS_NUMBER = "sos_number"
        const val KEY_SOS_AUTO_CALL = "sos_auto_call"
        const val KEY_SOS_DRY_RUN = "sos_dry_run"
        private const val SOS_NOTIF_ID = 1004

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
    private var consoleWaiter: CompletableDeferred<String>? = null
    private var consoleWaitPrefix: String = ""
    private var collectingApps = false
    private val appListBuf = mutableListOf<InstalledWasmApp>()

    private var loopJob: Job? = null
    private var scanJob: Job? = null
    private var reconnectJob: Job? = null
    private var activeScanner: BluetoothLeScanner? = null
    private var activeScanCallback: ScanCallback? = null
    private var pollBoostUntil = 0L
    private var lastSenderAppId = "ai"

    private data class VoiceAsm(
        val noteKey: Long,
        var rate: Int,
        val buf: ByteArrayOutputStream = ByteArrayOutputStream()
    )
    private var voiceAsm: VoiceAsm? = null

    override fun onCreate() {
        super.onCreate()
        instance = this
        createNotificationChannels()
        startAsForeground("Ready to connect")
    }

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        when (intent?.action) {
            ACTION_CONNECT -> {
                reconnectJob?.cancel()
                startScanOrConnect(scanOnly = false)
            }
            ACTION_SCAN_ONLY -> {
                reconnectJob?.cancel()
                startScanOrConnect(scanOnly = true)
            }
            ACTION_CONNECT_MAC -> {
                val mac = intent.getStringExtra(EXTRA_MAC)
                reconnectJob?.cancel()
                if (!mac.isNullOrBlank()) connectByMac(mac)
            }
            ACTION_DISCONNECT -> {
                reconnectJob?.cancel()
                stopActiveScan()
                closeGatt()
                PacketLogBus.setState(ConnectionState.DISCONNECTED, "Disconnected")
                PacketLogBus.log("BLE", "Disconnected by user")
            }
            ACTION_SYNC_FAVS -> scope.launch { DialerBridge.syncFavorites(this@BleWatchService) }
            ACTION_PUSH_MEDIA -> scope.launch { MediaBridge.pushAll(this@BleWatchService) }
            ACTION_TEST_GEMINI -> scope.launch { launchPhoneAssistant() }
            ACTION_REFRESH_HEALTH -> scope.launch { requestTelemetry() }
            ACTION_REFRESH_APPS -> scope.launch { requestAppList() }
            ACTION_CLEAR_WALLPAPER -> scope.launch { clearWatchWallpaper() }
            else -> {
                if (autoReconnectEnabled() && PacketLogBus.state.value == ConnectionState.DISCONNECTED) {
                    startScanOrConnect(scanOnly = false)
                }
            }
        }
        return START_STICKY
    }

    override fun onDestroy() {
        instance = null
        reconnectJob?.cancel()
        stopActiveScan()
        loopJob?.cancel()
        closeGatt()
        scope.cancel()
        super.onDestroy()
    }

    private fun autoReconnectEnabled(): Boolean =
        getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE).getBoolean(KEY_AUTO_RECONNECT, true)

    private fun geminiApiKey(): String =
        getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE).getString(KEY_GEMINI_API_KEY, "").orEmpty().trim()

    private fun createNotificationChannels() {
        val mgr = getSystemService(NotificationManager::class.java)
        val ch = NotificationChannel(CH_ID, "IDK Companion BLE", NotificationManager.IMPORTANCE_LOW).apply {
            description = "Maintains CMF Watch Pro 2 R1 & figOS Link bridge"
        }
        val urgent = NotificationChannel(CH_URGENT_ID, "Watch Assistant & Requests", NotificationManager.IMPORTANCE_HIGH).apply {
            description = "Opens Gemini from lock screen and alerts app permission requests"
            lockscreenVisibility = Notification.VISIBILITY_PUBLIC
        }
        mgr.createNotificationChannel(ch)
        mgr.createNotificationChannel(urgent)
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

    private fun hasConnectPerm(): Boolean =
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
            ContextCompat.checkSelfPermission(this, Manifest.permission.BLUETOOTH_CONNECT) == PackageManager.PERMISSION_GRANTED
        } else true

    private fun hasScanPerm(): Boolean =
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
            ContextCompat.checkSelfPermission(this, Manifest.permission.BLUETOOTH_SCAN) == PackageManager.PERMISSION_GRANTED
        } else {
            ContextCompat.checkSelfPermission(this, Manifest.permission.ACCESS_FINE_LOCATION) == PackageManager.PERMISSION_GRANTED
        }

    private fun isWatchNameMatch(name: String): Boolean {
        val lower = name.lowercase(Locale.US)
        return lower.contains("cmf") || lower.contains("watch") ||
            lower.contains("wp2") || lower.contains("nothing") || lower.contains("figos")
    }

    private fun scanErrorLabel(code: Int): String = when (code) {
        ScanCallback.SCAN_FAILED_ALREADY_STARTED -> "ALREADY_STARTED"
        ScanCallback.SCAN_FAILED_APPLICATION_REGISTRATION_FAILED -> "APP_REG_FAILED"
        ScanCallback.SCAN_FAILED_INTERNAL_ERROR -> "INTERNAL_ERROR"
        ScanCallback.SCAN_FAILED_FEATURE_UNSUPPORTED -> "FEATURE_UNSUPPORTED"
        else -> "CODE_$code"
    }

    @SuppressLint("MissingPermission")
    private fun stopActiveScan() {
        scanJob?.cancel()
        scanJob = null
        val cb = activeScanCallback
        val sc = activeScanner
        activeScanCallback = null
        activeScanner = null
        if (cb != null && sc != null) {
            runCatching { sc.stopScan(cb) }
        }
    }

    @SuppressLint("MissingPermission")
    private fun connectByMac(mac: String) {
        val btMgr = getSystemService(BluetoothManager::class.java)
        val adapter: BluetoothAdapter? = btMgr?.adapter
        if (adapter == null || !adapter.isEnabled) {
            PacketLogBus.setState(ConnectionState.DISCONNECTED, "Bluetooth is off")
            PacketLogBus.log("BLE", "Bluetooth adapter unavailable or off")
            return
        }
        if (!hasConnectPerm()) {
            PacketLogBus.setState(ConnectionState.DISCONNECTED, "Bluetooth connect permission missing")
            PacketLogBus.log("BLE", "Missing BLUETOOTH_CONNECT permission")
            return
        }
        stopActiveScan()
        try {
            val dev = adapter.getRemoteDevice(mac)
            getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE).edit().putString(KEY_MAC, mac).apply()
            PacketLogBus.log("BLE", "Direct connect chosen watch $mac")
            connectDevice(dev)
        } catch (e: Exception) {
            PacketLogBus.setState(ConnectionState.DISCONNECTED, "Invalid MAC address")
            PacketLogBus.log("BLE", "Direct connect failed for $mac: ${e.message}")
        }
    }

    @SuppressLint("MissingPermission")
    private fun collectKnownDevices(btMgr: BluetoothManager, adapter: BluetoothAdapter): BluetoothDevice? {
        var matchedConnected: BluetoothDevice? = null
        var matchedBonded: BluetoothDevice? = null
        if (!hasConnectPerm()) {
            PacketLogBus.log("BLE", "Missing BLUETOOTH_CONNECT; cannot read connected/paired devices")
            return null
        }
        val connectedList = try {
            btMgr.getConnectedDevices(BluetoothProfile.GATT)
        } catch (sec: SecurityException) {
            PacketLogBus.log("BLE", "getConnectedDevices denied: ${sec.message}")
            emptyList()
        }
        PacketLogBus.log("BLE", "GATT connected devices: ${connectedList.size}")
        for (dev in connectedList) {
            val name = runCatching { dev.name }.getOrNull().orEmpty().ifBlank { "Unnamed" }
            PacketLogBus.log("GATT", "$name (${dev.address})")
            PacketLogBus.upsertDiscovered(DiscoveredWatch(name, dev.address, "Connected"))
            if (matchedConnected == null && isWatchNameMatch(name)) matchedConnected = dev
        }
        val bondedSet = try {
            adapter.bondedDevices ?: emptySet()
        } catch (sec: SecurityException) {
            PacketLogBus.log("BLE", "bondedDevices denied: ${sec.message}")
            emptySet()
        }
        PacketLogBus.log("BLE", "Bonded BT devices: ${bondedSet.size}")
        for (dev in bondedSet) {
            val name = runCatching { dev.name }.getOrNull().orEmpty().ifBlank { "Unnamed" }
            PacketLogBus.log("PAIR", "$name (${dev.address})")
            PacketLogBus.upsertDiscovered(DiscoveredWatch(name, dev.address, "Paired"))
            if (matchedBonded == null && isWatchNameMatch(name)) matchedBonded = dev
        }
        return matchedConnected ?: matchedBonded
    }

    @SuppressLint("MissingPermission")
    private fun startScanOrConnect(scanOnly: Boolean = false) {
        val btMgr = getSystemService(BluetoothManager::class.java)
        val adapter: BluetoothAdapter? = btMgr?.adapter
        if (adapter == null || !adapter.isEnabled) {
            PacketLogBus.setState(ConnectionState.DISCONNECTED, "Bluetooth is off")
            PacketLogBus.log("BLE", "Bluetooth adapter unavailable or off")
            return
        }
        stopActiveScan()
        if (scanOnly) PacketLogBus.clearDiscovered()

        if (!scanOnly) {
            val savedMac = getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE).getString(KEY_MAC, null)
            if (!savedMac.isNullOrBlank() && hasConnectPerm()) {
                try {
                    val dev = adapter.getRemoteDevice(savedMac)
                    PacketLogBus.log("BLE", "Connecting saved watch $savedMac")
                    connectDevice(dev)
                    return
                } catch (e: Exception) {
                    PacketLogBus.log("BLE", "Saved MAC failed ($savedMac): ${e.message}")
                }
            }
        }

        val matchedKnown = collectKnownDevices(btMgr, adapter)
        if (!scanOnly && matchedKnown != null) {
            val name = runCatching { matchedKnown.name }.getOrNull().orEmpty().ifBlank { "Watch" }
            getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE).edit().putString(KEY_MAC, matchedKnown.address).apply()
            PacketLogBus.log("BLE", "Auto-matched known device $name (${matchedKnown.address})")
            connectDevice(matchedKnown)
            return
        }

        if (!hasScanPerm()) {
            val missing = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) "BLUETOOTH_SCAN" else "ACCESS_FINE_LOCATION"
            if (!scanOnly) PacketLogBus.setState(ConnectionState.DISCONNECTED, "Missing $missing")
            PacketLogBus.log("BLE", "Cannot start BLE scan: missing $missing")
            return
        }
        val scanner = adapter.bluetoothLeScanner ?: run {
            PacketLogBus.log("BLE", "BLE scanner unavailable")
            return
        }
        val loggedAddrs = HashSet<String>()
        val cb = object : ScanCallback() {
            override fun onScanResult(callbackType: Int, result: ScanResult) {
                val dev = result.device
                val addr = dev.address
                val name = (runCatching { dev.name }.getOrNull() ?: result.scanRecord?.deviceName).orEmpty().ifBlank { "Unnamed" }
                PacketLogBus.upsertDiscovered(DiscoveredWatch(name, addr, "BLE Scan", result.rssi))
                if (loggedAddrs.add(addr)) PacketLogBus.log("SCAN", "$name ($addr) rssi=${result.rssi}")
                if (!scanOnly && isWatchNameMatch(name)) {
                    stopActiveScan()
                    getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE).edit().putString(KEY_MAC, addr).apply()
                    PacketLogBus.log("BLE", "Matched BLE device $name ($addr)")
                    connectDevice(dev)
                }
            }

            override fun onScanFailed(errorCode: Int) {
                val label = scanErrorLabel(errorCode)
                stopActiveScan()
                if (!scanOnly) PacketLogBus.setState(ConnectionState.DISCONNECTED, "Scan failed ($label)")
                PacketLogBus.log("BLE", "onScanFailed($errorCode: $label)")
                if (!scanOnly) scheduleReconnect()
            }
        }
        val settings = ScanSettings.Builder().setScanMode(ScanSettings.SCAN_MODE_LOW_LATENCY).build()
        if (!scanOnly) {
            PacketLogBus.setState(ConnectionState.SCANNING, "Scanning nearby BLE...")
            updateNotification("Scanning...")
        }
        try {
            activeScanner = scanner
            activeScanCallback = cb
            scanner.startScan(null, settings, cb)
            PacketLogBus.log("BLE", "Unfiltered LOW_LATENCY BLE scan started")
        } catch (sec: SecurityException) {
            activeScanner = null
            activeScanCallback = null
            if (!scanOnly) PacketLogBus.setState(ConnectionState.DISCONNECTED, "Bluetooth scan permission missing")
            PacketLogBus.log("BLE", "startScan denied: ${sec.message}")
            return
        }
        scanJob = scope.launch {
            delay(15_000)
            stopActiveScan()
            PacketLogBus.log("BLE", "BLE scan finished (${loggedAddrs.size} unique nearby)")
            if (!scanOnly && PacketLogBus.state.value == ConnectionState.SCANNING) {
                PacketLogBus.setState(ConnectionState.DISCONNECTED, "Watch not found")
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

    private fun findChar(g: BluetoothGatt, uuid: UUID): BluetoothGattCharacteristic? {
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
            secretHex = getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE).getString(KEY_SECRET, null)
            if (secretHex != null) PacketLogBus.log("BLE", "Reusing cached pairing secret")
        } else {
            getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE).edit().putString(KEY_SECRET, secretHex).apply()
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

        // Instant startup sync: Time, Favorites, Media, Telemetry, Installed WASM Apps
        sendR1(R1Protocol.buildR1T(), "R1T sync")
        DialerBridge.syncFavorites(this)
        MediaBridge.pushAll(this)
        requestTelemetry()
        requestAppList()

        loopJob?.cancel()
        loopJob = scope.launch {
            while (isActive && gatt != null) {
                val key = sessionKey ?: break
                txMutex.withLock {
                    writeRaw(cmdW, Wp2LinkCodec.buildPingFrame(key), withResponse = false)
                }
                val period = if (System.currentTimeMillis() < pollBoostUntil) 35L else 250L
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

    suspend fun requestTelemetry() {
        sendR1(R1Protocol.buildR1HRequest(), "R1H telemetry req")
    }

    suspend fun requestAppList() {
        collectingApps = true
        appListBuf.clear()
        sendR1(FigLinkBridge.buildAppList(), "LINK app list")
    }

    suspend fun removeWasm(appId: String) {
        sendR1(FigLinkBridge.buildAppRemove(appId), "LINK app remove $appId")
        delay(600)
        requestAppList()
    }

    suspend fun uploadWallpaper(rgb565: ByteArray, w: Int, h: Int): Boolean {
        if (sessionKey == null || gatt == null) {
            PacketLogBus.log("R1W", "Watch not connected")
            return false
        }
        val chunks = R1Protocol.buildR1WChunks(rgb565)
        pollBoostUntil = System.currentTimeMillis() + 30_000L
        PacketLogBus.setTransfer(true, "Uploading wallpaper (${w}x${h})", 0)
        val okBegin = sendR1(R1Protocol.buildR1WBegin(w, h), "R1W begin ${w}x${h}")
        if (!okBegin) {
            PacketLogBus.setTransfer(false)
            return false
        }
        delay(40)
        chunks.forEachIndexed { idx, pkt ->
            if (!sendR1(pkt, null)) {
                PacketLogBus.setTransfer(false)
                PacketLogBus.log("R1W", "Chunk $idx failed")
                return false
            }
            if (idx % 12 == 0 || idx == chunks.lastIndex) {
                val pct = ((idx + 1) * 100) / chunks.size
                PacketLogBus.setTransfer(true, "Uploading wallpaper $pct%", pct)
            }
            delay(28)
        }
        val okCommit = sendR1(R1Protocol.buildR1WCommit(), "R1W commit (${chunks.size} chunks)")
        PacketLogBus.setTransfer(false)
        return okCommit
    }

    suspend fun clearWatchWallpaper() {
        sendR1(R1Protocol.buildR1WClear(), "R1W clear")
    }

    suspend fun installWasm(wasmBytes: ByteArray, version: Int = 0): Boolean {
        if (sessionKey == null || gatt == null) {
            PacketLogBus.log("LINK", "Watch not connected")
            return false
        }
        if (wasmBytes.isEmpty() || wasmBytes.size > FigLinkBridge.WASM_SIZE_MAX) {
            PacketLogBus.log("LINK", "Invalid .wasm size: ${wasmBytes.size} B (max 256 KiB)")
            return false
        }
        val crc = FigLinkBridge.crc32Value(wasmBytes)
        val dataLines = FigLinkBridge.buildAppDataLines(wasmBytes)
        pollBoostUntil = System.currentTimeMillis() + 45_000L
        PacketLogBus.setTransfer(true, "Installing app (0%)", 0)

        consoleWaitPrefix = "@OK app begin"
        consoleWaiter = CompletableDeferred()
        sendR1(FigLinkBridge.buildAppBegin(wasmBytes.size, crc, version), "LINK app begin ${wasmBytes.size} B")
        val beginAck = withTimeoutOrNull(12_000L) { consoleWaiter?.await() }
        if (beginAck == null || !beginAck.startsWith("@OK app begin")) {
            PacketLogBus.log("LINK", "app begin failed: ${beginAck ?: "timeout"}")
            PacketLogBus.setTransfer(false)
            return false
        }

        dataLines.forEachIndexed { idx, line ->
            sendR1(line, null)
            if (idx % 20 == 0 || idx == dataLines.lastIndex) {
                val pct = ((idx + 1) * 100) / dataLines.size
                PacketLogBus.setTransfer(true, "Installing app ($pct%)", pct)
            }
            delay(25)
        }
        delay(250)

        consoleWaitPrefix = "@APP "
        consoleWaiter = CompletableDeferred()
        sendR1(FigLinkBridge.buildAppEnd(), "LINK app end")
        val res = withTimeoutOrNull(30_000L) { consoleWaiter?.await() }
        PacketLogBus.setTransfer(false)
        PacketLogBus.log("LINK", "Install result: ${res ?: "timeout"}")
        delay(500)
        requestAppList()
        return res?.startsWith("@APP installed") == true
    }

    fun approvePendingRequest(reqId: String, allow: Boolean) {
        val req = PacketLogBus.removePendingRequest(reqId) ?: return
        FigLinkBridge.setAppAllowed(this, req.appId, allow)
        scope.launch {
            if (allow) {
                PacketLogBus.log("LINK", "Approved ${req.appId} — fulfilling request")
                val answer = FigLinkBridge.fulfillRequest(geminiApiKey(), req.appId, req.prompt)
                sendR1(R1Protocol.buildR1C(req.appId), "R1C ${req.appId}")
                for (pkt in R1Protocol.buildR1AChunks(req.reqId, answer)) {
                    sendR1(pkt, null)
                    delay(45)
                }
                PacketLogBus.log("LINK", "Sent R1A reply to ${req.appId}")
            } else {
                PacketLogBus.log("LINK", "Denied ${req.appId}")
                for (pkt in R1Protocol.buildR1AChunks(req.reqId, "Denied on phone", isError = true)) {
                    sendR1(pkt, null)
                    delay(40)
                }
            }
        }
    }

    private fun handleNotify(ch: BluetoothGattCharacteristic, value: ByteArray) {
        when (ch.uuid) {
            Wp2LinkCodec.SHELL_N -> {
                val s = value.toString(Charsets.UTF_8)
                shellBuf.append(s)
                val full = shellBuf.toString()
                val match = Regex("GETSECRET:([0-9a-fA-F]{32}),OK").find(full)
                if (match != null) secretReply?.complete(match.groupValues[1])
            }
            Wp2LinkCodec.CMD_N -> {
                val key = sessionKey ?: return
                val frames = parser.feed(value)
                for (fr in frames) {
                    if (fr.c1 == Wp2LinkCodec.SYSTEM && fr.c2 == Wp2LinkCodec.STUB_EVENT) {
                        val ev = runCatching { Wp2LinkCodec.parseEvent(key, fr.body) }.getOrNull() ?: continue
                        scope.launch { handleWatchPayload(ev.data) }
                    }
                }
            }
        }
    }

    private suspend fun handleWatchPayload(data: ByteArray) {
        if (data.size >= 3 && data[0] == 'R'.code.toByte() && data[1] == '1'.code.toByte()) {
            handleWatchR1(data)
            return
        }
        val text = data.toString(Charsets.UTF_8).trim()
        if (text.startsWith("@")) {
            PacketLogBus.log("WATCH", text)
            if (collectingApps && text.startsWith("@APP ")) {
                val parsed = FigLinkBridge.parseAppListLine(text)
                if (parsed != null) {
                    appListBuf.add(parsed)
                } else if (text.endsWith("installed")) {
                    collectingApps = false
                    PacketLogBus.setInstalledApps(appListBuf.toList())
                }
            }
            if (consoleWaitPrefix.isNotEmpty() && text.startsWith(consoleWaitPrefix)) {
                consoleWaiter?.complete(text)
                consoleWaitPrefix = ""
            } else if (text.startsWith("@ERR ") && consoleWaiter?.isActive == true) {
                consoleWaiter?.complete(text)
                consoleWaitPrefix = ""
            }
        }
    }

    private suspend fun handleWatchR1(data: ByteArray) {
        when (data[2].toInt().toChar()) {
            'R' -> {
                val r = R1Protocol.parseR1R(data) ?: return
                PacketLogBus.log("RX R1R", "key=0x%08x text=\"%s\"".format(r.noteKey, r.text))
                val status = WatchNotificationListener.sendReply(r.noteKey, r.text)
                sendR1(R1Protocol.buildR1RAck(r.noteKey, status), "R1R ACK status=$status")
            }
            'V' -> {
                val v = R1Protocol.parseR1V(data) ?: return
                pollBoostUntil = System.currentTimeMillis() + 25_000L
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
                        PacketLogBus.log("RX R1V", "saved ${outFile.name} (${adpcm.size} B ADPCM)")
                        val key = geminiApiKey()
                        if (key.isNotBlank()) {
                            val transcript = VoiceTranscriber.transcribe(key, outFile)
                            if (!transcript.isNullOrBlank()) {
                                PacketLogBus.setLastTranscript(transcript)
                                val st = WatchNotificationListener.sendReply(asm.noteKey, transcript)
                                PacketLogBus.log("R1V-STT", "\"$transcript\" -> reply status=$st")
                            }
                        } else {
                            PacketLogBus.log("R1V-STT", "Add Gemini API key in System tab for auto-reply")
                        }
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
            'F' -> {
                val sos = R1Protocol.parseR1FSos(data) ?: return
                handleEmergencySos(sos)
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
            'H' -> {
                val t = R1Protocol.parseR1H(data) ?: return
                PacketLogBus.applyTelemetry(t)
                PacketLogBus.log("RX R1H", "$t")
            }
            'W' -> {
                val status = R1Protocol.parseR1WAck(data) ?: return
                PacketLogBus.log("RX R1W", "ACK status=$status")
            }
            'I' -> {
                val appId = R1Protocol.parseR1I(data) ?: return
                lastSenderAppId = appId
                PacketLogBus.log("RX R1I", "sender=$appId")
            }
            'Q' -> {
                val q = R1Protocol.parseR1Q(data) ?: return
                val appId = lastSenderAppId
                PacketLogBus.log("RX R1Q", "app=$appId req=${q.reqId} prompt=\"${q.prompt}\"")
                if (q.cmd == 0x02) return
                if (FigLinkBridge.isAppAllowed(this, appId)) {
                    val answer = FigLinkBridge.fulfillRequest(geminiApiKey(), appId, q.prompt)
                    for (pkt in R1Protocol.buildR1AChunks(q.reqId, answer)) {
                        sendR1(pkt, null)
                        delay(45)
                    }
                    PacketLogBus.log("LINK", "Auto-replied R1A to $appId")
                } else {
                    val req = PendingAppRequest(
                        id = "${appId}_${q.reqId}_${System.currentTimeMillis()}",
                        appId = appId,
                        reqId = q.reqId,
                        prompt = q.prompt
                    )
                    PacketLogBus.addPendingRequest(req)
                    postPermissionAlert(appId, q.prompt)
                    PacketLogBus.log("LINK", "Queued approval request for $appId")
                }
            }
        }
    }

    private suspend fun handleEmergencySos(sos: R1Protocol.R1FSos) {
        val label = if (sos.isFall) "FALL DETECTED" else "MANUAL SOS"
        val prefs = getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)
        val number = prefs.getString(KEY_SOS_NUMBER, "").orEmpty().trim()
        val autoCall = prefs.getBoolean(KEY_SOS_AUTO_CALL, false)
        val dryRun = prefs.getBoolean(KEY_SOS_DRY_RUN, true)

        PacketLogBus.log("RX R1F", "$label (autoCall=$autoCall dryRun=$dryRun num=\"$number\")")
        val pm = getSystemService(PowerManager::class.java)
        val wake = pm?.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "idk:sos")?.apply { acquire(5_000L) }
        try {
            val openIntent = packageManager.getLaunchIntentForPackage(packageName)?.apply {
                addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TOP)
            }
            if (openIntent != null) {
                val pi = PendingIntent.getActivity(
                    this,
                    SOS_NOTIF_ID,
                    openIntent,
                    PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE
                )
                val notif = NotificationCompat.Builder(this, CH_URGENT_ID)
                    .setSmallIcon(android.R.drawable.ic_dialog_alert)
                    .setContentTitle("Watch Emergency: $label")
                    .setContentText(if (number.isNotBlank()) "Target: $number" else "Set emergency number in System tab")
                    .setPriority(NotificationCompat.PRIORITY_HIGH)
                    .setCategory(NotificationCompat.CATEGORY_ALARM)
                    .setFullScreenIntent(pi, true)
                    .setContentIntent(pi)
                    .setAutoCancel(true)
                    .build()
                getSystemService(NotificationManager::class.java).notify(SOS_NOTIF_ID, notif)
            }

            val status = when {
                dryRun -> {
                    PacketLogBus.log("SOS", "DRY-RUN: would dial \"$number\"")
                    2
                }
                autoCall && number.isNotBlank() -> {
                    DialerBridge.placeCall(this, number)
                    PacketLogBus.log("SOS", "Auto-calling $number")
                    1
                }
                else -> {
                    PacketLogBus.log("SOS", "Alert only (auto-call OFF or no number)")
                    0
                }
            }
            sendR1(R1Protocol.buildR1FSosAck(status), "R1F SOS ACK status=$status")
        } finally {
            runCatching { if (wake?.isHeld == true) wake.release() }
        }
    }

    private fun postPermissionAlert(appId: String, prompt: String) {
        val openIntent = packageManager.getLaunchIntentForPackage(packageName)?.apply {
            addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TOP)
        } ?: return
        val pi = PendingIntent.getActivity(
            this,
            PERM_NOTIF_ID,
            openIntent,
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE
        )
        val notif = NotificationCompat.Builder(this, CH_URGENT_ID)
            .setSmallIcon(android.R.drawable.ic_dialog_info)
            .setContentTitle("Watch app request: $appId")
            .setContentText(prompt.take(80))
            .setContentIntent(pi)
            .setAutoCancel(true)
            .setPriority(NotificationCompat.PRIORITY_HIGH)
            .build()
        getSystemService(NotificationManager::class.java).notify(PERM_NOTIF_ID, notif)
    }

    private fun launchPhoneAssistant(): Boolean {
        val pm = getSystemService(PowerManager::class.java)
        val km = getSystemService(KeyguardManager::class.java)
        val wake = pm?.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "idk:gemini")?.apply {
            acquire(5_000L)
        }
        return try {
            val canOverlay = Settings.canDrawOverlays(this)
            val locked = km?.isKeyguardLocked == true
            PacketLogBus.log("GEMINI", "overlay=$canOverlay locked=$locked")

            val candidates = listOf(
                Intent(Intent.ACTION_VOICE_COMMAND).setPackage("com.google.android.apps.bard"),
                Intent(Intent.ACTION_VOICE_COMMAND).setPackage("com.google.android.googlequicksearchbox"),
                Intent(Intent.ACTION_VOICE_COMMAND),
                Intent(Intent.ACTION_ASSIST)
            )
            var launched = false
            for (intent in candidates) {
                intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TOP)
                val resolved = intent.resolveActivity(packageManager)
                if (resolved == null) continue
                PacketLogBus.log("GEMINI", "resolve=${resolved.packageName}/${resolved.className}")
                val ok = runCatching { startActivity(intent); true }.getOrElse {
                    PacketLogBus.log("GEMINI", "startActivity err: ${it.message}")
                    false
                }
                if (ok) {
                    launched = true
                    break
                }
            }

            if (!launched || locked) {
                val fallback = Intent(Intent.ACTION_VOICE_COMMAND)
                    .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TOP)
                val pi = PendingIntent.getActivity(
                    this,
                    GEMINI_NOTIF_ID,
                    fallback,
                    PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE
                )
                val notif = NotificationCompat.Builder(this, CH_URGENT_ID)
                    .setSmallIcon(android.R.drawable.ic_btn_speak_now)
                    .setContentTitle("Gemini Voice Assistant")
                    .setContentText("Tap to talk to Gemini")
                    .setPriority(NotificationCompat.PRIORITY_HIGH)
                    .setCategory(NotificationCompat.CATEGORY_CALL)
                    .setFullScreenIntent(pi, true)
                    .setContentIntent(pi)
                    .setAutoCancel(true)
                    .build()
                getSystemService(NotificationManager::class.java).notify(GEMINI_NOTIF_ID, notif)
                PacketLogBus.log("GEMINI", "Posted fullScreenIntent fallback")
                launched = true
            }
            launched
        } finally {
            runCatching { if (wake?.isHeld == true) wake.release() }
        }
    }
}
