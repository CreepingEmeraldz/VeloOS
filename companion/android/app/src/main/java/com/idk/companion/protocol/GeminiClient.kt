package com.idk.companion.protocol

import org.json.JSONArray
import org.json.JSONObject
import java.io.IOException
import java.net.HttpURLConnection
import java.net.SocketTimeoutException
import java.net.URL
import java.util.Base64
import java.util.concurrent.ConcurrentHashMap

/** Gemini over HTTPS: what a recording says, and answers to spoken or typed questions. Every call blocks: not on main. */
object GeminiClient {
    // The aliases Google keeps on its newest Flash and Flash-Lite, then a fixed one. The big one is often overloaded: it
    // answers 503, or nothing for half a minute, while the small ones answer in 2 to 5 s (measured 30 December 2026).
    internal val MODELS = listOf("gemini-flash-latest", "gemini-flash-lite-latest", "gemini-3.1-flash-lite")
    private val WAIT_MS = intArrayOf(9_000, 15_000, 12_000) // for each: 36 s in all, and the watch waits 45
    private const val SKIP_MS = 10 * 60_000L // a model that failed isn't asked first again for this long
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

    /** One request: its HTTP code and body, or TIMED_OUT. The tests play it. */
    internal const val TIMED_OUT = 0
    internal var http: (url: String, key: String, body: String, waitMs: Int) -> Pair<Int, String> =
        { url, key, body, waitMs -> post(url, key, body, waitMs) }
    internal val failedAt = ConcurrentHashMap<String, Long>()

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
        val contents = talk()
        contents.add(
            user(
                audio(wav),
                text("Answer what I say in this recording. Reply as JSON: {\"heard\": \"my words, exactly\", \"answer\": \"your answer\"}. If nobody speaks, both are empty strings.")
            )
        )
        val a = parseAnswer(call(apiKey, ASSISTANT, contents, json = true))
        if (a.text.isBlank()) throw GeminiException(if (a.heard.isBlank()) Failure.NO_SPEECH else Failure.REFUSED, "no answer")
        return said(a)
    }

    /** A question typed on the watch, in the same conversation. */
    @Synchronized
    fun askTyped(apiKey: String, words: String): Answer {
        val contents = talk()
        contents.add(user(text(words)))
        val out = call(apiKey, ASSISTANT, contents, json = false).trim()
        if (out.isEmpty()) throw GeminiException(Failure.REFUSED, "no answer")
        return said(Answer(words, out))
    }

    /** What was said so far, as Gemini reads it; a conversation left alone for a while begins anew. */
    private fun talk(): ArrayList<JSONObject> {
        if (System.currentTimeMillis() - talkedAt > TALK_MS) turns.clear()
        val contents = ArrayList<JSONObject>()
        for (t in turns) {
            contents.add(user(text(t.heard.ifBlank { "…" })))
            contents.add(JSONObject().put("role", "model").put("parts", JSONArray().put(text(t.text))))
        }
        return contents
    }

    private fun said(a: Answer): Answer {
        turns.addLast(a)
        while (turns.size > TALK_TURNS) turns.removeFirst()
        talkedAt = System.currentTimeMillis()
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
        val plain = body.toString()
        // less thinking, a quicker answer; a model that doesn't know a setting answers 400: asked again without them
        val quick = JSONObject().put("thinkingConfig", JSONObject().put("thinkingLevel", "low"))
        if (json) quick.put("responseMimeType", "application/json")
        return words(firstAnswer(key, listOf(body.put("generationConfig", quick).toString(), plain)))
    }

    /** The first model that answers one of [bodies]. One that is gone, busy, over its quota or silent gives way to the next. */
    internal fun firstAnswer(key: String, bodies: List<String>, now: Long = System.currentTimeMillis()): String {
        var last = 0
        val order = MODELS.indices.sortedBy { i -> if (failedAt[MODELS[i]]?.let { now - it in 0 until SKIP_MS } == true) 1 else 0 }
        for (i in order) {
            val model = MODELS[i]
            for (body in bodies) {
                val (code, reply) = http("$BASE$model:generateContent", key, body, WAIT_MS[i])
                last = code
                if (code in 200..299) {
                    failedAt.remove(model)
                    return reply
                }
                PacketLogBus.log("GEMINI", if (code == TIMED_OUT) "$model: no answer in ${WAIT_MS[i] / 1000} s" else "$model: HTTP $code")
                if (code == 401 || code == 403 || reply.contains("API_KEY_INVALID")) {
                    throw GeminiException(Failure.NO_KEY, "HTTP $code")
                }
                if (code != 400) break
            }
            if (last == 400) break // the request itself: another model says the same
            failedAt[model] = now
        }
        throw GeminiException(Failure.REFUSED, if (last == TIMED_OUT) "no model answered" else "HTTP $last")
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

    private fun post(url: String, key: String, body: String, waitMs: Int): Pair<Int, String> {
        val conn = URL(url).openConnection() as HttpURLConnection
        var sent = false
        try {
            conn.requestMethod = "POST"
            conn.doOutput = true
            conn.connectTimeout = 8_000
            conn.readTimeout = waitMs
            conn.setRequestProperty("Content-Type", "application/json; charset=utf-8")
            conn.setRequestProperty("x-goog-api-key", key)
            conn.connect() // (a phone with no internet fails here, before the question counts as sent)
            conn.outputStream.use { it.write(body.toByteArray(Charsets.UTF_8)) }
            sent = true
            val code = conn.responseCode
            val stream = if (code in 200..299) conn.inputStream else conn.errorStream
            return code to stream?.bufferedReader(Charsets.UTF_8)?.use { it.readText() }.orEmpty()
        } catch (e: SocketTimeoutException) {
            if (sent) return TIMED_OUT to "" // it has the question: Google is slow, not the phone offline
            throw GeminiException(Failure.NO_INTERNET, e.javaClass.simpleName)
        } catch (e: IOException) {
            throw GeminiException(Failure.NO_INTERNET, e.javaClass.simpleName)
        } finally {
            conn.disconnect()
        }
    }
}
