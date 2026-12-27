package com.idk.companion.protocol

import android.content.Context
import org.json.JSONArray
import org.json.JSONObject
import java.io.OutputStreamWriter
import java.net.HttpURLConnection
import java.net.URL
import java.util.Base64
import java.util.zip.CRC32

/**
 * Native figOS Link & console-over-BLE bridge matching boards/wp2/firmware/wasm.py
 * and components/figos/sys/wasm_apps.c (R1I / R1Q / R1A / R1C + app begin/data/end/list/remove).
 */
object FigLinkBridge {
    const val WASM_MAX_SLOTS = 32
    const val WASM_SIZE_MAX = 256 * 1024
    const val FSTORE_BYTES = 2 * 1024 * 1024
    private const val PREFS_ALLOW = "figlink_allowlist"
    private const val LINE_MAX = Wp2LinkCodec.MSG_MAX

    private val APP_LINE_RE = Regex("""^@APP\s+(\S+)\s+"([^"]*)"\s+(\d+)\s+bytes\s+v(\d+)(.*)$""")

    // Pure-Kotlin console builders (unit-testable without Android Context)
    fun buildAppList(): ByteArray = "app list".toByteArray(Charsets.US_ASCII)

    fun buildAppRemove(appId: String): ByteArray = "app remove $appId".toByteArray(Charsets.US_ASCII)

    fun buildAppBegin(size: Int, crc32: Int, version: Int = 0): ByteArray {
        val hex = "%08x".format(crc32)
        return "app begin $size $hex $version".toByteArray(Charsets.US_ASCII)
    }

    fun buildAppEnd(): ByteArray = "app end".toByteArray(Charsets.US_ASCII)

    fun crc32Value(data: ByteArray): Int {
        val crc = CRC32()
        crc.update(data)
        return crc.value.toInt()
    }

    /** Splits WASM bytes into `app data <off> <base64>` lines <= 128 B (matches wasm.py). */
    fun buildAppDataLines(wasmBytes: ByteArray): List<ByteArray> {
        val encoder = Base64.getEncoder()
        val lines = ArrayList<ByteArray>()
        var off = 0
        while (off < wasmBytes.size) {
            val head = "app data $off "
            val chunkBytes = ((LINE_MAX - head.length) / 4) * 3
            val end = minOf(wasmBytes.size, off + chunkBytes)
            val b64 = encoder.encodeToString(wasmBytes.copyOfRange(off, end))
            val line = (head + b64).toByteArray(Charsets.US_ASCII)
            lines.add(line)
            off = end
        }
        return lines
    }

    fun parseAppListLine(line: String): InstalledWasmApp? {
        val trimmed = line.trim()
        val m = APP_LINE_RE.find(trimmed) ?: return null
        val tail = m.groupValues[5]
        return InstalledWasmApp(
            id = m.groupValues[1],
            name = m.groupValues[2],
            sizeBytes = m.groupValues[3].toIntOrNull() ?: 0,
            version = m.groupValues[4].toLongOrNull() ?: 0L,
            running = tail.contains("running"),
            damaged = tail.contains("damaged")
        )
    }

    fun isAppAllowed(ctx: Context, appId: String): Boolean =
        ctx.getSharedPreferences(PREFS_ALLOW, Context.MODE_PRIVATE).getBoolean("allow_$appId", false)

    fun setAppAllowed(ctx: Context, appId: String, allow: Boolean) {
        ctx.getSharedPreferences(PREFS_ALLOW, Context.MODE_PRIVATE).edit()
            .putBoolean("allow_$appId", allow)
            .apply()
    }

    /**
     * Executes an approved R1Q request from a WASM app (supports HTTPS GET URLs,
     * `url|...` payloads, or Gemini prompts when an API key is configured).
     */
    fun fulfillRequest(apiKey: String?, appId: String, prompt: String): String {
        val trimmed = prompt.trim()
        if (trimmed.startsWith("https://")) {
            return runCatching {
                val conn = (URL(trimmed).openConnection() as HttpURLConnection).apply {
                    requestMethod = "GET"
                    connectTimeout = 8_000
                    readTimeout = 8_000
                    setRequestProperty("User-Agent", "IDKCompanion/2.0 ($appId)")
                }
                val code = conn.responseCode
                val stream = if (code in 200..299) conn.inputStream else conn.errorStream
                val body = stream?.bufferedReader(Charsets.UTF_8)?.use { it.readText() }.orEmpty()
                conn.disconnect()
                body.take(800).ifBlank { "HTTP $code" }
            }.getOrElse { "Error: ${it.message ?: "network"}" }
        }
        if (apiKey.isNullOrBlank()) {
            return "Set Gemini API Key in System tab to answer $appId prompts."
        }
        return runCatching {
            val url = URL("https://generativelanguage.googleapis.com/v1beta/models/gemini-2.0-flash:generateContent?key=$apiKey")
            val conn = (url.openConnection() as HttpURLConnection).apply {
                requestMethod = "POST"
                doOutput = true
                connectTimeout = 10_000
                readTimeout = 15_000
                setRequestProperty("Content-Type", "application/json")
            }
            val payload = JSONObject().put(
                "contents",
                JSONArray().put(
                    JSONObject().put(
                        "parts",
                        JSONArray().put(
                            JSONObject().put(
                                "text",
                                "Reply briefly (max 3 short sentences, plain text, no markdown) for a round smartwatch screen.\n$trimmed"
                            )
                        )
                    )
                )
            )
            OutputStreamWriter(conn.outputStream, Charsets.UTF_8).use { it.write(payload.toString()) }
            val body = (if (conn.responseCode in 200..299) conn.inputStream else conn.errorStream)
                ?.bufferedReader(Charsets.UTF_8)?.use { it.readText() }.orEmpty()
            conn.disconnect()
            val root = JSONObject(body)
            val text = root.optJSONArray("candidates")
                ?.optJSONObject(0)
                ?.optJSONObject("content")
                ?.optJSONArray("parts")
                ?.optJSONObject(0)
                ?.optString("text")
                .orEmpty()
            text.trim().ifBlank { "No response" }
        }.getOrElse { "AI error: ${it.message ?: "failed"}" }
    }
}
