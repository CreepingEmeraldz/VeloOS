package com.idk.companion.ui

import android.Manifest
import android.annotation.SuppressLint
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.media.MediaPlayer
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.os.PowerManager
import android.provider.Settings
import android.widget.ArrayAdapter
import androidx.activity.result.contract.ActivityResultContracts
import androidx.appcompat.app.AlertDialog
import androidx.appcompat.app.AppCompatActivity
import androidx.core.app.NotificationManagerCompat
import androidx.core.content.ContextCompat
import androidx.lifecycle.lifecycleScope
import com.idk.companion.databinding.ActivityMainBinding
import com.idk.companion.protocol.ConnectionState
import com.idk.companion.protocol.DiscoveredWatch
import com.idk.companion.protocol.PacketLogBus
import com.idk.companion.service.BleWatchService
import kotlinx.coroutines.Job
import kotlinx.coroutines.flow.collectLatest
import kotlinx.coroutines.launch

class MainActivity : AppCompatActivity() {
    private lateinit var b: ActivityMainBinding
    private var player: MediaPlayer? = null

    private val permLauncher = registerForActivityResult(
        ActivityResultContracts.RequestMultiplePermissions()
    ) {
        updatePermissionsCard()
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        b = ActivityMainBinding.inflate(layoutInflater)
        setContentView(b.root)

        val prefs = getSharedPreferences("idk_companion_prefs", Context.MODE_PRIVATE)
        b.swAutoReconnect.isChecked = prefs.getBoolean(BleWatchService.KEY_AUTO_RECONNECT, true)
        b.swAutoReconnect.setOnCheckedChangeListener { _, checked ->
            prefs.edit().putBoolean(BleWatchService.KEY_AUTO_RECONNECT, checked).apply()
        }

        b.btnConnect.setOnClickListener { sendServiceAction(BleWatchService.ACTION_CONNECT) }
        b.btnPickDevice.setOnClickListener { openDevicePicker() }
        b.btnDisconnect.setOnClickListener { sendServiceAction(BleWatchService.ACTION_DISCONNECT) }
        b.btnGrantPerms.setOnClickListener { requestMissingRuntimePerms() }
        b.btnNotifAccess.setOnClickListener {
            startActivity(Intent(Settings.ACTION_NOTIFICATION_LISTENER_SETTINGS))
        }
        b.btnBattery.setOnClickListener { requestBatteryExemption() }
        b.btnSyncFavs.setOnClickListener { sendServiceAction(BleWatchService.ACTION_SYNC_FAVS) }
        b.btnPushMedia.setOnClickListener { sendServiceAction(BleWatchService.ACTION_PUSH_MEDIA) }
        b.btnTestGemini.setOnClickListener { sendServiceAction(BleWatchService.ACTION_TEST_GEMINI) }
        b.btnClearLog.setOnClickListener { PacketLogBus.clear() }
        b.btnPlayVoice.setOnClickListener { playLastVoice() }

        observeFlows()
    }

    override fun onResume() {
        super.onResume()
        updatePermissionsCard()
    }

    override fun onDestroy() {
        player?.release()
        player = null
        super.onDestroy()
    }

    private fun sendServiceAction(action: String) {
        val intent = Intent(this, BleWatchService::class.java).setAction(action)
        ContextCompat.startForegroundService(this, intent)
    }

    private fun observeFlows() {
        lifecycleScope.launch {
            PacketLogBus.state.collectLatest { st ->
                b.tvStatus.text = when (st) {
                    ConnectionState.DISCONNECTED -> "Disconnected"
                    ConnectionState.SCANNING -> "Scanning..."
                    ConnectionState.CONNECTING -> "Connecting..."
                    ConnectionState.CONNECTED -> "Connected"
                }
            }
        }
        lifecycleScope.launch {
            PacketLogBus.deviceLabel.collectLatest { b.tvDevice.text = it }
        }
        lifecycleScope.launch {
            PacketLogBus.logs.collectLatest { lines ->
                b.tvLog.text = if (lines.isEmpty()) "Waiting for R1 packets..." else lines.joinToString("\n")
            }
        }
        lifecycleScope.launch {
            PacketLogBus.lastVoiceWav.collectLatest { f ->
                b.btnPlayVoice.isEnabled = f != null && f.exists()
                b.btnPlayVoice.text = if (f != null) "Play ${f.name}" else "Play Last Voice Reply (R1V)"
            }
        }
    }

    private fun requiredRuntimePerms(): List<String> = buildList {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
            add(Manifest.permission.BLUETOOTH_SCAN)
            add(Manifest.permission.BLUETOOTH_CONNECT)
        } else {
            add(Manifest.permission.ACCESS_FINE_LOCATION)
        }
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            add(Manifest.permission.POST_NOTIFICATIONS)
        }
        add(Manifest.permission.READ_CONTACTS)
        add(Manifest.permission.CALL_PHONE)
    }

    private fun requestMissingRuntimePerms() {
        val missing = requiredRuntimePerms().filter {
            ContextCompat.checkSelfPermission(this, it) != PackageManager.PERMISSION_GRANTED
        }
        if (missing.isNotEmpty()) permLauncher.launch(missing.toTypedArray())
        updatePermissionsCard()
    }

    @SuppressLint("BatteryLife")
    private fun requestBatteryExemption() {
        val pm = getSystemService(PowerManager::class.java)
        if (!pm.isIgnoringBatteryOptimizations(packageName)) {
            startActivity(
                Intent(Settings.ACTION_REQUEST_IGNORE_BATTERY_OPTIMIZATIONS)
                    .setData(Uri.parse("package:$packageName"))
            )
        }
    }

    private fun updatePermissionsCard() {
        fun ok(flag: Boolean) = if (flag) "OK" else "MISSING"
        val btOk = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
            ContextCompat.checkSelfPermission(this, Manifest.permission.BLUETOOTH_CONNECT) == PackageManager.PERMISSION_GRANTED &&
                ContextCompat.checkSelfPermission(this, Manifest.permission.BLUETOOTH_SCAN) == PackageManager.PERMISSION_GRANTED
        } else {
            ContextCompat.checkSelfPermission(this, Manifest.permission.ACCESS_FINE_LOCATION) == PackageManager.PERMISSION_GRANTED
        }
        val notifOk = NotificationManagerCompat.getEnabledListenerPackages(this).contains(packageName)
        val contactsOk = ContextCompat.checkSelfPermission(this, Manifest.permission.READ_CONTACTS) == PackageManager.PERMISSION_GRANTED
        val callOk = ContextCompat.checkSelfPermission(this, Manifest.permission.CALL_PHONE) == PackageManager.PERMISSION_GRANTED
        val battOk = getSystemService(PowerManager::class.java).isIgnoringBatteryOptimizations(packageName)

        b.tvPermSummary.text =
            "Bluetooth     : ${ok(btOk)}\n" +
            "Notif Access  : ${ok(notifOk)}\n" +
            "Contacts (R1D): ${ok(contactsOk)}\n" +
            "Calls (R1D)   : ${ok(callOk)}\n" +
            "Battery Unres.: ${ok(battOk)}"
    }

    private fun openDevicePicker() {
        sendServiceAction(BleWatchService.ACTION_SCAN_ONLY)
        val shownDevices = mutableListOf<DiscoveredWatch>()
        val labels = mutableListOf("Searching paired & nearby devices...")
        val adapter = ArrayAdapter(this, android.R.layout.simple_list_item_1, labels)

        val dialog = AlertDialog.Builder(this)
            .setTitle("Pick Paired / Nearby Device")
            .setAdapter(adapter) { d, which ->
                val chosen = shownDevices.getOrNull(which) ?: return@setAdapter
                d.dismiss()
                val intent = Intent(this, BleWatchService::class.java)
                    .setAction(BleWatchService.ACTION_CONNECT_MAC)
                    .putExtra(BleWatchService.EXTRA_MAC, chosen.address)
                ContextCompat.startForegroundService(this, intent)
            }
            .setNegativeButton("Close", null)
            .create()

        val watchJob: Job = lifecycleScope.launch {
            PacketLogBus.discoveredDevices.collectLatest { list ->
                shownDevices.clear()
                labels.clear()
                if (list.isEmpty()) {
                    labels.add("Searching paired & nearby devices...")
                } else {
                    shownDevices.addAll(list)
                    for (item in list) {
                        val rssiPart = if (item.rssi != null) " (${item.rssi} dBm)" else ""
                        labels.add("${item.name} [${item.source}]$rssiPart\n${item.address}")
                    }
                }
                adapter.notifyDataSetChanged()
            }
        }
        dialog.setOnDismissListener { watchJob.cancel() }
        dialog.show()
    }

    private fun playLastVoice() {
        val file = PacketLogBus.lastVoiceWav.value ?: return
        if (!file.exists()) return
        player?.release()
        player = MediaPlayer().apply {
            setDataSource(file.absolutePath)
            prepare()
            start()
        }
        PacketLogBus.log("AUDIO", "Playing ${file.name}")
    }
}
