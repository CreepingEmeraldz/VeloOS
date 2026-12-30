package com.idk.companion.protocol

import org.json.JSONException
import org.json.JSONObject

/**
 * What the watch's Claude Usage app asks (R1Q 0x20): how much of Claude's 5-hour session and of its week is used. The
 * numbers come from an https address the user writes in Settings: their own store's (store/api/usage.js, a code
 * "address#key"), or any that answers { five_hour, seven_day } as Claude Code's status line gives them.
 */
object ClaudeUsage {
    /** What the watch can't be told; its message is shown there. */
    class NoUsage(message: String) : Exception(message)

    fun ask(code: String, nowSec: Long = System.currentTimeMillis() / 1000): String {
        val c = code.trim()
        if (c.isEmpty()) throw NoUsage("Write its code in IDK Companion: Settings, Claude Usage.")
        if (!c.startsWith("https://")) throw NoUsage("The code in IDK Companion's Settings isn't right.")
        val body = try {
            String(Http.get(c.substringBefore('#'), 64 * 1024L, c.substringAfter('#', "")), Charsets.UTF_8)
        } catch (e: Http.SiteException) {
            throw NoUsage(
                when (e.message) {
                    "HTTP 401", "HTTP 403" -> "The code in IDK Companion's Settings isn't right."
                    "HTTP 404" -> "Claude Code on your computer has told nothing yet."
                    else -> "The store didn't answer. Try again soon."
                }
            )
        } catch (e: java.io.IOException) {
            throw NoUsage("Your phone has no internet.")
        }
        return forWatch(body, nowSec)
    }

    /** "42 8100 63 342000 120": each one's % (-1: not told) and the seconds until it starts again, and how old they are. */
    fun forWatch(json: String, nowSec: Long): String {
        val o = try { JSONObject(json) } catch (e: JSONException) { throw NoUsage("That address gives no usage.") }
        var any = false
        fun one(key: String): String {
            val w = o.optJSONObject(key) ?: return "-1 0"
            val pct = w.optDouble("used_percentage", w.optDouble("utilization", Double.NaN))
            if (pct.isNaN()) return "-1 0"
            any = true
            val left = (time(w.opt("resets_at")) - nowSec).coerceIn(0, 30L * 86400)
            return "${if (left == 0L) 0 else pct.toInt().coerceIn(0, 999)} $left"
        }
        val both = one("five_hour") + " " + one("seven_day")
        if (!any) throw NoUsage("That address gives no usage.")
        val at = o.optLong("at", nowSec)
        return "$both ${(nowSec - at).coerceIn(0, 30L * 86400)}"
    }

    private fun time(v: Any?): Long = when (v) {
        is Number -> v.toLong()
        is String -> v.toLongOrNull() ?: runCatching { java.time.OffsetDateTime.parse(v).toEpochSecond() }.getOrDefault(0L)
        else -> 0L
    }
}
