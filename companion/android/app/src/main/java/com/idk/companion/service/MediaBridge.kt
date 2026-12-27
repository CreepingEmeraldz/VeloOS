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

    private val sessionsListener = MediaSessionManager.OnActiveSessionsChangedListener { list ->
        bindController(list?.firstOrNull())
    }

    private val ctrlCallback = object : MediaController.Callback() {
        override fun onMetadataChanged(metadata: MediaMetadata?) {
            BleWatchService.instance?.let { scope.launch { pushNowPlaying(it) } }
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
        msm = null
        listenerComp = null
    }

    private fun bindController(ctrl: MediaController?) {
        if (ctrl?.sessionToken == active?.sessionToken) return
        runCatching { active?.unregisterCallback(ctrlCallback) }
        active = ctrl
        ctrl?.registerCallback(ctrlCallback)
        if (ctrl != null) {
            PacketLogBus.log("MEDIA", "Active session: ${ctrl.packageName}")
            BleWatchService.instance?.let { scope.launch { pushAll(it) } }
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
        svc.sendR1(R1Protocol.buildR1MNow(playing, title, artist), "R1M now \"$title\"")
    }

    suspend fun pushQueue(svc: BleWatchService) {
        val ctrl = active ?: return
        val items = ctrl.queue?.take(8).orEmpty()
        if (items.isEmpty()) {
            svc.sendR1(R1Protocol.buildR1MQueueItem(0, 0, "", ""), "R1M queue clear")
            return
        }
        items.forEachIndexed { idx, qi ->
            val title = qi.description.title?.toString().orEmpty()
            val artist = qi.description.subtitle?.toString().orEmpty()
            svc.sendR1(R1Protocol.buildR1MQueueItem(idx, items.size, title, artist))
            delay(35)
        }
        PacketLogBus.log("TX", "R1M queue pushed (${items.size} items)")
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
                val item = ctrl?.queue?.getOrNull(arg)
                if (item != null) ctrl.transportControls.skipToQueueItem(item.queueId)
            }
            8 -> pushAll(svc)
        }
        if (cmd in 1..4 || cmd == 7) {
            delay(250)
            pushNowPlaying(svc)
        }
    }
}
