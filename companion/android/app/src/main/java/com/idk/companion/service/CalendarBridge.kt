package com.idk.companion.service

import android.Manifest
import android.content.ContentUris
import android.content.Context
import android.content.pm.PackageManager
import android.graphics.Color
import android.provider.CalendarContract.Instances
import androidx.core.content.ContextCompat
import com.idk.companion.protocol.EmojiCleaner
import com.idk.companion.protocol.PacketLogBus
import com.idk.companion.protocol.R1Protocol
import java.util.Calendar
import java.util.TimeZone

/** The phone's calendar on the watch (R1E): what comes from this midnight on. Read when the watch asks, and kept nowhere. */
object CalendarBridge {
    private const val MAX = 40 // core/companion.h CP_EVENTS_MAX

    fun allowed(ctx: Context) =
        ContextCompat.checkSelfPermission(ctx, Manifest.permission.READ_CALENDAR) == PackageManager.PERMISSION_GRANTED

    suspend fun send(svc: BleWatchService, days: Int) {
        if (!allowed(svc)) { svc.sendR1(R1Protocol.buildR1EError(1), "R1E the calendar isn't allowed"); return }
        val events = try {
            read(svc, days.coerceIn(1, 60))
        } catch (e: RuntimeException) {
            PacketLogBus.log("CALENDAR", e.javaClass.simpleName)
            svc.sendR1(R1Protocol.buildR1EError(2))
            return
        }
        if (events.isEmpty()) { svc.sendR1(R1Protocol.buildR1E(0, 0, null), "R1E nothing in the calendar"); return }
        events.forEachIndexed { i, e -> if (!svc.sendR1(R1Protocol.buildR1E(i, events.size, e))) return }
        PacketLogBus.log("CALENDAR", "${events.size} events sent")
    }

    private fun midnight(): Calendar = Calendar.getInstance().apply {
        set(Calendar.HOUR_OF_DAY, 0); set(Calendar.MINUTE, 0); set(Calendar.SECOND, 0); set(Calendar.MILLISECOND, 0)
    }

    private fun read(ctx: Context, days: Int): List<R1Protocol.Event> {
        val from = midnight()
        val to = (from.clone() as Calendar).apply { add(Calendar.DAY_OF_YEAR, days) }
        val where = Instances.CONTENT_URI.buildUpon()
            // (a whole-day event is kept in UTC: a day more on both sides, and cut below)
            .let { ContentUris.appendId(it, from.timeInMillis - DAY); ContentUris.appendId(it, to.timeInMillis + DAY); it.build() }
        val out = ArrayList<R1Protocol.Event>()
        ctx.contentResolver.query(
            where,
            arrayOf(Instances.TITLE, Instances.EVENT_LOCATION, Instances.BEGIN, Instances.END, Instances.ALL_DAY, Instances.DISPLAY_COLOR),
            "${Instances.VISIBLE} = 1", null, "${Instances.BEGIN} ASC"
        )?.use { c ->
            while (c.moveToNext()) {
                val whole = c.getInt(4) != 0
                val begin = if (whole) here(c.getLong(2)) else c.getLong(2)
                val end = if (whole) here(c.getLong(3)) else c.getLong(3)
                if (end <= from.timeInMillis && begin < from.timeInMillis || begin >= to.timeInMillis) continue
                out.add(
                    R1Protocol.Event(
                        begin / 1000, end / 1000, whole, hue(c.getInt(5)),
                        EmojiCleaner.clean(c.getString(0).orEmpty()), EmojiCleaner.clean(c.getString(1).orEmpty())
                    )
                )
            }
        }
        return out.sortedBy { it.start }.take(MAX)
    }

    /** Midnight in UTC, as Android keeps a day, to that day's midnight here. */
    private fun here(utc: Long): Long {
        val u = Calendar.getInstance(TimeZone.getTimeZone("UTC")).apply { timeInMillis = utc }
        return midnight().apply { set(u.get(Calendar.YEAR), u.get(Calendar.MONTH), u.get(Calendar.DAY_OF_MONTH)) }.timeInMillis
    }

    /** One of the watch's eight colours (apps/calendar SEED), the nearest. */
    private fun hue(color: Int): Int {
        val hsv = FloatArray(3)
        Color.colorToHSV(color, hsv)
        if (hsv[1] < 0.12f) return 0
        return HUES.indices.minByOrNull { i -> val d = Math.abs(HUES[i] - hsv[0]); minOf(d, 360 - d) } ?: 0
    }

    private const val DAY = 86_400_000L
    private val HUES = intArrayOf(208, 46, 143, 336, 8, 15, 42, 354)
}
