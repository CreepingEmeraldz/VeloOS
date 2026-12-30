package com.idk.companion.ui

import android.Manifest
import android.content.ClipData
import android.content.ClipboardManager
import android.content.Context
import android.content.pm.PackageManager
import android.media.MediaPlayer
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Check
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.FilledTonalButton
import androidx.compose.material3.FilterChip
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.input.PasswordVisualTransformation
import androidx.compose.ui.text.input.VisualTransformation
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.core.content.ContextCompat
import com.idk.companion.R
import com.idk.companion.protocol.PacketLogBus
import com.idk.companion.protocol.R1Protocol
import com.idk.companion.protocol.StoreSite
import com.idk.companion.service.BleWatchService
import com.idk.companion.service.DialerBridge
import com.idk.companion.service.MediaBridge
import com.idk.companion.service.SosAlarm
import com.idk.companion.service.StoreBridge
import com.idk.companion.service.WeatherBridge
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import java.io.File

@Composable
fun SettingsPage(looks: Looks, allowed: Allowed, ask: Ask) {
    val act = LocalActions.current
    val ctx = LocalContext.current
    val p = remember { ctx.getSharedPreferences(BleWatchService.PREFS_NAME, Context.MODE_PRIVATE) }
    val c = MaterialTheme.colorScheme
    PageList("Settings") {
        item(key = "look") {
            Panel(title = "Look") {
                Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    for (t in Looks.Theme.entries) FilterChip(looks.theme == t, { looks.theme = t }, { Text(t.name.lowercase().replaceFirstChar { it.uppercase() }) })
                }
                SwitchLine("Liquid glass", "Clear panes that bend what is behind them. The full effect needs Android 13", looks.glass) { looks.glass = it }
                SwitchLine("Colours of the phone", "From your wallpaper, on Android 12 and newer", looks.phoneColors) { looks.phoneColors = it }
            }
        }
        item(key = "firmware") { FirmwarePanel() }
        item(key = "allowed") {
            Panel(title = "Allowed") {
                val pkg = ctx.packageName
                Permission("Bluetooth", "The watch", allowed.bluetooth) { ask(MainActivity.forWatch()) {} }
                Permission("Notification access", "Replies, and what plays", allowed.listener) { act.open(MainActivity.listener()) }
                Permission("Display over other apps", "Opens Gemini, the camera and songs", allowed.overlay) { act.open(MainActivity.overlay(pkg)) }
                Permission("Calls and contacts", "Calls from the watch, and SOS", allowed.calls && allowed.contacts) { ask(MainActivity.forCalls()) {} }
                Permission("Calendar", "Events on the watch", allowed.calendar) { ask(listOf(Manifest.permission.READ_CALENDAR)) {} }
                Permission("No battery limits", "Keeps the watch connected", allowed.battery) { act.open(MainActivity.battery(pkg)) }
            }
        }
        item(key = "gemini") {
            Panel(title = "Gemini") {
                var key by remember { mutableStateOf(p.getString(BleWatchService.KEY_GEMINI_API_KEY, "").orEmpty()) }
                Field("API key", key, secret = true) { key = it; p.edit().putString(BleWatchService.KEY_GEMINI_API_KEY, it.trim()).apply() }
                Note("From aistudio.google.com. It stays on this phone; what you say to Gemini goes to Google.")
            }
        }
        item(key = "usage") {
            Panel(title = "Claude Usage") {
                var code by remember { mutableStateOf(p.getString(BleWatchService.KEY_USAGE_CODE, "").orEmpty()) }
                Field("Code", code, secret = true) { code = it; p.edit().putString(BleWatchService.KEY_USAGE_CODE, it.trim()).apply() }
                Note("For the watch's Claude Usage app. Copy the code from your store's Manage page, and give the same one to Claude Code on your computer.")
            }
        }
        item(key = "music") {
            Panel(title = "Music") {
                var on by remember { mutableStateOf(p.getBoolean(MediaBridge.KEY_COVERS, true)) }
                SwitchLine("Find covers online", "When a player gives no picture, Apple's music search is asked with the song's name. Searches from the watch go there too", on) {
                    on = it; p.edit().putBoolean(MediaBridge.KEY_COVERS, it).apply()
                }
            }
        }
        item(key = "sos") { SosPanel(allowed) }
        item(key = "weather") { WeatherPanel(ask) }
        item(key = "watch") {
            Panel(title = "Watch and store") {
                var again by remember { mutableStateOf(p.getBoolean(BleWatchService.KEY_AUTO_RECONNECT, true)) }
                var apps by remember { mutableStateOf(StoreBridge.autoApps(ctx)) }
                var url by remember { mutableStateOf(p.getString(BleWatchService.KEY_STORE_URL, "").orEmpty()) }
                SwitchLine("Connect by itself", null, again) { again = it; p.edit().putBoolean(BleWatchService.KEY_AUTO_RECONNECT, it).apply() }
                SwitchLine("Update the watch's apps", "When the store has a newer one", apps) { apps = it; StoreBridge.setAutoApps(ctx, it) }
                Field("Store address", url, hint = StoreSite.DEFAULT_URL) { url = it; p.edit().putString(BleWatchService.KEY_STORE_URL, it.trim().trimEnd('/')).apply(); Shelf.apps.value = null }
            }
        }
        item(key = "log") { LogPanel() }
        item(key = "end") { Text(stringOf(R.string.brand_sub), color = c.outline, style = MaterialTheme.typography.bodySmall) }
    }
}

@Composable private fun stringOf(id: Int) = androidx.compose.ui.res.stringResource(id)

@Composable
private fun Permission(name: String, why: String, ok: Boolean, fix: () -> Unit) = Line(name, why) {
    if (ok) Icon(Icons.Filled.Check, "Allowed", tint = MaterialTheme.colorScheme.tertiary) else FilledTonalButton(fix) { Text("Allow") }
}

@Composable
private fun Field(label: String, value: String, hint: String = "", secret: Boolean = false, type: KeyboardType = KeyboardType.Text, onChange: (String) -> Unit) {
    var seen by remember { mutableStateOf(false) }
    OutlinedTextField(
        value, onChange, Modifier.fillMaxWidth(), label = { Text(label) }, singleLine = true, shape = MaterialTheme.shapes.medium,
        placeholder = if (hint.isEmpty()) null else ({ Text(hint, maxLines = 1) }),
        visualTransformation = if (secret && !seen) PasswordVisualTransformation() else VisualTransformation.None,
        keyboardOptions = KeyboardOptions(keyboardType = if (secret) KeyboardType.Password else type, autoCorrectEnabled = false),
        trailingIcon = if (secret) ({ TextButton({ seen = !seen }) { Text(if (seen) "Hide" else "Show") } }) else null
    )
}

@Composable
private fun FirmwarePanel() {
    val act = LocalActions.current
    val ctx = LocalContext.current
    val u by StoreBridge.update.collectAsState()
    val t by PacketLogBus.telemetry.collectAsState()
    var sure by remember { mutableStateOf(false) }
    var alone by remember { mutableStateOf(StoreBridge.autoFirmware(ctx)) }
    val fw = u.firmware
    Panel(title = "Firmware") {
        Line(
            if (t.build > 0) "0x%X".format(t.build) else "Not known yet",
            when (u.state) {
                R1Protocol.UP_NONE -> "It's the newest"
                R1Protocol.UP_AVAILABLE, R1Protocol.UP_READY -> "New: ${fw?.version}" + if (fw?.notes.isNullOrBlank()) "" else "\n${fw?.notes}"
                R1Protocol.UP_FETCHING -> "Downloading ${fw?.version}: ${u.pct}%"
                R1Protocol.UP_INSTALLING -> if (u.pct < 100) "Installing ${fw?.version}: ${u.pct}%" else "The watch installs ${fw?.version} and restarts"
                R1Protocol.UP_FAILED -> StoreBridge.words(u.why)
                else -> "Not checked yet"
            }
        )
        FilledTonalButton(enabled = u.state != R1Protocol.UP_FETCHING && u.state != R1Protocol.UP_INSTALLING, onClick = {
            val svc = act.watch() ?: return@FilledTonalButton
            if (fw == null) svc.later { svc.store.check() } else sure = true
        }) { Text(if (fw == null) "Check for an update" else if (u.state == R1Protocol.UP_FAILED) "Try again" else "Install on the watch") }
        SwitchLine("Install by itself at night", "While the watch charges, between 1 and 5", alone) { alone = it; StoreBridge.setAutoFirmware(ctx, it) }
    }
    if (sure && fw != null) AlertDialog(
        onDismissRequest = { sure = false }, title = { Text("Install ${fw.version} on the watch?") },
        text = { Text("It takes about 3 minutes. Keep the phone next to the watch, and the watch at 40% or more. It restarts by itself.") },
        confirmButton = { TextButton({ sure = false; act.watch()?.let { svc -> svc.later { svc.store.installFirmware() } } }) { Text("Install") } },
        dismissButton = { TextButton({ sure = false }) { Text("Not now") } }
    )
}

@Composable
private fun SosPanel(allowed: Allowed) {
    val ctx = LocalContext.current
    val p = remember { ctx.getSharedPreferences(BleWatchService.PREFS_NAME, Context.MODE_PRIVATE) }
    var number by remember { mutableStateOf(p.getString(BleWatchService.KEY_SOS_NUMBER, "").orEmpty()) }
    var call by remember { mutableStateOf(SosAlarm.autoCall(ctx)) }
    var test by remember { mutableStateOf(SosAlarm.testMode(ctx)) }
    val c = MaterialTheme.colorScheme
    Panel(title = "SOS and falls") {
        Field("Number to call", number, type = KeyboardType.Phone) { number = it; p.edit().putString(BleWatchService.KEY_SOS_NUMBER, it.trim()).apply() }
        SwitchLine("Call by itself", null, call) { call = it; p.edit().putBoolean(BleWatchService.KEY_SOS_AUTO_CALL, it).apply() }
        SwitchLine("Test mode", "A fall only rings this phone", test) { test = it; p.edit().putBoolean(BleWatchService.KEY_SOS_DRY_RUN, it).apply() }
        val clean = DialerBridge.clean(number)
        val callOk = allowed.calls && ContextCompat.checkSelfPermission(ctx, Manifest.permission.CALL_PHONE) == PackageManager.PERMISSION_GRANTED
        val (words, color) = when {
            test -> "Test mode is on: nobody is called." to c.primary
            clean.isEmpty() -> "No number yet: a fall only rings this phone." to c.primary
            !call -> "Nobody is called: a fall only rings this phone." to c.primary
            !callOk -> "Calls aren't allowed: this app can't call $clean." to c.error
            DialerBridge.isEmergency(ctx, clean) ->
                "$clean opens on the dial screen with an alarm: Android lets no app call an emergency number by itself, so someone must press Call. A family member's number is called directly." to c.primary
            else -> "On a fall this phone calls $clean by itself." to c.tertiary
        }
        Note(words, color)
    }
}

@Composable
private fun WeatherPanel(ask: Ask) {
    val act = LocalActions.current
    val ctx = LocalContext.current
    var city by remember { mutableStateOf(WeatherBridge.city(ctx)) }
    var place by remember { mutableStateOf(WeatherBridge.place(ctx)?.name) }

    fun save(here: Boolean) = act.go {
        val ok = withContext(Dispatchers.IO) { if (here) WeatherBridge.locate(ctx, forget = true) else WeatherBridge.setCity(ctx, city.trim()) }
        if (!ok) act.toast(if (here) "Android doesn't know where this phone is yet: write a city" else "No such city, or no internet")
        if (ok && here) city = ""
        place = WeatherBridge.place(ctx)?.name
        if (ok) BleWatchService.instance?.takeIf { it.isReady }?.let { svc -> svc.later { svc.weather.send() } }
    }
    Panel(title = "Weather") {
        Note(place?.let { "For $it, from Open-Meteo.com" } ?: "Write a city, or use this phone's place.")
        Field("City", city) { city = it }
        Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            Button({ save(false) }, enabled = city.isNotBlank()) { Text("Save") }
            TextButton({ ask(listOf(Manifest.permission.ACCESS_COARSE_LOCATION)) { save(true) } }) { Text("Use this phone's place") }
        }
    }
}

@Composable
private fun LogPanel() {
    val act = LocalActions.current
    val lines by PacketLogBus.logs.collectAsState()
    val voice by PacketLogBus.lastVoiceWav.collectAsState()
    val heard by PacketLogBus.lastTranscript.collectAsState()
    var open by rememberSaveable { mutableStateOf(false) }
    var filter by rememberSaveable { mutableStateOf("") }
    var plays by remember { mutableIntStateOf(0) }
    val player = remember { arrayOfNulls<MediaPlayer>(1) }
    DisposableEffect(Unit) { onDispose { player[0]?.release(); player[0] = null } }

    fun play(f: File) {
        player[0]?.release()
        val m = MediaPlayer()
        player[0] = try {
            m.setDataSource(f.absolutePath); m.prepare(); m.start(); plays++; m
        } catch (e: Exception) { // Android emptied the cache, or the clip was cut
            m.release()
            act.toast("The recording isn't there any more")
            null
        }
    }
    Panel(title = "When something goes wrong") {
        voice?.let { f -> Line("The last recording", heard.ifBlank { "Hear what the watch's microphone sent" }) { TextButton({ play(f) }) { Text("Play") } } }
        SwitchLine("Show the log", "What the phone and the watch said. It stays here", open) { open = it }
        if (open) {
            Field("Only lines with", filter) { filter = it }
            val shown = lines.filter { filter.isBlank() || it.contains(filter.trim(), ignoreCase = true) }.takeLast(60)
            Text(
                shown.joinToString("\n").ifBlank { "Nothing yet." }, color = MaterialTheme.colorScheme.onSurfaceVariant,
                fontFamily = FontFamily.Monospace, fontSize = 11.sp, lineHeight = 15.sp
            )
            Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                FilledTonalButton({
                    act.activity.getSystemService(ClipboardManager::class.java)?.setPrimaryClip(ClipData.newPlainText("log", lines.joinToString("\n")))
                    act.toast("Copied")
                }) { Text("Copy all") }
                TextButton({ PacketLogBus.clear() }) { Text("Clear") }
            }
        }
    }
}
