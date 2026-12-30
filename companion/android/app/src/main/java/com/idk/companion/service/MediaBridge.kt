package com.idk.companion.service

import android.app.SearchManager
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.media.AudioManager
import android.media.MediaMetadata
import android.media.session.MediaController
import android.media.session.MediaSession
import android.media.session.MediaSessionManager
import android.media.session.PlaybackState
import android.net.Uri
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import android.provider.MediaStore
import android.view.KeyEvent
import com.idk.companion.protocol.EmojiCleaner
import com.idk.companion.protocol.Http
import com.idk.companion.protocol.MusicSearch
import com.idk.companion.protocol.PacketLogBus
import com.idk.companion.protocol.R1Protocol
import kotlinx.coroutines.CoroutineExceptionHandler
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.channels.Channel
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import java.io.IOException
import java.util.Locale

/**
 * The phone's player (Spotify, YouTube Music …) on the watch: what plays, where it is, what comes next, and the watch's
 * buttons. All of it on the main thread, where Android's media callbacks come. One loop sends to the watch, so two lists
 * never mix, and only what changed is sent.
 */
object MediaBridge {
    private const val QUEUE_MAX = 20 // core/companion.h CP_QUEUE_MAX
    private const val NOTHING = 0
    private const val NO_ACCESS = 1
    private const val NO_QUEUE = 2
    private const val FOUND_MAX = 10 // CP_FOUND_MAX
    private const val KEY_PLAYER = "last_player"
    const val KEY_COVERS = "find_covers"

    private data class Track(val title: String, val artist: String)
    private data class Now(val playing: Boolean, val track: Track)

    private val main = Handler(Looper.getMainLooper())
    private val scope = CoroutineScope(
        SupervisorJob() + Dispatchers.Main.immediate + CoroutineExceptionHandler { _, e ->
            PacketLogBus.log("MEDIA", "${e.javaClass.simpleName}: ${e.message}")
        }
    )
    private val changed = Channel<Unit>(Channel.CONFLATED)

    private var sessions: MediaSessionManager? = null
    private var component: ComponentName? = null
    @Volatile private var active: MediaController? = null

    // what the watch was told last (null: nothing yet), and the queue it shows: "play item 3" is the third of these
    private var sentState: Int? = null
    @Volatile private var sentNow: Now? = null
    private var sentQueue: List<Track>? = null
    private var sentProgress: ByteArray? = null
    @Volatile private var shown: List<MediaSession.QueueItem> = emptyList()
    @Volatile private var found: List<MusicSearch.Song> = emptyList()
    private var sentPlayer: String? = null

    init {
        scope.launch {
            for (x in changed) {
                delay(120) // a song change comes as three or four callbacks
                try {
                    tellWatch()
                } catch (e: RuntimeException) { // the player went away meanwhile
                    PacketLogBus.log("MEDIA", "${e.javaClass.simpleName}: ${e.message}")
                }
            }
        }
    }

    private val onSessions = MediaSessionManager.OnActiveSessionsChangedListener { choose(it.orEmpty()) }

    private val onPlayer = object : MediaController.Callback() {
        override fun onMetadataChanged(metadata: MediaMetadata?) { changed.trySend(Unit) }
        override fun onPlaybackStateChanged(state: PlaybackState?) { changed.trySend(Unit) }
        override fun onQueueChanged(queue: MutableList<MediaSession.QueueItem>?) { changed.trySend(Unit) }
        override fun onAudioInfoChanged(info: MediaController.PlaybackInfo) { changed.trySend(Unit) }
        override fun onSessionDestroyed() { refresh() }
    }

    fun attach(ctx: Context, comp: ComponentName) = scope.launch {
        drop()
        val m = ctx.applicationContext.getSystemService(MediaSessionManager::class.java) ?: return@launch
        try {
            m.addOnActiveSessionsChangedListener(onSessions, comp, main)
            sessions = m
            component = comp
        } catch (e: SecurityException) {
            PacketLogBus.log("MEDIA", "No notification access")
        }
        refresh()
    }

    fun detach() = scope.launch {
        drop()
        changed.trySend(Unit)
    }

    /** All of it again: the watch connected, or asked. */
    fun pushAll() {
        scope.launch {
            sentState = null; sentNow = null; sentQueue = null; sentProgress = null; sentPlayer = null
            refresh()
        }
    }

    private fun drop() {
        active?.let { runCatching { it.unregisterCallback(onPlayer) } }
        runCatching { sessions?.removeOnActiveSessionsChangedListener(onSessions) }
        active = null
        sessions = null
        component = null
    }

    private fun refresh() {
        val list = try {
            component?.let { sessions?.getActiveSessions(it) }
        } catch (e: SecurityException) {
            drop()
            null
        }
        choose(list.orEmpty())
    }

    /** The one that plays; else the one shown so far, while it lives; else the last used. */
    private fun choose(list: List<MediaController>) {
        val next = list.firstOrNull { it.playbackState?.state == PlaybackState.STATE_PLAYING }
            ?: list.firstOrNull { it.sessionToken == active?.sessionToken }
            ?: list.firstOrNull { it.metadata != null }
            ?: list.firstOrNull()
        if (next?.sessionToken != active?.sessionToken) {
            active?.let { runCatching { it.unregisterCallback(onPlayer) } }
            active = next
            next?.registerCallback(onPlayer, main)
            if (next != null) {
                PacketLogBus.log("MEDIA", "Player: ${next.packageName}")
                BleWatchService.instance?.let { prefs(it).edit().putString(KEY_PLAYER, next.packageName).apply() }
            }
        }
        changed.trySend(Unit)
    }

    // ----- to the watch -----

    private suspend fun tellWatch() {
        val svc = BleWatchService.instance?.takeIf { it.isReady } ?: return
        val c = active
        val md = c?.metadata
        val title = (md?.getString(MediaMetadata.METADATA_KEY_TITLE) ?: md?.getString(MediaMetadata.METADATA_KEY_DISPLAY_TITLE))
            .orEmpty().trim()
        if (c == null || title.isEmpty()) {
            val state = if (sessions == null) NO_ACCESS else NOTHING
            if (sentState != state && svc.sendR1(R1Protocol.buildR1MState(state), "R1M nothing to show ($state)")) {
                sentState = state
                sentNow = null; sentQueue = null; sentProgress = null
                shown = emptyList()
            }
            return
        }
        sentState = null
        val artist = (md?.getString(MediaMetadata.METADATA_KEY_ARTIST) ?: md?.getString(MediaMetadata.METADATA_KEY_DISPLAY_SUBTITLE))
            .orEmpty().trim()
        val playing = when (c.playbackState?.state) {
            PlaybackState.STATE_PLAYING, PlaybackState.STATE_BUFFERING -> true
            else -> false
        }
        val now = Now(playing, Track(EmojiCleaner.clean(title), EmojiCleaner.clean(artist)))
        if (now != sentNow) {
            if (!svc.sendR1(R1Protocol.buildR1MNow(playing, now.track.title, now.track.artist), "R1M now playing")) return
            sentNow = now
            sentProgress = null
        }
        val progress = progress(c, md)
        if (!progress.contentEquals(sentProgress)) {
            if (!svc.sendR1(progress)) return
            sentProgress = progress
        }
        val player = playerName(svc, c.packageName)
        if (player != sentPlayer && svc.sendR1(R1Protocol.buildR1MPlayer(player))) sentPlayer = player
        tellQueue(svc, c, title)
    }

    private fun prefs(ctx: Context) = ctx.getSharedPreferences(BleWatchService.PREFS_NAME, Context.MODE_PRIVATE)

    fun playerName(ctx: Context, pkg: String): String = runCatching {
        val pm = ctx.packageManager
        pm.getApplicationLabel(pm.getApplicationInfo(pkg, 0)).toString()
    }.getOrElse { pkg.substringAfterLast('.').replaceFirstChar { it.uppercase() } }

    // ----- pictures (service/Pictures), off the main thread -----

    /** Of the song that plays. A player often gives it a moment after the title: waited for. */
    suspend fun cover(): Bitmap? {
        repeat(8) {
            val md = active?.metadata ?: return null
            val b = md.getBitmap(MediaMetadata.METADATA_KEY_ALBUM_ART) ?: md.getBitmap(MediaMetadata.METADATA_KEY_ART)
                ?: md.getBitmap(MediaMetadata.METADATA_KEY_DISPLAY_ICON)
            if (b != null && !b.isRecycled) return b
            if (it == 0) {
                val at = md.getString(MediaMetadata.METADATA_KEY_ALBUM_ART_URI) ?: md.getString(MediaMetadata.METADATA_KEY_ART_URI)
                    ?: md.getString(MediaMetadata.METADATA_KEY_DISPLAY_ICON_URI)
                at?.let { u -> open(BleWatchService.instance, Uri.parse(u)) }?.let { p -> return p }
            }
            delay(300)
        }
        return sentNow?.track?.let { lookUp(it.title, it.artist) }
    }

    fun queueCover(ctx: Context, i: Int): Bitmap? {
        val d = shown.getOrNull(i)?.description ?: return null
        d.iconBitmap?.takeIf { !it.isRecycled }?.let { return it }
        d.iconUri?.let { u -> open(ctx, u) }?.let { return it }
        return lookUp(d.title?.toString().orEmpty(), d.subtitle?.toString().orEmpty())
    }

    fun foundCover(i: Int): Bitmap? = found.getOrNull(i)?.let { Pictures.load(MusicSearch.art(it, 200)) }

    private fun open(ctx: Context?, u: Uri): Bitmap? = runCatching {
        when (u.scheme) {
            "https" -> Pictures.load(u.toString())
            "content", "android.resource" -> ctx?.contentResolver?.openInputStream(u)?.use { BitmapFactory.decodeStream(it) }
            else -> null
        }
    }.getOrNull()

    /** The player gives no picture: the search has one, if the user lets it be asked. */
    private fun lookUp(title: String, artist: String): Bitmap? {
        val svc = BleWatchService.instance ?: return null
        if (title.isBlank() || !prefs(svc).getBoolean(KEY_COVERS, true)) return null
        val key = "$title $artist"
        val url = synchronized(covers) { covers[key] } ?: runCatching {
            MusicSearch.find(key.trim(), country(), 1).firstOrNull()?.let { MusicSearch.art(it, 200) }.orEmpty()
        }.getOrNull()?.also { synchronized(covers) { covers[key] = it } }
        return if (url.isNullOrEmpty()) null else Pictures.load(url)
    }

    private val covers = object : LinkedHashMap<String, String>(16, 0.75f, true) {
        override fun removeEldestEntry(eldest: MutableMap.MutableEntry<String, String>?) = size > 80
    }

    private fun country() = Locale.getDefault().country

    // ----- songs by words -----

    private suspend fun search(svc: BleWatchService, words: String) {
        val songs = try {
            withContext(Dispatchers.IO) { MusicSearch.find(words, country(), FOUND_MAX) }
        } catch (e: IOException) {
            PacketLogBus.log("MEDIA", "No search: ${e.message}")
            svc.sendR1(R1Protocol.buildR1MNoSearch(if (e is Http.SiteException) 2 else 1))
            return
        }
        found = songs
        if (songs.isEmpty()) svc.sendR1(R1Protocol.buildR1MFound(0, 0, "", ""))
        songs.forEachIndexed { i, s ->
            if (!svc.sendR1(R1Protocol.buildR1MFound(i, songs.size, EmojiCleaner.clean(s.title), EmojiCleaner.clean(s.artist)))) return
        }
    }

    /**
     * The phone's player is asked for the song by its name. One that is open is asked directly; when nothing comes of it (many
     * take no such words from another app) Android's own "play this" opens it, which needs "Display over other apps".
     */
    private suspend fun playFound(svc: BleWatchService, i: Int) {
        val song = found.getOrNull(i) ?: return
        val words = "${song.title} ${song.artist}"
        val c = active
        if (c != null) {
            val before = c.metadata?.getString(MediaMetadata.METADATA_KEY_TITLE)
            c.transportControls.playFromSearch(words, about(song))
            repeat(10) {
                delay(350)
                val now = active?.metadata?.getString(MediaMetadata.METADATA_KEY_TITLE)
                if (now != null && now != before) return
            }
        }
        val ask = Intent(MediaStore.INTENT_ACTION_MEDIA_PLAY_FROM_SEARCH).putExtras(about(song))
            .putExtra(SearchManager.QUERY, words).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
        val pm = svc.packageManager
        val player = c?.packageName ?: prefs(svc).getString(KEY_PLAYER, null)
        val to = listOfNotNull(player, "com.spotify.music", "com.google.android.apps.youtube.music")
            .firstOrNull { Intent(ask).setPackage(it).resolveActivity(pm) != null }
        if (to != null) ask.setPackage(to)
        if (ask.resolveActivity(pm) == null) { PacketLogBus.log("MEDIA", "No player on this phone takes a search"); return }
        svc.showOnPhone(ask, BleWatchService.MUSIC_NOTIF_ID, song.title, "Tap to play it")
    }

    private fun about(s: MusicSearch.Song) = Bundle().apply {
        putString(MediaStore.EXTRA_MEDIA_FOCUS, "vnd.android.cursor.item/audio")
        putString(MediaStore.EXTRA_MEDIA_TITLE, s.title)
        putString(MediaStore.EXTRA_MEDIA_ARTIST, s.artist)
    }

    private fun progress(c: MediaController, md: MediaMetadata?): ByteArray {
        val st = c.playbackState
        val dur = md?.getLong(MediaMetadata.METADATA_KEY_DURATION)?.coerceAtLeast(0L) ?: 0L
        var pos = st?.position?.coerceAtLeast(0L) ?: 0L
        if (st?.state == PlaybackState.STATE_PLAYING && st.lastPositionUpdateTime > 0) {
            pos += ((SystemClock.elapsedRealtime() - st.lastPositionUpdateTime) * st.playbackSpeed).toLong()
        }
        if (dur > 0) pos = pos.coerceIn(0L, dur)
        val info = c.playbackInfo
        val max = info?.maxVolume ?: 0
        val volume = if (max > 0) (info!!.currentVolume * 100 + max / 2) / max else 0
        return R1Protocol.buildR1MProgress((pos / 1000).toInt(), (dur / 1000).toInt(), volume)
    }

    /** What comes after the song that plays: the player's own queue, as it shares it with Android. */
    private suspend fun tellQueue(svc: BleWatchService, c: MediaController, title: String) {
        val all = c.queue.orEmpty()
        if (all.isEmpty()) {
            if (sentQueue == null || sentQueue!!.isNotEmpty()) {
                if (!svc.sendR1(R1Protocol.buildR1MState(NO_QUEUE), "R1M this player shares no queue")) return
                sentQueue = emptyList()
                shown = emptyList()
            }
            return
        }
        val id = c.playbackState?.activeQueueItemId ?: MediaSession.QueueItem.UNKNOWN_ID.toLong()
        var at = if (id != MediaSession.QueueItem.UNKNOWN_ID.toLong()) all.indexOfFirst { it.queueId == id } else -1
        if (at < 0) at = all.indexOfFirst { it.description.title?.toString()?.trim().equals(title, ignoreCase = true) }
        val next = all.drop(at + 1).filter { !it.description.title.isNullOrBlank() }.take(QUEUE_MAX)
        val tracks = next.map {
            Track(
                EmojiCleaner.clean(it.description.title.toString()),
                EmojiCleaner.clean(it.description.subtitle?.toString().orEmpty())
            )
        }
        shown = next
        if (tracks == sentQueue) return
        if (tracks.isEmpty()) {
            if (!svc.sendR1(R1Protocol.buildR1MQueueItem(0, 0, "", ""), "R1M the queue is empty")) return
        }
        tracks.forEachIndexed { i, t ->
            if (!svc.sendR1(R1Protocol.buildR1MQueueItem(i, tracks.size, t.title, t.artist))) return
        }
        if (tracks.isNotEmpty()) PacketLogBus.log("TX", "R1M queue (${tracks.size} next)")
        sentQueue = tracks
    }

    // ----- from the watch -----

    fun command(ctx: BleWatchService, cmd: Int, arg: Int, text: String = "") {
        scope.launch {
            if (cmd == R1Protocol.MUSIC_SEARCH) { search(ctx, text); return@launch }
            refresh()
            val c = active
            val go = c?.transportControls
            when (cmd) {
                1 -> if (go != null) go.play() else mediaKey(ctx, KeyEvent.KEYCODE_MEDIA_PLAY)
                2 -> if (go != null) go.pause() else mediaKey(ctx, KeyEvent.KEYCODE_MEDIA_PAUSE)
                3 -> if (go != null) go.skipToPrevious() else mediaKey(ctx, KeyEvent.KEYCODE_MEDIA_PREVIOUS)
                4 -> if (go != null) go.skipToNext() else mediaKey(ctx, KeyEvent.KEYCODE_MEDIA_NEXT)
                5 -> volume(ctx, c, AudioManager.ADJUST_RAISE)
                6 -> volume(ctx, c, AudioManager.ADJUST_LOWER)
                7 -> shown.getOrNull(arg)?.let { go?.skipToQueueItem(it.queueId) }
                8 -> pushAll()
                R1Protocol.MUSIC_PLAY_FOUND -> playFound(ctx, arg)
            }
            changed.trySend(Unit)
        }
    }

    /** No player is open: Android gives the key to the last one used, which starts it. */
    private fun mediaKey(ctx: Context, code: Int) {
        val audio = ctx.getSystemService(AudioManager::class.java) ?: return
        audio.dispatchMediaKeyEvent(KeyEvent(KeyEvent.ACTION_DOWN, code))
        audio.dispatchMediaKeyEvent(KeyEvent(KeyEvent.ACTION_UP, code))
    }

    private fun volume(ctx: Context, c: MediaController?, direction: Int) {
        try {
            if (c != null) c.adjustVolume(direction, 0)
            else ctx.getSystemService(AudioManager::class.java)
                ?.adjustStreamVolume(AudioManager.STREAM_MUSIC, direction, 0)
        } catch (e: SecurityException) { // do not disturb
            PacketLogBus.log("MEDIA", "The volume can't change now")
        }
    }
}
