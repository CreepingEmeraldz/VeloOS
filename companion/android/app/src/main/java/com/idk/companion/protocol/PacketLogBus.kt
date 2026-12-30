package com.idk.companion.protocol

import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import java.io.File
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

enum class ConnectionState { DISCONNECTED, SCANNING, CONNECTING, CONNECTED }

data class DiscoveredWatch(
    val name: String,
    val address: String,
    val source: String,
    val rssi: Int? = null
)

data class WatchTelemetry(
    val batteryPct: Int = -1,
    val charging: Boolean = false,
    val steps: Long = 0L,
    val kcal: Int = 0,
    val hrBpm: Int = 0,
    val asleepMin: Int = 0,
    val efficiencyPct: Int = 0,
    val deepMin: Int = 0,
    val lightMin: Int = 0,
    val remMin: Int = 0,
    val awakeMin: Int = 0,
    val heapFreeKb: Int = 0,
    val heapTotalKb: Int = 0,
    val nandFreeKb: Int = 0,
    val nandTotalKb: Int = 0,
    val legacyCount: Int = 0,
    val wasmCount: Int = 0,
    /** The firmware on the watch, its version code; 0: it doesn't say. */
    val build: Long = 0L,
    val updatedAtMs: Long = 0L
)

data class InstalledWasmApp(
    val id: String,
    val name: String,
    val sizeBytes: Int,
    val version: Long,
    val running: Boolean = false,
    val damaged: Boolean = false
)

data class PendingAppRequest(
    val id: String,
    val appId: String,
    val reqId: Int,
    val prompt: String,
    val cmd: Int = R1Protocol.ASK_TEXT,
    val createdAtMs: Long = System.currentTimeMillis()
)

data class ChatThread(
    val pkg: String,
    val appLabel: String,
    val title: String,
    val lastMessage: String,
    val timestampSec: Long,
    val canReply: Boolean
)

data class TransferStatus(
    val active: Boolean = false,
    val label: String = "",
    val progressPct: Int = 0
)

object PacketLogBus {
    /** The watch's faces, once it told them. */
    val faces = MutableStateFlow(Faces.State())
    fun setFaces(s: Faces.State) { faces.value = s }

    private const val MAX_LINES = 160
    private const val MAX_THREADS = 25
    private val fmt = SimpleDateFormat("HH:mm:ss", Locale.US)

    private val _state = MutableStateFlow(ConnectionState.DISCONNECTED)
    val state: StateFlow<ConnectionState> = _state.asStateFlow()

    private val _deviceLabel = MutableStateFlow("Not connected")
    val deviceLabel: StateFlow<String> = _deviceLabel.asStateFlow()

    private val _logs = MutableStateFlow<List<String>>(emptyList())
    val logs: StateFlow<List<String>> = _logs.asStateFlow()

    private val _lastVoiceWav = MutableStateFlow<File?>(null)
    val lastVoiceWav: StateFlow<File?> = _lastVoiceWav.asStateFlow()

    private val _lastTranscript = MutableStateFlow("")
    val lastTranscript: StateFlow<String> = _lastTranscript.asStateFlow()

    private val _discoveredDevices = MutableStateFlow<List<DiscoveredWatch>>(emptyList())
    val discoveredDevices: StateFlow<List<DiscoveredWatch>> = _discoveredDevices.asStateFlow()

    private val _telemetry = MutableStateFlow(WatchTelemetry())
    val telemetry: StateFlow<WatchTelemetry> = _telemetry.asStateFlow()

    private val _installedApps = MutableStateFlow<List<InstalledWasmApp>>(emptyList())
    val installedApps: StateFlow<List<InstalledWasmApp>> = _installedApps.asStateFlow()

    private val _pendingRequests = MutableStateFlow<List<PendingAppRequest>>(emptyList())
    val pendingRequests: StateFlow<List<PendingAppRequest>> = _pendingRequests.asStateFlow()

    private val _chatThreads = MutableStateFlow<List<ChatThread>>(emptyList())
    val chatThreads: StateFlow<List<ChatThread>> = _chatThreads.asStateFlow()

    private val _transferStatus = MutableStateFlow(TransferStatus())
    val transferStatus: StateFlow<TransferStatus> = _transferStatus.asStateFlow()

    private fun sourceRank(source: String): Int = when (source) {
        "Connected" -> 0
        "Paired" -> 1
        else -> 2
    }

    @Synchronized
    fun clearDiscovered() {
        _discoveredDevices.value = emptyList()
    }

    @Synchronized
    fun upsertDiscovered(device: DiscoveredWatch) {
        val current = _discoveredDevices.value.toMutableList()
        val idx = current.indexOfFirst { it.address.equals(device.address, ignoreCase = true) }
        if (idx >= 0) {
            val prev = current[idx]
            val bestSource = if (sourceRank(device.source) <= sourceRank(prev.source)) device.source else prev.source
            val bestName = when {
                device.name.isNotBlank() && device.name != "Unnamed" -> device.name
                else -> prev.name
            }
            current[idx] = DiscoveredWatch(
                name = bestName,
                address = prev.address,
                source = bestSource,
                rssi = device.rssi ?: prev.rssi
            )
        } else {
            current.add(device)
        }
        current.sortWith(compareBy<DiscoveredWatch>({ sourceRank(it.source) }, { it.name.lowercase(Locale.US) }))
        _discoveredDevices.value = current
    }

    fun setState(newState: ConnectionState, label: String? = null) {
        _state.value = newState
        if (label != null) _deviceLabel.value = label
    }

    fun setLastVoiceWav(file: File) {
        _lastVoiceWav.value = file
    }

    fun setLastTranscript(text: String) {
        _lastTranscript.value = text
    }

    fun applyTelemetry(pkt: R1Protocol.R1HTelemetry) {
        val cur = _telemetry.value
        val now = System.currentTimeMillis()
        _telemetry.value = when (pkt) {
            is R1Protocol.R1HTelemetry.BatteryActivity -> cur.copy(
                batteryPct = pkt.batteryPct,
                charging = pkt.charging,
                steps = pkt.steps,
                kcal = pkt.kcal,
                updatedAtMs = now
            )
            is R1Protocol.R1HTelemetry.SleepSummary -> cur.copy(
                asleepMin = pkt.asleepMin,
                efficiencyPct = pkt.efficiencyPct,
                deepMin = pkt.deepMin,
                lightMin = pkt.lightMin,
                remMin = pkt.remMin,
                awakeMin = pkt.awakeMin,
                updatedAtMs = now
            )
            is R1Protocol.R1HTelemetry.SystemStats -> cur.copy(
                heapFreeKb = pkt.heapFreeKb,
                heapTotalKb = pkt.heapTotalKb,
                nandFreeKb = pkt.nandFreeKb,
                nandTotalKb = pkt.nandTotalKb,
                legacyCount = pkt.legacyCount,
                wasmCount = pkt.wasmCount,
                hrBpm = pkt.hrBpm,
                build = pkt.build,
                updatedAtMs = now
            )
        }
    }

    fun setInstalledApps(apps: List<InstalledWasmApp>) {
        _installedApps.value = apps
    }

    @Synchronized
    fun addPendingRequest(req: PendingAppRequest) {
        val next = _pendingRequests.value.filterNot { it.id == req.id } + req
        _pendingRequests.value = next.takeLast(16)
    }

    @Synchronized
    fun removePendingRequest(reqId: String): PendingAppRequest? {
        val cur = _pendingRequests.value
        val found = cur.firstOrNull { it.id == reqId } ?: return null
        _pendingRequests.value = cur.filterNot { it.id == reqId }
        return found
    }

    @Synchronized
    fun upsertChatThread(thread: ChatThread) {
        val next = _chatThreads.value.filterNot {
            it.pkg == thread.pkg && it.title == thread.title
        }.toMutableList()
        next.add(0, thread)
        _chatThreads.value = next.take(MAX_THREADS)
    }

    fun setTransfer(active: Boolean, label: String = "", progressPct: Int = 0) {
        _transferStatus.value = TransferStatus(active, label, progressPct.coerceIn(0, 100))
    }

    @Synchronized
    fun log(tag: String, msg: String) {
        val line = "[${fmt.format(Date())}] $tag: ${msg.take(300)}"
        val next = (_logs.value + line).takeLast(MAX_LINES)
        _logs.value = next
    }

    @Synchronized
    fun clear() {
        _logs.value = emptyList()
    }
}
