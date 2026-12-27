package com.idk.companion.service

import android.content.ComponentName
import android.content.Context
import android.media.AudioManager
import android.media.MediaMetadata
import android.media.session.MediaController
import android.media.session.MediaSession
import android.media.session.MediaSessionManager
import android.media.session.PlaybackState
import com.idk.companion.protocol.PacketLogBus
import com.idk.companion.protocol.R1Protocol
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch

/** Bridges active Android MediaSession (Spotify / YouTube Music / etc.) to figOS R1M. */
object MediaBridge {
    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.IO)
    private var msm: MediaSessionManager? = null
    private var listenerComp: ComponentName? = null
    private var active: MediaController? = null

    @Volatile
    private var displayedQueue: List<MediaSession.QueueItem> = emptyList()

    private val sessionsListener = MediaSessionManager.OnActiveSessionsChangedListener { list ->
        bindController(list?.firstOrNull())
    }

    private val ctrlCallback = object : MediaController.Callback() {
        override fun onMetadataChanged(metadata: MediaMetadata?) {
            BleWatchService.instance?.let { scope.launch { pushAll(it) } }
        }

        override fun onPlaybackStateChanged(state: PlaybackState?) {
            BleWatchService.instance?.let { scope.launch { pushNowPlaying(it) } }
        }

        override fun onQueueChanged(queue: MutableList<MediaSession.QueueItem>?) {
            BleWatchService.instance?.let { scope.launch { pushQueue(it) } }
        }
    }

    fun attach(ctx: Context, manager: MediaSessionManager, comp: ComponentName) {
        detach()
        msm = manager
        listenerComp = comp
        runCatching {
            manager.addOnActiveSessionsChangedListener(sessionsListener, comp)
            bindController(manager.getActiveSessions(comp).firstOrNull())
        }.onFailure {
            PacketLogBus.log("MEDIA", "Session attach skipped: ${it.message}")
        }
    }

    fun detach() {
        runCatching { active?.unregisterCallback(ctrlCallback) }
        runCatching { msm?.removeOnActiveSessionsChangedListener(sessionsListener) }
        active = null
        displayedQueue = emptyList()
        msm = null
        listenerComp = null
    }

    private fun bindController(ctrl: MediaController?) {
        if (ctrl?.sessionToken == active?.sessionToken) return
        runCatching { active?.unregisterCallback(ctrlCallback) }
        active = ctrl
        displayedQueue = emptyList()
        ctrl?.registerCallback(ctrlCallback)
        if (ctrl != null) {
            PacketLogBus.log("MEDIA", "Active session: ${ctrl.packageName}")
            BleWatchService.instance?.let { scope.launch { pushAll(it) } }
        } else {
            BleWatchService.instance?.let {
                scope.launch { it.sendR1(R1Protocol.buildR1MQueueItem(0, 0, "", ""), "R1M queue clear") }
            }
        }
    }

    private fun refreshActive() {
        val m = msm ?: return
        val c = listenerComp ?: return
        runCatching { bindController(m.getActiveSessions(c).firstOrNull()) }
    }

    suspend fun pushAll(svc: BleWatchService) {
        refreshActive()
        pushNowPlaying(svc)
        pushQueue(svc)
    }

    suspend fun pushNowPlaying(svc: BleWatchService) {
        val ctrl = active ?: return
        val md = ctrl.metadata
        val title = md?.getString(MediaMetadata.METADATA_KEY_TITLE) ?: return
        val artist = md.getString(MediaMetadata.METADATA_KEY_ARTIST).orEmpty()
        val playing = ctrl.playbackState?.state == PlaybackState.STATE_PLAYING
        svc.sendR1(R1Protocol.buildR1MNow(playing, title, artist), "R1M now \"$title\" play=$playing")
    }

    /**
     * Slices controller.queue STRICTLY AFTER activeQueueItemId so already-played tracks
     * never appear under "Up next". Filters blanks & consecutive duplicates, and clears
     * the watch queue cleanly when switching to a player without a queue.
     */
    suspend fun pushQueue(svc: BleWatchService) {
        val ctrl = active
        val rawQueue = ctrl?.queue.orEmpty()
        if (ctrl == null || rawQueue.isEmpty()) {
            displayedQueue = emptyList()
            svc.sendR1(R1Protocol.buildR1MQueueItem(0, 0, "", ""), "R1M queue clear")
            return
        }

        val activeId = ctrl.playbackState?.activeQueueItemId ?: MediaSession.QueueItem.UNKNOWN_ID.toLong()
        val afterActive = if (activeId != MediaSession.QueueItem.UNKNOWN_ID.toLong()) {
            val activeIdx = rawQueue.indexOfFirst { it.queueId == activeId }
            if (activeIdx >= 0) rawQueue.drop(activeIdx + 1) else rawQueue
        } else {
            val curTitle = ctrl.metadata?.getString(MediaMetadata.METADATA_KEY_TITLE)?.trim().orEmpty()
            val curIdx = if (curTitle.isNotEmpty()) {
                rawQueue.indexOfFirst { it.description.title?.toString()?.trim().equals(curTitle, ignoreCase = true) }
            } else -1
            if (curIdx >= 0) rawQueue.drop(curIdx + 1) else rawQueue
        }

        val filtered = ArrayList<MediaSession.QueueItem>(8)
        var prevTitle = ""
        for (qi in afterActive) {
            val t = qi.description.title?.toString()?.trim().orEmpty()
            if (t.isEmpty() || t.equals(prevTitle, ignoreCase = true)) continue
            prevTitle = t
            filtered.add(qi)
            if (filtered.size >= 8) break
        }

        displayedQueue = filtered
        if (filtered.isEmpty()) {
            svc.sendR1(R1Protocol.buildR1MQueueItem(0, 0, "", ""), "R1M queue clear")
            return
        }
        filtered.forEachIndexed { idx, qi ->
            val title = qi.description.title?.toString()?.trim().orEmpty()
            val artist = qi.description.subtitle?.toString()?.trim().orEmpty()
            svc.sendR1(R1Protocol.buildR1MQueueItem(idx, filtered.size, title, artist))
            delay(30)
        }
        PacketLogBus.log("TX", "R1M queue pushed (${filtered.size} upcoming)")
    }

    suspend fun handleCommand(svc: BleWatchService, cmd: Int, arg: Int) {
        refreshActive()
        val ctrl = active
        val audio = svc.getSystemService(AudioManager::class.java)
        when (cmd) {
            1 -> ctrl?.transportControls?.play()
            2 -> ctrl?.transportControls?.pause()
            3 -> ctrl?.transportControls?.skipToPrevious()
            4 -> ctrl?.transportControls?.skipToNext()
            5 -> audio?.adjustStreamVolume(AudioManager.STREAM_MUSIC, AudioManager.ADJUST_RAISE, AudioManager.FLAG_SHOW_UI)
            6 -> audio?.adjustStreamVolume(AudioManager.STREAM_MUSIC, AudioManager.ADJUST_LOWER, AudioManager.FLAG_SHOW_UI)
            7 -> {
                val item = displayedQueue.getOrNull(arg)
                if (item != null) ctrl?.transportControls?.skipToQueueItem(item.queueId)
            }
            8 -> pushAll(svc)
        }
        if (cmd in 1..4 || cmd == 7) {
            delay(100)
            pushNowPlaying(svc)
            if (cmd == 3 || cmd == 4 || cmd == 7) {
                delay(180)
                pushQueue(svc)
            }
        }
    }
}
