package com.idk.companion.ui

import android.Manifest
import android.content.ClipData
import android.content.ClipboardManager
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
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
import androidx.lifecycle.lifecycleScope
import com.google.android.material.button.MaterialButton
import com.google.android.material.card.MaterialCardView
import com.idk.companion.R
import com.idk.companion.databinding.ActivityMainBinding
import com.idk.companion.protocol.ConnectionState
import com.idk.companion.protocol.DiscoveredWatch
import com.idk.companion.protocol.FigLinkBridge
import com.idk.companion.protocol.PacketLogBus
import com.idk.companion.service.BleWatchService
import com.idk.companion.service.WatchNotificationListener
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.flow.combine
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.net.HttpURLConnection
import java.net.URL
import java.text.NumberFormat
import java.util.Locale

class MainActivity : AppCompatActivity() {
    private lateinit var b: ActivityMainBinding
    private var mediaPlayer: MediaPlayer? = null
    private var logFilterText: String = ""
    private var pickerDialog: AlertDialog? = null

    private data class StoreApp(
        val id: String,
        val name: String,
        val author: String,
        val version: String,
        val sizeKb: Int,
        val description: String,
        val downloadUrl: String,
        val versionCode: Int
    )

    private val permLauncher = registerForActivityResult(
        ActivityResultContracts.RequestMultiplePermissions()
    ) {
        updatePermissionsChecklist()
        PacketLogBus.log("PERM", "Runtime permissions updated")
    }

    private val photoPicker = registerForActivityResult(
        ActivityResultContracts.PickVisualMedia()
    ) { uri: Uri? ->
        if (uri == null) return@registerForActivityResult
        lifecycleScope.launch {
            val bmp = withContext(Dispatchers.IO) {
                runCatching {
                    contentResolver.openInputStream(uri)?.use { BitmapFactory.decodeStream(it) }
                }.getOrNull()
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
                runCatching { contentResolver.openInputStream(uri)?.use { it.readBytes() } }.getOrNull()
            }
            if (bytes == null || bytes.size < 8 || bytes[0] != 0.toByte() || bytes[1] != 'a'.code.toByte()) {
                toast("Not a valid .wasm module")
                return@launch
            }
            val svc = BleWatchService.instance
            if (svc == null) {
                toast("Connect watch first")
                return@launch
            }
            withContext(Dispatchers.IO) { svc.installWasm(bytes, 1) }
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        b = ActivityMainBinding.inflate(layoutInflater)
        setContentView(b.root)

        val prefs = getSharedPreferences(BleWatchService.PREFS_NAME, Context.MODE_PRIVATE)
        b.swAutoReconnect.isChecked = prefs.getBoolean(BleWatchService.KEY_AUTO_RECONNECT, true)
        b.etGeminiKey.setText(prefs.getString(BleWatchService.KEY_GEMINI_API_KEY, "").orEmpty())
        val savedStoreUrl = prefs.getString(BleWatchService.KEY_STORE_URL, "").orEmpty()
        b.etStoreUrl.setText(savedStoreUrl)
        updateStoreInfo(savedStoreUrl)
        b.etSosNumber.setText(prefs.getString(BleWatchService.KEY_SOS_NUMBER, "").orEmpty())
        b.swSosAutoCall.isChecked = prefs.getBoolean(BleWatchService.KEY_SOS_AUTO_CALL, false)
        b.swSosDryRun.isChecked = prefs.getBoolean(BleWatchService.KEY_SOS_DRY_RUN, true)

        setupTabs()
        setupWatchActions()
        setupHealthActions()
        setupAppsActions()
        setupStoreActions()
        setupSystemActions()
        observeFlows()
        updatePermissionsChecklist()
    }

    override fun onResume() {
        super.onResume()
        updatePermissionsChecklist()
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
            requestNeededRuntimePermissions()
            startServiceAction(BleWatchService.ACTION_CONNECT)
        }
        b.btnPickDevice.setOnClickListener {
            requestNeededRuntimePermissions()
            startServiceAction(BleWatchService.ACTION_SCAN_ONLY)
            showDevicePickerDialog()
        }
        b.btnDisconnect.setOnClickListener { startServiceAction(BleWatchService.ACTION_DISCONNECT) }
        b.btnSyncFavs.setOnClickListener { startServiceAction(BleWatchService.ACTION_SYNC_FAVS) }
        b.btnPushMedia.setOnClickListener { startServiceAction(BleWatchService.ACTION_PUSH_MEDIA) }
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
            val svc = BleWatchService.instance
            if (svc == null) {
                toast("Connect watch first")
                return@setOnClickListener
            }
            lifecycleScope.launch(Dispatchers.IO) {
                val ok = svc.uploadWallpaper(rgb565, 116, 116)
                withContext(Dispatchers.Main) {
                    toast(if (ok) "Wallpaper uploaded!" else "Upload failed")
                }
            }
        }
        b.btnClearWallpaper.setOnClickListener {
            startServiceAction(BleWatchService.ACTION_CLEAR_WALLPAPER)
        }
    }

    private fun setupHealthActions() {
        b.btnRefreshHealth.setOnClickListener {
            startServiceAction(BleWatchService.ACTION_REFRESH_HEALTH)
        }
    }

    private fun setupAppsActions() {
        b.btnRefreshApps.setOnClickListener {
            startServiceAction(BleWatchService.ACTION_REFRESH_APPS)
        }
        b.btnInstallLocalWasm.setOnClickListener {
            wasmPicker.launch(arrayOf("*/*"))
        }
    }

    private fun setupStoreActions() {
        b.btnRefreshStore.setOnClickListener { fetchStoreCatalog() }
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
        b.btnGrantRuntime.setOnClickListener { requestNeededRuntimePermissions() }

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
            updateStoreInfo(url)
            toast("Settings saved")
            PacketLogBus.log("CFG", "Saved settings (SOS auto=$sosAuto dry=$sosDry)")
        }
        b.swSosAutoCall.setOnCheckedChangeListener { _, checked ->
            getSharedPreferences(BleWatchService.PREFS_NAME, Context.MODE_PRIVATE).edit()
                .putBoolean(BleWatchService.KEY_SOS_AUTO_CALL, checked).apply()
        }
        b.swSosDryRun.setOnCheckedChangeListener { _, checked ->
            getSharedPreferences(BleWatchService.PREFS_NAME, Context.MODE_PRIVATE).edit()
                .putBoolean(BleWatchService.KEY_SOS_DRY_RUN, checked).apply()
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

    private fun observeFlows() {
        lifecycleScope.launch {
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
        lifecycleScope.launch {
            PacketLogBus.transferStatus.collect { tr ->
                b.layoutTransfer.visibility = if (tr.active) View.VISIBLE else View.GONE
                b.tvTransferLabel.text = tr.label
                b.pbTransfer.progress = tr.progressPct
            }
        }
        lifecycleScope.launch {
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
        lifecycleScope.launch {
            PacketLogBus.installedApps.collect { apps ->
                b.tvWasmQuota.text = "${apps.size} / ${FigLinkBridge.WASM_MAX_SLOTS} slots · FSTORE 2 MiB max · 256 KiB/app"
                renderInstalledApps(apps)
            }
        }
        lifecycleScope.launch {
            PacketLogBus.pendingRequests.collect { reqs ->
                b.tvPendingEmpty.visibility = if (reqs.isEmpty()) View.VISIBLE else View.GONE
                renderPendingRequests(reqs)
            }
        }
        lifecycleScope.launch {
            PacketLogBus.chatThreads.collect { threads -> renderChatThreads(threads) }
        }
        lifecycleScope.launch {
            PacketLogBus.logs.collect { lines -> renderLogs(lines) }
        }
        lifecycleScope.launch {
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

    private fun updateStoreInfo(url: String) {
        b.tvStoreUrlInfo.text = if (url.isBlank()) {
            "Configure your Vercel Store Base URL in System tab (Phase 10)."
        } else {
            "Catalog: $url/api/apps"
        }
    }

    private fun fetchStoreCatalog() {
        val baseUrl = getSharedPreferences(BleWatchService.PREFS_NAME, Context.MODE_PRIVATE)
            .getString(BleWatchService.KEY_STORE_URL, "").orEmpty().trim().trimEnd('/')
        if (baseUrl.isBlank()) {
            toast("Set Store Base URL in System tab first")
            return
        }
        lifecycleScope.launch {
            val apps = withContext(Dispatchers.IO) {
                runCatching {
                    val conn = (URL("$baseUrl/api/apps").openConnection() as HttpURLConnection).apply {
                        connectTimeout = 8_000
                        readTimeout = 8_000
                    }
                    val body = conn.inputStream.bufferedReader(Charsets.UTF_8).use { it.readText() }
                    conn.disconnect()
                    val arr = if (body.trimStart().startsWith("[")) JSONArray(body) else JSONObject(body).optJSONArray("apps") ?: JSONArray()
                    List(arr.length()) { i ->
                        val o = arr.getJSONObject(i)
                        StoreApp(
                            id = o.optString("id"),
                            name = o.optString("name", o.optString("id")),
                            author = o.optString("author", "IDK"),
                            version = o.optString("version", "1.0.0"),
                            sizeKb = o.optInt("sizeKb", 0),
                            description = o.optString("description", ""),
                            downloadUrl = o.optString("url", ""),
                            versionCode = o.optInt("versionCode", 1)
                        )
                    }
                }.onFailure {
                    PacketLogBus.log("STORE", "Fetch failed: ${it.message}")
                }.getOrNull()
            }
            if (apps == null) {
                toast("Store fetch failed")
                return@launch
            }
            renderStoreApps(apps)
        }
    }

    private fun renderStoreApps(apps: List<StoreApp>) {
        b.containerStoreApps.removeAllViews()
        if (apps.isEmpty()) {
            b.containerStoreApps.addView(TextView(this).apply {
                text = "No apps found in catalog."
                setTextColor(ContextCompat.getColor(this@MainActivity, R.color.text_secondary))
                textSize = 12f
            })
            return
        }
        for (app in apps) {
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
                text = "${app.name} · v${app.version} (${app.sizeKb} KB)\nBy ${app.author} — ${app.description}"
                setTextColor(ContextCompat.getColor(this@MainActivity, R.color.text_primary))
                textSize = 12f
            })
            inner.addView(MaterialButton(this).apply {
                text = "Install to Watch"
                setBackgroundColor(ContextCompat.getColor(this@MainActivity, R.color.accent_green))
                setOnClickListener {
                    val svc = BleWatchService.instance
                    if (svc == null) {
                        toast("Connect watch first")
                        return@setOnClickListener
                    }
                    lifecycleScope.launch(Dispatchers.IO) {
                        val bytes = runCatching {
                            URL(app.downloadUrl).openStream().use { it.readBytes() }
                        }.getOrNull()
                        if (bytes == null) {
                            withContext(Dispatchers.Main) { toast("Download failed") }
                            return@launch
                        }
                        val ok = svc.installWasm(bytes, app.versionCode)
                        withContext(Dispatchers.Main) {
                            toast(if (ok) "Installed ${app.name}!" else "Install failed")
                        }
                    }
                }
            })
            card.addView(inner)
            b.containerStoreApps.addView(card)
        }
    }

    private fun startServiceAction(action: String) {
        val intent = Intent(this, BleWatchService::class.java).apply { this.action = action }
        ContextCompat.startForegroundService(this, intent)
    }

    private fun connectSpecificMac(mac: String, label: String) {
        PacketLogBus.log("UI", "Selected watch $label ($mac)")
        val intent = Intent(this, BleWatchService::class.java).apply {
            action = BleWatchService.ACTION_CONNECT_MAC
            putExtra(BleWatchService.EXTRA_MAC, mac)
        }
        ContextCompat.startForegroundService(this, intent)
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

    private fun requestNeededRuntimePermissions() {
        val req = mutableListOf(Manifest.permission.READ_CONTACTS, Manifest.permission.CALL_PHONE)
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
        if (missing.isNotEmpty()) permLauncher.launch(missing.toTypedArray())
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
    }

    private fun playWav(file: File) {
        mediaPlayer?.release()
        mediaPlayer = MediaPlayer().apply {
            setDataSource(file.absolutePath)
            prepare()
            start()
        }
        PacketLogBus.log("AUDIO", "Playing ${file.name}")
    }

    private fun toast(msg: String) = Toast.makeText(this, msg, Toast.LENGTH_SHORT).show()
}
