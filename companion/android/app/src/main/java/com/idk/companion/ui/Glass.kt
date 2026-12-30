package com.idk.companion.ui

import android.graphics.RenderEffect
import android.graphics.RuntimeShader
import android.graphics.Shader
import android.os.Build
import androidx.annotation.RequiresApi
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxScope
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.MaterialTheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.draw.drawBehind
import androidx.compose.ui.draw.drawWithContent
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.asComposeRenderEffect
import androidx.compose.ui.graphics.drawscope.translate
import androidx.compose.ui.graphics.layer.GraphicsLayer
import androidx.compose.ui.graphics.layer.drawLayer
import androidx.compose.ui.graphics.nativeCanvas
import androidx.compose.ui.graphics.rememberGraphicsLayer
import androidx.compose.ui.layout.onGloballyPositioned
import androidx.compose.ui.layout.positionInRoot
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp

/**
 * What lies under a floating pane, kept so the pane can show it blurred and bent at its edge as thick glass does. Blur needs
 * Android 12 and the bending Android 13; before them the pane is only less clear.
 */
class Under(val layer: GraphicsLayer) { var at by mutableStateOf(Offset.Zero) }

@Composable
fun rememberUnder(): Under {
    val layer = rememberGraphicsLayer()
    return remember(layer) { Under(layer) }
}

fun Modifier.keepUnder(under: Under, on: Boolean): Modifier = if (!on) this else
    onGloballyPositioned { under.at = it.positionInRoot() }.drawWithContent {
        if (!drawContext.canvas.nativeCanvas.isHardwareAccelerated) return@drawWithContent drawContent() // (layers need the GPU)
        under.layer.record { this@drawWithContent.drawContent() }
        drawLayer(under.layer)
    }

private const val LENS = """
uniform shader content;
uniform float2 size;
uniform float radius;
uniform float depth;
float box(float2 p) {
    float2 q = abs(p - size * 0.5) - size * 0.5 + radius;
    return min(max(q.x, q.y), 0.0) + length(max(q, 0.0)) - radius;
}
half4 main(float2 p) {
    float d = box(p);
    float t = clamp(1.0 + d / depth, 0.0, 1.0);
    float2 e = float2(1.0, 0.0);
    float2 n = float2(box(p + e.xy) - box(p - e.xy), box(p + e.yx) - box(p - e.yx));
    n = n / max(length(n), 0.001);
    float bend = (1.0 - sqrt(max(1.0 - t * t, 0.0))) * depth * 0.9;
    half4 c = content.eval(p - n * bend);
    c.rgb += half3(t * t * t * 0.10);
    return c;
}
"""

@RequiresApi(Build.VERSION_CODES.S)
private fun blur(px: Float): RenderEffect = RenderEffect.createBlurEffect(px, px, Shader.TileMode.CLAMP)

@RequiresApi(Build.VERSION_CODES.TIRAMISU)
private fun lens(w: Float, h: Float, radius: Float, depth: Float, blurPx: Float): RenderEffect? = runCatching {
    val s = RuntimeShader(LENS)
    s.setFloatUniform("size", w, h)
    s.setFloatUniform("radius", minOf(radius, h / 2))
    s.setFloatUniform("depth", depth)
    RenderEffect.createChainEffect(RenderEffect.createRuntimeShaderEffect(s, "content"), blur(blurPx))
}.getOrNull()

/** A pane that floats over [under]: real glass when the user wants it, else Material's own. */
@Composable
fun FloatingPane(under: Under, modifier: Modifier = Modifier, corner: Dp = 34.dp, content: @Composable BoxScope.() -> Unit) {
    val shape = RoundedCornerShape(corner)
    val glass = LocalGlass.current
    val base = MaterialTheme.colorScheme.surfaceContainerHigh
    if (!glass) {
        Box(modifier.clip(shape).drawBehind { drawRect(base) }, content = content)
        return
    }
    val mine = rememberGraphicsLayer()
    var at by remember { mutableStateOf(Offset.Zero) }
    val back = MaterialTheme.colorScheme.background
    Box(
        modifier.onGloballyPositioned { at = it.positionInRoot() }.clip(shape).drawBehind {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S && drawContext.canvas.nativeCanvas.isHardwareAccelerated) {
                val px = 9.dp.toPx()
                mine.record {
                    drawRect(back)
                    val d = under.at - at
                    translate(d.x, d.y) { drawLayer(under.layer) }
                    drawRect(back.copy(alpha = 0.42f)) // so the words on it stay readable over anything
                }
                val e = (if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) lens(size.width, size.height, corner.toPx(), 18.dp.toPx(), px) else null)
                    ?: blur(px * 2)
                mine.renderEffect = e.asComposeRenderEffect()
                drawLayer(mine)
            } else drawRect(base.copy(alpha = 0.94f))
        }.pane(shape),
        content = content
    )
}
