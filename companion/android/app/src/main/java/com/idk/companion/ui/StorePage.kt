package com.idk.companion.ui

import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.lazy.LazyRow
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.ArrowBack
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.FilledTonalButton
import androidx.compose.material3.FilterChip
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.FilterQuality
import androidx.compose.ui.graphics.luminance
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import com.idk.companion.protocol.FigLinkBridge
import com.idk.companion.protocol.InstalledWasmApp
import com.idk.companion.protocol.PacketLogBus
import com.idk.companion.protocol.StoreSite
import com.idk.companion.service.BleWatchService
import com.idk.companion.service.StoreBridge
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.withContext
import java.io.IOException

/** What the store's site has, kept while the app runs. */
object Shelf {
    val apps = MutableStateFlow<List<StoreSite.App>?>(null)
    val error = MutableStateFlow<String?>(null)

    /** The app on its way to the watch. */
    val going = MutableStateFlow<String?>(null)
}

private enum class Kind(val label: String) { ALL("All"), APPS("Apps"), GAMES("Games"), FACES("Faces"), MINE("On the watch") }

@Composable
fun StorePage(opened: String?, onOpen: (String?) -> Unit, linked: String?, onLinked: () -> Unit) {
    val act = LocalActions.current
    val ctx = LocalContext.current
    val apps by Shelf.apps.collectAsState()
    val error by Shelf.error.collectAsState()
    val mine by PacketLogBus.installedApps.collectAsState()
    var kind by rememberSaveable { mutableStateOf(Kind.ALL) }

    fun load() = act.go {
        Shelf.error.value = null
        try {
            Shelf.apps.value = withContext(Dispatchers.IO) { StoreBridge.catalog(ctx) }
        } catch (e: IOException) {
            Shelf.error.value = StoreBridge.words(StoreBridge.why(e))
        }
    }

    fun install(app: StoreSite.App) {
        val svc = act.watch() ?: return
        if (!Shelf.going.compareAndSet(null, app.id)) return act.toast("One app at a time")
        act.go {
            try {
                val why = withContext(Dispatchers.IO) { svc.store.put(app) }
                act.toast(if (why == null) "${app.name} is on the watch" else StoreBridge.words(why))
            } finally {
                Shelf.going.value = null
            }
        }
    }

    fun remove(id: String) { act.watch()?.let { svc -> svc.later { svc.removeWasm(id) } } }

    LaunchedEffect(Unit) { if (apps == null) load() }
    val app = apps?.firstOrNull { it.id == opened }
    if (app != null) {
        AppPage(app, mine.firstOrNull { it.id == app.id }, { onOpen(null) }, { install(app) }, { remove(app.id) })
    } else PageList("Store") {
        item(key = "kinds") {
            LazyRow(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                items(Kind.entries.size) { i -> FilterChip(kind == Kind.entries[i], { kind = Kind.entries[i] }, { Text(Kind.entries[i].label) }) }
            }
        }
        val all = apps
        if (kind == Kind.MINE) {
            mineItems(mine, all.orEmpty(), onOpen, ::remove)
            return@PageList
        }
        if (all == null) {
            item(key = "wait") {
                Panel {
                    if (error == null) Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(14.dp)) { CircularProgressIndicator(Modifier.size(28.dp)); Note("Asking the store") }
                    else { Note(error.orEmpty()); FilledTonalButton({ load() }) { Text("Try again") } }
                }
            }
            return@PageList
        }
        val shown = all.filter { a ->
            when (kind) { Kind.APPS -> !a.isFace && !a.isGame; Kind.GAMES -> a.isGame; Kind.FACES -> a.isFace; else -> true }
        }
        if (kind == Kind.ALL && all.isNotEmpty()) item(key = "first") { Featured(all, onOpen) }
        items(shown.size, key = { "app" + shown[it].id }) { i ->
            val a = shown[i]
            val has = mine.firstOrNull { it.id == a.id }
            Panel(onClick = { onOpen(a.id) }, padding = 14.dp) {
                Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(14.dp)) {
                    AppIcon(a, 56.dp)
                    Column(Modifier.weight(1f)) {
                        One(a.name)
                        Text(a.about, color = MaterialTheme.colorScheme.onSurfaceVariant, style = MaterialTheme.typography.bodySmall, maxLines = 2, overflow = TextOverflow.Ellipsis)
                    }
                    Get(a, has) { install(a) }
                }
            }
        }
        if (shown.isEmpty()) item { Note("Nothing here yet.") }
    }
    if (linked != null && apps != null) {
        val it = apps!!.firstOrNull { a -> a.id == linked }
        if (it == null) LaunchedEffect(linked) { act.toast("The store doesn't have that app"); onLinked() }
        else AlertDialog(
            onDismissRequest = onLinked, title = { Text("Install ${it.name} on the watch?") },
            text = { Text("${it.about}\n\n${it.sizeKb} KB, version ${it.version}") },
            confirmButton = { TextButton({ onLinked(); onOpen(it.id); install(it) }) { Text("Install") } },
            dismissButton = { TextButton(onLinked) { Text("Cancel") } }
        )
    }
}

@Composable
private fun Featured(all: List<StoreSite.App>, onOpen: (String) -> Unit) {
    val some = remember(all) { all.filter { it.shots.isNotEmpty() }.sortedBy { if (it.isFace) 1 else 0 }.take(6) }
    LazyRow(horizontalArrangement = Arrangement.spacedBy(12.dp)) {
        items(some.size, key = { some[it].id }) { i ->
            val a = some[i]
            Column(
                Modifier.size(210.dp, 252.dp).pane(MaterialTheme.shapes.large, strong = true).background(Color(a.seed).copy(alpha = 0.22f)).clickable { onOpen(a.id) }.padding(16.dp),
                horizontalAlignment = Alignment.CenterHorizontally, verticalArrangement = Arrangement.SpaceBetween
            ) {
                WatchPicture(netPicture(a.shots[0]), Modifier.size(166.dp), strap = false)
                Column(Modifier.fillMaxWidth()) { One(a.name); Label(if (a.isGame) "Game" else if (a.isFace) "Watch face" else "App") }
            }
        }
    }
}

@Composable
fun AppIcon(a: StoreSite.App, size: Dp) {
    val icon = netPicture(a.icon)
    val shot = if (a.icon.isEmpty()) netPicture(a.shots.firstOrNull().orEmpty()) else null
    val b = icon ?: shot
    Box(Modifier.size(size).clip(CircleShape).background(Color(a.seed)), Alignment.Center) {
        if (b != null) Image(b, null, Modifier.fillMaxSize(), contentScale = ContentScale.Crop, filterQuality = FilterQuality.High)
        else Text(a.name.take(1), color = if (Color(a.seed).luminance() > 0.35f) Color.Black else Color.White, style = MaterialTheme.typography.titleLarge)
    }
}

/** Get, update, or there already; and how far it is while it goes. */
@Composable
private fun Get(a: StoreSite.App, has: InstalledWasmApp?, wide: Boolean = false, install: () -> Unit) {
    val going by Shelf.going.collectAsState()
    val moving by PacketLogBus.transferStatus.collectAsState()
    val m = if (wide) Modifier.fillMaxWidth().height(52.dp) else Modifier
    when {
        going == a.id && wide -> LinearProgressIndicator({ if (moving.active) moving.progressPct / 100f else 0f }, Modifier.fillMaxWidth(), drawStopIndicator = {})
        going == a.id -> CircularProgressIndicator({ if (moving.active) moving.progressPct / 100f else 0f }, Modifier.size(36.dp))
        has == null -> Button(install, m, enabled = going == null) { Text(if (wide) "Install on the watch" else "Get") }
        has.version < a.versionCode -> Button(install, m, enabled = going == null) { Text("Update") }
        wide -> OutlinedButton(install, m, enabled = going == null) { Text("Install again") }
        else -> Label("On watch")
    }
}

@Composable
private fun AppPage(a: StoreSite.App, has: InstalledWasmApp?, back: () -> Unit, install: () -> Unit, remove: () -> Unit) {
    val c = MaterialTheme.colorScheme
    PageList(null) {
        item { IconButton(back) { Icon(Icons.AutoMirrored.Filled.ArrowBack, "Back", tint = c.onBackground) } }
        item {
            Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(18.dp)) {
                AppIcon(a, 84.dp)
                Column {
                    Text(a.name, style = MaterialTheme.typography.headlineMedium, color = c.onBackground)
                    Note(listOf(a.author, "version ${a.version}", "${a.sizeKb} KB").filter { it.isNotBlank() }.joinToString(" · "))
                }
            }
        }
        item { Get(a, has, wide = true, install) }
        if (a.shots.isNotEmpty()) item {
            LazyRow(horizontalArrangement = Arrangement.spacedBy(12.dp)) {
                items(a.shots.size) { i -> WatchPicture(netPicture(a.shots[i]), Modifier.size(220.dp), strap = false) }
            }
        }
        item { Panel(title = "About") { Text(a.more.ifBlank { a.about }, color = c.onSurface, style = MaterialTheme.typography.bodyLarge) } }
        if (has != null) item { TextButton({ remove(); back() }) { Text("Remove it from the watch", color = c.error) } }
    }
}

private fun androidx.compose.foundation.lazy.LazyListScope.mineItems(
    mine: List<InstalledWasmApp>, all: List<StoreSite.App>, onOpen: (String?) -> Unit, remove: (String) -> Unit
) {
    item(key = "local") { LocalInstall(mine.size) }
    items(mine.size, key = { "mine" + mine[it].id }) { i ->
        val m = mine[i]
        val a = all.firstOrNull { it.id == m.id }
        Panel(padding = 14.dp, onClick = if (a != null) ({ onOpen(a.id) }) else null) {
            Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(14.dp)) {
                if (a != null) AppIcon(a, 48.dp)
                Column(Modifier.weight(1f)) {
                    One(m.name)
                    Note("${(m.sizeBytes + 1023) / 1024} KB" + if (m.running) " · open now" else if (m.damaged) " · damaged" else "")
                }
                TextButton({ remove(m.id) }) { Text("Remove") }
            }
        }
    }
}

@Composable
private fun LocalInstall(count: Int) {
    val act = LocalActions.current
    val ctx = LocalContext.current
    val pick = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { u ->
        if (u != null) act.go {
            val b = withContext(Dispatchers.IO) {
                ctx.contentResolver.openInputStream(u)?.use { i ->
                    val out = java.io.ByteArrayOutputStream()
                    val buf = ByteArray(16 * 1024)
                    while (out.size() <= FigLinkBridge.WASM_SIZE_MAX) { val n = i.read(buf); if (n < 0) break; out.write(buf, 0, n) }
                    out.toByteArray()
                }
            }
            if (b == null || b.size < 8 || b.size > FigLinkBridge.WASM_SIZE_MAX || b[0] != 0.toByte() || b[1] != 'a'.code.toByte()) act.toast("That isn't a watch app (.wasm)")
            else act.watch()?.let { svc ->
                val why = withContext(Dispatchers.IO) { svc.installWasm(b, 1) }
                act.toast(if (why == null) "Installed on the watch" else "Not installed: $why")
            }
        }
    }
    Panel(title = "$count of ${FigLinkBridge.WASM_MAX_SLOTS} apps") {
        Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            FilledTonalButton({ pick.launch(arrayOf("*/*")) }) { Text("From a file") }
            OutlinedButton({ if (act.watch() != null) act.service(BleWatchService.ACTION_REFRESH_APPS) }) { Text("Read again") }
        }
    }
}
