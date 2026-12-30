package com.idk.companion.ui

import android.content.ClipData
import android.content.ClipboardManager
import androidx.compose.animation.AnimatedVisibility
import androidx.compose.animation.core.animateFloatAsState
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.widthIn
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Call
import androidx.compose.material.icons.filled.DateRange
import androidx.compose.material.icons.filled.Notifications
import androidx.compose.material.icons.filled.PlayArrow
import androidx.compose.material.icons.filled.Refresh
import androidx.compose.material.icons.filled.Warning
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.FilledTonalButton
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.unit.dp
import com.idk.companion.App
import com.idk.companion.protocol.ConnectionState
import com.idk.companion.protocol.FigLinkBridge
import com.idk.companion.protocol.PacketLogBus
import com.idk.companion.protocol.R1Protocol
import com.idk.companion.service.BleWatchService
import com.idk.companion.service.StoreBridge

/** The watch: a picture of it with the face it wears, how it is, and what needs the user. */
@Composable
fun WatchPage(allowed: Allowed, ask: Ask, onPage: (Page) -> Unit) {
    val act = LocalActions.current
    val state by PacketLogBus.state.collectAsState()
    val said by PacketLogBus.deviceLabel.collectAsState()
    val t by PacketLogBus.telemetry.collectAsState()
    val faces by PacketLogBus.faces.collectAsState()
    val moving by PacketLogBus.transferStatus.collectAsState()
    val requests by PacketLogBus.pendingRequests.collectAsState()
    val update by StoreBridge.update.collectAsState()
    val crash by App.crash.collectAsState()
    var picking by rememberSaveable { mutableStateOf(false) }
    val on = state == ConnectionState.CONNECTED
    val c = MaterialTheme.colorScheme

    PageList(null) {
        item(key = "watch") {
            Column(Modifier.fillMaxWidth().padding(top = 4.dp), horizontalAlignment = Alignment.CenterHorizontally) {
                Label("CMF by Nothing")
                Text("Watch Pro 2", style = MaterialTheme.typography.headlineMedium, color = c.onBackground)
                val worn = faces.faces.firstOrNull { it.worn }
                val a by animateFloatAsState(if (on) 1f else 0.55f, label = "on")
                WatchPicture(facePicture(worn), Modifier.padding(vertical = 10.dp).height(330.dp).alpha(a))
                Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    Dot(when (state) { ConnectionState.CONNECTED -> c.tertiary; ConnectionState.DISCONNECTED -> c.outline; else -> c.primaryContainer })
                    Text(if (on) "Connected" else said, color = c.onSurface, style = MaterialTheme.typography.titleMedium)
                }
            }
        }
        item(key = "battery") {
            Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(12.dp)) {
                Panel(Modifier.weight(1f), "Battery") {
                    DotNumber(if (t.batteryPct >= 0) "${t.batteryPct}%" else "--%", 34.dp)
                    LinearProgressIndicator({ t.batteryPct.coerceAtLeast(0) / 100f }, Modifier.fillMaxWidth(), color = if (t.batteryPct in 0..15) c.error else c.primaryContainer, trackColor = c.onSurface.copy(alpha = 0.12f), drawStopIndicator = {})
                    Note(if (t.batteryPct < 0) "Not known yet" else if (t.charging) "Charging" else "On battery")
                }
                Panel(Modifier.weight(1f), "Steps", onClick = { onPage(Page.HEALTH) }) {
                    DotNumber(if (t.updatedAtMs > 0) t.steps.toString() else "--", 34.dp)
                    LinearProgressIndicator({ (t.steps / STEPS_GOAL.toFloat()).coerceIn(0f, 1f) }, Modifier.fillMaxWidth(), color = c.tertiary, trackColor = c.onSurface.copy(alpha = 0.12f), drawStopIndicator = {})
                    Note(if (t.hrBpm > 0) "${t.hrBpm} bpm" else "Today")
                }
            }
        }
        item(key = "connect") {
            Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(10.dp)) {
                if (state == ConnectionState.DISCONNECTED) {
                    Button({ ask(MainActivity.forWatch()) { act.service(BleWatchService.ACTION_CONNECT) } }, Modifier.weight(1f).height(52.dp)) { Text("Connect") }
                } else {
                    FilledTonalButton({ act.service(BleWatchService.ACTION_DISCONNECT) }, Modifier.weight(1f).height(52.dp)) { Text(if (on) "Disconnect" else "Stop") }
                }
                OutlinedButton({ ask(MainActivity.forWatch()) { act.service(BleWatchService.ACTION_SCAN_ONLY); picking = true } }, Modifier.weight(1f).height(52.dp)) { Text("Pick a watch") }
            }
        }
        if (moving.active) item(key = "moving") {
            Panel {
                Text(moving.label, color = c.onSurface, style = MaterialTheme.typography.titleMedium)
                LinearProgressIndicator({ moving.progressPct / 100f }, Modifier.fillMaxWidth(), drawStopIndicator = {})
            }
        }
        val told = crash
        if (told != null) item(key = "crash") {
            Panel(title = "The app closed by itself") {
                Note("This is what Android said about it. Nothing was sent anywhere: copy it and pass it on, and it can be fixed.")
                Text(told.lineSequence().drop(1).take(3).joinToString("\n") { it.trim() }, color = c.onSurface, style = MaterialTheme.typography.bodySmall)
                Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    FilledTonalButton({
                        act.activity.getSystemService(ClipboardManager::class.java)?.setPrimaryClip(ClipData.newPlainText("crash", told))
                        act.toast("Copied")
                    }) { Text("Copy") }
                    TextButton({ App.forgetCrash(act.activity) }) { Text("Forget it") }
                }
            }
        }
        items(requests.size, key = { "ask" + requests[it].id }) { i ->
            val r = requests[i]
            Panel(title = "${r.appId} asks") {
                Text(r.prompt.take(160), color = c.onSurface)
                Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    Button({ BleWatchService.instance?.approvePendingRequest(r.id, true) }) { Text("Allow") }
                    OutlinedButton({ BleWatchService.instance?.approvePendingRequest(r.id, false) }) { Text("Deny") }
                }
            }
        }
        val fw = update.firmware
        if (fw != null && update.state in listOf(R1Protocol.UP_AVAILABLE, R1Protocol.UP_READY)) item(key = "firmware") {
            Panel(title = "New firmware", onClick = { onPage(Page.SETTINGS) }) { Line(fw.version, fw.notes.ifBlank { "Tap to install it" }, icon = Icons.Filled.Refresh) }
        }
        if (!allowed.listener || !allowed.overlay || !allowed.calls || !allowed.calendar) item(key = "allow") {
            Panel(title = "To finish") {
                if (!allowed.listener) Line("Notification access", "For replies from the watch, and for its music", icon = Icons.Filled.Notifications, onClick = { act.open(MainActivity.listener()) })
                if (!allowed.overlay) Line("Display over other apps", "Lets the watch open Gemini, the camera and songs on this phone", icon = Icons.Filled.Warning, onClick = { act.open(MainActivity.overlay(act.activity.packageName)) })
                if (!allowed.calls || !allowed.contacts) Line("Calls and contacts", "To call from the watch, and for SOS", icon = Icons.Filled.Call, onClick = { ask(MainActivity.forCalls()) {} })
                if (!allowed.calendar) Line("Calendar", "Your events, on the watch", icon = Icons.Filled.DateRange, onClick = { ask(listOf(android.Manifest.permission.READ_CALENDAR)) {} })
            }
        }
        item(key = "do") {
            Panel(title = "Send again") {
                Line("Favourite contacts", "The starred ones, for the watch's Phone", icon = Icons.Filled.Call, onClick = { if (act.watch() != null) { act.service(BleWatchService.ACTION_SYNC_FAVS); act.toast("Sent") } })
                Line("Music", "What plays, its cover and its queue", icon = Icons.Filled.PlayArrow, onClick = { if (act.watch() != null) { act.service(BleWatchService.ACTION_PUSH_MEDIA); act.toast("Sent") } })
            }
        }
        item(key = "about") {
            Note(
                buildString {
                    if (t.build > 0) append("Firmware 0x%X".format(t.build))
                    if (t.nandTotalKb > 0) append(" · ${t.nandFreeKb} KB free of ${t.nandTotalKb} KB for apps · ${t.wasmCount} of ${FigLinkBridge.WASM_MAX_SLOTS} apps")
                }
            )
        }
    }
    if (picking) Picker { picking = false }
}

const val STEPS_GOAL = 8000L

@Composable
private fun Picker(close: () -> Unit) {
    val act = LocalActions.current
    val found by PacketLogBus.discoveredDevices.collectAsState()
    AlertDialog(
        onDismissRequest = close, confirmButton = { TextButton(close) { Text("Close") } }, title = { Text("Pick your watch") },
        text = {
            Column {
                if (found.isEmpty()) Note("Looking for paired and nearby devices…")
                androidx.compose.foundation.lazy.LazyColumn(Modifier.widthIn(min = 260.dp)) {
                    items(found.size) { i ->
                        val d = found[i]
                        Line(d.name, "${d.address} · ${d.source}" + d.rssi?.let { " · $it dBm" }.orEmpty(), onClick = {
                            act.service(BleWatchService.ACTION_CONNECT_MAC, d.address)
                            close()
                        })
                    }
                }
            }
        }
    )
}
