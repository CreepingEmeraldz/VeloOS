package com.idk.companion.protocol

import java.io.ByteArrayOutputStream
import java.io.IOException
import java.io.OutputStream
import java.net.HttpURLConnection
import java.net.URL

/** What the store's site and the weather's need of HTTP: a GET, no bigger than it may be. */
object Http {
    /** The site answered, but not with what was asked. Any other IOException: it couldn't be reached. */
    class SiteException(message: String) : IOException(message)

    fun get(url: String, maxBytes: Long, onPart: (Long) -> Unit = {}): ByteArray =
        ByteArrayOutputStream().also { get(url, maxBytes, it, onPart) }.toByteArray()

    fun get(url: String, maxBytes: Long, to: OutputStream, onPart: (Long) -> Unit = {}) {
        val conn = URL(url).openConnection() as HttpURLConnection
        try {
            conn.connectTimeout = 10_000
            conn.readTimeout = 20_000
            conn.setRequestProperty("User-Agent", "watch-companion") // (not the phone's model, which Android sends)
            val code = conn.responseCode
            if (code !in 200..299) throw SiteException("HTTP $code")
            conn.inputStream.use { input ->
                val buf = ByteArray(32 * 1024)
                var got = 0L
                while (true) {
                    val n = input.read(buf)
                    if (n < 0) break
                    got += n
                    if (got > maxBytes) throw SiteException("more than $maxBytes bytes")
                    to.write(buf, 0, n)
                    onPart(got)
                }
            }
        } finally {
            conn.disconnect()
        }
    }
}
