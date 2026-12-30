package com.idk.companion.ui

import android.content.Context
import android.os.Build
import androidx.compose.animation.core.animateFloatAsState
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.interaction.collectIsPressedAsState
import androidx.compose.foundation.isSystemInDarkTheme
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Shapes
import androidx.compose.material3.Text
import androidx.compose.material3.Typography
import androidx.compose.material3.darkColorScheme
import androidx.compose.material3.dynamicDarkColorScheme
import androidx.compose.material3.dynamicLightColorScheme
import androidx.compose.material3.lightColorScheme
import androidx.compose.material3.ripple
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.runtime.staticCompositionLocalOf
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.draw.drawBehind
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Shape
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.idk.companion.service.BleWatchService

/** How the app looks, as the user chose it in Settings › Look. */
class Looks(ctx: Context) {
    enum class Theme { SYSTEM, DARK, LIGHT }

    private val p = ctx.applicationContext.getSharedPreferences(BleWatchService.PREFS_NAME, Context.MODE_PRIVATE)
    private var themeState by mutableStateOf(runCatching { Theme.valueOf(p.getString(KEY_THEME, null).orEmpty()) }.getOrDefault(Theme.DARK))
    private var glassState by mutableStateOf(p.getBoolean(KEY_GLASS, false))
    private var phoneState by mutableStateOf(p.getBoolean(KEY_PHONE, false))

    var theme: Theme
        get() = themeState
        set(v) { themeState = v; p.edit().putString(KEY_THEME, v.name).apply() }

    /** Liquid glass in place of Material's flat surfaces. */
    var glass: Boolean
        get() = glassState
        set(v) { glassState = v; p.edit().putBoolean(KEY_GLASS, v).apply() }

    /** The colours of the phone's wallpaper (Android 12). */
    var phoneColors: Boolean
        get() = phoneState
        set(v) { phoneState = v; p.edit().putBoolean(KEY_PHONE, v).apply() }

    private companion object {
        const val KEY_THEME = "look_theme"
        const val KEY_GLASS = "look_glass"
        const val KEY_PHONE = "look_phone_colors"
    }
}

val LocalGlass = staticCompositionLocalOf { false }
val LocalDark = staticCompositionLocalOf { true }

private val Red = Color(0xFFFF5A3C) // the CMF orange
private val Dark = darkColorScheme(
    primary = Color(0xFFFFB4A2), onPrimary = Color(0xFF5F1505), primaryContainer = Color(0xFFFF5A3C), onPrimaryContainer = Color(0xFF2B0500),
    secondary = Color(0xFFD9D9DE), onSecondary = Color(0xFF1B1B1F), secondaryContainer = Color(0xFF2E2E33), onSecondaryContainer = Color(0xFFF1F1F5),
    tertiary = Color(0xFF9BD5B0), onTertiary = Color(0xFF00391F), tertiaryContainer = Color(0xFF1B5136), onTertiaryContainer = Color(0xFFB6F2CB),
    background = Color.Black, onBackground = Color(0xFFF2F2F5), surface = Color.Black, onSurface = Color(0xFFF2F2F5),
    surfaceVariant = Color(0xFF26262A), onSurfaceVariant = Color(0xFFA9A9B2), outline = Color(0xFF74747D), outlineVariant = Color(0xFF36363C),
    surfaceContainerLowest = Color(0xFF0A0A0B), surfaceContainerLow = Color(0xFF121214), surfaceContainer = Color(0xFF18181B),
    surfaceContainerHigh = Color(0xFF212125), surfaceContainerHighest = Color(0xFF2B2B30)
)
private val Light = lightColorScheme(
    primary = Color(0xFFB3280E), onPrimary = Color.White, primaryContainer = Color(0xFFFF5A3C), onPrimaryContainer = Color(0xFF2B0500),
    secondary = Color(0xFF3B3B41), onSecondary = Color.White, secondaryContainer = Color(0xFFE2E2E7), onSecondaryContainer = Color(0xFF1B1B1F),
    tertiary = Color(0xFF20693F), onTertiary = Color.White, tertiaryContainer = Color(0xFFB6F2CB), onTertiaryContainer = Color(0xFF00210F),
    background = Color(0xFFF4F4F6), onBackground = Color(0xFF17171A), surface = Color(0xFFF4F4F6), onSurface = Color(0xFF17171A),
    surfaceVariant = Color(0xFFE3E3E8), onSurfaceVariant = Color(0xFF5C5C65), outline = Color(0xFF8A8A94), outlineVariant = Color(0xFFD2D2D9),
    surfaceContainerLowest = Color.White, surfaceContainerLow = Color(0xFFFBFBFC), surfaceContainer = Color.White,
    surfaceContainerHigh = Color(0xFFECECF0), surfaceContainerHighest = Color(0xFFE2E2E8)
)

private val Type = Typography().run {
    copy(
        headlineMedium = headlineMedium.copy(fontWeight = FontWeight.SemiBold, letterSpacing = (-0.5).sp),
        titleLarge = titleLarge.copy(fontWeight = FontWeight.SemiBold),
        titleMedium = titleMedium.copy(fontWeight = FontWeight.SemiBold)
    )
}

@Composable
fun CompanionTheme(looks: Looks, content: @Composable () -> Unit) {
    val dark = when (looks.theme) { Looks.Theme.SYSTEM -> isSystemInDarkTheme(); Looks.Theme.DARK -> true; Looks.Theme.LIGHT -> false }
    val ctx = LocalContext.current
    val colors = when {
        looks.phoneColors && Build.VERSION.SDK_INT >= Build.VERSION_CODES.S ->
            if (dark) dynamicDarkColorScheme(ctx).copy(background = Color.Black, surface = Color.Black) else dynamicLightColorScheme(ctx)
        dark -> Dark
        else -> Light
    }
    CompositionLocalProvider(LocalGlass provides looks.glass, LocalDark provides dark) {
        MaterialTheme(
            colorScheme = colors, typography = Type,
            shapes = Shapes(small = RoundedCornerShape(12.dp), medium = RoundedCornerShape(20.dp), large = RoundedCornerShape(28.dp)),
            content = content
        )
    }
}

/** Behind everything: a quiet grid of dots, or under glass soft lights for it to bend. */
@Composable
fun Backdrop(modifier: Modifier = Modifier) {
    val c = MaterialTheme.colorScheme
    val glass = LocalGlass.current
    val dark = LocalDark.current
    Canvas(modifier.background(c.background)) {
        if (glass) {
            fun light(x: Float, y: Float, r: Float, color: Color, a: Float) = drawRect(
                Brush.radialGradient(listOf(color.copy(alpha = a), Color.Transparent), Offset(size.width * x, size.height * y), size.width * r)
            )
            val k = if (dark) 1f else 0.75f
            light(0.05f, 0.08f, 0.95f, c.primaryContainer, 0.42f * k)
            light(1.05f, 0.34f, 0.95f, Color(0xFF6C7BFF), 0.40f * k)
            light(0.10f, 0.70f, 0.90f, Color(0xFF1FA888), 0.34f * k)
            light(0.95f, 1.0f, 0.90f, c.primaryContainer, 0.30f * k)
        } else {
            val step = 18.dp.toPx()
            val dot = c.onBackground.copy(alpha = if (dark) 0.09f else 0.10f)
            var y = step / 2
            while (y < size.height) {
                var x = step / 2
                while (x < size.width) { drawCircle(dot, 1.1.dp.toPx(), Offset(x, y)); x += step }
                y += step
            }
        }
    }
}

/** A container: Material's flat one, or a pane of glass with light on its edge. */
@Composable
fun Modifier.pane(shape: Shape, strong: Boolean = false): Modifier {
    val c = MaterialTheme.colorScheme
    if (!LocalGlass.current) return clip(shape).background(if (strong) c.surfaceContainerHigh else c.surfaceContainer)
    val dark = LocalDark.current
    val top = if (dark) 0.17f else 0.72f
    val low = if (dark) 0.07f else 0.46f
    return clip(shape)
        .background(Brush.verticalGradient(listOf(Color.White.copy(alpha = top + if (strong) 0.06f else 0f), Color.White.copy(alpha = low))))
        .border(1.dp, Brush.linearGradient(listOf(Color.White.copy(alpha = if (dark) 0.55f else 0.95f), Color.White.copy(alpha = 0.06f), Color.White.copy(alpha = if (dark) 0.28f else 0.7f))), shape)
}

@Composable
fun Panel(
    modifier: Modifier = Modifier, title: String? = null, onClick: (() -> Unit)? = null, padding: Dp = 20.dp,
    content: @Composable ColumnScope.() -> Unit
) {
    val press = remember { MutableInteractionSource() }
    val down by press.collectIsPressedAsState()
    val k by animateFloatAsState(if (down && onClick != null) 0.975f else 1f, label = "press")
    Column(
        modifier.graphicsLayer { scaleX = k; scaleY = k }.fillMaxWidth().pane(RoundedCornerShape(28.dp))
            .let { if (onClick != null) it.clickable(press, ripple(), onClick = onClick) else it }.padding(padding),
        verticalArrangement = Arrangement.spacedBy(12.dp)
    ) {
        if (title != null) Label(title)
        content()
    }
}

/** A small heading in capitals. */
@Composable
fun Label(text: String, modifier: Modifier = Modifier) = Text(
    text.uppercase(), modifier, color = MaterialTheme.colorScheme.onSurfaceVariant,
    style = TextStyle(fontFamily = FontFamily.Monospace, fontSize = 12.sp, letterSpacing = 1.5.sp, fontWeight = FontWeight.Medium)
)

// ----- numbers out of dots -----

private val GLYPHS: Map<Char, List<String>> = mapOf(
    '0' to listOf("01110", "10001", "10011", "10101", "11001", "10001", "01110"),
    '1' to listOf("00100", "01100", "00100", "00100", "00100", "00100", "01110"),
    '2' to listOf("01110", "10001", "00001", "00010", "00100", "01000", "11111"),
    '3' to listOf("11111", "00010", "00100", "00010", "00001", "10001", "01110"),
    '4' to listOf("00010", "00110", "01010", "10010", "11111", "00010", "00010"),
    '5' to listOf("11111", "10000", "11110", "00001", "00001", "10001", "01110"),
    '6' to listOf("00110", "01000", "10000", "11110", "10001", "10001", "01110"),
    '7' to listOf("11111", "00001", "00010", "00100", "01000", "01000", "01000"),
    '8' to listOf("01110", "10001", "10001", "01110", "10001", "10001", "01110"),
    '9' to listOf("01110", "10001", "10001", "01111", "00001", "00010", "01100"),
    ':' to listOf("0", "1", "0", "0", "0", "1", "0"),
    ',' to listOf("00", "00", "00", "00", "00", "01", "10"),
    '%' to listOf("11001", "11001", "00010", "00100", "01000", "10011", "10011"),
    '-' to listOf("000", "000", "000", "111", "000", "000", "000"),
    ' ' to listOf("00", "00", "00", "00", "00", "00", "00")
)

/** Digits as a dot matrix; [height] of the seven rows. */
@Composable
fun DotNumber(text: String, height: Dp, modifier: Modifier = Modifier, color: Color = MaterialTheme.colorScheme.onSurface) {
    val glyphs = text.mapNotNull { GLYPHS[it] }
    val columns = (glyphs.sumOf { it[0].length + 1 } - 1).coerceAtLeast(1)
    val cell = height / 7
    Canvas(modifier.size(cell * columns, height).semantics { contentDescription = text }) {
        val s = cell.toPx()
        var x0 = 0
        for (g in glyphs) {
            g.forEachIndexed { r, row ->
                row.forEachIndexed { c, on -> if (on == '1') drawCircle(color, s * 0.42f, Offset((x0 + c + 0.5f) * s, (r + 0.5f) * s)) }
            }
            x0 += g[0].length + 1
        }
    }
}

/** A coloured dot before a word: connected, looking, off. */
@Composable
fun Dot(color: Color, size: Dp = 8.dp) = Box(Modifier.size(size).drawBehind { drawCircle(color) })
