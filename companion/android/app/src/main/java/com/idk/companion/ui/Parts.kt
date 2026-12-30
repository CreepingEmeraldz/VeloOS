package com.idk.companion.ui

import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.WindowInsets
import androidx.compose.foundation.layout.asPaddingValues
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.safeDrawing
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.LazyListScope
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp

/** A page: its big title, then its panels, clear of the bar that floats over its end. */
@Composable
fun PageList(title: String?, content: LazyListScope.() -> Unit) {
    val edges = WindowInsets.safeDrawing.asPaddingValues()
    Box(Modifier.fillMaxSize(), contentAlignment = Alignment.TopCenter) {
        LazyColumn(
            Modifier.widthIn(max = 640.dp).fillMaxSize(),
            contentPadding = PaddingValues(16.dp, edges.calculateTopPadding() + 12.dp, 16.dp, edges.calculateBottomPadding() + 112.dp),
            verticalArrangement = Arrangement.spacedBy(12.dp)
        ) {
            if (title != null) item(key = "title") { Text(title, Modifier.padding(start = 4.dp, top = 8.dp, bottom = 6.dp), style = MaterialTheme.typography.headlineMedium, color = MaterialTheme.colorScheme.onBackground) }
            content()
        }
    }
}

@Composable
fun Line(
    title: String, sub: String? = null, modifier: Modifier = Modifier, icon: ImageVector? = null, onClick: (() -> Unit)? = null,
    end: @Composable (() -> Unit)? = null
) {
    val c = MaterialTheme.colorScheme
    Row(
        modifier.fillMaxWidth().let { if (onClick != null) it.clip(MaterialTheme.shapes.small).clickable(role = Role.Button, onClick = onClick) else it }.padding(vertical = 6.dp),
        horizontalArrangement = Arrangement.spacedBy(14.dp), verticalAlignment = Alignment.CenterVertically
    ) {
        if (icon != null) Box(Modifier.size(40.dp).clip(CircleShape).background(c.onSurface.copy(alpha = 0.08f)), Alignment.Center) { Icon(icon, null, Modifier.size(20.dp), tint = c.onSurface) }
        Column(Modifier.weight(1f)) {
            Text(title, style = MaterialTheme.typography.bodyLarge, color = c.onSurface)
            if (!sub.isNullOrBlank()) Text(sub, style = MaterialTheme.typography.bodyMedium, color = c.onSurfaceVariant)
        }
        end?.invoke()
    }
}

@Composable
fun SwitchLine(title: String, sub: String? = null, on: Boolean, onChange: (Boolean) -> Unit) =
    Line(title, sub, onClick = { onChange(!on) }) { Switch(on, onChange) }

@Composable
fun Note(text: String, color: Color = MaterialTheme.colorScheme.onSurfaceVariant) =
    Text(text, color = color, style = MaterialTheme.typography.bodyMedium)

@Composable
fun One(text: String, modifier: Modifier = Modifier, color: Color = MaterialTheme.colorScheme.onSurface) =
    Text(text, modifier, color = color, style = MaterialTheme.typography.titleMedium, maxLines = 1, overflow = TextOverflow.Ellipsis)
