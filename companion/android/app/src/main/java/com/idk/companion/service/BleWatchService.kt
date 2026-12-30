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
import android.bluetooth.BluetoothManager
import android.bluetooth.BluetoothProfile
import android.bluetooth.le.BluetoothLeScanner
import android.bluetooth.le.ScanCallback
import android.bluetooth.le.ScanResult
import android.bluetooth.le.ScanSettings
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.pm.PackageManager
import android.content.pm.ServiceInfo
import android.os.Build
import android.os.IBinder
import android.os.PowerManager
import android.os.SystemClock
import android.provider.Settings
import androidx.core.app.NotificationCompat
import androidx.core.content.ContextCompat
import com.idk.companion.protocol.ConnectionState
import com.idk.companion.protocol.DiscoveredWatch
import com.idk.companion.protocol.Faces
import com.idk.companion.protocol.ClaudeUsage
import com.idk.companion.protocol.FigLinkBridge
import com.idk.companion.protocol.GeminiClient
import com.idk.companion.protocol.ImaAdpcmDecoder
import com.idk.companion.protocol.InstalledWasmApp
import com.idk.companion.protocol.PacketLogBus
import com.idk.companion.protocol.PendingAppRequest
import com.idk.companion.protocol.R1Protocol
import com.idk.companion.protocol.VoiceClip
import com.idk.companion.ui.MainActivity
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.CoroutineExceptionHandler
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.cancel
import kotlinx.coroutines.delay
import kotlinx.coroutines.ensureActive
import kotlinx.coroutines.launch
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import kotlinx.coroutines.withTimeoutOrNull
import java.io.File
import java.io.RandomAccessFile
import java.util.Locale

/**
 * Keeps the watch connected (WatchLink) and does what it asks: replies, Gemini, music, calls, SOS. Everything about the
 * connection itself (which watch, when to try again) happens on the main thread; slow work goes to [io].
 */
class BleWatchService : Service(), WatchLink.Listener {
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

        private const val CH_ID = "idk_companion_ble"
        const val CH_URGENT_ID = "idk_companion_urgent"
        private const val NOTIF_ID = 1001
        private const val GEMINI_NOTIF_ID = 1002
        private const val PERM_NOTIF_ID = 1003
        const val CAMERA_NOTIF_ID = 1004
        const val MUSIC_NOTIF_ID = 1006
        private const val TICK_MS = 15 * 60_000L

        const val PREFS_NAME = "idk_companion_prefs"
        private const val KEY_MAC = "watch_mac"
        private const val KEY_SECRET = "watch_secret"
        const val KEY_AUTO_RECONNECT = "auto_reconnect"
        const val KEY_GEMINI_API_KEY = "gemini_api_key"
        const val KEY_USAGE_CODE = "claude_usage_code"
        const val KEY_STORE_URL = "store_base_url"
        const val KEY_SOS_NUMBER = "sos_number"
        const val KEY_SOS_AUTO_CALL = "sos_auto_call"
        const val KEY_SOS_DRY_RUN = "sos_dry_run"

        @Volatile
        var instance: BleWatchService? = null
            private set

        fun canConnect(ctx: Context): Boolean = Build.VERSION.SDK_INT < Build.VERSION_CODES.S ||
            ContextCompat.checkSelfPermission(ctx, Manifest.permission.BLUETOOTH_CONNECT) == PackageManager.PERMISSION_GRANTED

        /**
         * Starts the service with an action. False: it can't start now. Without the Bluetooth permission Android 14 ends
         * the whole app when the service goes to the foreground, so it isn't started at all.
         */
        fun start(ctx: Context, action: String, mac: String? = null): Boolean {
            if (!canConnect(ctx)) {
                PacketLogBus.setState(ConnectionState.DISCONNECTED, "Allow Bluetooth (Nearby devices) first")
                return false
            }
            instance?.let { up -> up.ctl.launch { up.act(action, mac) }; return true } // (it runs: nothing to start)
            val intent = Intent(ctx, BleWatchService::class.java).setAction(action)
            if (mac != null) intent.putExtra(EXTRA_MAC, mac)
            return runCatching { ContextCompat.startForegroundService(ctx, intent) }
                .onFailure { PacketLogBus.log("SVC", "Didn't start: ${it.javaClass.simpleName}") }.isSuccess
        }

        /** The app opened, or the phone restarted: connect to the watch of last time, if the user wants that. */
        fun startIfWanted(ctx: Context) {
            if (instance != null || !canConnect(ctx)) return
            val prefs = ctx.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)
            if (prefs.getBoolean(KEY_AUTO_RECONNECT, true) && !prefs.getString(KEY_MAC, null).isNullOrBlank()) {
                start(ctx, ACTION_CONNECT)
            }
        }
    }

    private val onError = CoroutineExceptionHandler { _, e ->
        PacketLogBus.log("SVC", "${e.javaClass.simpleName}: ${e.message}")
    }
    private val ctl = CoroutineScope(SupervisorJob() + Dispatchers.Main.immediate + onError)
    private val io = CoroutineScope(SupervisorJob() + Dispatchers.IO + onError)

    // the connection (main thread)
    @Volatile private var link: WatchLink? = null
    private var wanted = false // the user wants a watch connected: false after Disconnect
    private var fails = 0
    private var reconnectJob: Job? = null
    private var scanJob: Job? = null
    private var scanner: BluetoothLeScanner? = null
    private var scanCallback: ScanCallback? = null
    private var awake: PowerManager.WakeLock? = null

    // the watch's messages (one at a time, in its order: onMessage)
    private val clip = VoiceClip()
    private var askJob: Job? = null
    private var senderApp = "ai"
    private val apps = ArrayList<InstalledWasmApp>()
    private var listing = false
    private val sos by lazy { SosAlarm(this, io) }

    private class Line(val starts: List<String>) { val said = CompletableDeferred<String>() }
    @Volatile private var line: Line? = null
    @Volatile private var wallGot: CompletableDeferred<Boolean>? = null
    private var faces = Faces()
    private val transfer = Mutex()
    val store by lazy { StoreBridge(this) }
    val weather by lazy { WeatherBridge(this) }
    val pictures by lazy { Pictures(this) }

    val isReady: Boolean get() = link?.ready == true

    private val phoneChanged = object : BroadcastReceiver() {
        override fun onReceive(context: Context, intent: Intent) {
            when (intent.action) {
                BluetoothAdapter.ACTION_STATE_CHANGED -> when (intent.getIntExtra(BluetoothAdapter.EXTRA_STATE, 0)) {
                    BluetoothAdapter.STATE_ON -> if (wanted && link == null) reconnect(1_500L)
                    BluetoothAdapter.STATE_TURNING_OFF -> link?.close("Bluetooth is off")
                }
                Intent.ACTION_TIMEZONE_CHANGED, Intent.ACTION_TIME_CHANGED ->
                    io.launch { sendR1(R1Protocol.buildR1T(), "R1T sync") }
            }
        }
    }

    // ----- the service -----

    override fun onCreate() {
        super.onCreate()
        createNotificationChannels()
        val up = runCatching { startAsForeground("Ready to connect") }
        if (up.isFailure) { // restarted by Android in the background, or a permission was taken back
            PacketLogBus.log("SVC", "Can't run now: ${up.exceptionOrNull()?.javaClass?.simpleName}")
            stopSelf()
            return
        }
        instance = this
        val events = IntentFilter().apply {
            addAction(BluetoothAdapter.ACTION_STATE_CHANGED)
            addAction(Intent.ACTION_TIMEZONE_CHANGED)
            addAction(Intent.ACTION_TIME_CHANGED)
        }
        io.launch {
            while (true) {
                delay(TICK_MS)
                if (isReady) keepUp()
            }
        }
        ContextCompat.registerReceiver(this, phoneChanged, events, ContextCompat.RECEIVER_EXPORTED) // (only Android sends these)
    }

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        // Android ends the whole app when a start isn't answered by this, each time
        val up = runCatching { startAsForeground(PacketLogBus.deviceLabel.value) }.isSuccess
        if (!up || instance !== this) {
            stopSelf()
            return START_NOT_STICKY
        }
        act(intent?.action, intent?.getStringExtra(EXTRA_MAC))
        return START_STICKY
    }

    /** What the app's screen, or a notification's button, asks for (main thread). */
    private fun act(action: String?, mac: String?) {
        when (action) {
            ACTION_CONNECT -> { fails = 0; connect() }
            ACTION_SCAN_ONLY -> scan(showOnly = true)
            ACTION_CONNECT_MAC -> mac?.let { fails = 0; connectMac(it) }
            ACTION_DISCONNECT -> disconnect()
            ACTION_SYNC_FAVS -> io.launch { DialerBridge.syncFavorites(this@BleWatchService) }
            ACTION_PUSH_MEDIA -> MediaBridge.pushAll()
            ACTION_TEST_GEMINI -> io.launch { launchPhoneAssistant() }
            ACTION_REFRESH_HEALTH -> io.launch { requestTelemetry() }
            ACTION_REFRESH_APPS -> io.launch { requestAppList() }
            SosAlarm.ACTION_STOP -> sos.stop()
            else -> if (autoReconnect() && link == null) connect()
        }
    }

    override fun onDestroy() {
        if (instance === this) {
            instance = null
            runCatching { unregisterReceiver(phoneChanged) }
            wanted = false
            stopScan()
            link?.close("Stopped")
            link = null
            sos.stop()
            sleep()
        }
        ctl.cancel()
        io.cancel()
        super.onDestroy()
    }

    private fun prefs() = getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)
    private fun autoReconnect() = prefs().getBoolean(KEY_AUTO_RECONNECT, true)
    private fun geminiApiKey() = prefs().getString(KEY_GEMINI_API_KEY, "").orEmpty().trim()

    private fun createNotificationChannels() {
        val mgr = getSystemService(NotificationManager::class.java)
        mgr.createNotificationChannel(
            NotificationChannel(CH_ID, "IDK Companion BLE", NotificationManager.IMPORTANCE_LOW).apply {
                description = "Maintains CMF Watch Pro 2 R1 & figOS Link bridge"
            }
        )
        mgr.createNotificationChannel(
            NotificationChannel(CH_URGENT_ID, "Watch Assistant & Requests", NotificationManager.IMPORTANCE_HIGH).apply {
                description = "SOS from the watch, Gemini from the lock screen, and app permission requests"
                lockscreenVisibility = Notification.VISIBILITY_PUBLIC
            }
        )
    }

    private fun buildNotification(text: String): Notification =
        NotificationCompat.Builder(this, CH_ID)
            .setSmallIcon(android.R.drawable.stat_sys_data_bluetooth)
            .setContentTitle("IDK Companion")
            .setContentText(text)
            .setContentIntent(openApp(0))
            .setOnlyAlertOnce(true)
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

    private fun openApp(code: Int): PendingIntent = PendingIntent.getActivity(
        this, code,
        Intent(this, MainActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TOP),
        PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE
    )

    private fun show(state: ConnectionState, label: String) {
        PacketLogBus.setState(state, label)
        if (instance === this) runCatching { getSystemService(NotificationManager::class.java).notify(NOTIF_ID, buildNotification(label)) }
    }

    // The watch speaks only after the phone pings it, and a sleeping phone sends no ping: with its screen off an SOS or
    // a tap on "next" would wait until somebody wakes it. So the CPU stays up while a watch is connected.
    @SuppressLint("WakelockTimeout")
    private fun stayAwake() {
        if (awake != null) return
        awake = getSystemService(PowerManager::class.java)
            ?.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "idk:watch")
            ?.apply { setReferenceCounted(false); acquire() }
    }

    private fun sleep() {
        runCatching { awake?.release() }
        awake = null
    }

    // ----- which watch, and when (main thread) -----

    private fun adapter(): BluetoothAdapter? {
        val a = getSystemService(BluetoothManager::class.java)?.adapter
        if (a?.isEnabled == true) return a
        show(ConnectionState.DISCONNECTED, "Bluetooth is off")
        return null
    }

    private fun connect() {
        wanted = true
        val mac = prefs().getString(KEY_MAC, null)
        if (!mac.isNullOrBlank()) return connectMac(mac)
        val a = adapter() ?: return
        val known = knownWatch(a)
        if (known != null) connectTo(known) else scan(showOnly = false)
    }

    private fun connectMac(mac: String) {
        wanted = true
        val a = adapter() ?: return
        val dev = runCatching { a.getRemoteDevice(mac) }.getOrNull()
        if (dev == null) show(ConnectionState.DISCONNECTED, "Invalid MAC address") else connectTo(dev)
    }

    private fun connectTo(dev: BluetoothDevice) {
        stopScan()
        reconnectJob?.cancel()
        val old = link
        link = null
        old?.close("Replaced")
        if (!canConnect(this)) return show(ConnectionState.DISCONNECTED, "Allow Bluetooth (Nearby devices) first")
        val patient = fails >= 2 // out of reach: Android waits for it, and we don't knock every few seconds
        val l = WatchLink(this, dev, prefs().getString(KEY_SECRET, null), this)
        link = l
        show(ConnectionState.CONNECTING, if (patient) "Waiting for the watch" else "Connecting…")
        try {
            l.open(patient)
        } catch (e: SecurityException) {
            l.close("Allow Bluetooth (Nearby devices) first")
        }
    }

    private fun disconnect() {
        wanted = false
        reconnectJob?.cancel()
        stopScan()
        val l = link
        link = null
        l?.close("Disconnected")
        sleep()
        show(ConnectionState.DISCONNECTED, "Disconnected")
    }

    private fun reconnect(afterMs: Long) {
        if (!wanted || !autoReconnect()) return
        reconnectJob?.cancel()
        reconnectJob = ctl.launch {
            delay(afterMs)
            if (wanted && link == null) connect()
        }
    }

    override fun onSecret(hex: String) = prefs().edit().putString(KEY_SECRET, hex).apply()

    override fun onReady(link: WatchLink) {
        ctl.launch {
            if (link !== this@BleWatchService.link) return@launch
            fails = 0
            prefs().edit().putString(KEY_MAC, link.address).apply()
            stayAwake()
            show(ConnectionState.CONNECTED, "Connected to CMF Watch Pro 2")
            MediaBridge.pushAll()
            io.launch {
                sendR1(R1Protocol.buildR1T(), "R1T sync")
                DialerBridge.syncFavorites(this@BleWatchService)
                requestTelemetry()
                requestAppList()
                askFaces()
                delay(3_000) // (what it runs, before the store is asked about something newer)
                keepUp()
            }
        }
    }

    /** What the watch gets without asking: the weather, and what's new in the store. */
    private suspend fun keepUp() {
        weather.keepFresh()
        store.tick()
    }

    override fun onClosed(link: WatchLink, why: String) {
        ctl.launch {
            if (link !== this@BleWatchService.link) return@launch // replaced already
            this@BleWatchService.link = null
            sleep()
            show(ConnectionState.DISCONNECTED, why)
            fails++
            reconnect(minOf(3_000L shl minOf(fails - 1, 5), 60_000L))
        }
    }

    private fun isWatch(name: String): Boolean {
        val n = name.lowercase(Locale.US)
        return n.contains("figos") || n.contains("wp2") || (n.contains("watch") && (n.contains("cmf") || n.contains("pro 2")))
    }

    @SuppressLint("MissingPermission")
    private fun nameOf(dev: BluetoothDevice): String =
        runCatching { dev.name }.getOrNull().orEmpty().ifBlank { "Unnamed" }

    /** The watch among the devices Android knows; all of them go to the picker's list. */
    @SuppressLint("MissingPermission")
    private fun knownWatch(a: BluetoothAdapter): BluetoothDevice? {
        if (!canConnect(this)) return null
        val connected = runCatching {
            getSystemService(BluetoothManager::class.java).getConnectedDevices(BluetoothProfile.GATT)
        }.getOrDefault(emptyList())
        val bonded = runCatching { a.bondedDevices }.getOrNull().orEmpty()
        connected.forEach { PacketLogBus.upsertDiscovered(DiscoveredWatch(nameOf(it), it.address, "Connected")) }
        bonded.forEach { PacketLogBus.upsertDiscovered(DiscoveredWatch(nameOf(it), it.address, "Paired")) }
        return (connected + bonded).firstOrNull { isWatch(nameOf(it)) }
    }

    @SuppressLint("MissingPermission")
    private fun scan(showOnly: Boolean) {
        val a = adapter() ?: return
        stopScan()
        if (showOnly) {
            PacketLogBus.clearDiscovered()
            knownWatch(a)
        }
        val permission = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) Manifest.permission.BLUETOOTH_SCAN
        else Manifest.permission.ACCESS_FINE_LOCATION
        if (ContextCompat.checkSelfPermission(this, permission) != PackageManager.PERMISSION_GRANTED) {
            PacketLogBus.log("BLE", "Can't scan: ${permission.substringAfterLast('.')} isn't allowed")
            if (!showOnly) show(ConnectionState.DISCONNECTED, "Allow Bluetooth (Nearby devices) first")
            return
        }
        val sc = a.bluetoothLeScanner ?: return
        val cb = object : ScanCallback() {
            override fun onScanResult(type: Int, result: ScanResult) {
                val name = result.scanRecord?.deviceName?.ifBlank { null } ?: nameOf(result.device)
                PacketLogBus.upsertDiscovered(DiscoveredWatch(name, result.device.address, "BLE Scan", result.rssi))
                if (!showOnly && isWatch(name)) ctl.launch { if (scanCallback != null) connectTo(result.device) }
            }

            override fun onScanFailed(errorCode: Int) {
                PacketLogBus.log("BLE", "Scan failed ($errorCode)")
                ctl.launch {
                    stopScan()
                    if (!showOnly) notFound("Scan failed")
                }
            }
        }
        try {
            sc.startScan(null, ScanSettings.Builder().setScanMode(ScanSettings.SCAN_MODE_LOW_LATENCY).build(), cb)
        } catch (e: RuntimeException) { // a permission taken back, or Bluetooth turning off
            PacketLogBus.log("BLE", "Scan refused: ${e.javaClass.simpleName}")
            return
        }
        scanner = sc
        scanCallback = cb
        if (!showOnly) show(ConnectionState.SCANNING, "Looking for the watch…")
        scanJob = ctl.launch {
            delay(15_000L)
            stopScan()
            if (!showOnly) notFound("Watch not found")
        }
    }

    private fun notFound(why: String) {
        if (link != null) return
        show(ConnectionState.DISCONNECTED, why)
        fails++
        reconnect(60_000L)
    }

    @SuppressLint("MissingPermission")
    private fun stopScan() {
        val cb = scanCallback
        scanCallback = null
        if (cb != null) runCatching { scanner?.stopScan(cb) }
        scanner = null
        scanJob?.cancel()
        scanJob = null
    }

    // ----- to the watch -----

    /** True once the watch has it. */
    suspend fun sendR1(payload: ByteArray, label: String? = null): Boolean {
        val l = link?.takeIf { it.ready } ?: return false
        val ok = l.send(payload)
        if (label != null || !ok) PacketLogBus.log(if (ok) "TX" else "TX-ERR", label ?: "The watch didn't take a message")
        return ok
    }

    /** Parts in any order, as fast as the link goes. */
    suspend fun sendParts(parts: List<ByteArray>): Boolean {
        val l = link?.takeIf { it.ready } ?: return false
        if (parts.isEmpty()) return false
        l.hurry(4_000L)
        return l.sendMany(parts)
    }

    /** The watch is polled fast for a while. */
    fun hurry(ms: Long) { link?.hurry(ms) }

    /** Something to do off the main thread, for as long as the service lives. */
    fun later(what: suspend () -> Unit) { io.launch { what() } }

    private suspend fun sendAll(messages: List<ByteArray>): Boolean = messages.all { sendR1(it) }

    /** A console command, and the first line of its answer that starts so (or its error). */
    private suspend fun console(command: ByteArray, vararg starts: String, waitMs: Long = 12_000L): String? {
        val l = Line(starts.toList())
        line = l
        try {
            if (!sendR1(command)) return null
            return withTimeoutOrNull(waitMs) { l.said.await() }
        } finally {
            if (line === l) line = null
        }
    }

    suspend fun requestTelemetry() {
        sendR1(R1Protocol.buildR1HRequest(), "R1H telemetry req")
    }

    suspend fun requestAppList() {
        sendR1(FigLinkBridge.buildAppList(), "LINK app list")
    }

    suspend fun removeWasm(appId: String) {
        val said = console(FigLinkBridge.buildAppRemove(appId), "@APP removed", "@APP not removed")
        PacketLogBus.log("LINK", said ?: "app remove $appId: no answer")
        requestAppList()
    }

    /** Minimal's picture, a JPEG as the watch shows it. null: the watch has it; else why not. */
    suspend fun sendWallpaper(jpeg: ByteArray): String? = transfer.withLock {
        val l = link?.takeIf { it.ready } ?: return@withLock "not connected"
        val got = CompletableDeferred<Boolean>()
        wallGot = got
        l.hurry(30_000L)
        PacketLogBus.setTransfer(true, "Sending the picture", 0)
        try {
            repeat(2) {
                if (!pictures.send(R1Protocol.PIC_WALL, 0, jpeg)) return@withLock "the connection was lost"
                when (withTimeoutOrNull(8_000L) { got.await() }) {
                    true -> return@withLock null
                    false -> return@withLock "the watch can't read this picture"
                    null -> PacketLogBus.log("PICTURE", "The watch didn't say it has it: again")
                }
            }
            "the watch didn't answer: it needs firmware 0x10022 or newer"
        } finally {
            wallGot = null
            l.calm()
            PacketLogBus.setTransfer(false)
        }
    }

    suspend fun removeWallpaper(): Boolean = sendR1(R1Protocol.buildR1JNoWall(), "R1J no wallpaper")

    // ----- the faces (R1B): what the watch has, and what the user changes of them here -----

    suspend fun askFaces() { sendR1(Faces.ask(), "R1B faces") }

    fun changeFace(m: ByteArray) = later {
        link?.hurry(5_000L)
        sendR1(m, "R1B a face changed")
    }

    /** null: the watch has it. Else why not, in its words. */
    suspend fun installWasm(wasm: ByteArray, version: Int = 0, onProgress: suspend (Int) -> Unit = {}): String? = transfer.withLock {
        if (!isReady) return@withLock "not connected"
        if (wasm.isEmpty() || wasm.size > FigLinkBridge.WASM_SIZE_MAX) {
            PacketLogBus.log("LINK", "Invalid .wasm size: ${wasm.size} B (max 256 KiB)")
            return@withLock "it's bigger than an app may be"
        }
        link?.hurry(240_000L)
        PacketLogBus.setTransfer(true, "Installing app (0%)", 0)
        try {
            val begun = console(FigLinkBridge.buildAppBegin(wasm.size, FigLinkBridge.crc32Value(wasm), version), "@OK app begin")
            if (begun?.startsWith("@OK") != true) {
                PacketLogBus.log("LINK", "app begin: ${begun ?: "no answer"}")
                return@withLock begun ?: "no answer"
            }
            val lines = FigLinkBridge.buildAppDataLines(wasm)
            lines.forEachIndexed { i, l ->
                if (!sendR1(l)) return@withLock "the connection was lost"
                if (i % 20 == 0) (i * 100 / lines.size).let {
                    PacketLogBus.setTransfer(true, "Installing app ($it%)", it)
                    onProgress(it)
                }
            }
            val said = console(FigLinkBridge.buildAppEnd(), "@APP installed", "@APP not installed", waitMs = 30_000L)
            PacketLogBus.log("LINK", "Install: ${said ?: "no answer"}")
            if (said?.startsWith("@APP installed") == true) null else said ?: "no answer"
        } finally {
            link?.calm()
            PacketLogBus.setTransfer(false)
            io.launch { requestAppList() }
        }
    }

    /** The watch's own updater takes the image, then the watch restarts. null: done; else why not. */
    suspend fun installFirmware(image: RandomAccessFile, onProgress: suspend (Int) -> Unit): String? = transfer.withLock {
        val l = link?.takeIf { it.ready } ?: return@withLock "not connected"
        PacketLogBus.setTransfer(true, "Updating the watch (0%)", 0)
        try {
            l.update(image) {
                PacketLogBus.setTransfer(true, "Updating the watch ($it%)", it)
                onProgress(it)
            }
            null
        } catch (e: WatchLink.UpdateException) {
            e.message ?: "it failed"
        } finally {
            PacketLogBus.setTransfer(false)
        }
    }

    fun approvePendingRequest(reqId: String, allow: Boolean) {
        val req = PacketLogBus.removePendingRequest(reqId) ?: return
        FigLinkBridge.setAppAllowed(this, req.appId, allow)
        io.launch {
            if (allow) {
                sendR1(R1Protocol.buildR1C(req.appId))
                answerApp(req.appId, req.reqId, req.cmd, req.prompt)
            } else {
                sendAll(R1Protocol.buildR1AChunks(req.reqId, "Denied on phone", isError = true))
            }
            PacketLogBus.log("LINK", "${if (allow) "Allowed" else "Denied"} ${req.appId}")
        }
    }

    private suspend fun answerApp(appId: String, reqId: Int, cmd: Int, prompt: String) {
        val chunks = when (cmd) {
            R1Protocol.ASK_TEXT -> R1Protocol.buildR1AChunks(reqId, FigLinkBridge.fulfillRequest(geminiApiKey(), appId, prompt))
            R1Protocol.ASK_USAGE -> try {
                R1Protocol.buildR1AChunks(reqId, ClaudeUsage.ask(prefs().getString(KEY_USAGE_CODE, "").orEmpty()))
            } catch (e: ClaudeUsage.NoUsage) {
                R1Protocol.buildR1AChunks(reqId, e.message.orEmpty(), isError = true)
            }
            else -> R1Protocol.buildR1AChunks(reqId, "IDK Companion can't do that.", isError = true)
        }
        sendAll(chunks)
        PacketLogBus.log("LINK", "Answered $appId")
    }

    // ----- from the watch: one at a time, in its order; what takes long goes to io -----

    override suspend fun onMessage(link: WatchLink, data: ByteArray) {
        if (data.size >= 3 && data[0] == 'R'.code.toByte() && data[1] == '1'.code.toByte()) return onR1(link, data)
        val text = String(data, Charsets.UTF_8).trim()
        if (!text.startsWith("@")) return
        if (!text.startsWith("@OK app data")) PacketLogBus.log("WATCH", text)
        if (text == "@OK app list") {
            apps.clear()
            listing = true
        } else if (listing && text.startsWith("@APP ")) {
            val app = FigLinkBridge.parseAppListLine(text)
            if (app != null) apps.add(app)
            else if (text.endsWith(" installed")) {
                listing = false
                PacketLogBus.setInstalledApps(apps.toList())
            }
        }
        val l = line ?: return
        if (l.starts.any { text.startsWith(it) } || (text.startsWith("@ERR app") && !text.startsWith("@ERR app data"))) l.said.complete(text)
    }

    private suspend fun onR1(link: WatchLink, data: ByteArray) {
        when (data[2].toInt().toChar()) {
            'N' -> R1Protocol.parseR1N(data)?.let { WatchNotificationListener.about(it) }
            'R' -> {
                val r = R1Protocol.parseR1R(data) ?: return
                val status = WatchNotificationListener.sendReply(r.noteKey, r.text)
                sendR1(R1Protocol.buildR1RAck(r.noteKey, status), "R1R reply: status $status")
            }
            'V' -> onVoice(link, R1Protocol.parseR1V(data) ?: return)
            'G' -> when (R1Protocol.parseR1G(data)) {
                0x03 -> askJob?.cancel()
                0x04 -> R1Protocol.parseR1GText(data)?.let { words ->
                    askJob?.cancel()
                    askJob = io.launch { answerTyped(words) }
                }
                0x00 -> sendR1(R1Protocol.buildR1GAck(if (launchPhoneAssistant()) 1 else 0), "R1G opened the assistant")
            }
            'F' -> {
                val s = R1Protocol.parseR1FSos(data) ?: return
                val answer = sos.handle(s, SystemClock.elapsedRealtime())
                sendR1(R1Protocol.buildR1FSosAck(answer), "R1F SOS: status $answer")
            }
            'M' -> R1Protocol.parseR1M(data)?.let { MediaBridge.command(this, it.cmd, it.arg, it.text) }
            'D' -> when (val d = R1Protocol.parseR1D(data)) {
                is R1Protocol.R1DRequest.Dial -> {
                    val status = DialerBridge.placeCall(this, d.number)
                    sendR1(R1Protocol.buildR1DStatus(status), "R1D call: status $status")
                }
                is R1Protocol.R1DRequest.SyncFavorites -> io.launch { DialerBridge.syncFavorites(this@BleWatchService) }
                null -> Unit
            }
            'H' -> R1Protocol.parseR1H(data)?.let { PacketLogBus.applyTelemetry(it) } // (health: never in the log)
            'J' -> {
                R1Protocol.parseR1JAsk(data)?.let { ask -> io.launch { pictures.answer(ask) } }
                R1Protocol.parseR1JGot(data)?.let { if (it.kind == R1Protocol.PIC_WALL) wallGot?.complete(it.ok) }
            }
            'E' -> R1Protocol.parseR1E(data)?.let { days -> io.launch { CalendarBridge.send(this@BleWatchService, days) } }
            'B' -> faces.add(data)?.let { PacketLogBus.setFaces(it) }
            'I' -> R1Protocol.parseR1I(data)?.let { senderApp = it }
            'P' -> io.launch { weather.send() }
            'C' -> R1Protocol.parseR1C(data)?.let { CameraBridge.command(this, it.cmd, it.arg) }
            'S' -> R1Protocol.parseR1S(data)?.let { io.launch { if (it.id.isEmpty()) store.list() else if (it.about) store.about(it.id) else store.install(it.id) } }
            'U' -> when (R1Protocol.parseR1U(data)) {
                1 -> io.launch { store.check() }
                2 -> io.launch { store.installFirmware() }
            }
            'Q' -> onAppRequest(R1Protocol.parseR1Q(data) ?: return, senderApp)
        }
    }

    private fun onAppRequest(q: R1Protocol.R1QRequest, appId: String) {
        if (q.cmd == R1Protocol.ASK_CANCEL) return
        val words = if (q.cmd == R1Protocol.ASK_USAGE) "Read your Claude usage" else q.prompt
        if (FigLinkBridge.isAppAllowed(this, appId)) {
            io.launch { answerApp(appId, q.reqId, q.cmd, q.prompt) }
            return
        }
        PacketLogBus.addPendingRequest(
            PendingAppRequest(id = "${appId}_${q.reqId}_${System.currentTimeMillis()}", appId = appId, reqId = q.reqId, prompt = words, cmd = q.cmd)
        )
        postPermissionAlert(appId, words)
        PacketLogBus.log("LINK", "$appId waits for your answer")
    }

    // ----- a recording: a reply to a message, or a question for Gemini -----

    private suspend fun onVoice(link: WatchLink, part: R1Protocol.R1VChunk) {
        if (part.isStart) link.hurry(25_000L)
        when (clip.add(part)) {
            VoiceClip.State.MORE -> Unit
            VoiceClip.State.PART_MISSING -> sendR1(R1Protocol.buildR1VAck(part.noteKey, 5), "R1V a part is missing")
            VoiceClip.State.WHOLE -> {
                val adpcm = clip.take()
                val rate = clip.rate
                link.calm()
                sendR1(R1Protocol.buildR1VAck(part.noteKey, 2), "R1V got ${adpcm.size / 4000} s")
                askJob?.cancel()
                askJob = io.launch { answerVoice(part.noteKey, rate, adpcm) }
            }
        }
    }

    private suspend fun answerVoice(key: Long, rate: Int, adpcm: ByteArray) {
        val ask = key == R1Protocol.ASK_KEY
        val dictated = key == R1Protocol.DICTATE_KEY
        try {
            val file = File(cacheDir, "last_voice.wav") // the last one only: they are private, and add up
            ImaAdpcmDecoder.writeWav(ImaAdpcmDecoder.louder(ImaAdpcmDecoder.decodeToPcm16(adpcm), rate), rate, file)
            PacketLogBus.setLastVoiceWav(file)
            val wav = file.readBytes()
            if (ask) {
                val a = GeminiClient.askAloud(geminiApiKey(), wav)
                stillAsked()
                PacketLogBus.setLastTranscript(a.heard)
                if (a.heard.isNotEmpty()) sendAll(R1Protocol.buildR1GHeard(a.heard))
                if (sendAll(R1Protocol.buildR1GAnswer(a.text))) PacketLogBus.log("GEMINI", "Answered (${a.text.length} letters)")
            } else if (dictated) { // a note: its words go back as an answer does
                val words = GeminiClient.transcribe(geminiApiKey(), wav)
                stillAsked()
                if (sendAll(R1Protocol.buildR1GAnswer(words))) PacketLogBus.log("GEMINI", "Wrote ${words.length} letters down")
            } else {
                val words = GeminiClient.transcribe(geminiApiKey(), wav)
                stillAsked()
                PacketLogBus.setLastTranscript(words)
                val status = WatchNotificationListener.sendReply(key, words)
                sendR1(R1Protocol.buildR1VAck(key, if (status == 1) 1 else 0), "R1V reply: status $status")
            }
        } catch (e: GeminiClient.GeminiException) {
            PacketLogBus.log("GEMINI", "${e.why}: ${e.message}")
            sendR1(if (ask || dictated) R1Protocol.buildR1GError(e.why.r1g) else R1Protocol.buildR1VAck(key, e.why.r1v))
        } catch (e: CancellationException) { // the watch gave the question up
            throw e
        } catch (e: Exception) { // (no room for the recording, an answer that can't be read): the watch is told, always
            PacketLogBus.log("GEMINI", "${e.javaClass.simpleName}: ${e.message}")
            sendR1(if (ask || dictated) R1Protocol.buildR1GError(4) else R1Protocol.buildR1VAck(key, 0))
        }
    }

    private suspend fun answerTyped(words: String) {
        try {
            val a = GeminiClient.askTyped(geminiApiKey(), words)
            stillAsked()
            if (sendAll(R1Protocol.buildR1GAnswer(a.text))) PacketLogBus.log("GEMINI", "Answered (${a.text.length} letters)")
        } catch (e: GeminiClient.GeminiException) {
            PacketLogBus.log("GEMINI", "${e.why}: ${e.message}")
            sendR1(R1Protocol.buildR1GError(e.why.r1g))
        } catch (e: CancellationException) {
            throw e
        } catch (e: Exception) {
            PacketLogBus.log("GEMINI", "${e.javaClass.simpleName}: ${e.message}")
            sendR1(R1Protocol.buildR1GError(4))
        }
    }

    /** Ends here when the watch gave the question up while Gemini was thinking. */
    private suspend fun stillAsked() = kotlin.coroutines.coroutineContext.ensureActive()

    private fun postPermissionAlert(appId: String, prompt: String) {
        val notif = NotificationCompat.Builder(this, CH_URGENT_ID)
            .setSmallIcon(android.R.drawable.ic_dialog_info)
            .setContentTitle("Watch app request: $appId")
            .setContentText(prompt.take(80))
            .setContentIntent(openApp(PERM_NOTIF_ID))
            .setAutoCancel(true)
            .setPriority(NotificationCompat.PRIORITY_HIGH)
            .build()
        getSystemService(NotificationManager::class.java).notify(PERM_NOTIF_ID, notif)
    }

    /**
     * Gemini (or the phone's assistant) on the phone's own screen. From the background Android lets a window open only
     * with "Display over other apps"; else, and over the lock screen, a full-screen notification does.
     */
    private fun launchPhoneAssistant(): Boolean {
        val intent = listOf(
            Intent(Intent.ACTION_VOICE_COMMAND).setPackage("com.google.android.apps.bard"),
            Intent(Intent.ACTION_VOICE_COMMAND).setPackage("com.google.android.googlequicksearchbox"),
            Intent(Intent.ACTION_VOICE_COMMAND),
            Intent(Intent.ACTION_ASSIST)
        ).firstOrNull { it.resolveActivity(packageManager) != null }
        if (intent == null) {
            PacketLogBus.log("GEMINI", "No assistant on this phone")
            return false
        }
        intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TOP)
        showOnPhone(intent, GEMINI_NOTIF_ID, "Gemini", "Tap to talk to Gemini")
        return true
    }

    /**
     * A screen of the phone's, from the background. True: it opens now. Else a notification asks for a tap (over the
     * lock screen Android opens it by itself).
     */
    fun showOnPhone(intent: Intent, id: Int, title: String, text: String): Boolean {
        val locked = getSystemService(KeyguardManager::class.java)?.isKeyguardLocked == true
        if (!locked && Settings.canDrawOverlays(this) && runCatching { startActivity(Intent(intent).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)) }.isSuccess) return true
        val pi = PendingIntent.getActivity(
            this, id, intent, PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE
        )
        val notif = NotificationCompat.Builder(this, CH_URGENT_ID)
            .setSmallIcon(if (id == CAMERA_NOTIF_ID) android.R.drawable.ic_menu_camera else android.R.drawable.ic_btn_speak_now)
            .setContentTitle(title)
            .setContentText(text)
            .setPriority(NotificationCompat.PRIORITY_HIGH)
            .setCategory(NotificationCompat.CATEGORY_CALL)
            .setFullScreenIntent(pi, true)
            .setContentIntent(pi)
            .setAutoCancel(true)
            .build()
        runCatching { getSystemService(NotificationManager::class.java).notify(id, notif) }
        return false
    }
}
