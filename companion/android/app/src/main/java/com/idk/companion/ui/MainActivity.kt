package com.idk.companion.ui

import android.Manifest
import android.content.ClipData
import android.content.ClipboardManager
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.media.MediaPlayer
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.os.PowerManager
import android.provider.Settings
import android.text.Editable
import android.text.TextWatcher
import android.view.View
import android.widget.LinearLayout
import android.widget.TextView
import android.widget.Toast
import androidx.activity.result.PickVisualMediaRequest
import androidx.activity.result.contract.ActivityResultContracts
import androidx.appcompat.app.AlertDialog
import androidx.appcompat.app.AppCompatActivity
import androidx.core.content.ContextCompat
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.lifecycleScope
import androidx.lifecycle.repeatOnLifecycle
import com.google.android.material.button.MaterialButton
import com.google.android.material.card.MaterialCardView
import com.idk.companion.R
import com.idk.companion.databinding.ActivityMainBinding
import com.idk.companion.protocol.ConnectionState
import com.idk.companion.protocol.DiscoveredWatch
import com.idk.companion.protocol.FigLinkBridge
import com.idk.companion.protocol.PacketLogBus
import com.idk.companion.protocol.R1Protocol
import com.idk.companion.protocol.StoreSite
import com.idk.companion.service.BleWatchService
import com.idk.companion.service.DialerBridge
import com.idk.companion.service.SosAlarm
import com.idk.companion.service.StoreBridge
import com.idk.companion.service.WatchNotificationListener
import com.idk.companion.service.WeatherBridge
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.combine
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import java.io.ByteArrayOutputStream
import java.io.File
import java.io.IOException
import java.io.InputStream
import java.text.NumberFormat
import java.util.Locale

class MainActivity : AppCompatActivity() {
    private lateinit var b: ActivityMainBinding
    private var mediaPlayer: MediaPlayer? = null
    private var logFilterText: String = ""
    private var pickerDialog: AlertDialog? = null

    private var afterPermissions: (() -> Unit)? = null
    private var shownPlaceAsk = false // (Android asks for the place once; then the user writes a city)

    private val permLauncher = registerForActivityResult(
        ActivityResultContracts.RequestMultiplePermissions()
    ) {
        updatePermissionsChecklist()
        val next = afterPermissions
        afterPermissions = null
        next?.invoke()
    }

    private val photoPicker = registerForActivityResult(
        ActivityResultContracts.PickVisualMedia()
    ) { uri: Uri? ->
        if (uri == null) return@registerForActivityResult
        lifecycleScope.launch {
            val bmp = withContext(Dispatchers.IO) {
                runCatching { decodeSmall(uri) }.getOrNull()
            }
            if (bmp != null) {
                b.cropWallpaper.setBitmap(bmp)
                PacketLogBus.log("R1W", "Loaded photo ${bmp.width}x${bmp.height}")
            } else {
                toast("Could not decode image")
            }
        }
    }

    private val wasmPicker = registerForActivityResult(
        ActivityResultContracts.OpenDocument()
    ) { uri: Uri? ->
        if (uri == null) return@registerForActivityResult
        lifecycleScope.launch {
            val bytes = withContext(Dispatchers.IO) {
                runCatching { contentResolver.openInputStream(uri)?.use { it.readAtMost(FigLinkBridge.WASM_SIZE_MAX) } }.getOrNull()
            }
            if (bytes == null || bytes.size < 8 || bytes[0] != 0.toByte() || bytes[1] != 'a'.code.toByte()) {
                toast("Not a valid .wasm module")
                return@launch
            }
            val svc = connectedService() ?: return@launch
            val why = withContext(Dispatchers.IO) { svc.installWasm(bytes, 1) }
            toast(if (why == null) "Installed on the watch" else "Install failed: $why")
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        b = ActivityMainBinding.inflate(layoutInflater)
        setContentView(b.root)

        val prefs = getSharedPreferences(BleWatchService.PREFS_NAME, Context.MODE_PRIVATE)
        b.swAutoReconnect.isChecked = prefs.getBoolean(BleWatchService.KEY_AUTO_RECONNECT, true)
        b.etGeminiKey.setText(prefs.getString(BleWatchService.KEY_GEMINI_API_KEY, "").orEmpty())
        b.etStoreUrl.setText(prefs.getString(BleWatchService.KEY_STORE_URL, "").orEmpty())
        b.etCity.setText(WeatherBridge.city(this))
        updateStoreInfo()
        b.etSosNumber.setText(prefs.getString(BleWatchService.KEY_SOS_NUMBER, "").orEmpty())
        b.swSosAutoCall.isChecked = SosAlarm.autoCall(this)
        b.swSosDryRun.isChecked = SosAlarm.testMode(this)

        setupTabs()
        setupWatchActions()
        setupHealthActions()
        setupAppsActions()
        setupStoreActions()
        setupSystemActions()
        observeFlows()
        updatePermissionsChecklist()
        updateSosSummary()
        if (savedInstanceState == null) openStoreLink(intent)
    }

    override fun onStart() {
        super.onStart()
        BleWatchService.startIfWanted(this)
    }

    override fun onResume() {
        super.onResume()
        updatePermissionsChecklist()
        lifecycleScope.launch { // where the weather is for, while the app is open
            withContext(Dispatchers.IO) { WeatherBridge.locate(this@MainActivity) }
            showPlace()
        }
    }

    override fun onDestroy() {
        pickerDialog?.dismiss()
        mediaPlayer?.release()
        mediaPlayer = null
        super.onDestroy()
    }

    private fun setupTabs() {
        b.bottomNav.setOnItemSelectedListener { item ->
            b.tabWatch.visibility = if (item.itemId == R.id.nav_watch) View.VISIBLE else View.GONE
            b.tabHealth.visibility = if (item.itemId == R.id.nav_health) View.VISIBLE else View.GONE
            b.tabApps.visibility = if (item.itemId == R.id.nav_apps) View.VISIBLE else View.GONE
            b.tabStore.visibility = if (item.itemId == R.id.nav_store) View.VISIBLE else View.GONE
            b.tabSystem.visibility = if (item.itemId == R.id.nav_system) View.VISIBLE else View.GONE
            renderLogs(PacketLogBus.logs.value)
            true
        }
    }

    private fun setupWatchActions() {
        b.swAutoReconnect.setOnCheckedChangeListener { _, checked ->
            getSharedPreferences(BleWatchService.PREFS_NAME, Context.MODE_PRIVATE).edit()
                .putBoolean(BleWatchService.KEY_AUTO_RECONNECT, checked)
                .apply()
        }
        b.btnConnect.setOnClickListener {
            withPermissions { startServiceAction(BleWatchService.ACTION_CONNECT) }
        }
        b.btnPickDevice.setOnClickListener {
            withPermissions { if (startServiceAction(BleWatchService.ACTION_SCAN_ONLY)) showDevicePickerDialog() }
        }
        b.btnDisconnect.setOnClickListener {
            if (BleWatchService.instance != null) startServiceAction(BleWatchService.ACTION_DISCONNECT)
        }
        b.btnSyncFavs.setOnClickListener { watchAction(BleWatchService.ACTION_SYNC_FAVS) }
        b.btnPushMedia.setOnClickListener { watchAction(BleWatchService.ACTION_PUSH_MEDIA) }
        b.btnTestGemini.setOnClickListener { startServiceAction(BleWatchService.ACTION_TEST_GEMINI) }

        b.btnPickPhoto.setOnClickListener {
            photoPicker.launch(PickVisualMediaRequest(ActivityResultContracts.PickVisualMedia.ImageOnly))
        }
        b.btnUploadWallpaper.setOnClickListener {
            val rgb565 = b.cropWallpaper.exportCroppedRgb565()
            if (rgb565 == null) {
                toast("Pick a photo first")
                return@setOnClickListener
            }
            val svc = connectedService() ?: return@setOnClickListener
            lifecycleScope.launch(Dispatchers.IO) {
                val ok = svc.uploadWallpaper(rgb565, 116, 116)
                withContext(Dispatchers.Main) {
                    toast(if (ok) "Wallpaper uploaded!" else "Upload failed")
                }
            }
        }
        b.btnClearWallpaper.setOnClickListener {
            watchAction(BleWatchService.ACTION_CLEAR_WALLPAPER)
        }
    }

    private fun setupHealthActions() {
        b.btnRefreshHealth.setOnClickListener {
            watchAction(BleWatchService.ACTION_REFRESH_HEALTH)
        }
    }

    private fun setupAppsActions() {
        b.btnRefreshApps.setOnClickListener {
            watchAction(BleWatchService.ACTION_REFRESH_APPS)
        }
        b.btnInstallLocalWasm.setOnClickListener {
            wasmPicker.launch(arrayOf("*/*"))
        }
    }

    private fun setupStoreActions() {
        b.btnRefreshStore.setOnClickListener { fetchStoreCatalog() }
        b.swAutoApps.isChecked = StoreBridge.autoApps(this)
        b.swAutoApps.setOnCheckedChangeListener { _, on -> StoreBridge.setAutoApps(this, on) }
        b.swAutoFirmware.isChecked = StoreBridge.autoFirmware(this)
        b.swAutoFirmware.setOnCheckedChangeListener { _, on -> StoreBridge.setAutoFirmware(this, on) }
        b.btnFirmware.setOnClickListener {
            val svc = connectedService() ?: return@setOnClickListener
            val fw = StoreBridge.update.value.firmware
            if (fw == null) svc.later { svc.store.check() }
            else AlertDialog.Builder(this)
                .setTitle("Install ${fw.version} on the watch?")
                .setMessage(
                    "It takes about 3 minutes. Keep the phone next to the watch, and the watch at 40% or more. It restarts by itself." +
                        if (fw.notes.isBlank()) "" else "\n\n${fw.notes}"
                )
                .setPositiveButton("Install") { _, _ -> svc.later { svc.store.installFirmware() } }
                .setNegativeButton("Not now", null)
                .show()
        }
    }

    private fun setupSystemActions() {
        b.btnGrantOverlay.setOnClickListener {
            val intent = Intent(
                Settings.ACTION_MANAGE_OVERLAY_PERMISSION,
                Uri.parse("package:$packageName")
            )
            runCatching { startActivity(intent) }
        }
        b.btnGrantNotif.setOnClickListener {
            runCatching { startActivity(Intent(Settings.ACTION_NOTIFICATION_LISTENER_SETTINGS)) }
        }
        b.btnGrantBattery.setOnClickListener {
            val intent = Intent(Settings.ACTION_REQUEST_IGNORE_BATTERY_OPTIMIZATIONS).apply {
                data = Uri.parse("package:$packageName")
            }
            runCatching { startActivity(intent) }
        }
        b.btnGrantRuntime.setOnClickListener { withPermissions { } }

        b.btnSaveSettings.setOnClickListener {
            val key = b.etGeminiKey.text?.toString().orEmpty().trim()
            val url = b.etStoreUrl.text?.toString().orEmpty().trim().trimEnd('/')
            val sosNum = b.etSosNumber.text?.toString().orEmpty().trim()
            val sosAuto = b.swSosAutoCall.isChecked
            val sosDry = b.swSosDryRun.isChecked
            getSharedPreferences(BleWatchService.PREFS_NAME, Context.MODE_PRIVATE).edit()
                .putString(BleWatchService.KEY_GEMINI_API_KEY, key)
                .putString(BleWatchService.KEY_STORE_URL, url)
                .putString(BleWatchService.KEY_SOS_NUMBER, sosNum)
                .putBoolean(BleWatchService.KEY_SOS_AUTO_CALL, sosAuto)
                .putBoolean(BleWatchService.KEY_SOS_DRY_RUN, sosDry)
                .apply()
            updateStoreInfo()
            updateSosSummary()
            saveCity(b.etCity.text?.toString().orEmpty().trim())
            toast("Settings saved")
        }
        b.swSosAutoCall.setOnCheckedChangeListener { _, checked ->
            getSharedPreferences(BleWatchService.PREFS_NAME, Context.MODE_PRIVATE).edit()
                .putBoolean(BleWatchService.KEY_SOS_AUTO_CALL, checked).apply()
            updateSosSummary()
        }
        b.swSosDryRun.setOnCheckedChangeListener { _, checked ->
            getSharedPreferences(BleWatchService.PREFS_NAME, Context.MODE_PRIVATE).edit()
                .putBoolean(BleWatchService.KEY_SOS_DRY_RUN, checked).apply()
            updateSosSummary()
        }

        b.etLogFilter.addTextChangedListener(object : TextWatcher {
            override fun beforeTextChanged(s: CharSequence?, start: Int, count: Int, after: Int) = Unit
            override fun onTextChanged(s: CharSequence?, start: Int, before: Int, count: Int) {
                logFilterText = s?.toString().orEmpty().trim()
                renderLogs(PacketLogBus.logs.value)
            }
            override fun afterTextChanged(s: Editable?) = Unit
        })
        b.btnCopyLog.setOnClickListener {
            val cm = getSystemService(ClipboardManager::class.java)
            cm.setPrimaryClip(ClipData.newPlainText("IDK R1 Logs", b.tvLog.text))
            toast("Logs copied")
        }
        b.btnClearLog.setOnClickListener { PacketLogBus.clear() }
        b.btnPlayVoice.setOnClickListener {
            val file = PacketLogBus.lastVoiceWav.value ?: return@setOnClickListener
            playWav(file)
        }
    }

    /** Only while the screen shows: the rest of the day nobody sees it. */
    private fun observeFlows() {
        lifecycleScope.launch { repeatOnLifecycle(Lifecycle.State.STARTED) { showFlows() } }
    }

    private fun CoroutineScope.showFlows() {
        launch {
            combine(PacketLogBus.state, PacketLogBus.deviceLabel) { st, label -> st to label }
                .collect { (st, label) ->
                    b.tvStatus.text = label
                    val colorRes = when (st) {
                        ConnectionState.CONNECTED -> R.color.accent_green
                        ConnectionState.CONNECTING, ConnectionState.SCANNING -> R.color.status_warn
                        ConnectionState.DISCONNECTED -> R.color.text_secondary
                    }
                    b.tvStatus.setTextColor(ContextCompat.getColor(this@MainActivity, colorRes))
                }
        }
        launch {
            PacketLogBus.transferStatus.collect { tr ->
                b.layoutTransfer.visibility = if (tr.active) View.VISIBLE else View.GONE
                b.tvTransferLabel.text = tr.label
                b.pbTransfer.progress = tr.progressPct
            }
        }
        launch {
            combine(StoreBridge.update, PacketLogBus.telemetry) { u, t -> u to t.build }.collect { (u, build) -> showFirmware(u, build) }
        }
        launch {
            PacketLogBus.telemetry.collect { t ->
                val nf = NumberFormat.getIntegerInstance(Locale.US)
                b.tvHeaderBattery.text = if (t.batteryPct >= 0) {
                    "${t.batteryPct}%${if (t.charging) "+" else ""}"
                } else "--%"

                b.tvHealthSteps.text = "${nf.format(t.steps)} / 8,000 steps"
                b.pbSteps.progress = t.steps.coerceIn(0L, 8000L).toInt()
                b.tvHealthKcal.text = "Calories: ${if (t.kcal > 0) "${t.kcal} kcal" else "--"}"
                b.tvHealthHr.text = "Heart: ${if (t.hrBpm > 0) "${t.hrBpm} BPM" else "--"}"

                if (t.asleepMin > 0) {
                    val h = t.asleepMin / 60
                    val m = t.asleepMin % 60
                    b.tvSleepTotal.text = "${h}h ${m}m · ${t.efficiencyPct}% eff"
                    b.tvSleepBreakdown.text =
                        "Deep ${t.deepMin}m · Light ${t.lightMin}m · REM ${t.remMin}m · Awake ${t.awakeMin}m"
                    setWeight(b.barSleepDeep, maxOf(t.deepMin, 1))
                    setWeight(b.barSleepLight, maxOf(t.lightMin, 1))
                    setWeight(b.barSleepRem, maxOf(t.remMin, 1))
                    setWeight(b.barSleepAwake, maxOf(t.awakeMin, 1))
                }

                b.tvSysTelemetry.text =
                    "Heap: ${t.heapFreeKb} / ${t.heapTotalKb} KB free\n" +
                    "NAND: ${t.nandFreeKb} / ${t.nandTotalKb} KB free\n" +
                    "Legacy files: ${t.legacyCount} · WASM: ${t.wasmCount} / ${FigLinkBridge.WASM_MAX_SLOTS}"
            }
        }
        launch {
            PacketLogBus.installedApps.collect { apps ->
                b.tvWasmQuota.text = "${apps.size} / ${FigLinkBridge.WASM_MAX_SLOTS} slots · FSTORE 2 MiB max · 256 KiB/app"
                renderInstalledApps(apps)
            }
        }
        launch {
            PacketLogBus.pendingRequests.collect { reqs ->
                b.tvPendingEmpty.visibility = if (reqs.isEmpty()) View.VISIBLE else View.GONE
                renderPendingRequests(reqs)
            }
        }
        launch {
            PacketLogBus.chatThreads.collect { threads -> renderChatThreads(threads) }
        }
        launch {
            PacketLogBus.logs.collect { lines ->
                renderLogs(lines)
                delay(250) // (a transfer writes many lines a second)
            }
        }
        launch {
            combine(PacketLogBus.lastVoiceWav, PacketLogBus.lastTranscript) { f, tr -> f to tr }
                .collect { (file, tr) ->
                    val show = file != null
                    b.tvLastVoice.visibility = if (show) View.VISIBLE else View.GONE
                    b.btnPlayVoice.visibility = if (show) View.VISIBLE else View.GONE
                    b.tvLastVoice.text = buildString {
                        if (file != null) append("Voice: ${file.name}")
                        if (tr.isNotBlank()) append("\nSTT: $tr")
                    }
                }
        }
    }

    private fun setWeight(v: View, w: Int) {
        val lp = v.layoutParams as? LinearLayout.LayoutParams ?: return
        lp.weight = w.toFloat()
        v.layoutParams = lp
    }

    private fun renderLogs(lines: List<String>) {
        if (b.tabSystem.visibility != View.VISIBLE) return // (laying out 160 lines nobody sees)
        val shown = if (logFilterText.isBlank()) lines else lines.filter {
            it.contains(logFilterText, ignoreCase = true)
        }
        b.tvLog.text = if (shown.isEmpty()) "Waiting for watch..." else shown.joinToString("\n")
    }

    private fun renderInstalledApps(apps: List<com.idk.companion.protocol.InstalledWasmApp>) {
        b.containerInstalledApps.removeAllViews()
        for (app in apps) {
            val row = LinearLayout(this).apply {
                orientation = LinearLayout.HORIZONTAL
                setPadding(0, 10, 0, 10)
            }
            val tv = TextView(this).apply {
                layoutParams = LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f)
                text = "${app.name} (${app.id})\n${app.sizeBytes / 1024} KB · v${app.version}${if (app.running) " · running" else ""}"
                setTextColor(ContextCompat.getColor(this@MainActivity, R.color.text_primary))
                textSize = 12f
            }
            val btn = MaterialButton(this, null, com.google.android.material.R.attr.materialButtonOutlinedStyle).apply {
                text = "Remove"
                textSize = 11f
                setOnClickListener {
                    lifecycleScope.launch(Dispatchers.IO) {
                        BleWatchService.instance?.removeWasm(app.id)
                    }
                }
            }
            row.addView(tv)
            row.addView(btn)
            b.containerInstalledApps.addView(row)
        }
    }

    private fun renderPendingRequests(reqs: List<com.idk.companion.protocol.PendingAppRequest>) {
        b.containerPendingRequests.removeAllViews()
        for (req in reqs) {
            val card = MaterialCardView(this).apply {
                setCardBackgroundColor(ContextCompat.getColor(this@MainActivity, R.color.surface_slate))
                radius = 16f
                layoutParams = LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.MATCH_PARENT,
                    LinearLayout.LayoutParams.WRAP_CONTENT
                ).apply { topMargin = 8 }
            }
            val inner = LinearLayout(this).apply {
                orientation = LinearLayout.VERTICAL
                setPadding(24, 18, 24, 18)
            }
            val tv = TextView(this).apply {
                text = "App: ${req.appId}\n${req.prompt.take(120)}"
                setTextColor(ContextCompat.getColor(this@MainActivity, R.color.text_primary))
                textSize = 12f
            }
            val btns = LinearLayout(this).apply {
                orientation = LinearLayout.HORIZONTAL
                setPadding(0, 10, 0, 0)
            }
            val approve = MaterialButton(this).apply {
                text = "Approve"
                setBackgroundColor(ContextCompat.getColor(this@MainActivity, R.color.accent_green))
                setOnClickListener { BleWatchService.instance?.approvePendingRequest(req.id, true) }
            }
            val deny = MaterialButton(this, null, com.google.android.material.R.attr.materialButtonOutlinedStyle).apply {
                text = "Deny"
                setOnClickListener { BleWatchService.instance?.approvePendingRequest(req.id, false) }
            }
            btns.addView(approve)
            btns.addView(deny)
            inner.addView(tv)
            inner.addView(btns)
            card.addView(inner)
            b.containerPendingRequests.addView(card)
        }
    }

    private fun renderChatThreads(threads: List<com.idk.companion.protocol.ChatThread>) {
        b.containerChatThreads.removeAllViews()
        if (threads.isEmpty()) {
            b.containerChatThreads.addView(TextView(this).apply {
                text = "Incoming WhatsApp/Discord/Telegram chats appear here."
                setTextColor(ContextCompat.getColor(this@MainActivity, R.color.text_secondary))
                textSize = 12f
            })
            return
        }
        for (t in threads.take(10)) {
            val tv = TextView(this).apply {
                setPadding(0, 8, 0, 8)
                text = "${t.appLabel} · ${t.title}${if (t.canReply) " [replyable]" else ""}\n${t.lastMessage}"
                setTextColor(ContextCompat.getColor(this@MainActivity, R.color.text_primary))
                textSize = 12f
            }
            b.containerChatThreads.addView(tv)
        }
    }

    private fun updateStoreInfo() {
        val url = StoreBridge.url(this)
        b.tvStoreUrlInfo.text = if (url.isBlank()) "Write the store's address in the System tab first." else url
    }

    /** The city in the weather's box; none: where this phone is. */
    private fun saveCity(city: String) {
        if (city == WeatherBridge.city(this) && WeatherBridge.place(this) != null) return
        lifecycleScope.launch {
            if (city.isNotEmpty()) {
                if (!withContext(Dispatchers.IO) { WeatherBridge.setCity(this@MainActivity, city) }) toast("Weather: no city \"$city\" found")
            } else if (WeatherBridge.mayLocate(this@MainActivity)) {
                withContext(Dispatchers.IO) { WeatherBridge.locate(this@MainActivity, forget = true) }
            } else if (!shownPlaceAsk) {
                shownPlaceAsk = true
                afterPermissions = { saveCity("") }
                permLauncher.launch(arrayOf(Manifest.permission.ACCESS_COARSE_LOCATION))
            }
            showPlace()
            BleWatchService.instance?.takeIf { it.isReady && WeatherBridge.place(this@MainActivity) != null }?.let { svc -> svc.later { svc.weather.send() } }
        }
    }

    private fun showPlace() {
        val p = WeatherBridge.place(this)
        b.tvPlace.text = when {
            p != null -> "Weather for ${p.name} (Open-Meteo.com)"
            WeatherBridge.mayLocate(this) -> "Weather: Android doesn't know where this phone is yet. Write a city."
            else -> "Weather: write a city, or save it empty to use this phone's place."
        }
    }

    private fun showFirmware(u: StoreBridge.Update, build: Long) {
        val has = if (build > 0) "On the watch: 0x%X".format(build) else "On the watch: an older firmware that doesn't say its number"
        val fw = u.firmware
        b.tvFirmware.text = has + "\n" + when (u.state) {
            R1Protocol.UP_NONE -> "It's the newest."
            R1Protocol.UP_AVAILABLE, R1Protocol.UP_READY -> "New: ${fw?.version}" + if (fw?.notes.isNullOrBlank()) "" else "\n${fw?.notes}"
            R1Protocol.UP_FETCHING -> "Downloading ${fw?.version}: ${u.pct}%"
            R1Protocol.UP_INSTALLING -> if (u.pct < 100) "Installing ${fw?.version}: ${u.pct}%" else "The watch installs ${fw?.version} and restarts."
            R1Protocol.UP_FAILED -> StoreBridge.words(u.why)
            else -> "Not checked yet."
        }
        b.btnFirmware.text = if (fw == null) "Check for an update" else if (u.state == R1Protocol.UP_FAILED) "Try again" else "Install on the watch"
        b.btnFirmware.isEnabled = u.state != R1Protocol.UP_FETCHING && u.state != R1Protocol.UP_INSTALLING
    }

    private fun fetchStoreCatalog() {
        lifecycleScope.launch {
            val apps = withContext(Dispatchers.IO) {
                runCatching { StoreBridge.catalog(this@MainActivity) }.onFailure { PacketLogBus.log("STORE", "Fetch failed: ${it.message}") }
            }
            apps.onSuccess(::renderStoreApps).onFailure { toast(if (it is IOException) StoreBridge.words(StoreBridge.why(it)) else "Store fetch failed") }
        }
    }

    private fun renderStoreApps(apps: List<StoreSite.App>) {
        b.containerStoreApps.removeAllViews()
        if (apps.isEmpty()) {
            b.containerStoreApps.addView(TextView(this).apply {
                text = "The store has no apps yet."
                setTextColor(ContextCompat.getColor(this@MainActivity, R.color.text_secondary))
                textSize = 12f
            })
            return
        }
        val has = PacketLogBus.installedApps.value.associateBy { it.id }
        for (app in apps) {
            val mine = has[app.id]
            val card = MaterialCardView(this).apply {
                setCardBackgroundColor(ContextCompat.getColor(this@MainActivity, R.color.surface_slate))
                radius = 18f
                layoutParams = LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.MATCH_PARENT,
                    LinearLayout.LayoutParams.WRAP_CONTENT
                ).apply { topMargin = 10 }
            }
            val inner = LinearLayout(this).apply {
                orientation = LinearLayout.VERTICAL
                setPadding(24, 18, 24, 18)
            }
            inner.addView(TextView(this).apply {
                text = "${app.name} · ${app.version} (${app.sizeKb} KB)\n${app.about}" + if (app.author.isBlank()) "" else "\nBy ${app.author}"
                setTextColor(ContextCompat.getColor(this@MainActivity, R.color.text_primary))
                textSize = 12f
            })
            inner.addView(MaterialButton(this).apply {
                text = if (mine == null) "Install" else if (mine.version < app.versionCode) "Update" else "Install again"
                setBackgroundColor(ContextCompat.getColor(this@MainActivity, R.color.accent_green))
                setOnClickListener { install(app, this) }
            })
            card.addView(inner)
            b.containerStoreApps.addView(card)
        }
    }

    private fun install(app: StoreSite.App, button: View? = null) {
        val svc = connectedService() ?: return
        button?.isEnabled = false
        lifecycleScope.launch {
            val why = withContext(Dispatchers.IO) { svc.store.put(app) }
            button?.isEnabled = true
            toast(if (why == null) "${app.name} is on the watch" else StoreBridge.words(why))
        }
    }

    /** The site's "Install on my watch" (idkstore://app/ID): the app is the store's own with that id, after a yes here. */
    private fun openStoreLink(link: Intent) {
        val id = link.data?.takeIf { it.scheme == "idkstore" && it.host == "app" }?.lastPathSegment ?: return
        link.data = null
        b.bottomNav.selectedItemId = R.id.nav_store
        lifecycleScope.launch {
            val apps = withContext(Dispatchers.IO) { runCatching { StoreBridge.catalog(this@MainActivity) }.getOrNull() }
            if (apps != null) renderStoreApps(apps)
            val app = apps?.find { it.id == id } ?: return@launch toast("The store in this app doesn't have it: look at its address in the System tab")
            AlertDialog.Builder(this@MainActivity)
                .setTitle("Install ${app.name} on the watch?")
                .setMessage("${app.about}\n\n${app.sizeKb} KB, version ${app.version}")
                .setPositiveButton("Install") { _, _ -> install(app) }
                .setNegativeButton("Cancel", null)
                .show()
        }
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        openStoreLink(intent)
    }

    private fun startServiceAction(action: String): Boolean {
        val ok = BleWatchService.start(this, action)
        if (!ok) toast("Allow Bluetooth (Nearby devices) first")
        return ok
    }

    /** What only a connected watch can do. */
    private fun watchAction(action: String) {
        if (connectedService() != null) startServiceAction(action)
    }

    private fun connectedService(): BleWatchService? {
        val svc = BleWatchService.instance?.takeIf { it.isReady }
        if (svc == null) toast("Connect the watch first")
        return svc
    }

    /** What the phone does on a fall, with the settings as they are now. */
    private fun updateSosSummary() {
        val number = SosAlarm.number(this)
        val callOk = ContextCompat.checkSelfPermission(this, Manifest.permission.CALL_PHONE) == PackageManager.PERMISSION_GRANTED
        val (text, color) = when {
            SosAlarm.testMode(this) -> "Test mode is on: a fall only rings this phone. Nobody is called." to R.color.status_warn
            number.isEmpty() -> "No number yet: a fall only rings this phone. Write one and tap Save." to R.color.status_warn
            !SosAlarm.autoCall(this) -> "Auto-call is off: a fall only rings this phone. Nobody is called." to R.color.status_warn
            !callOk -> "The Phone permission is missing: this app can't call $number." to R.color.status_err
            DialerBridge.isEmergency(this, number) ->
                "On a fall $number opens on the dial screen with an alarm: Android lets no app call an emergency number " +
                    "by itself, so someone must press Call. A family member's number is called directly." to R.color.status_warn
            else -> "On a fall this phone calls $number by itself." to R.color.accent_green
        }
        b.tvSosSummary.text = text
        b.tvSosSummary.setTextColor(ContextCompat.getColor(this, color))
    }

    /** A camera's photo is 50 MB or more once decoded, and too big to draw; the watch needs 116 pixels of it. */
    private fun decodeSmall(uri: Uri): Bitmap? {
        val size = BitmapFactory.Options().apply { inJustDecodeBounds = true }
        contentResolver.openInputStream(uri)?.use { BitmapFactory.decodeStream(it, null, size) }
        val opts = BitmapFactory.Options().apply { inSampleSize = 1 }
        while (maxOf(size.outWidth, size.outHeight) / opts.inSampleSize > 1600) opts.inSampleSize *= 2
        return contentResolver.openInputStream(uri)?.use { BitmapFactory.decodeStream(it, null, opts) }
    }

    /** All of it, or null when it is bigger than that. */
    private fun InputStream.readAtMost(max: Int): ByteArray? {
        val out = ByteArrayOutputStream()
        val buf = ByteArray(16 * 1024)
        while (true) {
            val n = read(buf)
            if (n < 0) return out.toByteArray()
            out.write(buf, 0, n)
            if (out.size() > max) return null
        }
    }

    private fun connectSpecificMac(mac: String, label: String) {
        PacketLogBus.log("UI", "Selected $label")
        if (!BleWatchService.start(this, BleWatchService.ACTION_CONNECT_MAC, mac)) toast("Allow Bluetooth (Nearby devices) first")
    }

    private fun showDevicePickerDialog() {
        pickerDialog?.dismiss()
        val items = mutableListOf<DiscoveredWatch>()
        val labels = mutableListOf<String>()
        val adapter = android.widget.ArrayAdapter(this, android.R.layout.simple_list_item_1, labels)

        val dialog = AlertDialog.Builder(this)
            .setTitle("Pick Paired / Nearby Watch")
            .setAdapter(adapter) { _, which ->
                val chosen = items.getOrNull(which) ?: return@setAdapter
                connectSpecificMac(chosen.address, chosen.name)
            }
            .setNegativeButton("Close", null)
            .create()

        pickerDialog = dialog
        dialog.show()

        val collectJob = lifecycleScope.launch {
            PacketLogBus.discoveredDevices.collect { list ->
                items.clear()
                labels.clear()
                if (list.isEmpty()) {
                    labels.add("Scanning bonded & nearby devices...")
                } else {
                    items.addAll(list)
                    for (d in list) {
                        val rssi = d.rssi?.let { " · ${it} dBm" }.orEmpty()
                        labels.add("${d.name}\n${d.address} · ${d.source}$rssi")
                    }
                }
                adapter.notifyDataSetChanged()
            }
        }
        dialog.setOnDismissListener {
            collectJob.cancel()
            if (pickerDialog === dialog) pickerDialog = null
        }
    }

    /** Asks for what is missing, then runs [then]: the service can't start before the answer. */
    private fun withPermissions(then: () -> Unit) {
        val req = mutableListOf(
            Manifest.permission.READ_CONTACTS, Manifest.permission.CALL_PHONE, Manifest.permission.READ_PHONE_STATE
        )
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
            req.add(Manifest.permission.BLUETOOTH_SCAN)
            req.add(Manifest.permission.BLUETOOTH_CONNECT)
        } else {
            req.add(Manifest.permission.ACCESS_FINE_LOCATION)
        }
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            req.add(Manifest.permission.POST_NOTIFICATIONS)
        }
        val missing = req.filter {
            ContextCompat.checkSelfPermission(this, it) != PackageManager.PERMISSION_GRANTED
        }
        if (missing.isEmpty()) return then()
        afterPermissions = then
        permLauncher.launch(missing.toTypedArray())
    }

    private fun isNotifListenerEnabled(): Boolean {
        val flat = Settings.Secure.getString(contentResolver, "enabled_notification_listeners").orEmpty()
        val cn = ComponentName(this, WatchNotificationListener::class.java)
        return flat.contains(cn.flattenToString()) || flat.contains(cn.flattenToShortString())
    }

    private fun updatePermissionsChecklist() {
        val btOk = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
            ContextCompat.checkSelfPermission(this, Manifest.permission.BLUETOOTH_CONNECT) == PackageManager.PERMISSION_GRANTED &&
                ContextCompat.checkSelfPermission(this, Manifest.permission.BLUETOOTH_SCAN) == PackageManager.PERMISSION_GRANTED
        } else {
            ContextCompat.checkSelfPermission(this, Manifest.permission.ACCESS_FINE_LOCATION) == PackageManager.PERMISSION_GRANTED
        }
        val overlayOk = Settings.canDrawOverlays(this)
        val notifOk = isNotifListenerEnabled()
        val contactsOk = ContextCompat.checkSelfPermission(this, Manifest.permission.READ_CONTACTS) == PackageManager.PERMISSION_GRANTED
        val callOk = ContextCompat.checkSelfPermission(this, Manifest.permission.CALL_PHONE) == PackageManager.PERMISSION_GRANTED
        val pm = getSystemService(PowerManager::class.java)
        val batOk = pm.isIgnoringBatteryOptimizations(packageName)

        fun mark(ok: Boolean) = if (ok) "OK" else "MISSING"
        b.tvPerms.text =
            "Overlay (Gemini & Calls): ${mark(overlayOk)} · Notif Access: ${mark(notifOk)}\n" +
            "Bluetooth: ${mark(btOk)} · Contacts: ${mark(contactsOk)} · Calls: ${mark(callOk)}\n" +
            "Battery Unrestricted: ${mark(batOk)}"
        updateSosSummary()
    }

    private fun playWav(file: File) {
        mediaPlayer?.release()
        mediaPlayer = null
        val p = MediaPlayer()
        try {
            p.setDataSource(file.absolutePath)
            p.prepare()
            p.start()
            mediaPlayer = p
        } catch (e: Exception) { // Android emptied the cache, or the clip was cut
            p.release()
            toast("The recording isn't there any more")
        }
    }

    private fun toast(msg: String) = Toast.makeText(this, msg, Toast.LENGTH_SHORT).show()
}
