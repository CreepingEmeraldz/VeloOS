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

object PacketLogBus {
    private const val MAX_LINES = 120
    private val fmt = SimpleDateFormat("HH:mm:ss", Locale.US)

    private val _state = MutableStateFlow(ConnectionState.DISCONNECTED)
    val state: StateFlow<ConnectionState> = _state.asStateFlow()

    private val _deviceLabel = MutableStateFlow("Not connected")
    val deviceLabel: StateFlow<String> = _deviceLabel.asStateFlow()

    private val _logs = MutableStateFlow<List<String>>(emptyList())
    val logs: StateFlow<List<String>> = _logs.asStateFlow()

    private val _lastVoiceWav = MutableStateFlow<File?>(null)
    val lastVoiceWav: StateFlow<File?> = _lastVoiceWav.asStateFlow()

    private val _discoveredDevices = MutableStateFlow<List<DiscoveredWatch>>(emptyList())
    val discoveredDevices: StateFlow<List<DiscoveredWatch>> = _discoveredDevices.asStateFlow()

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

    @Synchronized
    fun log(tag: String, msg: String) {
        val line = "[${fmt.format(Date())}] $tag: $msg"
        val next = (_logs.value + line).takeLast(MAX_LINES)
        _logs.value = next
    }

    @Synchronized
    fun clear() {
        _logs.value = emptyList()
    }
}
