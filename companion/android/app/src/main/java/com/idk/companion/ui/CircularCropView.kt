package com.idk.companion.ui

import android.annotation.SuppressLint
import android.content.Context
import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Matrix
import android.graphics.Paint
import android.graphics.Path
import android.graphics.RectF
import android.util.AttributeSet
import android.view.MotionEvent
import android.view.ScaleGestureDetector
import android.view.View
import com.idk.companion.protocol.R1Protocol

/**
 * Interactive Circular Watch Crop Tool for R1W Wallpaper Studio:
 * drag to pan, pinch to zoom, live circular AMOLED bezel mask + subtle clock overlay,
 * exports cropped RGB565 bytes (default 116x116).
 */
class CircularCropView @JvmOverloads constructor(
    context: Context,
    attrs: AttributeSet? = null,
    defStyleAttr: Int = 0
) : View(context, attrs, defStyleAttr) {

    private var source: Bitmap? = null
    private val imgMatrix = Matrix()
    private val drawPaint = Paint(Paint.ANTI_ALIAS_FLAG or Paint.FILTER_BITMAP_FLAG)
    private val scrimPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Color.parseColor("#B0000000") }
    private val ringPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = Color.parseColor("#34A853")
        style = Paint.Style.STROKE
        strokeWidth = 4f
    }
    private val clockPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = Color.parseColor("#E6F2F5F7")
        textAlign = Paint.Align.CENTER
        textSize = 44f
        isFakeBoldText = true
    }
    private val clipPath = Path()
    private val outerRect = RectF()

    private var scaleFactor = 1f
    private var minScale = 1f
    private var lastX = 0f
    private var lastY = 0f
    private var isScaling = false

    private val scaleDetector = ScaleGestureDetector(context, object : ScaleGestureDetector.SimpleOnScaleGestureListener() {
        override fun onScaleBegin(detector: ScaleGestureDetector): Boolean {
            isScaling = true
            return true
        }

        override fun onScale(detector: ScaleGestureDetector): Boolean {
            val bmp = source ?: return false
            val factor = detector.scaleFactor
            val target = (scaleFactor * factor).coerceIn(minScale, minScale * 6f)
            val delta = target / scaleFactor
            scaleFactor = target
            imgMatrix.postScale(delta, delta, detector.focusX, detector.focusY)
            invalidate()
            return true
        }

        override fun onScaleEnd(detector: ScaleGestureDetector) {
            isScaling = false
        }
    })

    fun setBitmap(bmp: Bitmap) {
        source = bmp
        fitCenter()
        invalidate()
    }

    fun hasImage(): Boolean = source != null

    override fun onSizeChanged(w: Int, h: Int, oldw: Int, oldh: Int) {
        super.onSizeChanged(w, h, oldw, oldh)
        outerRect.set(0f, 0f, w.toFloat(), h.toFloat())
        if (source != null) fitCenter()
    }

    private fun fitCenter() {
        val bmp = source ?: return
        if (width <= 0 || height <= 0) return
        val diameter = minOf(width, height) * 0.84f
        val sx = diameter / bmp.width.toFloat()
        val sy = diameter / bmp.height.toFloat()
        minScale = maxOf(sx, sy)
        scaleFactor = minScale
        val dx = (width - bmp.width * scaleFactor) * 0.5f
        val dy = (height - bmp.height * scaleFactor) * 0.5f
        imgMatrix.reset()
        imgMatrix.postScale(scaleFactor, scaleFactor)
        imgMatrix.postTranslate(dx, dy)
    }

    @SuppressLint("ClickableViewAccessibility")
    override fun onTouchEvent(event: MotionEvent): Boolean {
        if (source == null) return false
        parent?.requestDisallowInterceptTouchEvent(true)
        scaleDetector.onTouchEvent(event)
        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                lastX = event.x
                lastY = event.y
            }
            MotionEvent.ACTION_MOVE -> {
                if (!isScaling && event.pointerCount == 1) {
                    imgMatrix.postTranslate(event.x - lastX, event.y - lastY)
                    lastX = event.x
                    lastY = event.y
                    invalidate()
                }
            }
            MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                parent?.requestDisallowInterceptTouchEvent(false)
            }
        }
        return true
    }

    override fun onDraw(canvas: Canvas) {
        super.onDraw(canvas)
        canvas.drawColor(Color.parseColor("#080E12"))
        val cx = width * 0.5f
        val cy = height * 0.5f
        val r = minOf(width, height) * 0.42f

        val bmp = source
        if (bmp != null) {
            canvas.drawBitmap(bmp, imgMatrix, drawPaint)
        }

        // Scrim outside circle
        clipPath.reset()
        clipPath.fillType = Path.FillType.EVEN_ODD
        clipPath.addRect(outerRect, Path.Direction.CW)
        clipPath.addCircle(cx, cy, r, Path.Direction.CW)
        canvas.drawPath(clipPath, scrimPaint)

        // Watch bezel ring + clock preview overlay
        canvas.drawCircle(cx, cy, r, ringPaint)
        clockPaint.textSize = r * 0.40f
        canvas.drawText("12:30", cx, cy + clockPaint.textSize * 0.32f, clockPaint)
        if (bmp == null) {
            clockPaint.textSize = r * 0.16f
            canvas.drawText("Pick a photo", cx, cy + r * 0.50f, clockPaint)
        }
    }

    /** Renders the visible circular watch region to size x size RGB565 LE bytes. */
    fun exportCroppedRgb565(size: Int = R1Protocol.WALL_MAX): ByteArray? {
        val bmp = source ?: return null
        if (width <= 0 || height <= 0) return null
        val cx = width * 0.5f
        val cy = height * 0.5f
        val r = minOf(width, height) * 0.42f
        val outBmp = Bitmap.createBitmap(size, size, Bitmap.Config.ARGB_8888)
        val c = Canvas(outBmp)
        c.drawColor(Color.BLACK)
        val m = Matrix(imgMatrix)
        val outScale = size.toFloat() / (r * 2f)
        m.postTranslate(-(cx - r), -(cy - r))
        m.postScale(outScale, outScale)
        c.drawBitmap(bmp, m, drawPaint)

        val pixels = IntArray(size * size)
        outBmp.getPixels(pixels, 0, size, 0, 0, size, size)
        outBmp.recycle()
        return R1Protocol.encodeRgb565(pixels)
    }
}
