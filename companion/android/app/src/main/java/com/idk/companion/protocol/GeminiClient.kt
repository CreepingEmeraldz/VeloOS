package com.idk.companion.protocol

import org.json.JSONArray
import org.json.JSONObject
import java.io.IOException
import java.net.HttpURLConnection
import java.net.URL
import java.util.Base64

/** Gemini over HTTPS: what a recording says, and answers to spoken or typed questions. Every call blocks: not on main. */
object GeminiClient {
    // The alias Google keeps on its newest Flash model, then a fixed one: gemini-2.0-flash, which this app used, was shut
    // down on 1 June 2026 and answered nothing after it.
    private val MODELS = listOf("gemini-flash-latest", "gemini-3.8-flash")
    private const val BASE = "https://generativelanguage.googleapis.com/v1beta/models/"
    private const val TALK_MS = 10 * 60_000L // a question later than this starts a new conversation
    private const val TALK_TURNS = 6

    /** Why there is no answer. The numbers are the watch's (R1G 0x2F). */
    enum class Failure(val r1g: Int, val r1v: Int) {
        REFUSED(4, 0), NO_KEY(1, 4), NO_SPEECH(2, 3), NO_INTERNET(3, 6)
    }

    class GeminiException(val why: Failure, detail: String) : Exception(detail)

    data class Answer(val heard: String, val text: String)

    private const val ASSISTANT =
        "You are the assistant on the user's round smartwatch. Answer in the language and dialect the user speaks " +
            "(Egyptian Arabic when they speak it). Plain text only: no markdown, no lists, no emoji. Be brief: one to " +
            "four short sentences."

    private val turns = ArrayDeque<Answer>()
    private var talkedAt = 0L

    /** The words in a WAV recording, in their own language. */
    fun transcribe(apiKey: String, wav: ByteArray): String {
        val out = call(
            apiKey, null,
            listOf(
                user(
                    text("Write down exactly what is said in this recording, in the language it is said in (often Egyptian Arabic or English). Reply as JSON: {\"heard\": \"the words\"}. If nobody speaks, heard is an empty string."),
                    audio(wav)
                )
            ),
            json = true
        )
        return parseAnswer(out).heard.ifBlank { throw GeminiException(Failure.NO_SPEECH, "no speech") }
    }

    /** A spoken question, with the last few of this conversation before it. */
    @Synchronized
    fun askAloud(apiKey: String, wav: ByteArray): Answer {
        val now = System.currentTimeMillis()
        if (now - talkedAt > TALK_MS) turns.clear()
        val contents = ArrayList<JSONObject>()
        for (t in turns) {
            contents.add(user(text(t.heard.ifBlank { "…" })))
            contents.add(JSONObject().put("role", "model").put("parts", JSONArray().put(text(t.text))))
        }
        contents.add(
            user(
                audio(wav),
                text("Answer what I say in this recording. Reply as JSON: {\"heard\": \"my words, exactly\", \"answer\": \"your answer\"}. If nobody speaks, both are empty strings.")
            )
        )
        val a = parseAnswer(call(apiKey, ASSISTANT, contents, json = true))
        if (a.text.isBlank()) throw GeminiException(if (a.heard.isBlank()) Failure.NO_SPEECH else Failure.REFUSED, "no answer")
        turns.addLast(a)
        while (turns.size > TALK_TURNS) turns.removeFirst()
        talkedAt = now
        return a
    }

    /** A typed question (the watch's installed apps). */
    fun ask(apiKey: String, prompt: String): String =
        call(apiKey, ASSISTANT, listOf(user(text(prompt))), json = false).trim()
            .ifBlank { throw GeminiException(Failure.REFUSED, "empty answer") }

    /** {"heard": …, "answer": …}, also when the model wraps it in a code fence or answers in plain words. */
    internal fun parseAnswer(out: String): Answer {
        val from = out.indexOf('{')
        val to = out.lastIndexOf('}')
        if (from >= 0 && to > from) {
            val o = runCatching { JSONObject(out.substring(from, to + 1)) }.getOrNull()
            if (o != null) return Answer(o.optString("heard").trim(), o.optString("answer").trim())
        }
        return Answer("", out.trim())
    }

    private fun text(s: String) = JSONObject().put("text", s)
    private fun audio(wav: ByteArray) = JSONObject().put(
        "inline_data",
        JSONObject().put("mime_type", "audio/wav").put("data", Base64.getEncoder().encodeToString(wav))
    )
    private fun user(vararg parts: JSONObject) =
        JSONObject().put("role", "user").put("parts", JSONArray().also { a -> parts.forEach { a.put(it) } })

    private fun call(apiKey: String, system: String?, contents: List<JSONObject>, json: Boolean): String {
        val key = apiKey.trim()
        if (key.isEmpty()) throw GeminiException(Failure.NO_KEY, "no key")
        val body = JSONObject().put("contents", JSONArray().also { a -> contents.forEach { a.put(it) } })
        if (system != null) body.put("systemInstruction", JSONObject().put("parts", JSONArray().put(text(system))))
        // less thinking, a quicker answer; a model that doesn't know a setting answers 400: asked again without them
        val quick = JSONObject().put("thinkingConfig", JSONObject().put("thinkingLevel", "low"))
        if (json) quick.put("responseMimeType", "application/json")
        var last = 0
        for (model in MODELS) {
            for (config in listOf(quick, null)) {
                if (config != null) body.put("generationConfig", config) else body.remove("generationConfig")
                val (code, reply) = post("$BASE$model:generateContent", key, body.toString())
                last = code
                if (code in 200..299) return words(reply)
                PacketLogBus.log("GEMINI", "$model: HTTP $code")
                if (code == 401 || code == 403 || reply.contains("API_KEY_INVALID")) {
                    throw GeminiException(Failure.NO_KEY, "HTTP $code")
                }
                if (code != 400) break
            }
            if (last != 404 && last != 503) break // another model helps only when this one is gone, or overloaded
        }
        throw GeminiException(Failure.REFUSED, "HTTP $last")
    }

    private fun words(reply: String): String {
        val parts = JSONObject(reply).optJSONArray("candidates")?.optJSONObject(0)
            ?.optJSONObject("content")?.optJSONArray("parts") ?: return ""
        return buildString {
            for (i in 0 until parts.length()) {
                val p = parts.optJSONObject(i) ?: continue
                if (!p.optBoolean("thought")) append(p.optString("text"))
            }
        }
    }

    private fun post(url: String, key: String, body: String): Pair<Int, String> {
        val conn = URL(url).openConnection() as HttpURLConnection
        try {
            conn.requestMethod = "POST"
            conn.doOutput = true
            conn.connectTimeout = 10_000
            conn.readTimeout = 35_000 // the watch waits 45 s
            conn.setRequestProperty("Content-Type", "application/json; charset=utf-8")
            conn.setRequestProperty("x-goog-api-key", key)
            conn.outputStream.use { it.write(body.toByteArray(Charsets.UTF_8)) }
            val code = conn.responseCode
            val stream = if (code in 200..299) conn.inputStream else conn.errorStream
            return code to stream?.bufferedReader(Charsets.UTF_8)?.use { it.readText() }.orEmpty()
        } catch (e: IOException) {
            throw GeminiException(Failure.NO_INTERNET, e.javaClass.simpleName)
        } finally {
            conn.disconnect()
        }
    }
}
