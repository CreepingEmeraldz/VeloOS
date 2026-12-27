package com.idk.companion.service

import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import androidx.core.content.ContextCompat
import com.idk.companion.protocol.PacketLogBus

/**
 * Restarts BleWatchService automatically after reboot or app update when Auto-reconnect is enabled.
 */
class BootReceiver : BroadcastReceiver() {
    override fun onReceive(context: Context, intent: Intent?) {
        val action = intent?.action ?: return
        if (action != Intent.ACTION_BOOT_COMPLETED && action != Intent.ACTION_MY_PACKAGE_REPLACED) return
        val prefs = context.getSharedPreferences(BleWatchService.PREFS_NAME, Context.MODE_PRIVATE)
        if (!prefs.getBoolean(BleWatchService.KEY_AUTO_RECONNECT, true)) return
        runCatching {
            val svc = Intent(context, BleWatchService::class.java).apply {
                this.action = BleWatchService.ACTION_CONNECT
            }
            ContextCompat.startForegroundService(context, svc)
            PacketLogBus.log("BOOT", "Started BleWatchService on $action")
        }.onFailure {
            PacketLogBus.log("BOOT", "Auto-start deferred: ${it.message}")
        }
    }
}
