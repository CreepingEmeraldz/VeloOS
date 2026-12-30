package com.idk.companion

import android.app.Application
import android.content.Context
import com.idk.companion.protocol.PacketLogBus
import kotlinx.coroutines.flow.MutableStateFlow
import java.io.File
import java.util.Date

/** Keeps the last crash on the phone (nothing is sent anywhere), and shows it on the first page at the next start. */
class App : Application() {
    override fun onCreate() {
        super.onCreate()
        val file = crashFile(this)
        runCatching {
            if (file.exists()) {
                crash.value = file.readText().take(12_000)
                file.readLines().take(14).forEach { PacketLogBus.log("CRASH", it.trim()) }
            }
        }
        val before = Thread.getDefaultUncaughtExceptionHandler()
        Thread.setDefaultUncaughtExceptionHandler { thread, e ->
            runCatching { file.writeText("${Date()} on ${thread.name}\n${e.stackTraceToString()}") }
            before?.uncaughtException(thread, e)
        }
    }

    companion object {
        val crash = MutableStateFlow<String?>(null)
        private fun crashFile(ctx: Context) = File(ctx.filesDir, "last_crash.txt")

        fun forgetCrash(ctx: Context) {
            crash.value = null
            runCatching { crashFile(ctx).delete() }
        }
    }
}
