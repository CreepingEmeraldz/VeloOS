package com.idk.companion.service

import android.app.Notification
import android.app.PendingIntent
import android.app.RemoteInput
import android.content.ComponentName
import android.content.Intent
import android.os.Bundle
import android.service.notification.NotificationListenerService
import android.service.notification.StatusBarNotification
import com.idk.companion.protocol.ChatThread
import com.idk.companion.protocol.EmojiCleaner
import com.idk.companion.protocol.NoteMatch
import com.idk.companion.protocol.PacketLogBus
import com.idk.companion.protocol.R1Protocol
import java.util.Locale

/**
 * Keeps the last chat messages that can be answered from their notification, so a reply from the watch goes to the chat
 * it was written for (NoteMatch); lists the chats in the app; and gives MediaBridge its access to the players.
 */
class WatchNotificationListener : NotificationListenerService() {
    private class ReplyTarget(
        val pkg: String,
        val title: String,
        val text: String,
        val intent: PendingIntent,
        val input: RemoteInput
    )

    companion object {
        private const val KEEP = 60

        @Volatile
        private var instance: WatchNotificationListener? = null

        // by Android's key for the notification: the newest message of each chat, the latest last
        private val targets = LinkedHashMap<String, ReplyTarget>()

        // the messages the watch is replying to: its key for each, and their first words (R1N)
        private val notes = object : LinkedHashMap<Long, R1Protocol.R1NNote>() {
            override fun removeEldestEntry(eldest: MutableMap.MutableEntry<Long, R1Protocol.R1NNote>?) = size > 16
        }

        private val CHAT_LABELS = mapOf(
            "com.whatsapp" to "WhatsApp",
            "com.whatsapp.w4b" to "WhatsApp Business",
            "com.discord" to "Discord",
            "org.telegram.messenger" to "Telegram",
            "org.thoughtcrime.securesms" to "Signal",
            "com.facebook.orca" to "Messenger",
            "com.instagram.android" to "Instagram",
            "com.google.android.apps.messaging" to "Messages",
            "com.snapchat.android" to "Snapchat",
            "com.slack" to "Slack",
            "com.viber.voip" to "Viber"
        )

        fun about(note: R1Protocol.R1NNote) {
            synchronized(targets) { notes[note.noteKey] = note }
        }

        /**
         * 1 sent, 0 this message isn't here any more, 2 it takes no reply. A reply whose chat isn't known for certain is
         * not sent: the wrong person must never get it.
         */
        fun sendReply(noteKey: Long, words: String): Int {
            val ctx = instance
            if (ctx == null) {
                PacketLogBus.log("REPLY", "Notification access is off")
                return 0
            }
            val target = synchronized(targets) {
                val note = notes[noteKey]
                if (note == null) null
                else targets.values.reversed().map { it to NoteMatch.score(note.title, note.text, it.title, it.text) }
                    .filter { it.second > 0 }.maxByOrNull { it.second }?.first
            }
            if (target == null) {
                PacketLogBus.log("REPLY", "The message isn't among the phone's notifications")
                return 0
            }
            return try {
                val fill = Intent()
                RemoteInput.addResultsToIntent(
                    arrayOf(target.input), fill, Bundle().apply { putCharSequence(target.input.resultKey, words) }
                )
                target.intent.send(ctx, 0, fill)
                PacketLogBus.log("REPLY", "Sent through ${label(target.pkg)}")
                1
            } catch (e: PendingIntent.CanceledException) {
                PacketLogBus.log("REPLY", "${label(target.pkg)} took its reply button back")
                2
            }
        }

        private fun label(pkg: String): String =
            CHAT_LABELS[pkg] ?: pkg.substringAfterLast('.').replaceFirstChar { it.uppercase(Locale.US) }
    }

    override fun onListenerConnected() {
        instance = this
        PacketLogBus.log("NOTIF", "Listener connected")
        runCatching { activeNotifications?.sortedBy { it.postTime }?.forEach { keep(it) } }
            .onFailure { PacketLogBus.log("NOTIF", "${it.javaClass.simpleName}: ${it.message}") }
        MediaBridge.attach(this, ComponentName(this, WatchNotificationListener::class.java))
    }

    override fun onListenerDisconnected() {
        MediaBridge.detach()
        instance = null
        PacketLogBus.log("NOTIF", "Listener disconnected")
        // (Android drops it now and then, after an update of the app for one, and never comes back on its own)
        runCatching { requestRebind(ComponentName(this, WatchNotificationListener::class.java)) }
    }

    override fun onDestroy() {
        MediaBridge.detach()
        instance = null
        super.onDestroy()
    }

    override fun onNotificationPosted(sbn: StatusBarNotification?) {
        // (another app's extras can be anything: a class we don't have makes reading them throw)
        runCatching { keep(sbn ?: return) }
            .onFailure { PacketLogBus.log("NOTIF", "Unreadable notification: ${it.javaClass.simpleName}") }
    }

    private fun isChat(pkg: String): Boolean {
        val low = pkg.lowercase(Locale.US)
        return pkg in CHAT_LABELS || listOf("whatsapp", "telegram", "discord", "messaging", "sms").any { it in low }
    }

    private fun keep(sbn: StatusBarNotification) {
        if (sbn.packageName == packageName) return
        val n = sbn.notification ?: return
        if (n.flags and Notification.FLAG_GROUP_SUMMARY != 0) return // ("5 messages from 2 chats": no chat to answer)
        val title = n.extras?.getCharSequence(Notification.EXTRA_TITLE)?.toString().orEmpty()
        val text = n.extras?.getCharSequence(Notification.EXTRA_TEXT)?.toString().orEmpty()
        if (title.isBlank() || text.isBlank()) return

        val action = n.actions?.firstOrNull { a -> a.actionIntent != null && a.remoteInputs?.any { it.allowFreeFormInput } == true }
        val input = action?.remoteInputs?.firstOrNull { it.allowFreeFormInput }
        if (action != null && input != null) {
            synchronized(targets) {
                targets.remove(sbn.key)
                targets[sbn.key] = ReplyTarget(sbn.packageName, title, text, action.actionIntent, input)
                while (targets.size > KEEP) targets.remove(targets.keys.first())
            }
        }
        if (input != null || isChat(sbn.packageName)) {
            PacketLogBus.upsertChatThread(
                ChatThread(
                    pkg = sbn.packageName,
                    appLabel = label(sbn.packageName),
                    title = EmojiCleaner.clean(title),
                    lastMessage = EmojiCleaner.clean(text),
                    timestampSec = sbn.postTime / 1000L,
                    canReply = input != null
                )
            )
        }
    }
}
