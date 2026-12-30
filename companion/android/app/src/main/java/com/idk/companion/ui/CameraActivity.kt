package com.idk.companion.ui

import android.Manifest
import android.app.NotificationManager
import android.content.ContentValues
import android.content.pm.PackageManager
import android.os.Build
import android.os.Bundle
import android.os.SystemClock
import android.provider.MediaStore
import android.view.Gravity
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
import android.view.ViewGroup.LayoutParams.WRAP_CONTENT
import android.view.WindowManager
import android.widget.FrameLayout
import android.widget.TextView
import androidx.activity.result.contract.ActivityResultContracts
import androidx.appcompat.app.AppCompatActivity
import androidx.camera.core.CameraSelector
import androidx.camera.core.ImageAnalysis
import androidx.camera.core.ImageCapture
import androidx.camera.core.ImageCaptureException
import androidx.camera.core.ImageProxy
import androidx.camera.core.Preview
import androidx.camera.lifecycle.ProcessCameraProvider
import androidx.camera.view.PreviewView
import androidx.core.content.ContextCompat
import androidx.lifecycle.lifecycleScope
import com.idk.companion.R
import com.idk.companion.protocol.CameraPicture
import com.idk.companion.protocol.PacketLogBus
import com.idk.companion.protocol.R1Protocol
import com.idk.companion.service.BleWatchService
import com.idk.companion.service.CameraBridge
import kotlinx.coroutines.Job
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import kotlinx.coroutines.runBlocking
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.concurrent.Executors

/**
 * The phone's camera while the watch looks through it: opened by the watch, closed when it stops looking. Photos go to
 * the phone's gallery; nothing of what the camera sees leaves the phone but the small picture the watch shows.
 */
class CameraActivity : AppCompatActivity() {
    private lateinit var preview: PreviewView
    private lateinit var said: TextView
    private val eye = Executors.newSingleThreadExecutor()
    private val picture = CameraPicture() // (the eye's thread)
    @Volatile private var fresh = true
    @Volatile private var front = false
    private var provider: ProcessCameraProvider? = null
    private var capture: ImageCapture? = null
    private var counting: Job? = null
    private var failed = false
    private var hiddenAt = 0L // (over a lock screen Android hides it for a moment while it opens)

    private val asked = registerForActivityResult(ActivityResultContracts.RequestMultiplePermissions()) {
        if (needed().isEmpty()) start() else fail(1)
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O_MR1) {
            setShowWhenLocked(true)
            setTurnScreenOn(true)
        }
        preview = PreviewView(this)
        said = TextView(this).apply {
            text = getString(R.string.camera_watching)
            setTextColor(ContextCompat.getColor(this@CameraActivity, R.color.text_primary))
            textSize = 16f
            gravity = Gravity.CENTER
            setPadding(32, 32, 32, 96)
        }
        setContentView(FrameLayout(this).apply {
            addView(preview, FrameLayout.LayoutParams(MATCH_PARENT, MATCH_PARENT))
            addView(said, FrameLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT, Gravity.BOTTOM))
        })
        front = savedInstanceState?.getBoolean("front") ?: false
        CameraBridge.screen = this
        getSystemService(NotificationManager::class.java).cancel(BleWatchService.CAMERA_NOTIF_ID)
        val missing = needed()
        if (missing.isEmpty()) start()
        else {
            tell(R1Protocol.CAM_TOUCH)
            asked.launch(missing.toTypedArray())
        }
        lifecycleScope.launch {
            while (CameraBridge.watching() && (hiddenAt == 0L || SystemClock.elapsedRealtime() - hiddenAt < HIDDEN_MS)) delay(1_000)
            finish()
        }
    }

    override fun onStart() { super.onStart(); hiddenAt = 0L }
    override fun onStop() { hiddenAt = SystemClock.elapsedRealtime(); super.onStop() }

    override fun onSaveInstanceState(outState: Bundle) {
        super.onSaveInstanceState(outState)
        outState.putBoolean("front", front)
    }

    override fun onDestroy() {
        if (CameraBridge.screen === this) CameraBridge.screen = null
        if (isFinishing && !failed && CameraBridge.watching()) tell(R1Protocol.CAM_FAILED) // closed here, on the phone
        super.onDestroy()
        eye.shutdown()
    }

    private fun needed(): List<String> = buildList {
        add(Manifest.permission.CAMERA)
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.Q) add(Manifest.permission.WRITE_EXTERNAL_STORAGE)
    }.filter { ContextCompat.checkSelfPermission(this, it) != PackageManager.PERMISSION_GRANTED }

    private fun tell(state: Int, value: Int = 0) {
        val svc = BleWatchService.instance ?: return
        val m = R1Protocol.buildR1CState(state, value, front)
        svc.later { svc.sendR1(m) }
    }

    /** value: 1 the camera isn't allowed. */
    private fun fail(value: Int) {
        failed = true
        tell(R1Protocol.CAM_FAILED, value)
        finish()
    }

    /** The watch opened its camera again while this was still up. */
    fun watchCame() {
        fresh = true
        if (capture != null) tell(R1Protocol.CAM_READY)
    }

    private fun start() {
        val soon = ProcessCameraProvider.getInstance(this)
        soon.addListener({
            provider = runCatching { soon.get() }.getOrNull()
            if (!isDestroyed) bind()
        }, ContextCompat.getMainExecutor(this))
    }

    private fun bind() {
        val p = provider ?: return fail(0)
        val which = if (front) CameraSelector.DEFAULT_FRONT_CAMERA else CameraSelector.DEFAULT_BACK_CAMERA
        val seen = Preview.Builder().build().also { it.setSurfaceProvider(preview.surfaceProvider) }
        val photo = ImageCapture.Builder().setCaptureMode(ImageCapture.CAPTURE_MODE_MINIMIZE_LATENCY).build()
        val eyes = ImageAnalysis.Builder()
            .setBackpressureStrategy(ImageAnalysis.STRATEGY_KEEP_ONLY_LATEST)
            .setOutputImageFormat(ImageAnalysis.OUTPUT_IMAGE_FORMAT_RGBA_8888)
            .build()
        eyes.setAnalyzer(eye) { image -> look(image) }
        try {
            p.unbindAll()
            p.bindToLifecycle(this, which, seen, photo, eyes)
        } catch (e: IllegalArgumentException) { // no such camera on this phone
            PacketLogBus.log("CAMERA", "${e.message}")
            return fail(0)
        } catch (e: IllegalStateException) {
            PacketLogBus.log("CAMERA", "${e.message}")
            return fail(0)
        }
        capture = photo
        fresh = true
        tell(R1Protocol.CAM_READY)
    }

    fun flip() {
        val p = provider ?: return
        val other = if (front) CameraSelector.DEFAULT_BACK_CAMERA else CameraSelector.DEFAULT_FRONT_CAMERA
        if (counting?.isActive == true || !runCatching { p.hasCamera(other) }.getOrDefault(false)) return
        front = !front
        bind()
    }

    /** A photo after so many seconds. */
    fun shoot(wait: Int) {
        if (counting?.isActive == true) return
        counting = lifecycleScope.launch {
            for (left in wait.coerceIn(0, 10) downTo 1) {
                said.text = left.toString()
                tell(R1Protocol.CAM_COUNTING, left)
                delay(1_000)
            }
            take()
        }
    }

    private fun take() {
        val photo = capture ?: return
        val values = ContentValues().apply {
            put(MediaStore.MediaColumns.DISPLAY_NAME, "IMG_" + SimpleDateFormat("yyyyMMdd_HHmmss", Locale.US).format(Date()))
            put(MediaStore.MediaColumns.MIME_TYPE, "image/jpeg")
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) put(MediaStore.MediaColumns.RELATIVE_PATH, "DCIM/Camera")
        }
        val to = ImageCapture.OutputFileOptions.Builder(contentResolver, MediaStore.Images.Media.EXTERNAL_CONTENT_URI, values).build()
        photo.takePicture(to, ContextCompat.getMainExecutor(this), object : ImageCapture.OnImageSavedCallback {
            override fun onImageSaved(output: ImageCapture.OutputFileResults) {
                said.text = getString(R.string.camera_saved)
                tell(R1Protocol.CAM_TAKEN)
                lifecycleScope.launch {
                    delay(900)
                    said.text = getString(R.string.camera_watching)
                    tell(R1Protocol.CAM_READY)
                }
            }

            override fun onError(e: ImageCaptureException) {
                PacketLogBus.log("CAMERA", "No photo: ${e.message}")
                fail(0)
            }
        })
    }

    /** One picture to the watch; the next one the camera gives waits until the watch has this. */
    private fun look(image: ImageProxy) {
        val px = image.use {
            val p = it.planes[0]
            CameraPicture.square(p.buffer, it.width, it.height, p.rowStride, it.imageInfo.rotationDegrees, front)
        }
        val svc = BleWatchService.instance ?: return
        if (fresh) { fresh = false; picture.forget() }
        runBlocking {
            for (m in picture.messages(px)) if (!svc.sendR1(m)) { picture.forget(); break }
        }
    }

    private companion object { const val HIDDEN_MS = 5_000L }
}
