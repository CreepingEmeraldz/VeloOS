package com.idk.companion.service

import android.app.NotificationManager
import android.app.PendingIntent
import android.content.Context
import android.content.Intent
import android.media.AudioAttributes
import android.media.AudioManager
import android.media.MediaPlayer
import android.media.RingtoneManager
import androidx.core.app.NotificationCompat
import com.idk.companion.protocol.PacketLogBus
import com.idk.companion.protocol.R1Protocol
import com.idk.companion.ui.MainActivity
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Job
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch

/** The watch's SOS (a hard fall, or asked for): the phone calls the number the user set, and rings where it can't. */
class SosAlarm(private val svc: BleWatchService, private val scope: CoroutineScope) {
    companion object {
        const val ACTION_STOP = "com.idk.companion.ACTION_STOP_SOS_ALARM"
        private const val NOTIF_ID = 1005
        private const val RING_S = 90
        private const val SAME_MS = 15_000L // the watch repeats an SOS every 3 s until it is answered

        // the answers to the watch (core/companion.h cp_sos_how_t)
        const val CALLS = 1
        const val ALARM = 2
        const val DIALLED = 3

        fun number(ctx: Context): String = DialerBridge.clean(prefs(ctx).getString(BleWatchService.KEY_SOS_NUMBER, "").orEmpty())
        fun autoCall(ctx: Context): Boolean = prefs(ctx).getBoolean(BleWatchService.KEY_SOS_AUTO_CALL, true)
        fun testMode(ctx: Context): Boolean = prefs(ctx).getBoolean(BleWatchService.KEY_SOS_DRY_RUN, false)
        private fun prefs(ctx: Context) = ctx.getSharedPreferences(BleWatchService.PREFS_NAME, Context.MODE_PRIVATE)
    }

    private var lastId = -1
    private var lastAt = 0L
    private var answer = 0
    private var player: MediaPlayer? = null
    private var stopJob: Job? = null

    /** What to tell the watch. The same SOS again gets the same answer and no second call. */
    fun handle(sos: R1Protocol.R1FSos, now: Long): Int {
        val again = sos.id == lastId && now - lastAt < SAME_MS
        lastId = sos.id
        lastAt = now
        if (again) return answer
        val number = number(svc)
        val call = number.isNotEmpty() && autoCall(svc) && !testMode(svc)
        answer = if (!call) ALARM else when (DialerBridge.placeCall(svc, number)) {
            DialerBridge.CALLING -> CALLS
            DialerBridge.SHOWN -> DIALLED
            else -> ALARM
        }
        PacketLogBus.log("SOS", "${if (sos.isFall) "Fall" else "Asked for"}: answer $answer (number set: ${number.isNotEmpty()}, test: ${testMode(svc)})")
        notify(sos.isFall, number)
        if (answer != CALLS) ring()
        return answer
    }

    @Synchronized
    fun stop() {
        stopJob?.cancel()
        player?.let { p ->
            runCatching { p.stop() }
            p.release()
        }
        player = null
    }

    @Synchronized
    private fun ring() {
        stop()
        val sound = RingtoneManager.getDefaultUri(RingtoneManager.TYPE_ALARM)
            ?: RingtoneManager.getDefaultUri(RingtoneManager.TYPE_RINGTONE) ?: return
        val p = MediaPlayer()
        try {
            p.setAudioAttributes(
                AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_ALARM)
                    .setContentType(AudioAttributes.CONTENT_TYPE_SONIFICATION).build()
            )
            p.setDataSource(svc, sound)
            p.isLooping = true
            p.prepare()
            p.start()
            player = p
        } catch (e: Exception) {
            p.release()
            PacketLogBus.log("SOS", "The alarm didn't play: ${e.javaClass.simpleName}")
            return
        }
        stopJob = scope.launch {
            val audio = svc.getSystemService(AudioManager::class.java)
            for (s in 1..RING_S) {
                delay(1_000L)
                if (audio?.mode == AudioManager.MODE_IN_CALL) break // someone called: quiet, to be heard
            }
            stop()
        }
    }

    private fun notify(fall: Boolean, number: String) {
        val flags = PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE
        val open = PendingIntent.getActivity(
            svc, NOTIF_ID,
            if (number.isNotEmpty()) DialerBridge.dialIntent(number)
            else Intent(svc, MainActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK),
            flags
        )
        val stop = PendingIntent.getService(
            svc, NOTIF_ID, Intent(svc, BleWatchService::class.java).setAction(ACTION_STOP), flags
        )
        val b = NotificationCompat.Builder(svc, BleWatchService.CH_URGENT_ID)
            .setSmallIcon(android.R.drawable.ic_dialog_alert)
            .setContentTitle(if (fall) "Hard fall detected by your watch" else "SOS from your watch")
            .setContentText(
                when {
                    answer == CALLS -> "Calling $number"
                    number.isEmpty() -> "Set an emergency number in IDK Companion, System tab"
                    else -> "Tap to call $number"
                }
            )
            .setPriority(NotificationCompat.PRIORITY_MAX)
            .setCategory(NotificationCompat.CATEGORY_ALARM)
            .setVisibility(NotificationCompat.VISIBILITY_PUBLIC)
            .setContentIntent(open)
            .setDeleteIntent(stop)
        if (answer != CALLS) {
            // (over the lock screen; when a call is on its way the phone's own call screen comes instead)
            b.setFullScreenIntent(open, true).addAction(0, "Stop alarm", stop)
        }
        svc.getSystemService(NotificationManager::class.java).notify(NOTIF_ID, b.build())
    }
}
