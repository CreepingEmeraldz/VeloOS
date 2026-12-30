package com.idk.companion.ui

import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Color as Argb
import android.graphics.LinearGradient
import android.graphics.Matrix
import android.graphics.Paint
import android.graphics.Shader
import android.net.Uri
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.PickVisualMediaRequest
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.gestures.detectTransformGestures
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyRow
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Check
import androidx.compose.material.icons.filled.KeyboardArrowRight
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.FilledTonalButton
import androidx.compose.material3.FilterChip
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.Slider
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.produceState
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import com.idk.companion.protocol.Faces
import com.idk.companion.protocol.PacketLogBus
import com.idk.companion.protocol.R1Protocol
import com.idk.companion.service.BleWatchService
import com.idk.companion.service.Pictures
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext

/** The watch's faces: one is worn from here, and its shape, colour and values are changed here too. */
@Composable
fun FacesPage() {
    val act = LocalActions.current
    val told by PacketLogBus.faces.collectAsState()
    var code by rememberSaveable { mutableStateOf<String?>(null) }
    var here by remember { mutableStateOf<Faces.State?>(null) } // what was changed here, until the watch says it too
    LaunchedEffect(told) { here = null }
    val all = here ?: told
    val f = all.faces.firstOrNull { it.code == code } ?: all.faces.firstOrNull { it.worn } ?: all.faces.firstOrNull()
    var slot by remember { mutableStateOf<Int?>(null) }
    val c = MaterialTheme.colorScheme

    fun change(m: ByteArray, now: (Faces.Face) -> Faces.Face) {
        val svc = act.watch() ?: return
        val face = f ?: return
        here = all.copy(faces = all.faces.map { if (it.code == face.code) now(it) else if (now(face).worn && !face.worn) it.copy(worn = false) else it })
        svc.changeFace(m)
    }

    PageList("Watch faces") {
        if (f == null) {
            item {
                Panel {
                    WatchPicture(facePicture(null), Modifier.align(Alignment.CenterHorizontally).height(240.dp))
                    Note("Connect the watch to see its faces and change them. It needs firmware 0x10022 or newer.")
                    FilledTonalButton({ act.watch()?.let { svc -> svc.later { svc.askFaces() } } }) { Text("Ask the watch") }
                }
            }
            item { WallpaperPanel() }
            return@PageList
        }
        item(key = "big") {
            Column(Modifier.fillMaxWidth(), horizontalAlignment = Alignment.CenterHorizontally, verticalArrangement = Arrangement.spacedBy(10.dp)) {
                WatchPicture(facePicture(f), Modifier.height(270.dp))
                Text(f.name, style = MaterialTheme.typography.titleLarge, color = c.onBackground)
                if (f.worn) Row(Modifier.height(44.dp), verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) { Dot(c.tertiary); Text("On your watch", color = c.onSurfaceVariant) }
                else Button({ change(Faces.wear(f.code)) { it.copy(worn = true, hidden = false) } }) { Text("Wear it") }
            }
        }
        item(key = "all") {
            LazyRow(horizontalArrangement = Arrangement.spacedBy(10.dp)) {
                items(all.faces.size, key = { all.faces[it].code }) { i ->
                    val one = all.faces[i]
                    val on = one.code == f.code
                    Column(
                        Modifier.width(92.dp).clip(RoundedCornerShape(22.dp)).background(if (on) c.onSurface.copy(alpha = 0.12f) else Color.Transparent)
                            .clickable { code = one.code }.padding(8.dp),
                        horizontalAlignment = Alignment.CenterHorizontally, verticalArrangement = Arrangement.spacedBy(6.dp)
                    ) {
                        WatchPicture(if (one.app) null else facePicture(one), Modifier.size(74.dp), strap = false)
                        Text(one.name, color = if (one.hidden) c.outline else c.onSurface, style = MaterialTheme.typography.labelMedium, maxLines = 1, overflow = TextOverflow.Ellipsis, textAlign = TextAlign.Center)
                    }
                }
            }
        }
        if (f.styles.size > 1) item(key = "style") {
            Panel(title = "Shape") {
                LazyRow(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    items(f.styles.size) { i -> FilterChip(i == f.style, { change(Faces.style(f.code, i)) { it.copy(style = i) } }, { Text(f.styles[i]) }) }
                }
            }
        }
        if (f.colors.size > 1) item(key = "colour") {
            Panel(title = "Colour") {
                LazyRow(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    items(f.colors.size) { i ->
                        val on = i == f.color
                        Box(
                            Modifier.size(46.dp).border(if (on) 3.dp else 0.dp, if (on) c.onSurface else Color.Transparent, CircleShape).padding(6.dp).clip(CircleShape)
                                .background(Color(f.colors[i])).clickable { change(Faces.color(f.code, i)) { it.copy(color = i) } }
                                .semantics { contentDescription = "Colour ${i + 1}" },
                            Alignment.Center
                        ) { if (on) Icon(Icons.Filled.Check, null, tint = Color.Black) }
                    }
                }
            }
        }
        if (f.slots.isNotEmpty()) item(key = "slots") {
            Panel(title = "What it shows") {
                f.slots.forEachIndexed { i, s ->
                    Line(s.label, all.providers.firstOrNull { it.id == s.shows }?.name ?: if (s.shows.isEmpty()) "Nothing" else s.shows, onClick = { slot = i }) {
                        Icon(Icons.Filled.KeyboardArrowRight, null, tint = c.onSurfaceVariant)
                    }
                }
            }
        }
        if (f.code == "mn") item(key = "wall") { WallpaperPanel(f) }
        if (!f.worn) item(key = "hide") {
            Panel { SwitchLine("In the watch's face list", "Off: it is not offered when you hold the face", !f.hidden) { on -> change(Faces.hide(f.code, !on)) { it.copy(hidden = !on) } } }
        }
    }
    val at = slot
    if (at != null && f != null && at < f.slots.size) {
        val s = f.slots[at]
        AlertDialog(
            onDismissRequest = { slot = null }, confirmButton = { TextButton({ slot = null }) { Text("Close") } }, title = { Text(s.label) },
            text = {
                val can = listOf(Faces.Provider("", "Nothing", 0xFF)) + all.providers.filter { it.types and s.types != 0 }
                androidx.compose.foundation.lazy.LazyColumn(Modifier.height(360.dp)) {
                    items(can.size) { i ->
                        val p = can[i]
                        Line(p.name, onClick = {
                            change(Faces.slot(f.code, at, p.id)) { it.copy(slots = it.slots.mapIndexed { k, x -> if (k == at) x.copy(shows = p.id) else x }) }
                            slot = null
                        }) { if (p.id == s.shows) Icon(Icons.Filled.Check, "Chosen") }
                    }
                }
            }
        )
    }
}

/** Minimal's picture: chosen, moved and darkened here, seen under the face as the watch will show it. */
@Composable
private fun WallpaperPanel(face: Faces.Face? = null) {
    val act = LocalActions.current
    val ctx = LocalContext.current
    var from by rememberSaveable { mutableStateOf<Uri?>(null) }
    val pick = rememberLauncherForActivityResult(ActivityResultContracts.PickVisualMedia()) { if (it != null) from = it }
    val photo by produceState<Bitmap?>(null, from) {
        val u = from
        value = if (u == null) null else withContext(Dispatchers.IO) {
            runCatching { ctx.contentResolver.openInputStream(u)?.use { it.readBytes() }?.let { Pictures.decode(it, 700) } }.getOrNull()
        }
        if (u != null && value == null) { act.toast("This picture can't be opened"); from = null }
    }
    var zoom by remember(from) { mutableFloatStateOf(1f) }
    var move by remember(from) { mutableStateOf(Offset.Zero) } // in parts of the picture's shorter side
    var dim by rememberSaveable { mutableFloatStateOf(0.45f) }
    var sending by remember { mutableStateOf(false) }
    val ready = photo?.let { p -> remember(p, zoom, move, dim) { Wallpaper.crop(p, 300, zoom, move.x, move.y, dim) } }
    val min = facePicture(face ?: Faces.Face("mn", "", false, false, false, 0, emptyList(), 0, emptyList(), emptyList()))

    Panel(title = "Your picture on Minimal") {
        if (ready == null) {
            Note("Choose a photo. You can move it, zoom it and darken it, so the time stays easy to read.")
        } else {
            WatchPicture(
                min, wall = ready.asImageBitmap(), strap = false,
                modifier = Modifier.align(Alignment.CenterHorizontally).size(260.dp).pointerInput(from) {
                    detectTransformGestures { _, pan, k, _ ->
                        zoom = (zoom * k).coerceIn(1f, 5f)
                        move = Offset((move.x - pan.x / size.width / zoom).coerceIn(-1f, 1f), (move.y - pan.y / size.height / zoom).coerceIn(-1f, 1f))
                    }
                }
            )
            Note("Darker")
            Slider(dim, { dim = it }, valueRange = 0f..0.85f)
        }
        Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            OutlinedButton({ pick.launch(PickVisualMediaRequest(ActivityResultContracts.PickVisualMedia.ImageOnly)) }) { Text(if (ready == null) "Choose a photo" else "Another") }
            val p = photo
            if (p != null) Button(enabled = !sending, onClick = {
                val svc = act.watch() ?: return@Button
                sending = true
                act.go {
                    try {
                        val why = withContext(Dispatchers.IO) {
                            val jpeg = Wallpaper.jpeg(p, zoom, move.x, move.y, dim) ?: return@withContext "this picture can't be made small enough"
                            svc.sendWallpaper(jpeg)
                        }
                        if (why == null && face?.worn == false) svc.changeFace(Faces.wear("mn"))
                        act.toast(if (why == null) "It's on the watch" else "Not sent: $why")
                    } finally {
                        sending = false
                    }
                }
            }) { Text(if (sending) "Sending…" else "Put it on") }
        }
        TextButton({ act.watch()?.let { svc -> svc.later { svc.removeWallpaper() }; act.toast("Removed") } }) { Text("Remove the picture from the watch") }
    }
}

object Wallpaper {
    /** A square of the photo: zoomed, moved from its middle, darkened, and a little more behind the time and the edge. */
    fun crop(p: Bitmap, side: Int, zoom: Float, x: Float, y: Float, dim: Float): Bitmap {
        val s = minOf(p.width, p.height) / zoom
        val left = (p.width / 2f + x * minOf(p.width, p.height) - s / 2).coerceIn(0f, p.width - s)
        val top = (p.height / 2f + y * minOf(p.width, p.height) - s / 2).coerceIn(0f, p.height - s)
        val out = Bitmap.createBitmap(side, side, Bitmap.Config.ARGB_8888)
        val c = Canvas(out)
        c.drawColor(Argb.BLACK)
        val k = side / s
        c.drawBitmap(p, Matrix().apply { postTranslate(-left, -top); postScale(k, k) }, Paint(Paint.FILTER_BITMAP_FLAG or Paint.ANTI_ALIAS_FLAG))
        c.drawColor(Argb.argb((dim * 255).toInt(), 0, 0, 0))
        val soft = Argb.argb((dim * 90).toInt(), 0, 0, 0)
        c.drawRect(0f, 0f, side.toFloat(), side.toFloat(), Paint().apply {
            shader = LinearGradient(0f, side * 0.2f, 0f, side * 0.8f, intArrayOf(0, soft, 0), null, Shader.TileMode.CLAMP)
        })
        return out
    }

    /** As fine as the watch can keep. */
    fun jpeg(p: Bitmap, zoom: Float, x: Float, y: Float, dim: Float): ByteArray? {
        for (side in intArrayOf(400, 360, 320, 260)) {
            var q = 80
            while (q >= 48) {
                val b = crop(p, side, zoom, x, y, dim)
                val o = java.io.ByteArrayOutputStream()
                b.compress(Bitmap.CompressFormat.JPEG, q, o)
                b.recycle()
                if (o.size() <= R1Protocol.WALL_JPEG_MAX) return o.toByteArray()
                q -= 8
            }
        }
        return Pictures.jpeg(crop(p, 260, zoom, x, y, dim), 260, R1Protocol.WALL_JPEG_MAX)
    }
}
