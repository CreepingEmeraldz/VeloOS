package com.idk.companion.protocol

import org.json.JSONObject
import java.net.URLEncoder

/**
 * Songs by words, and their covers: Apple's public search of its catalogue (no key, no account). It is told the words, the
 * country the phone is set to, and nothing else; the song itself is played by the phone's own player.
 */
object MusicSearch {
    data class Song(val title: String, val artist: String, val artUrl: String)

    fun url(words: String, country: String, limit: Int): String =
        "https://itunes.apple.com/search?media=music&entity=song&limit=$limit" +
            (if (COUNTRY.matches(country)) "&country=$country" else "") +
            "&term=" + URLEncoder.encode(words, "UTF-8")

    /** null: not the site's answer. */
    fun parse(json: String): List<Song>? {
        val list = runCatching { JSONObject(json).getJSONArray("results") }.getOrNull() ?: return null
        val seen = HashSet<String>()
        return List(list.length()) { list.optJSONObject(it) }.mapNotNull { o ->
            val title = o?.optString("trackName").orEmpty().trim()
            val artist = o?.optString("artistName").orEmpty().trim()
            if (title.isEmpty() || !seen.add("$title|$artist".lowercase())) null
            else Song(title, artist, o!!.optString("artworkUrl100"))
        }
    }

    /** The same cover [side] pixels wide: its address says how big it is. */
    fun art(song: Song, side: Int): String = song.artUrl.replace(SIZE, "/${side}x${side}bb")

    /** Off the main thread. An IOException: no internet, or not the site's answer. */
    fun find(words: String, country: String, limit: Int): List<Song> {
        fun ask(c: String) = parse(String(Http.get(url(words, c, limit), 512 * 1024), Charsets.UTF_8))
            ?: throw Http.SiteException("not the search's answer")
        return ask(country).ifEmpty { if (country.isEmpty()) emptyList() else ask("") }
    }

    private val COUNTRY = Regex("[A-Z]{2}")
    private val SIZE = Regex("/\\d+x\\d+bb")
}
