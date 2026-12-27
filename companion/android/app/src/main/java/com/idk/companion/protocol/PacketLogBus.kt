package com.idk.companion.protocol

import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import java.io.File
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

enum class ConnectionState { DISCONNECTED, SCANNING, CONNECTING, CONNECTED }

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
