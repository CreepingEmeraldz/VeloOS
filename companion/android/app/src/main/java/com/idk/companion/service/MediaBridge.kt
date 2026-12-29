package com.idk.companion.service

import android.content.ComponentName
import android.content.Context
import android.media.AudioManager
import android.media.MediaMetadata
import android.media.session.MediaController
import android.media.session.MediaSession
import android.media.session.MediaSessionManager
import android.media.session.PlaybackState
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import android.view.KeyEvent
import com.idk.companion.protocol.EmojiCleaner
import com.idk.companion.protocol.PacketLogBus
import com.idk.companion.protocol.R1Protocol
import kotlinx.coroutines.CoroutineExceptionHandler
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.channels.Channel
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch

/**
 * The phone's player (Spotify, YouTube Music …) on the watch: what plays, where it is, what comes next, and the watch's
 * buttons. All of it on the main thread, where Android's media callbacks come. One loop sends to the watch, so two lists
 * never mix, and only what changed is sent.
 */
object MediaBridge {
    private const val QUEUE_MAX = 8 // core/companion.h CP_QUEUE_MAX
    private const val NOTHING = 0
    private const val NO_ACCESS = 1
    private const val NO_QUEUE = 2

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
    private var active: MediaController? = null

    // what the watch was told last (null: nothing yet), and the queue it shows: "play item 3" is the third of these
    private var sentState: Int? = null
    private var sentNow: Now? = null
    private var sentQueue: List<Track>? = null
    private var sentProgress: ByteArray? = null
    private var shown: List<MediaSession.QueueItem> = emptyList()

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
            sentState = null; sentNow = null; sentQueue = null; sentProgress = null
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
            if (next != null) PacketLogBus.log("MEDIA", "Player: ${next.packageName}")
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
        tellQueue(svc, c, title)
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

    fun command(ctx: Context, cmd: Int, arg: Int) {
        scope.launch {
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
