package com.idk.companion.protocol

import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertThrows
import org.junit.Test

/** Which model is asked, and what a failure is called. The network is played. */
class GeminiClientTest {
    private val real = GeminiClient.http
    private val asked = ArrayList<String>()
    private var clock = 0L

    @After
    fun restore() {
        GeminiClient.http = real
        GeminiClient.failedAt.clear()
    }

    /** Each model's answers, by its place in MODELS. */
    private fun play(vararg codes: Int, reply: String = "") {
        asked.clear()
        GeminiClient.http = { url, _, _, _ ->
            val i = GeminiClient.MODELS.indexOfFirst { url.contains("/$it:") }
            asked.add(GeminiClient.MODELS[i])
            codes[i] to if (codes[i] == 200) "from $i" else reply
        }
    }

    private fun ask(bodies: Int = 1) = GeminiClient.firstAnswer("k", List(bodies) { "{}" }, clock)
    private fun failure(bodies: Int = 1) =
        assertThrows(GeminiClient.GeminiException::class.java) { ask(bodies) }.why

    @Test
    fun aSilentOrBusyModelGivesWayAndIsAskedLastForAWhile() {
        for ((day, code) in listOf(GeminiClient.TIMED_OUT, 503, 429, 404).withIndex()) {
            clock = (day + 1) * 86_400_000L
            play(code, 200, 200)
            assertEquals("from 1", ask())
            assertEquals(GeminiClient.MODELS.take(2), asked)
            asked.clear()
            clock += 60_000L
            assertEquals("from 1", ask())
            assertEquals(listOf(GeminiClient.MODELS[1]), asked)
            clock += 11 * 60_000L
            play(200, 200, 200)
            assertEquals("from 0", ask())
        }
    }

    @Test
    fun aRefusedKeyIsSaidAtOnce() {
        clock = 20 * 86_400_000L
        play(403, 200, 200)
        assertEquals(GeminiClient.Failure.NO_KEY, failure())
        play(400, 200, 200, reply = "API_KEY_INVALID")
        assertEquals(GeminiClient.Failure.NO_KEY, failure())
        assertEquals(1, asked.size)
    }

    @Test
    fun noModelAnsweringIsNotCalledOffline() {
        clock = 30 * 86_400_000L
        play(GeminiClient.TIMED_OUT, 503, GeminiClient.TIMED_OUT)
        assertEquals(GeminiClient.Failure.REFUSED, failure())
        assertEquals(3, asked.size)
    }

    @Test
    fun aBadRequestIsAskedAgainPlainThenGivenUp() {
        clock = 40 * 86_400_000L
        play(400, 200, 200)
        assertEquals(GeminiClient.Failure.REFUSED, failure(bodies = 2))
        assertEquals(2, asked.size)
    }
}
