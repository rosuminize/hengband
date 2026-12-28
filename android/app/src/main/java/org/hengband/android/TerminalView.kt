package org.hengband.android

import android.content.Context
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.Typeface
import android.text.InputType
import android.util.AttributeSet
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.View
import android.view.inputmethod.BaseInputConnection
import android.view.inputmethod.EditorInfo
import android.view.inputmethod.InputConnection
import kotlin.math.abs
import kotlin.math.atan2
import kotlin.math.floor
import kotlin.math.hypot
import kotlin.math.max
import kotlin.math.min

class TerminalView @JvmOverloads constructor(
    context: Context,
    attrs: AttributeSet? = null
) : View(context, attrs) {

    var activeTermIndex: Int = 0
        set(value) {
            val clamped = value.coerceIn(0, 3)
            if (field != clamped) {
                field = clamped
                lastRevision = -1L
                postInvalidate()
            }
        }

    var onDirectionInput: ((Char) -> Unit)? = null
    var onTapAction: (() -> Unit)? = null

    private val textPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        typeface = Typeface.MONOSPACE
        textAlign = Paint.Align.LEFT
        color = Color.WHITE
    }

    private val cursorPaint = Paint().apply {
        color = Color.argb(180, 255, 230, 80)
        style = Paint.Style.STROKE
        strokeWidth = 2.5f
    }

    private val cursorFillPaint = Paint().apply {
        color = Color.argb(60, 255, 230, 80)
        style = Paint.Style.FILL
    }

    private val termInfo = IntArray(7)
    private var cellBuffer = IntArray(80 * 24)
    private var colorBuffer = IntArray(80 * 24)
    private val charBuf = CharArray(2)

    private var termCols = 80
    private var termRows = 24
    private var cursorX = 0
    private var cursorY = 0
    private var cursorVisible = false
    private var lastRevision = -1L

    private var zoomScale = 1.0f
    private var cellWidth = 10f
    private var cellHeight = 20f
    private var textBaselineOffset = 15f
    private var drawOffsetX = 0f
    private var drawOffsetY = 0f

    private var lastRequestedCols = 80
    private var lastRequestedRows = 24

    // タッチジェスチャー追跡
    private var touchDownX = 0f
    private var touchDownY = 0f
    private var touchMoved = false
    private var swipeTriggered = false

    init {
        isFocusable = true
        isFocusableInTouchMode = true
        setBackgroundColor(Color.BLACK)
    }

    fun adjustZoom(delta: Float) {
        zoomScale = (zoomScale + delta).coerceIn(0.75f, 2.8f)
        recomputeLayoutAndRequestResize()
        invalidate()
    }

    fun resetZoom() {
        zoomScale = 1.0f
        recomputeLayoutAndRequestResize()
        invalidate()
    }

    fun getCurrentGridSize(): Pair<Int, Int> {
        return Pair(lastRequestedCols, lastRequestedRows)
    }

    @Volatile
    var renderSuppressed: Boolean = false
        set(value) {
            if (field != value) {
                field = value
                if (!value) {
                    lastRevision = -1L
                    postInvalidateOnAnimation()
                }
            }
        }

    fun notifyNativeFrameUpdated(termIndex: Int) {
        if (!renderSuppressed && termIndex == activeTermIndex) {
            postInvalidateOnAnimation()
        }
    }

    override fun onSizeChanged(w: Int, h: Int, oldw: Int, oldh: Int) {
        super.onSizeChanged(w, h, oldw, oldh)
        recomputeLayoutAndRequestResize()
    }

    private fun recomputeLayoutAndRequestResize() {
        val w = width.toFloat()
        val h = height.toFloat()
        if (w <= 0f || h <= 0f) {
            return
        }

        // 基本は 80x24 が確実に収まるセルサイズを算出
        val baseCellW = w / 80f
        val baseCellH = h / 24f

        // 等幅文字の理想アスペクト比 (幅:高さ ≒ 1:2) を基準に、画面を最大限活かす
        val fitCellH = min(baseCellH, baseCellW * 2.15f)
        val fitCellW = min(baseCellW, fitCellH * 0.56f)

        val targetCellW = max(6f, fitCellW * zoomScale)
        val targetCellH = max(12f, fitCellH * zoomScale)

        val desiredCols = if (zoomScale <= 1.01f) {
            floor(w / targetCellW).toInt().coerceIn(80, 140)
        } else {
            80
        }
        val desiredRows = if (zoomScale <= 1.01f) {
            floor(h / targetCellH).toInt().coerceIn(24, 34)
        } else {
            24
        }

        if (activeTermIndex == 0 && (desiredCols != lastRequestedCols || desiredRows != lastRequestedRows)) {
            lastRequestedCols = desiredCols
            lastRequestedRows = desiredRows
            if (NativeBridge.nativeGetState() == NativeBridge.STATE_RUNNING) {
                NativeBridge.nativeRequestResize(0, desiredCols, desiredRows)
            }
        }

        updateFontMetricsForGrid(termCols, termRows)
    }

    private fun updateFontMetricsForGrid(cols: Int, rows: Int) {
        val w = width.toFloat()
        val h = height.toFloat()
        if (w <= 0f || h <= 0f || cols <= 0 || rows <= 0) {
            return
        }

        val maxCellW = w / cols.toFloat()
        val maxCellH = h / rows.toFloat()

        // ズーム時は拡大し、通常時は画面ぴったりに収める
        if (zoomScale <= 1.01f) {
            cellHeight = min(maxCellH, maxCellW * 2.15f)
            cellWidth = min(maxCellW, cellHeight * 0.55f)
        } else {
            cellWidth = maxCellW * zoomScale
            cellHeight = min(maxCellH * zoomScale, cellWidth * 2.1f)
        }

        // フォントサイズをセル高さに合わせて設定
        textPaint.textScaleX = 1.0f
        textPaint.textSize = cellHeight * 0.86f
        val measuredAsciiW = textPaint.measureText("M")
        if (measuredAsciiW > cellWidth * 0.96f && measuredAsciiW > 0f) {
            textPaint.textSize *= (cellWidth * 0.96f / measuredAsciiW)
        }

        val fm = textPaint.fontMetrics
        val fontHeight = fm.descent - fm.ascent
        textBaselineOffset = (cellHeight - fontHeight) * 0.5f - fm.ascent

        computeDrawOffsets()
    }

    private fun computeDrawOffsets() {
        val w = width.toFloat()
        val h = height.toFloat()
        if (w <= 0f || h <= 0f || termCols <= 0 || termRows <= 0) {
            return
        }

        val totalGridW = cellWidth * termCols
        val totalGridH = cellHeight * termRows

        // 横方向のオフセット: 収まれば中央寄せ、拡大時はカーソル(@)へ自動追従
        drawOffsetX = if (totalGridW <= w) {
            (w - totalGridW) * 0.5f
        } else if (cursorVisible && cursorX in 0 until termCols) {
            if (cursorY == 0) {
                // メッセージ行入力/確認時は先頭から読めるようにしつつカーソルが画面内に入るよう調整
                val cursorRight = (cursorX + 2) * cellWidth
                if (cursorRight <= w) 0f else (w - cursorRight).coerceIn(w - totalGridW, 0f)
            } else {
                val targetX = w * 0.5f - (cursorX + 0.5f) * cellWidth
                targetX.coerceIn(w - totalGridW, 0f)
            }
        } else {
            0f
        }

        // 縦方向のオフセット: 収まれば中央寄せ、拡大時はカーソル(@)へ自動追従
        drawOffsetY = if (totalGridH <= h) {
            (h - totalGridH) * 0.5f
        } else if (cursorVisible && cursorY in 0 until termRows) {
            if (cursorY == 0) {
                0f
            } else {
                val targetY = h * 0.5f - (cursorY + 0.5f) * cellHeight
                targetY.coerceIn(h - totalGridH, 0f)
            }
        } else {
            0f
        }
    }

    private fun pullSnapshot(): Boolean {
        if (!NativeBridge.nativeGetTermInfo(activeTermIndex, termInfo)) {
            return false
        }

        val cols = termInfo[0]
        val rows = termInfo[1]
        if (cols <= 0 || rows <= 0) {
            return false
        }

        val revision = (termInfo[5].toLong() and 0xFFFFFFFFL) or (termInfo[6].toLong() shl 32)
        val total = cols * rows
        if (cellBuffer.size < total) {
            cellBuffer = IntArray(total)
            colorBuffer = IntArray(total)
        }

        val sizeChanged = (cols != termCols || rows != termRows)
        if (revision != lastRevision || sizeChanged) {
            if (!NativeBridge.nativeCopyTermBuffer(activeTermIndex, cellBuffer, colorBuffer)) {
                return false
            }
            termCols = cols
            termRows = rows
            cursorX = termInfo[2]
            cursorY = termInfo[3]
            cursorVisible = termInfo[4] != 0
            lastRevision = revision
            if (sizeChanged) {
                updateFontMetricsForGrid(termCols, termRows)
            }
        }
        return true
    }

    override fun onDraw(canvas: Canvas) {
        super.onDraw(canvas)
        canvas.drawColor(Color.BLACK)
        if (renderSuppressed) {
            return
        }

        if (!pullSnapshot()) {
            textPaint.color = Color.LTGRAY
            textPaint.textSize = 36f
            canvas.drawText("変愚蛮怒を起動しています...", 32f, 80f, textPaint)
            return
        }

        computeDrawOffsets()

        val viewW = width.toFloat()
        val viewH = height.toFloat()
        val cols = termCols
        val rows = termRows
        val cw = cellWidth
        val ch = cellHeight
        val ox = drawOffsetX
        val oy = drawOffsetY
        val baseline = textBaselineOffset
        val baseTextSize = textPaint.textSize

        for (y in 0 until rows) {
            val topY = oy + y * ch
            if (topY + ch < 0f || topY > viewH) {
                continue
            }
            val rowOffset = y * cols
            val py = topY + baseline
            for (x in 0 until cols) {
                val raw = cellBuffer[rowOffset + x]
                if (raw == NativeBridge.CELL_WIDE_TRAIL) {
                    continue
                }

                val isWide = (raw and NativeBridge.CELL_WIDE_FLAG) != 0
                val cp = raw and NativeBridge.CELL_WIDE_FLAG.inv()
                if (cp == 0x20 || cp <= 0) {
                    continue
                }

                val px = ox + x * cw
                val drawW = if (isWide) cw * 2.0f else cw
                if (px + drawW < 0f || px > viewW) {
                    continue
                }

                textPaint.color = colorBuffer[rowOffset + x]

                val count = Character.toChars(cp, charBuf, 0)
                if (isWide) {
                    val targetW = cw * 2.0f
                    val measured = textPaint.measureText(charBuf, 0, count)
                    if (measured > targetW * 0.98f && measured > 0f) {
                        textPaint.textScaleX = (targetW * 0.98f) / measured
                        canvas.drawText(charBuf, 0, count, px, py, textPaint)
                        textPaint.textScaleX = 1.0f
                    } else {
                        val centerPad = (targetW - measured) * 0.5f
                        canvas.drawText(charBuf, 0, count, px + centerPad, py, textPaint)
                    }
                } else {
                    textPaint.textSize = baseTextSize
                    canvas.drawText(charBuf, 0, count, px, py, textPaint)
                }
            }
        }

        if (cursorVisible && cursorX in 0 until cols && cursorY in 0 until rows) {
            val left = ox + cursorX * cw
            val top = oy + cursorY * ch
            val right = left + cw
            val bottom = top + ch
            canvas.drawRect(left, top, right, bottom, cursorFillPaint)
            canvas.drawRect(left, top, right, bottom, cursorPaint)
        }
    }

    override fun onTouchEvent(event: MotionEvent): Boolean {
        val swipeThreshold = max(36f, resources.displayMetrics.density * 28f)
        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                requestFocus()
                touchDownX = event.x
                touchDownY = event.y
                touchMoved = false
                swipeTriggered = false
                return true
            }

            MotionEvent.ACTION_MOVE -> {
                val dx = event.x - touchDownX
                val dy = event.y - touchDownY
                if (hypot(dx.toDouble(), dy.toDouble()) > swipeThreshold) {
                    touchMoved = true
                    if (!swipeTriggered) {
                        swipeTriggered = true
                        val dir = angleToDirectionKey(dx, dy)
                        onDirectionInput?.invoke(dir)
                    }
                }
                return true
            }

            MotionEvent.ACTION_UP -> {
                if (!touchMoved && !swipeTriggered) {
                    onTapAction?.invoke()
                }
                return true
            }
        }
        return super.onTouchEvent(event)
    }

    private fun angleToDirectionKey(dx: Float, dy: Float): Char {
        // 画面座標は Y 下向きが正
        val angleDeg = Math.toDegrees(atan2(dy.toDouble(), dx.toDouble()))
        // 8方向 (45度刻み)
        return when {
            angleDeg >= -22.5 && angleDeg < 22.5 -> '6'      // 右
            angleDeg >= 22.5 && angleDeg < 67.5 -> '3'       // 右下
            angleDeg >= 67.5 && angleDeg < 112.5 -> '2'      // 下
            angleDeg >= 112.5 && angleDeg < 157.5 -> '1'     // 左下
            angleDeg >= 157.5 || angleDeg < -157.5 -> '4'    // 左
            angleDeg >= -157.5 && angleDeg < -112.5 -> '7'   // 左上
            angleDeg >= -112.5 && angleDeg < -67.5 -> '8'    // 上
            else -> '9'                                      // 右上
        }
    }

    override fun onCheckIsTextEditor(): Boolean = true

    override fun onCreateInputConnection(outAttrs: EditorInfo): InputConnection {
        outAttrs.inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS
        outAttrs.imeOptions = EditorInfo.IME_FLAG_NO_FULLSCREEN or EditorInfo.IME_ACTION_NONE
        return object : BaseInputConnection(this, false) {
            override fun commitText(text: CharSequence?, newCursorPosition: Int): Boolean {
                val s = text?.toString() ?: return true
                if (s.isNotEmpty()) {
                    val normalized = s.replace("\n", "\r")
                    NativeBridge.nativePushText(normalized)
                }
                return true
            }

            override fun deleteSurroundingText(beforeLength: Int, afterLength: Int): Boolean {
                val count = max(1, beforeLength)
                repeat(count) {
                    NativeBridge.nativePushKey(NativeBridge.KEY_BACKSPACE)
                }
                return true
            }

            override fun sendKeyEvent(event: KeyEvent): Boolean {
                if (event.action == KeyEvent.ACTION_DOWN) {
                    if (handleKeyDown(event.keyCode, event)) {
                        return true
                    }
                }
                return super.sendKeyEvent(event)
            }
        }
    }

    override fun onKeyDown(keyCode: Int, event: KeyEvent): Boolean {
        if (handleKeyDown(keyCode, event)) {
            return true
        }
        return super.onKeyDown(keyCode, event)
    }

    fun handleKeyDown(keyCode: Int, event: KeyEvent): Boolean {
        when (keyCode) {
            KeyEvent.KEYCODE_ENTER, KeyEvent.KEYCODE_NUMPAD_ENTER -> {
                NativeBridge.nativePushKey(NativeBridge.KEY_ENTER)
                return true
            }
            KeyEvent.KEYCODE_ESCAPE -> {
                NativeBridge.nativePushKey(NativeBridge.KEY_ESC)
                return true
            }
            KeyEvent.KEYCODE_DEL -> {
                NativeBridge.nativePushKey(NativeBridge.KEY_BACKSPACE)
                return true
            }
            KeyEvent.KEYCODE_TAB -> {
                NativeBridge.nativePushKey(NativeBridge.KEY_TAB)
                return true
            }
            KeyEvent.KEYCODE_SPACE -> {
                NativeBridge.nativePushKey(NativeBridge.KEY_SPACE)
                return true
            }
            KeyEvent.KEYCODE_DPAD_UP -> {
                onDirectionInput?.invoke('8') ?: NativeBridge.nativePushKey('8'.code)
                return true
            }
            KeyEvent.KEYCODE_DPAD_DOWN -> {
                onDirectionInput?.invoke('2') ?: NativeBridge.nativePushKey('2'.code)
                return true
            }
            KeyEvent.KEYCODE_DPAD_LEFT -> {
                onDirectionInput?.invoke('4') ?: NativeBridge.nativePushKey('4'.code)
                return true
            }
            KeyEvent.KEYCODE_DPAD_RIGHT -> {
                onDirectionInput?.invoke('6') ?: NativeBridge.nativePushKey('6'.code)
                return true
            }
            KeyEvent.KEYCODE_DPAD_CENTER -> {
                NativeBridge.nativePushKey(NativeBridge.KEY_ENTER)
                return true
            }
        }

        if (event.isCtrlPressed) {
            val baseChar = event.getUnicodeChar(0)
            if (baseChar in 'a'.code..'z'.code) {
                NativeBridge.nativePushKey(baseChar - 'a'.code + 1)
                return true
            }
            if (baseChar in 'A'.code..'Z'.code) {
                NativeBridge.nativePushKey(baseChar - 'A'.code + 1)
                return true
            }
        }

        val unicodeChar = event.unicodeChar
        if (unicodeChar > 0 && abs(unicodeChar) < 0x110000) {
            val str = String(Character.toChars(unicodeChar))
            NativeBridge.nativePushText(str)
            return true
        }

        return false
    }
}
