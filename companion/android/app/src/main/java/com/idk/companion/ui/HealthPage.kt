package com.idk.companion.ui

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.FilledTonalButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.unit.dp
import com.idk.companion.protocol.PacketLogBus
import com.idk.companion.service.BleWatchService
import java.text.NumberFormat
import java.util.Locale

/** The day as the watch measured it. It stays on this phone, and only while the app runs. */
@Composable
fun HealthPage() {
    val act = LocalActions.current
    val t by PacketLogBus.telemetry.collectAsState()
    val c = MaterialTheme.colorScheme
    val known = t.updatedAtMs > 0
    PageList("Health") {
        item {
            Panel(title = "Steps") {
                Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(22.dp)) {
                    val k = (t.steps / STEPS_GOAL.toFloat()).coerceIn(0f, 1f)
                    Canvas(Modifier.size(116.dp)) {
                        val w = 14.dp.toPx()
                        val at = Offset(w / 2, w / 2)
                        val s = Size(size.width - w, size.height - w)
                        drawArc(c.tertiary.copy(alpha = 0.18f), 0f, 360f, false, at, s, style = Stroke(w))
                        if (k > 0) drawArc(c.tertiary, -90f, 360f * k, false, at, s, style = Stroke(w, cap = StrokeCap.Round))
                    }
                    Column(verticalArrangement = Arrangement.spacedBy(10.dp)) {
                        DotNumber(if (known) NumberFormat.getIntegerInstance(Locale.US).format(t.steps) else "--", 32.dp)
                        Note("of ${NumberFormat.getIntegerInstance(Locale.US).format(STEPS_GOAL)} steps")
                    }
                }
            }
        }
        item {
            Row(horizontalArrangement = Arrangement.spacedBy(12.dp)) {
                Panel(Modifier.weight(1f), "Heart") { DotNumber(if (t.hrBpm > 0) "${t.hrBpm}" else "--", 30.dp, color = Color(0xFFFF6B6B)); Note("bpm, last reading") }
                Panel(Modifier.weight(1f), "Calories") { DotNumber(if (t.kcal > 0) "${t.kcal}" else "--", 30.dp, color = Color(0xFFFFA94D)); Note("kcal today") }
            }
        }
        item {
            Panel(title = "Sleep") {
                if (t.asleepMin <= 0) Note("No sleep from the watch yet.")
                else {
                    Text("${t.asleepMin / 60} h ${t.asleepMin % 60} min", style = MaterialTheme.typography.headlineMedium, color = c.onSurface)
                    val parts = listOf(
                        Triple("Deep", t.deepMin, Color(0xFF5B6CFF)), Triple("Light", t.lightMin, Color(0xFF8FA6FF)),
                        Triple("REM", t.remMin, Color(0xFF4FC3D9)), Triple("Awake", t.awakeMin, Color(0xFFFFB38A))
                    ).filter { it.second > 0 }
                    Row(Modifier.fillMaxWidth().height(18.dp), horizontalArrangement = Arrangement.spacedBy(4.dp)) {
                        for (p in parts) Box(Modifier.weight(p.second.toFloat()).height(18.dp).background(p.third, RoundedCornerShape(6.dp)))
                    }
                    for (p in parts) Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(10.dp)) {
                        Dot(p.third, 10.dp)
                        Text(p.first, Modifier.weight(1f), color = c.onSurface)
                        Text("${p.second} min", color = c.onSurfaceVariant)
                    }
                    if (t.efficiencyPct > 0) Note("Asleep for ${t.efficiencyPct}% of the time in bed")
                }
            }
        }
        item { FilledTonalButton({ if (act.watch() != null) act.service(BleWatchService.ACTION_REFRESH_HEALTH) }, Modifier.fillMaxWidth().height(52.dp)) { Text("Read again") } }
        item { Note("The watch keeps the details by hour: open Heart, Oxygen, Stress, Sleep or Activity there and scroll.") }
    }
}
