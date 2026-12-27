package com.idk.companion.protocol

import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.io.OutputStreamWriter
import java.net.HttpURLConnection
import java.net.URL
import java.util.Base64

/**
 * Lightweight Gemini inline audio/wav transcriber for R1V voice replies (Arabic & English).
 * Uses only JDK HttpURLConnection and Android's built-in org.json (zero extra Gradle deps).
 */
object VoiceTranscriber {
    private const val ENDPOINT =
        "https://generativelanguage.googleapis.com/v1beta/models/gemini-2.0-flash:generateContent?key="

    fun transcribe(apiKey: String, wavFile: File): String? {
        if (apiKey.isBlank() || !wavFile.exists() || wavFile.length() <= 44L) return null
        return runCatching {
            val b64 = Base64.getEncoder().encodeToString(wavFile.readBytes())
            val body = JSONObject().put(
                "contents",
                JSONArray().put(
                    JSONObject().put(
                        "parts",
                        JSONArray()
                            .put(
                                JSONObject().put(
                                    "text",
                                    "Transcribe this voice message accurately in its original language (Arabic or English). Return only the plain transcript text, with no quotes or explanation."
                                )
                            )
                            .put(
                                JSONObject().put(
                                    "inline_data",
                                    JSONObject()
                                        .put("mime_type", "audio/wav")
                                        .put("data", b64)
                                )
                            )
                    )
                )
            )
            val conn = (URL(ENDPOINT + apiKey.trim()).openConnection() as HttpURLConnection).apply {
                requestMethod = "POST"
                doOutput = true
                connectTimeout = 10_000
                readTimeout = 20_000
                setRequestProperty("Content-Type", "application/json")
            }
            OutputStreamWriter(conn.outputStream, Charsets.UTF_8).use { it.write(body.toString()) }
            val code = conn.responseCode
            val resp = (if (code in 200..299) conn.inputStream else conn.errorStream)
                ?.bufferedReader(Charsets.UTF_8)?.use { it.readText() }.orEmpty()
            conn.disconnect()
            if (code !in 200..299) {
                PacketLogBus.log("STT", "Gemini HTTP $code")
                return null
            }
            val text = JSONObject(resp)
                .optJSONArray("candidates")
                ?.optJSONObject(0)
                ?.optJSONObject("content")
                ?.optJSONArray("parts")
                ?.optJSONObject(0)
                ?.optString("text")
                ?.trim()
                .orEmpty()
            if (text.isBlank()) null else text
        }.onFailure {
            PacketLogBus.log("STT", "Transcribe failed: ${it.message}")
        }.getOrNull()
    }
}
