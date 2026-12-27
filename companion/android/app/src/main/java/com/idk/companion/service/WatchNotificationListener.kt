package com.idk.companion.service

import android.app.Notification
import android.app.PendingIntent
import android.app.RemoteInput
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.media.session.MediaSessionManager
import android.os.Bundle
import android.service.notification.NotificationListenerService
import android.service.notification.StatusBarNotification
import com.idk.companion.protocol.EmojiCleaner
import com.idk.companion.protocol.PacketLogBus
import com.idk.companion.protocol.R1Protocol
import java.util.concurrent.ConcurrentHashMap

/**
 * Caches active chat notifications with RemoteInput indexed by the EXACT FNV-1a note_key
 * computed by components/figos/sys/notify.c, plus binds MediaSessionManager for Spotify/Media sync.
 */
class WatchNotificationListener : NotificationListenerService() {
    data class ReplyTarget(
        val pkg: String,
        val title: String,
        val text: String,
        val pendingIntent: PendingIntent,
        val remoteInput: RemoteInput,
        val postedAtSec: Long
    )

    companion object {
        @Volatile
        private var instance: WatchNotificationListener? = null

        private val byKey = ConcurrentHashMap<Long, ReplyTarget>()
        private val byContent = ConcurrentHashMap<Long, ReplyTarget>()
        private val byPkg = ConcurrentHashMap<String, ReplyTarget>()

        fun componentName(ctx: Context): ComponentName =
            ComponentName(ctx, WatchNotificationListener::class.java)

        /** Status: 1 = sent, 0 = failed, 2 = RemoteInput unavailable. */
        fun sendReply(noteKey: Long, replyText: String): Int {
            val ctx = instance ?: return 0
            val target = byKey[noteKey] ?: byPkg.values.maxByOrNull { it.postedAtSec } ?: return 2
            return try {
                val fill = Intent()
                val bundle = Bundle().apply {
                    putCharSequence(target.remoteInput.resultKey, replyText)
                }
                RemoteInput.addResultsToIntent(arrayOf(target.remoteInput), fill, bundle)
                target.pendingIntent.send(ctx, 0, fill)
                PacketLogBus.log("REPLY", "Sent via ${target.pkg} to \"${target.title}\"")
                1
            } catch (e: Exception) {
                PacketLogBus.log("REPLY-ERR", "${e.message}")
                0
            }
        }
    }

    override fun onListenerConnected() {
        super.onListenerConnected()
        instance = this
        PacketLogBus.log("NOTIF", "Listener connected")
        runCatching {
            activeNotifications?.forEach { cacheNotification(it) }
            val msm = getSystemService(MediaSessionManager::class.java)
            MediaBridge.attach(this, msm, componentName(this))
        }.onFailure {
            PacketLogBus.log("NOTIF-ERR", "${it.message}")
        }
    }

    override fun onListenerDisconnected() {
        MediaBridge.detach()
        instance = null
        PacketLogBus.log("NOTIF", "Listener disconnected")
        super.onListenerDisconnected()
    }

    override fun onNotificationPosted(sbn: StatusBarNotification) {
        cacheNotification(sbn)
    }

    private fun cacheNotification(sbn: StatusBarNotification) {
        val n = sbn.notification ?: return
        val actions = n.actions ?: return
        var chosenIntent: PendingIntent? = null
        var chosenInput: RemoteInput? = null
        for (act in actions) {
            val inputs = act.remoteInputs ?: continue
            val ri = inputs.firstOrNull { it.allowFreeFormInput } ?: inputs.firstOrNull()
            if (ri != null && act.actionIntent != null) {
                chosenIntent = act.actionIntent
                chosenInput = ri
                break
            }
        }
        if (chosenIntent == null || chosenInput == null) return

        val extras = n.extras
        val rawTitle = extras?.getCharSequence(Notification.EXTRA_TITLE)?.toString().orEmpty()
        val rawText = extras?.getCharSequence(Notification.EXTRA_TEXT)?.toString().orEmpty()
        val title = EmojiCleaner.clean(rawTitle)
        val text = EmojiCleaner.clean(rawText)
        val wallSec = sbn.postTime / 1000L

        val target = ReplyTarget(sbn.packageName, title, text, chosenIntent, chosenInput, wallSec)
        val key = R1Protocol.computeNoteKey(title, text, wallSec).toLong() and 0xFFFFFFFFL
        val contentHash = R1Protocol.fnv1aContent(title, text).toLong() and 0xFFFFFFFFL
        byKey[key] = target
        byContent[contentHash] = target
        byPkg[sbn.packageName] = target
    }
}
