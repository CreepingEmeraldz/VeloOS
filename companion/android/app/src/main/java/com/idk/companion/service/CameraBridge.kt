package com.idk.companion.service

import android.content.Intent
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import com.idk.companion.protocol.R1Protocol
import com.idk.companion.ui.CameraActivity

/** The watch as the phone camera's shutter (R1C): what it presses goes to CameraActivity, which is open only for it. */
object CameraBridge {
    private const val OPEN = 1
    private const val SHOOT = 2
    private const val FLIP = 3
    private const val CLOSE = 4
    private const val GONE_MS = 13_000L // the watch says it still looks every 4 s

    private val main = Handler(Looper.getMainLooper())
    @Volatile private var heardAt = 0L

    /** The camera's screen, on the main thread; it says when it comes and goes. */
    var screen: CameraActivity? = null

    fun watching(): Boolean = SystemClock.elapsedRealtime() - heardAt < GONE_MS

    suspend fun command(svc: BleWatchService, cmd: Int, arg: Int) {
        heardAt = if (cmd == CLOSE) 0L else SystemClock.elapsedRealtime()
        when (cmd) {
            OPEN -> {
                svc.hurry(30_000L)
                val intent = Intent(svc, CameraActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_SINGLE_TOP)
                val shown = screen != null || svc.showOnPhone(intent, BleWatchService.CAMERA_NOTIF_ID, "Camera", "The watch wants the camera: tap to open it")
                if (screen != null) main.post { screen?.watchCame() }
                else if (!shown) svc.sendR1(R1Protocol.buildR1CState(R1Protocol.CAM_TOUCH, 0, false))
            }
            SHOOT -> main.post { screen?.shoot(arg) }
            FLIP -> main.post { screen?.flip() }
            CLOSE -> main.post { screen?.finish() }
            else -> svc.hurry(8_000L) // still looking
        }
    }
}
