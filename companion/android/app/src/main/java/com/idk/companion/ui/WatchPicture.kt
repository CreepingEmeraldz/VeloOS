package com.idk.companion.ui

import android.content.Context
import android.graphics.BitmapFactory
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.layout.aspectRatio
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.produceState
import androidx.compose.runtime.remember
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.CornerRadius
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.BlendMode
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.FilterQuality
import androidx.compose.ui.graphics.ImageBitmap
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.graphics.drawscope.DrawScope
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.graphics.drawscope.clipPath
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.unit.IntOffset
import androidx.compose.ui.unit.IntSize
import com.idk.companion.protocol.Faces
import com.idk.companion.service.Pictures
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext

/** The faces as the watch draws them, taken in figOS's simulator: assets/faces/CODE-STYLE-COLOUR.webp. */
object FacePictures {
    private val kept = HashMap<String, ImageBitmap?>()

    /** What is here already: a page that comes back shows it at once. */
    fun has(name: String): ImageBitmap? = synchronized(kept) { kept[name] }

    fun load(ctx: Context, name: String): ImageBitmap? = synchronized(kept) {
        kept.getOrPut(name) {
            runCatching { ctx.assets.open("faces/$name.webp").use { BitmapFactory.decodeStream(it) }.asImageBitmap() }.getOrNull()
        }
    }
}

@Composable
fun facePicture(f: Faces.Face?): ImageBitmap? {
    val ctx = LocalContext.current
    val name = if (f == null) "md-0-0" else "${f.code}-${f.style}-${f.color}"
    val b by produceState(FacePictures.has(name), name) { value = withContext(Dispatchers.IO) { FacePictures.load(ctx, name) } }
    return b
}

/** A picture of the store's or a cover: null until it is here, or when there is none. */
@Composable
fun netPicture(url: String): ImageBitmap? {
    val b by produceState(remember(url) { Pictures.has(url)?.asImageBitmap() }, url) {
        value = if (url.isEmpty()) null else withContext(Dispatchers.IO) { runCatching { Pictures.load(url)?.asImageBitmap() }.getOrNull() }
    }
    return b
}

/**
 * The watch itself: its case, crown and strap, and on its glass a face (or an app's picture). [wall]: Minimal's picture
 * under the face; [strap] false: the round case alone.
 */
@Composable
fun WatchPicture(screen: ImageBitmap?, modifier: Modifier = Modifier, wall: ImageBitmap? = null, strap: Boolean = true, body: Color = Color(0xFF3A3B40)) {
    Canvas(modifier.aspectRatio(if (strap) 0.72f else 1f)) {
        val r = if (strap) size.width * 0.44f else size.width * 0.47f
        val c = Offset(size.width * if (strap) 0.48f else 0.49f, size.height / 2)
        if (strap) strap(c, r)
        crown(c, r, body)
        case(c, r, body)
        glass(c, r * 0.885f, screen, wall)
    }
}

private fun DrawScope.strap(c: Offset, r: Float) {
    val wide = r * 1.18f
    val narrow = r * 1.02f
    for (up in listOf(true, false)) {
        val y0 = if (up) c.y - r * 0.72f else c.y + r * 0.72f
        val y1 = if (up) 0f else size.height
        val p = Path().apply {
            moveTo(c.x - wide / 2, y0); lineTo(c.x - narrow / 2, y1); lineTo(c.x + narrow / 2, y1); lineTo(c.x + wide / 2, y0); close()
        }
        drawPath(p, Brush.verticalGradient(listOf(Color(0xFF26272B), Color(0xFF17181B)).let { if (up) it.reversed() else it }, minOf(y0, y1), maxOf(y0, y1)))
        drawPath(
            p, Brush.horizontalGradient(
                0f to Color.Black.copy(alpha = 0.45f), 0.16f to Color.White.copy(alpha = 0.05f), 0.5f to Color.Transparent,
                0.84f to Color.White.copy(alpha = 0.05f), 1f to Color.Black.copy(alpha = 0.45f), startX = c.x - wide / 2, endX = c.x + wide / 2
            )
        )
    }
}

private fun DrawScope.crown(c: Offset, r: Float, body: Color) {
    val w = r * 0.16f
    val h = r * 0.34f
    val at = Offset(c.x + r * 0.95f, c.y - h / 2)
    drawRoundRect(
        Brush.verticalGradient(listOf(lighter(body, 0.10f), lighter(body, 0.42f), lighter(body, 0.05f)), at.y, at.y + h), at, Size(w, h), CornerRadius(w * 0.35f)
    )
    for (i in 1..8) {
        val y = at.y + h * i / 9
        drawLine(Color.Black.copy(alpha = 0.35f), Offset(at.x + w * 0.45f, y), Offset(at.x + w * 0.96f, y), h * 0.025f)
    }
}

private fun DrawScope.case(c: Offset, r: Float, body: Color) {
    drawCircle(Brush.radialGradient(listOf(Color.Black.copy(alpha = 0.55f), Color.Transparent), c + Offset(0f, r * 0.06f), r * 1.12f), r * 1.12f, c + Offset(0f, r * 0.06f))
    drawCircle(Brush.linearGradient(listOf(lighter(body, 0.45f), body, lighter(body, -0.35f)), c - Offset(r, r), c + Offset(r, r)), r, c)
    drawCircle(Brush.linearGradient(listOf(lighter(body, -0.2f), lighter(body, 0.30f)), c - Offset(r, r), c + Offset(r, r)), r * 0.965f, c, style = Stroke(r * 0.022f))
    // the bezel, with its minute marks
    drawCircle(Color(0xFF0B0B0D), r * 0.945f, c)
    drawCircle(Color.White.copy(alpha = 0.10f), r * 0.945f, c, style = Stroke(r * 0.008f))
}

private fun lighter(c: Color, by: Float): Color = if (by >= 0) Color(c.red + (1 - c.red) * by, c.green + (1 - c.green) * by, c.blue + (1 - c.blue) * by)
else Color(c.red * (1 + by), c.green * (1 + by), c.blue * (1 + by))

private fun DrawScope.glass(c: Offset, r: Float, screen: ImageBitmap?, wall: ImageBitmap?) {
    drawCircle(Color.Black, r, c)
    val round = Path().apply { addOval(androidx.compose.ui.geometry.Rect(c, r)) }
    fun full(b: ImageBitmap, mode: BlendMode) = drawImage(
        b, IntOffset.Zero, IntSize(b.width, b.height), IntOffset((c.x - r).toInt(), (c.y - r).toInt()), IntSize((2 * r).toInt(), (2 * r).toInt()),
        blendMode = mode, filterQuality = FilterQuality.High
    )
    clipPath(round) {
        if (wall != null) full(wall, BlendMode.SrcOver)
        if (screen != null) full(screen, if (wall != null) BlendMode.Screen else BlendMode.SrcOver)
        // the light of a window on it
        drawCircle(
            Brush.linearGradient(listOf(Color.White.copy(alpha = 0.10f), Color.Transparent), c - Offset(r * 0.8f, r), c + Offset(r * 0.1f, r * 0.2f)), r, c
        )
    }
}
