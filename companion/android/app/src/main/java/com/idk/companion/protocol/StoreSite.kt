package com.idk.companion.protocol

import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.net.URL
import java.security.MessageDigest

/** The store's own site (/store in this repository): its apps and the watch's firmware. */
object StoreSite {
    /** Where it is unless the user writes another address in the System tab. */
    const val DEFAULT_URL = "https://idk-watch-store.vercel.app"
    private const val LIST_MAX = 1024L * 1024
    private const val FIRMWARE_MAX = 64L * 1024 * 1024

    data class App(
        val id: String, val name: String, val about: String, val author: String, val version: String,
        val versionCode: Long, val sizeBytes: Int, val kind: String, val url: String, val sha256: String,
        val icon: String = "", val shots: List<String> = emptyList(), val more: String = "", val seed: Int = 0xFF9BC2E5.toInt()
    ) {
        val isFace: Boolean get() = kind == "face"
        val isGame: Boolean get() = kind == "game"
        val sizeKb: Int get() = (sizeBytes + 1023) / 1024
    }

    data class Firmware(
        val build: Long, val version: String, val notes: String, val sizeBytes: Long, val url: String, val sha256: String
    )

    fun apps(base: String): List<App> = parseApps(base, String(Http.get("$base/api/apps", LIST_MAX), Charsets.UTF_8))

    /** The newest one for this watch; null: the site has none. */
    fun firmware(base: String): Firmware? =
        parseFirmware(base, String(Http.get("$base/api/firmware", LIST_MAX), Charsets.UTF_8))

    /** Its module, whole: the site says its SHA-256. */
    fun fetch(app: App, onPart: (Int) -> Unit = {}): ByteArray {
        val bytes = Http.get(app.url, FigLinkBridge.WASM_SIZE_MAX.toLong()) { if (app.sizeBytes > 0) onPart((it * 100 / app.sizeBytes).toInt()) }
        if (hex(MessageDigest.getInstance("SHA-256").digest(bytes)) != app.sha256) throw Http.SiteException("${app.id}: another file than the site says")
        return bytes
    }

    /** Into [to], which holds nothing unless it is whole and right. */
    fun fetch(fw: Firmware, to: File, onPart: (Int) -> Unit) {
        val part = File(to.path + ".part")
        try {
            part.outputStream().use { out -> Http.get(fw.url, FIRMWARE_MAX, out) { if (fw.sizeBytes > 0) onPart((it * 100 / fw.sizeBytes).toInt()) } }
            if (sha256(part) != fw.sha256) throw Http.SiteException("the firmware is another file than the site says")
            to.delete()
            if (!part.renameTo(to)) throw Http.SiteException("no room for the firmware on this phone")
        } finally {
            part.delete()
        }
    }

    fun sha256(f: File): String {
        val d = MessageDigest.getInstance("SHA-256")
        f.inputStream().use { i ->
            val buf = ByteArray(64 * 1024)
            while (true) { val n = i.read(buf); if (n < 0) break; d.update(buf, 0, n) }
        }
        return hex(d.digest())
    }

    fun parseApps(base: String, json: String): List<App> = site {
        val list = if (json.trimStart().startsWith("[")) JSONArray(json) else JSONObject(json).getJSONArray("apps")
        List(list.length()) { list.getJSONObject(it) }.mapNotNull { o ->
            val id = o.optString("id")
            val sha = o.optString("sha256").lowercase()
            val url = o.optString("url")
            if (!ID.matches(id) || sha.length != 64 || url.isEmpty()) return@mapNotNull null
            App(
                id = id, name = o.optString("name").ifBlank { id }, about = o.optString("description"),
                author = o.optString("author"), version = o.optString("version"), versionCode = o.optLong("versionCode", 1),
                sizeBytes = o.optInt("sizeBytes"), kind = o.optString("kind", "app"), url = whole(base, url), sha256 = sha,
                icon = picture(base, o.opt("icon")), more = o.optString("about").trim(),
                shots = (o.optJSONArray("shots")?.let { a -> List(a.length()) { a.opt(it) } } ?: listOf(o.opt("shot")))
                    .map { picture(base, it) }.filter { it.isNotEmpty() },
                seed = o.optString("seed").toIntOrNull(16)?.let { 0xFF000000.toInt() or it } ?: 0xFF9BC2E5.toInt()
            )
        }
    }

    fun parseFirmware(base: String, json: String): Firmware? = site {
        val o = JSONObject(json).optJSONObject("latest") ?: return@site null
        val sha = o.optString("sha256").lowercase()
        val url = o.optString("url")
        val build = o.optLong("build")
        if (build <= 0 || sha.length != 64 || url.isEmpty()) return@site null
        Firmware(build, o.optString("version").ifBlank { build.toString() }, o.optString("notes"), o.optLong("sizeBytes"), whole(base, url), sha)
    }

    private inline fun <T> site(read: () -> T): T = try {
        read()
    } catch (e: org.json.JSONException) {
        throw Http.SiteException("not the store's answer")
    }

    private fun picture(base: String, path: Any?): String =
        (path as? String)?.takeIf { it.isNotBlank() }?.let { runCatching { whole(base, it) }.getOrNull() }.orEmpty()

    private fun whole(base: String, url: String): String = URL(URL("$base/"), url).toString()
    private fun hex(b: ByteArray): String = Wp2LinkCodec.bytesToHex(b)
    private val ID = Regex("[a-z][a-z0-9_-]{0,14}")
}
