package org.hengband.android

import android.app.Activity
import android.app.AlertDialog
import android.content.Context
import android.content.Intent
import android.content.res.Configuration
import android.graphics.Color
import android.graphics.Rect
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.os.Process
import android.os.SystemClock
import android.view.Gravity
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.View
import android.view.WindowInsets
import android.view.WindowInsetsController
import android.view.WindowManager
import android.view.inputmethod.InputMethodManager
import android.widget.Button
import android.widget.EditText
import android.widget.FrameLayout
import android.widget.HorizontalScrollView
import android.widget.LinearLayout
import android.widget.TextView
import android.widget.Toast
import java.io.File
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.concurrent.Executors

class MainActivity : Activity(), NativeBridge.Callback {

    private lateinit var terminalView: TerminalView
    private lateinit var statusOverlay: TextView
    private lateinit var autoBannerView: TextView
    private lateinit var stealthOverlay: FrameLayout
    private lateinit var stealthHintText: TextView
    private lateinit var quickBarScroll: HorizontalScrollView
    private lateinit var quickBarRow: LinearLayout
    private lateinit var padContainer: LinearLayout
    private lateinit var numpadContainer: LinearLayout
    private lateinit var runToggleButton: Button
    private lateinit var termCycleButton: Button
    private lateinit var autoToolbarButton: Button
    private var autoQuickButton: Button? = null
    private lateinit var padToggleButton: Button
    private lateinit var kbToolbarButton: Button

    private val bgExecutor = Executors.newSingleThreadExecutor()
    private val repeatHandler = Handler(Looper.getMainLooper())
    private var activeRepeatRunnable: Runnable? = null
    private var activeRepeatButton: Button? = null
    private var activeRepeatNormalBgHex: String = "#1D2633"
    private var hideAutoBannerRunnable: Runnable? = null
    private var hideStealthHintRunnable: Runnable? = null
    private var stealthScreenOff = false
    private var savedScreenBrightness = WindowManager.LayoutParams.BRIGHTNESS_OVERRIDE_NONE
    private var lastStealthTapMs = 0L
    private var pendingStealthReason: String? = null
    private var softKeyboardVisible = false
    private var kbOpeningGraceUntilMs = 0L

    private var extractedLibDir: File? = null
    private var runModeActive = false
    private var autoCombatActive = false
    private var numpadMode = false
    private var padMode = 2 // 2 = full (quick bar + D-pad), 1 = compact (quick bar only), 0 = hidden
    private var padSizeMode = 1 // 0 = small, 1 = normal (large & comfy), 2 = extra large
    private var repeatSpeedMode = 1 // 0 = slow, 1 = normal, 2 = fast
    private var autoExploreEnabled = true
    private var autoLootEnabled = true
    private var autoDestroyGoodEquip = true
    private var autoMultiplierMode = NativeBridge.AUTO_MULTIPLIER_BURST_OR_STOP
    private var autoSpeedMode = NativeBridge.AUTO_SPEED_OFF
    private var autoCombatStyle = NativeBridge.AUTO_STYLE_SHOOT_OR_MELEE
    private var autoCombatHpPct = 60
    private var autoCombatSpeedMode = 1 // 0 = slow (180ms), 1 = normal (95ms), 2 = fast (45ms)
    private var autoCombatRangedMacro = ""
    private var currentPlayerName = "PLAYER"
    private var quickBarVisibleIds: MutableSet<String> = mutableSetOf()

    private val prefs by lazy { getSharedPreferences("hengband_prefs", Context.MODE_PRIVATE) }

    private data class QuickBarItem(
        val id: String,
        val label: String,
        val menuName: String,
        val defaultVisible: Boolean,
        val bgHex: String = "#1E2530",
        val textHex: String = "#E6EDF3",
        val textSp: Float = 13.5f,
        val minWidthDp: Int = 52,
        val bold: Boolean = false,
        val action: () -> Unit
    )

    private fun getQuickBarCatalog(): List<QuickBarItem> = listOf(
        QuickBarItem("auto", "⚡ オート探索", "⚡ オート探索 / 自動戦闘", true, "#24362E", "#A7F3D0", 13.5f, 86, true) { toggleAutoCombat() },
        QuickBarItem("stealth", "🌑 画面OFF", "🌑 画面OFF（ステルス）", true, "#1A1F29", "#CBD5E1", 13f, 76, true) { setStealthScreenOff(true) },
        QuickBarItem("stairs_up", "↑上階段", "↑上階段へ移動", true, "#1E3246", "#93C5FD", 13f, 64, true) { startAutoStairs(true) },
        QuickBarItem("stairs_down", "↓下階段", "↓下階段へ移動", true, "#1E3246", "#93C5FD", 13f, 64, true) { startAutoStairs(false) },
        QuickBarItem("return_home", "🏠 徒歩帰還", "🏠 徒歩帰還（満杯OK）", true, "#2D2546", "#DDD6FE", 13f, 78, true) { startAutoReturnToSurface() },
        QuickBarItem("stair_go_up", "< 上り", "< 階段を上る", true) { NativeBridge.nativePushKey('<'.code) },
        QuickBarItem("stair_go_down", "> 下り", "> 階段を下りる", true) { NativeBridge.nativePushKey('>'.code) },
        QuickBarItem("rest", "R 休む", "R 休む", true) { NativeBridge.nativePushKey('R'.code) },
        QuickBarItem("scroll", "r 巻物", "r 巻物を読む", true) { NativeBridge.nativePushKey('r'.code) },
        QuickBarItem("quaff", "q 薬", "q 薬を飲む", true) { NativeBridge.nativePushKey('q'.code) },
        QuickBarItem("equip", "e 装備", "e 装備一覧", true) { NativeBridge.nativePushKey('e'.code) },
        QuickBarItem("fire", "f 射撃", "f 射撃", true) { NativeBridge.nativePushKey('f'.code) },
        QuickBarItem("look", "l 見る", "l 周囲を見る", true) { NativeBridge.nativePushKey('l'.code) },
        QuickBarItem("search", "s 探索", "s 周囲を探索", true) { NativeBridge.nativePushKey('s'.code) },
        QuickBarItem("char", "C 状態", "C キャラクター状態", true) { NativeBridge.nativePushKey('C'.code) },
        QuickBarItem("map", "M 地図", "M ダンジョン地図", true) { NativeBridge.nativePushKey('M'.code) },
        QuickBarItem("macro", "@ マクロ", "@ マクロ設定", true) { NativeBridge.nativePushKey('@'.code) },
        QuickBarItem("options", "= 設定", "= ゲームオプション", true) { NativeBridge.nativePushKey('='.code) },
        QuickBarItem("history", "^P 履歴", "^P メッセージ履歴", true) { NativeBridge.nativePushKey(NativeBridge.KEY_CTRL_P) },
        QuickBarItem("magic", "m 魔法", "m 魔法・特殊能力", false) { NativeBridge.nativePushKey('m'.code) },
        QuickBarItem("pickup", "g 拾う", "g 足元を拾う", false) { NativeBridge.nativePushKey('g'.code) },
        QuickBarItem("open", "o 開く", "o 扉・箱を開く", false) { NativeBridge.nativePushKey('o'.code) },
        QuickBarItem("close", "c 閉", "c 扉を閉める", false) { NativeBridge.nativePushKey('c'.code) },
        QuickBarItem("inv", "i 持物", "i 持ち物一覧（パッド重複）", false) { NativeBridge.nativePushKey('i'.code) },
        QuickBarItem("yes", "y", "y はい（パッド重複）", false) { NativeBridge.nativePushKey('y'.code) },
        QuickBarItem("no", "n", "n いいえ（パッド重複）", false) { NativeBridge.nativePushKey('n'.code) },
        QuickBarItem("enter", "↵Menu", "↵Menu（パッド重複）", false, "#2B3A4E", "#FFD580") { NativeBridge.nativePushKey(NativeBridge.KEY_ENTER) },
        QuickBarItem("esc", "ESC", "ESC（パッド重複）", false, "#2B3A4E", "#FFD580") { NativeBridge.nativePushKey(NativeBridge.KEY_ESC) },
        QuickBarItem("space", "Space", "Space（パッド重複）", false) { NativeBridge.nativePushKey(NativeBridge.KEY_SPACE) },
        QuickBarItem("zero", "0", "0（テンキー重複）", false) { NativeBridge.nativePushKey('0'.code) },
        QuickBarItem("bs", "⌫", "⌫ 削除（テンキー重複）", false) { NativeBridge.nativePushKey(NativeBridge.KEY_BACKSPACE) },
        QuickBarItem("tab", "Tab", "Tab", false) { NativeBridge.nativePushKey(NativeBridge.KEY_TAB) },
        QuickBarItem("redraw", "^R 再描", "^R 再描画（Menu重複）", false) { NativeBridge.nativePushKey(NativeBridge.KEY_CTRL_R) },
        QuickBarItem("save_quit", "^X 保存", "^X 保存終了（Menu重複）", false) { NativeBridge.nativePushKey(NativeBridge.KEY_CTRL_X) }
    )

    private fun getDefaultQuickBarIds(): MutableSet<String> {
        return getQuickBarCatalog().filter { it.defaultVisible }.map { it.id }.toMutableSet()
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)

        currentPlayerName = prefs.getString("player_name", "PLAYER") ?: "PLAYER"
        padMode = prefs.getInt("pad_mode", 2)
        padSizeMode = prefs.getInt("pad_size", 1).coerceIn(0, 2)
        repeatSpeedMode = prefs.getInt("repeat_speed", 1).coerceIn(0, 2)
        autoExploreEnabled = prefs.getBoolean("auto_explore", true)
        autoLootEnabled = prefs.getBoolean("auto_loot", true)
        autoDestroyGoodEquip = prefs.getBoolean("auto_destroy_good_equip", true)
        autoMultiplierMode = prefs.getInt("auto_multiplier_mode", NativeBridge.AUTO_MULTIPLIER_BURST_OR_STOP).coerceIn(0, 2)
        autoSpeedMode = prefs.getInt("auto_speed_mode", NativeBridge.AUTO_SPEED_OFF).coerceIn(0, 4)
        autoCombatStyle = prefs.getInt("auto_style", NativeBridge.AUTO_STYLE_SHOOT_OR_MELEE).coerceIn(0, 2)
        autoCombatHpPct = prefs.getInt("auto_hp_pct", 60).coerceIn(10, 95)
        autoCombatSpeedMode = prefs.getInt("auto_speed", 1).coerceIn(0, 2)
        autoCombatRangedMacro = prefs.getString("auto_macro", "") ?: ""
        val savedQuickIds = prefs.getStringSet("quick_bar_visible_ids", null)
        quickBarVisibleIds = if (savedQuickIds != null) {
            savedQuickIds.toMutableSet()
        } else {
            getDefaultQuickBarIds()
        }
        val startNewGame = prefs.getBoolean("pending_new_game", false)
        if (startNewGame) {
            prefs.edit().putBoolean("pending_new_game", false).apply()
        }

        applyAutoCombatConfig()

        setContentView(buildRootView())
        applyPadSize()
        applyPadVisibility()
        updateAutoCombatButtonStyle()
        extractAssetsAndStart(newGame = startNewGame)
    }

    private fun buildRootView(): View {
        val root = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(Color.parseColor("#0D1117"))
            fitsSystemWindows = true
        }

        // 上部ツールバー
        root.addView(
            buildTopBar(),
            LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, dp(40))
        )

        // 中央: 端末描画 + 起動オーバーレイ
        val centerFrame = FrameLayout(this).apply {
            setBackgroundColor(Color.BLACK)
        }
        terminalView = TerminalView(this).apply {
            onDirectionInput = { dir -> sendDirection(dir) }
            onTapAction = { NativeBridge.nativePushKey(NativeBridge.KEY_SPACE) }
        }
        centerFrame.addView(
            terminalView,
            FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.MATCH_PARENT
            )
        )

        statusOverlay = TextView(this).apply {
            text = "データファイルを展開しています..."
            setTextColor(Color.parseColor("#E6EDF3"))
            setBackgroundColor(Color.argb(210, 13, 17, 23))
            textSize = 15f
            gravity = Gravity.CENTER
            setPadding(dp(16), dp(12), dp(16), dp(12))
        }
        centerFrame.addView(
            statusOverlay,
            FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.MATCH_PARENT
            )
        )

        // 通知バナー（Android Toast の2行見切れを防ぎ、複数行で全文表示・タップで即消去）
        autoBannerView = TextView(this).apply {
            setTextColor(Color.parseColor("#F8FAFC"))
            textSize = 13.5f
            typeface = Typeface.DEFAULT_BOLD
            gravity = Gravity.CENTER
            maxLines = 4
            setLineSpacing(dp(2).toFloat(), 1.0f)
            setPadding(dp(12), dp(8), dp(12), dp(8))
            background = makeRoundedBg("#EB161B22", "#F0C674", 10)
            elevation = dp(6).toFloat()
            visibility = View.GONE
            setOnClickListener { hideAutoBanner() }
        }
        centerFrame.addView(
            autoBannerView,
            FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.WRAP_CONTENT,
                Gravity.BOTTOM or Gravity.CENTER_HORIZONTAL
            ).apply {
                setMargins(dp(8), dp(8), dp(8), dp(8))
            }
        )

        root.addView(
            centerFrame,
            LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, 0, 1f)
        )

        // クイックコマンドバー（横スクロール）
        quickBarScroll = buildQuickKeyBar()
        root.addView(
            quickBarScroll,
            LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, dp(48))
        )

        // 下部 8方向パッド + アクションパネル
        padContainer = buildControlPad()
        root.addView(
            padContainer,
            LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, dp(220))
        )

        // 下部 専用テンキー (数字入力モード)
        numpadContainer = buildNumpad()
        numpadContainer.visibility = View.GONE
        root.addView(
            numpadContainer,
            LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, dp(248))
        )

        val outerRoot = FrameLayout(this).apply {
            setBackgroundColor(Color.BLACK)
        }
        outerRoot.addView(
            root,
            FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.MATCH_PARENT
            )
        )

        // 画面OFF（ステルス／省電力）フルスクリーン黒幕オーバーレイ
        // 一見何も映っていない状態でオート探索を継続でき、ダブルタップまたは戻るキーで即座に再表示
        stealthOverlay = FrameLayout(this).apply {
            setBackgroundColor(Color.BLACK)
            visibility = View.GONE
            isClickable = true
            isFocusable = true
            elevation = dp(24).toFloat()
            setOnTouchListener { _, event ->
                if (event.action == MotionEvent.ACTION_DOWN) {
                    val now = SystemClock.uptimeMillis()
                    if (now - lastStealthTapMs <= 450L) {
                        lastStealthTapMs = 0L
                        setStealthScreenOff(false)
                    } else {
                        lastStealthTapMs = now
                    }
                }
                true
            }
        }
        stealthHintText = TextView(this).apply {
            text = "画面OFF中（裏で実行中）\nダブルタップ または 戻るキーで再表示"
            setTextColor(Color.parseColor("#3B3F46"))
            textSize = 12f
            gravity = Gravity.CENTER
            visibility = View.GONE
        }
        stealthOverlay.addView(
            stealthHintText,
            FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.WRAP_CONTENT,
                FrameLayout.LayoutParams.WRAP_CONTENT,
                Gravity.CENTER
            )
        )
        outerRoot.addView(
            stealthOverlay,
            FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.MATCH_PARENT
            )
        )

        // ソフトキーボード(IME)の開閉を検知し、表示中はテンキー/パッドを自動非表示にして画面を広く保つ
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            outerRoot.setOnApplyWindowInsetsListener { v, insets ->
                val imeOpen = insets.isVisible(WindowInsets.Type.ime())
                onImeVisibilityChanged(imeOpen)
                v.onApplyWindowInsets(insets)
            }
        } else {
            val visibleRect = Rect()
            outerRoot.viewTreeObserver.addOnGlobalLayoutListener {
                outerRoot.getWindowVisibleDisplayFrame(visibleRect)
                val rootHeight = outerRoot.rootView.height
                val imeOpen = (rootHeight - visibleRect.bottom) > dp(140)
                onImeVisibilityChanged(imeOpen)
            }
        }

        return outerRoot
    }

    private fun buildTopBar(): View {
        val outer = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setBackgroundColor(Color.parseColor("#161B22"))
            setPadding(dp(4), dp(2), dp(4), dp(2))
        }

        val scroll = HorizontalScrollView(this).apply {
            isHorizontalScrollBarEnabled = false
            isFillViewport = true
        }

        val bar = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(2), 0, dp(2), 0)
        }

        val title = TextView(this).apply {
            text = "変愚蛮怒"
            setTextColor(Color.parseColor("#F0C674"))
            textSize = 13f
            typeface = Typeface.DEFAULT_BOLD
            setPadding(dp(2), 0, dp(4), 0)
        }
        bar.addView(title)

        termCycleButton = makeToolbarButton("Main") {
            val next = (terminalView.activeTermIndex + 1) % 4
            terminalView.activeTermIndex = next
            termCycleButton.text = if (next == 0) "Main" else "T$next"
        }
        bar.addView(termCycleButton)

        autoToolbarButton = makeToolbarButton("AUTO") {
            toggleAutoCombat()
        }.apply {
            typeface = Typeface.DEFAULT_BOLD
            setOnLongClickListener {
                showAutoCombatSettingsDialog()
                true
            }
        }
        bar.addView(autoToolbarButton)

        val stealthBtn = makeToolbarButton("画面OFF") {
            setStealthScreenOff(true)
        }.apply {
            setTextColor(Color.parseColor("#94A3B8"))
        }
        bar.addView(stealthBtn)

        bar.addView(makeToolbarButton("A-") { terminalView.adjustZoom(-0.12f) })
        bar.addView(makeToolbarButton("A+") { terminalView.adjustZoom(0.12f) })

        padToggleButton = makeToolbarButton("Pad") {
            numpadMode = false
            if (softKeyboardVisible) {
                hideSoftKeyboard()
            }
            padMode = (padMode + 2) % 3 // 2 -> 1 -> 0 -> 2
            prefs.edit().putInt("pad_mode", padMode).apply()
            applyPadVisibility()
        }
        bar.addView(padToggleButton)

        kbToolbarButton = makeToolbarButton("KB") { toggleSoftKeyboard() }
        bar.addView(kbToolbarButton)

        scroll.addView(bar)
        outer.addView(
            scroll,
            LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.MATCH_PARENT, 1f)
        )

        // Menu ボタンは右端に常時固定表示（狭い画面でも切れない）
        val menuBtn = makeToolbarButton("Menu") { showOptionsMenu() }.apply {
            typeface = Typeface.DEFAULT_BOLD
            setTextColor(Color.parseColor("#FFD580"))
        }
        outer.addView(menuBtn)

        return outer
    }

    private fun buildQuickKeyBar(): HorizontalScrollView {
        val scroll = HorizontalScrollView(this).apply {
            isHorizontalScrollBarEnabled = false
            setBackgroundColor(Color.parseColor("#11161D"))
        }

        quickBarRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(4), dp(3), dp(4), dp(3))
        }

        rebuildQuickKeyBar()
        scroll.addView(quickBarRow)
        return scroll
    }

    private fun rebuildQuickKeyBar() {
        if (!::quickBarRow.isInitialized) return
        quickBarRow.removeAllViews()
        autoQuickButton = null

        for (item in getQuickBarCatalog()) {
            if (!quickBarVisibleIds.contains(item.id)) continue
            val btn = makeKeyButton(
                label = item.label,
                bgHex = item.bgHex,
                textHex = item.textHex,
                textSp = item.textSp,
                onClick = item.action
            ).apply {
                if (item.bold) {
                    typeface = Typeface.DEFAULT_BOLD
                }
                minWidth = dp(item.minWidthDp)
                setPadding(dp(9), 0, dp(9), 0)
                if (item.id == "auto") {
                    setOnLongClickListener {
                        showAutoCombatSettingsDialog()
                        true
                    }
                }
            }
            if (item.id == "auto") {
                autoQuickButton = btn
            }
            val lp = LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT,
                LinearLayout.LayoutParams.MATCH_PARENT
            ).apply {
                setMargins(dp(2), 0, dp(3), 0)
            }
            quickBarRow.addView(btn, lp)
        }

        // 末尾に表示編集ボタン（⚙）を置いてすぐカスタマイズできるようにする
        val editBtn = makeKeyButton(
            label = "⚙ 編集",
            bgHex = "#161D27",
            textHex = "#94A3B8",
            textSp = 12.5f,
            onClick = { showQuickBarCustomizeDialog() }
        ).apply {
            minWidth = dp(56)
            setPadding(dp(8), 0, dp(8), 0)
        }
        quickBarRow.addView(
            editBtn,
            LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT,
                LinearLayout.LayoutParams.MATCH_PARENT
            ).apply {
                setMargins(dp(4), 0, dp(4), 0)
            }
        )

        updateAutoCombatButtonStyle()
    }

    private fun buildControlPad(): LinearLayout {
        val container = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            setBackgroundColor(Color.parseColor("#0F141A"))
            setPadding(dp(6), dp(5), dp(6), dp(8))
        }

        // 左側: 3x3 8方向パッド（大きく押しやすい正方形寄りレイアウト＋長押し連続移動＋数字併記）
        val dpadGrid = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
        }
        val dpadRows = listOf(
            listOf("↖ 7" to '7', "↑ 8" to '8', "↗ 9" to '9'),
            listOf("← 4" to '4', "・ 5" to '5', "→ 6" to '6'),
            listOf("↙ 1" to '1', "↓ 2" to '2', "↘ 3" to '3')
        )
        for (rowSpec in dpadRows) {
            val row = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
            for ((symbol, dirChar) in rowSpec) {
                val bgHex = if (dirChar == '5') "#252D38" else "#1D2633"
                val btn = makeKeyButton(
                    label = symbol,
                    bgHex = bgHex,
                    textHex = "#F0F6FC",
                    textSp = 18.5f
                ) {}.apply {
                    typeface = Typeface.DEFAULT_BOLD
                }
                attachHoldRepeat(
                    button = btn,
                    normalBgHex = bgHex,
                    onStep = { sendDirection(dirChar) },
                    shouldRepeatAfterFirst = { wasRunning -> !wasRunning }
                )
                val lp = LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.MATCH_PARENT, 1f).apply {
                    setMargins(dp(3), dp(3), dp(3), dp(3))
                }
                row.addView(btn, lp)
            }
            dpadGrid.addView(
                row,
                LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, 0, 1f)
            )
        }
        container.addView(
            dpadGrid,
            LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.MATCH_PARENT, 1.45f)
        )

        // 中央スペーサー
        container.addView(View(this), LinearLayout.LayoutParams(dp(8), 1))

        // 右側: アクションボタン 3 行
        val actionCol = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
        }

        // Row 1: ↵ 決定/メニュー, ESC
        val r1 = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        r1.addView(
            makeKeyButton("↵ 決定/Menu", "#2E4C3E", "#C8FFD8", 13.5f) {
                NativeBridge.nativePushKey(NativeBridge.KEY_ENTER)
            }.apply { typeface = Typeface.DEFAULT_BOLD },
            LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.MATCH_PARENT, 1.2f).apply {
                setMargins(dp(3), dp(3), dp(3), dp(3))
            }
        )
        r1.addView(
            makeKeyButton("ESC 取消", "#4A2A2E", "#FFD0D6", 13.5f) {
                runModeActive = false
                updateRunButtonStyle()
                NativeBridge.nativePushKey(NativeBridge.KEY_ESC)
            }.apply { typeface = Typeface.DEFAULT_BOLD },
            LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.MATCH_PARENT, 1f).apply {
                setMargins(dp(3), dp(3), dp(3), dp(3))
            }
        )
        actionCol.addView(r1, LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, 0, 1f))

        // Row 2: Space, 走る (.)
        val r2 = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        r2.addView(
            makeKeyButton("Space 続", "#223042", "#E6EDF3", 13.5f) {
                NativeBridge.nativePushKey(NativeBridge.KEY_SPACE)
            }.apply { typeface = Typeface.DEFAULT_BOLD },
            LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.MATCH_PARENT, 1f).apply {
                setMargins(dp(3), dp(3), dp(3), dp(3))
            }
        )
        runToggleButton = makeKeyButton("走る (.)", "#223042", "#E6EDF3", 13.5f) {
            runModeActive = !runModeActive
            updateRunButtonStyle()
        }.apply { typeface = Typeface.DEFAULT_BOLD }
        r2.addView(
            runToggleButton,
            LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.MATCH_PARENT, 1f).apply {
                setMargins(dp(3), dp(3), dp(3), dp(3))
            }
        )
        actionCol.addView(r2, LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, 0, 1f))

        // Row 3: 持物 i, y, n, KB キーボード切替
        val r3 = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        r3.addView(
            makeKeyButton("持物 i", "#1E2530", "#D2DCE6", 13f) {
                NativeBridge.nativePushKey('i'.code)
            }.apply { typeface = Typeface.DEFAULT_BOLD },
            LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.MATCH_PARENT, 1.05f).apply {
                setMargins(dp(3), dp(3), dp(2), dp(3))
            }
        )
        r3.addView(
            makeKeyButton("y", "#233B2E", "#A7F3D0", 15f) {
                NativeBridge.nativePushKey('y'.code)
            }.apply { typeface = Typeface.DEFAULT_BOLD },
            LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.MATCH_PARENT, 0.72f).apply {
                setMargins(dp(2), dp(3), dp(2), dp(3))
            }
        )
        r3.addView(
            makeKeyButton("n", "#3E262B", "#FCA5A5", 15f) {
                NativeBridge.nativePushKey('n'.code)
            }.apply { typeface = Typeface.DEFAULT_BOLD },
            LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.MATCH_PARENT, 0.72f).apply {
                setMargins(dp(2), dp(3), dp(2), dp(3))
            }
        )
        r3.addView(
            makeKeyButton("KB", "#27374D", "#FFD580", 14f) {
                toggleSoftKeyboard()
            }.apply { typeface = Typeface.DEFAULT_BOLD },
            LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.MATCH_PARENT, 0.85f).apply {
                setMargins(dp(2), dp(3), dp(3), dp(3))
            }
        )
        actionCol.addView(r3, LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, 0, 1f))

        container.addView(
            actionCol,
            LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.MATCH_PARENT, 1.0f)
        )

        return container
    }

    private fun buildNumpad(): LinearLayout {
        val container = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(Color.parseColor("#0F141A"))
            setPadding(dp(6), dp(5), dp(6), dp(8))
        }

        val numRows = listOf(
            listOf("7", "8", "9", "⌫ 削除"),
            listOf("4", "5", "6", "↵ 決定"),
            listOf("1", "2", "3", "ESC 取消"),
            listOf("0", "00", "* 全/敵", "← 移動")
        )

        for (spec in numRows) {
            val row = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
            for (label in spec) {
                val (bgHex, textHex, textSp) = when (label) {
                    "↵ 決定" -> Triple("#2E4C3E", "#C8FFD8", 15f)
                    "ESC 取消" -> Triple("#4A2A2E", "#FFD0D6", 15f)
                    "⌫ 削除" -> Triple("#3A2E25", "#FFE0B2", 15f)
                    "← 移動" -> Triple("#27374D", "#FFD580", 15f)
                    "* 全/敵", "00" -> Triple("#222C3A", "#D2DCE6", 16.5f)
                    else -> Triple("#1D2633", "#FFFFFF", 22f)
                }

                val btn = makeKeyButton(label, bgHex, textHex, textSp) {
                    when (label) {
                        "↵ 決定" -> NativeBridge.nativePushKey(NativeBridge.KEY_ENTER)
                        "ESC 取消" -> NativeBridge.nativePushKey(NativeBridge.KEY_ESC)
                        "← 移動" -> {
                            numpadMode = false
                            applyPadVisibility()
                        }
                        "00" -> {
                            NativeBridge.nativePushKey('0'.code)
                            NativeBridge.nativePushKey('0'.code)
                        }
                        "* 全/敵" -> NativeBridge.nativePushKey('*'.code)
                        "⌫ 削除" -> NativeBridge.nativePushKey(NativeBridge.KEY_BACKSPACE)
                        else -> NativeBridge.nativePushKey(label[0].code)
                    }
                }.apply {
                    typeface = Typeface.DEFAULT_BOLD
                }

                if (label == "⌫ 削除") {
                    attachHoldRepeat(
                        button = btn,
                        normalBgHex = bgHex,
                        onStep = { NativeBridge.nativePushKey(NativeBridge.KEY_BACKSPACE) },
                        shouldRepeatAfterFirst = { true }
                    )
                }

                val lp = LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.MATCH_PARENT, 1f).apply {
                    setMargins(dp(3), dp(3), dp(3), dp(3))
                }
                row.addView(btn, lp)
            }
            container.addView(
                row,
                LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, 0, 1f)
            )
        }

        return container
    }

    private fun getRepeatTimings(): Pair<Long, Long> {
        return when (repeatSpeedMode) {
            0 -> Pair(320L, 130L) // 遅い
            2 -> Pair(180L, 55L)  // 速い
            else -> Pair(240L, 85L) // 標準
        }
    }

    private fun attachHoldRepeat(
        button: Button,
        normalBgHex: String,
        onStep: () -> Unit,
        shouldRepeatAfterFirst: (wasRunning: Boolean) -> Boolean
    ) {
        button.setOnTouchListener { v, event ->
            when (event.actionMasked) {
                MotionEvent.ACTION_DOWN -> {
                    stopKeyRepeat()
                    val wasRunning = runModeActive
                    activeRepeatButton = button
                    activeRepeatNormalBgHex = normalBgHex
                    button.background = makeRoundedBg("#33547A", "#79C0FF", 7)
                    onStep()

                    if (shouldRepeatAfterFirst(wasRunning)) {
                        val (initialDelay, interval) = getRepeatTimings()
                        val runnable = object : Runnable {
                            override fun run() {
                                if (activeRepeatRunnable !== this) return
                                onStep()
                                repeatHandler.postDelayed(this, interval)
                            }
                        }
                        activeRepeatRunnable = runnable
                        repeatHandler.postDelayed(runnable, initialDelay)
                    }
                    true
                }

                MotionEvent.ACTION_MOVE -> {
                    val slop = dp(16).toFloat()
                    val inside = event.x >= -slop && event.x <= v.width + slop &&
                        event.y >= -slop && event.y <= v.height + slop
                    if (!inside && activeRepeatButton === button) {
                        stopKeyRepeat()
                    }
                    true
                }

                MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                    if (activeRepeatButton === button) {
                        stopKeyRepeat()
                    }
                    true
                }

                else -> false
            }
        }
    }

    private fun stopKeyRepeat() {
        activeRepeatRunnable?.let { repeatHandler.removeCallbacks(it) }
        activeRepeatRunnable = null
        activeRepeatButton?.let { btn ->
            btn.background = makeRoundedBg(activeRepeatNormalBgHex, "#364150", 7)
        }
        activeRepeatButton = null
    }

    private fun toggleNumpadMode() {
        stopKeyRepeat()
        numpadMode = !numpadMode
        applyPadVisibility()
    }

    private fun makeToolbarButton(label: String, onClick: () -> Unit): Button {
        return Button(this).apply {
            text = label
            isAllCaps = false
            textSize = 11.5f
            setTextColor(Color.parseColor("#E6EDF3"))
            background = makeRoundedBg("#21262D", "#30363D", 6)
            setPadding(dp(7), 0, dp(7), 0)
            minWidth = dp(34)
            minimumWidth = dp(34)
            minHeight = dp(28)
            minimumHeight = dp(28)
            val lp = LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT,
                dp(28)
            ).apply {
                setMargins(dp(2), 0, dp(2), 0)
            }
            layoutParams = lp
            setOnClickListener { onClick() }
        }
    }

    private fun makeKeyButton(
        label: String,
        bgHex: String,
        textHex: String,
        textSp: Float,
        onClick: () -> Unit
    ): Button {
        return Button(this).apply {
            text = label
            isAllCaps = false
            textSize = textSp
            setTextColor(Color.parseColor(textHex))
            background = makeRoundedBg(bgHex, "#364150", 7)
            setPadding(dp(2), dp(2), dp(2), dp(2))
            minWidth = 0
            minimumWidth = 0
            minHeight = 0
            minimumHeight = 0
            setOnClickListener { onClick() }
        }
    }

    private fun makeRoundedBg(fillHex: String, strokeHex: String, radiusDp: Int): GradientDrawable {
        return GradientDrawable().apply {
            setColor(Color.parseColor(fillHex))
            setStroke(dp(1), Color.parseColor(strokeHex))
            cornerRadius = dp(radiusDp).toFloat()
        }
    }

    private fun updateRunButtonStyle() {
        if (runModeActive) {
            runToggleButton.text = "走る: ON"
            runToggleButton.background = makeRoundedBg("#8A5A12", "#F0C674", 7)
            runToggleButton.setTextColor(Color.WHITE)
        } else {
            runToggleButton.text = "走る (.)"
            runToggleButton.background = makeRoundedBg("#223042", "#364150", 7)
            runToggleButton.setTextColor(Color.parseColor("#E6EDF3"))
        }
    }

    private fun getAutoCombatDelayMs(): Int {
        return when (autoCombatSpeedMode) {
            0 -> 180 // ゆっくり
            2 -> 45  // 速い
            else -> 95 // 標準
        }
    }

    private fun applyAutoCombatConfig() {
        NativeBridge.nativeConfigureAutoCombat(
            autoExplore = autoExploreEnabled,
            style = autoCombatStyle,
            hpThresholdPct = autoCombatHpPct,
            delayMs = getAutoCombatDelayMs(),
            rangedMacro = autoCombatRangedMacro
        )
        NativeBridge.nativeSetAutoDestroyGoodEquip(
            enabled = autoDestroyGoodEquip,
            sweepNow = false
        )
        NativeBridge.nativeSetAutoMultiplierMode(autoMultiplierMode)
        NativeBridge.nativeSetAutoLootEnabled(autoLootEnabled)
        NativeBridge.nativeSetAutoSpeedMode(autoSpeedMode)
    }

    private fun toggleAutoCombat() {
        stopKeyRepeat()
        val next = !autoCombatActive
        if (next) {
            runModeActive = false
            updateRunButtonStyle()
            applyAutoCombatConfig()
        }
        NativeBridge.nativeSetAutoCombat(next)
    }

    private fun startAutoStairs(goUp: Boolean) {
        stopKeyRepeat()
        runModeActive = false
        updateRunButtonStyle()
        applyAutoCombatConfig()
        NativeBridge.nativeStartAutoStairs(goUp)
    }

    private fun startAutoReturnToSurface() {
        stopKeyRepeat()
        runModeActive = false
        updateRunButtonStyle()
        applyAutoCombatConfig()
        NativeBridge.nativeStartAutoReturnToSurface()
    }

    private fun updateAutoCombatButtonStyle() {
        if (::autoToolbarButton.isInitialized) {
            if (autoCombatActive) {
                autoToolbarButton.text = "AUTO:ON"
                autoToolbarButton.background = makeRoundedBg("#B45309", "#FBBF24", 6)
                autoToolbarButton.setTextColor(Color.WHITE)
            } else {
                autoToolbarButton.text = "AUTO"
                autoToolbarButton.background = makeRoundedBg("#21262D", "#30363D", 6)
                autoToolbarButton.setTextColor(Color.parseColor("#A7F3D0"))
            }
        }
        autoQuickButton?.let { btn ->
            if (autoCombatActive) {
                btn.text = "⏹ オート停止"
                btn.background = makeRoundedBg("#B91C1C", "#FCA5A5", 7)
                btn.setTextColor(Color.WHITE)
            } else {
                btn.text = if (autoExploreEnabled) "⚡ オート探索" else "⚔ 自動戦闘"
                btn.background = makeRoundedBg("#24362E", "#3D6352", 7)
                btn.setTextColor(Color.parseColor("#A7F3D0"))
            }
        }
    }

    private fun hideAutoBanner() {
        hideAutoBannerRunnable?.let { repeatHandler.removeCallbacks(it) }
        hideAutoBannerRunnable = null
        if (::autoBannerView.isInitialized) {
            autoBannerView.visibility = View.GONE
        }
    }

    private fun showAutoToast(message: String) {
        if (message.isBlank()) return
        if (stealthScreenOff) {
            pendingStealthReason = message
            return
        }
        if (!::autoBannerView.isInitialized) {
            Toast.makeText(this, message, Toast.LENGTH_SHORT).show()
            return
        }
        hideAutoBannerRunnable?.let { repeatHandler.removeCallbacks(it) }
        autoBannerView.text = message
        autoBannerView.visibility = View.VISIBLE
        val hideRunnable = Runnable {
            autoBannerView.visibility = View.GONE
            hideAutoBannerRunnable = null
        }
        hideAutoBannerRunnable = hideRunnable
        repeatHandler.postDelayed(hideRunnable, 4500L)
    }

    private fun setStealthScreenOff(enabled: Boolean) {
        if (stealthScreenOff == enabled) return
        stealthScreenOff = enabled
        lastStealthTapMs = 0L

        hideStealthHintRunnable?.let { repeatHandler.removeCallbacks(it) }
        hideStealthHintRunnable = null

        if (enabled) {
            stopKeyRepeat()
            if (softKeyboardVisible) {
                hideSoftKeyboard()
            }
            hideAutoBanner()
            pendingStealthReason = null
            if (::terminalView.isInitialized) {
                terminalView.renderSuppressed = true
            }
            if (::stealthOverlay.isInitialized) {
                stealthOverlay.visibility = View.VISIBLE
                stealthHintText.visibility = View.VISIBLE
                val hideHint = Runnable {
                    if (::stealthHintText.isInitialized) {
                        stealthHintText.visibility = View.GONE
                    }
                    hideStealthHintRunnable = null
                }
                hideStealthHintRunnable = hideHint
                repeatHandler.postDelayed(hideHint, 1800L)
            }
            val lp = window.attributes
            savedScreenBrightness = lp.screenBrightness
            lp.screenBrightness = 0.01f
            window.attributes = lp
            applyStealthSystemBars(hide = true)
        } else {
            if (::stealthHintText.isInitialized) {
                stealthHintText.visibility = View.GONE
            }
            if (::stealthOverlay.isInitialized) {
                stealthOverlay.visibility = View.GONE
            }
            val lp = window.attributes
            lp.screenBrightness = savedScreenBrightness
            window.attributes = lp
            applyStealthSystemBars(hide = false)
            if (::terminalView.isInitialized) {
                terminalView.renderSuppressed = false
            }
            val reason = pendingStealthReason
            pendingStealthReason = null
            if (!reason.isNullOrBlank()) {
                showAutoToast(reason)
            } else if (autoCombatActive) {
                showAutoToast("画面表示 ON（オート継続中）")
            }
        }
    }

    @Suppress("DEPRECATION")
    private fun applyStealthSystemBars(hide: Boolean) {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            val controller = window.insetsController ?: return
            if (hide) {
                controller.systemBarsBehavior = WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
                controller.hide(WindowInsets.Type.statusBars() or WindowInsets.Type.navigationBars())
            } else {
                controller.show(WindowInsets.Type.statusBars() or WindowInsets.Type.navigationBars())
            }
        } else {
            window.decorView.systemUiVisibility = if (hide) {
                View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY or
                    View.SYSTEM_UI_FLAG_FULLSCREEN or
                    View.SYSTEM_UI_FLAG_HIDE_NAVIGATION or
                    View.SYSTEM_UI_FLAG_LAYOUT_STABLE or
                    View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN or
                    View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
            } else {
                View.SYSTEM_UI_FLAG_VISIBLE
            }
        }
    }

    private fun applyPadSize() {
        val screenHeightPx = resources.displayMetrics.heightPixels
        val maxPadPx = (screenHeightPx * 0.48f).toInt().coerceAtLeast(dp(140))

        val (quickDp, dpadDp, numpadDp) = when (padSizeMode) {
            0 -> Triple(44, 168, 192) // 小
            2 -> Triple(52, 264, 292) // 大
            else -> Triple(48, 220, 248) // 標準（大きめ）
        }

        quickBarScroll.layoutParams = (quickBarScroll.layoutParams as LinearLayout.LayoutParams).apply {
            height = dp(quickDp)
        }
        padContainer.layoutParams = (padContainer.layoutParams as LinearLayout.LayoutParams).apply {
            height = minOf(dp(dpadDp), maxPadPx)
        }
        numpadContainer.layoutParams = (numpadContainer.layoutParams as LinearLayout.LayoutParams).apply {
            height = minOf(dp(numpadDp), maxPadPx)
        }
    }

    override fun onConfigurationChanged(newConfig: Configuration) {
        super.onConfigurationChanged(newConfig)
        applyPadSize()
    }

    private fun applyPadVisibility() {
        stopKeyRepeat()
        if (::kbToolbarButton.isInitialized) {
            if (softKeyboardVisible) {
                kbToolbarButton.text = "KB:ON"
                kbToolbarButton.background = makeRoundedBg("#2B4C7E", "#79C0FF", 6)
                kbToolbarButton.setTextColor(Color.WHITE)
            } else {
                kbToolbarButton.text = "KB"
                kbToolbarButton.background = makeRoundedBg("#21262D", "#30363D", 6)
                kbToolbarButton.setTextColor(Color.parseColor("#E6EDF3"))
            }
        }

        if (softKeyboardVisible) {
            // ソフトキーボード表示中はテンキー・パッドを隠してゲーム画面を広く確保する
            quickBarScroll.visibility = if (padMode == 0) View.GONE else View.VISIBLE
            padContainer.visibility = View.GONE
            numpadContainer.visibility = View.GONE
            return
        }

        if (numpadMode) {
            quickBarScroll.visibility = View.VISIBLE
            padContainer.visibility = View.GONE
            numpadContainer.visibility = View.VISIBLE
        } else {
            numpadContainer.visibility = View.GONE
            when (padMode) {
                2 -> {
                    quickBarScroll.visibility = View.VISIBLE
                    padContainer.visibility = View.VISIBLE
                    padToggleButton.text = "Pad:全"
                }
                1 -> {
                    quickBarScroll.visibility = View.VISIBLE
                    padContainer.visibility = View.GONE
                    padToggleButton.text = "Pad:小"
                }
                else -> {
                    quickBarScroll.visibility = View.GONE
                    padContainer.visibility = View.GONE
                    padToggleButton.text = "Pad:無"
                }
            }
        }
    }

    private fun sendDirection(dirChar: Char) {
        if (runModeActive && dirChar != '5') {
            NativeBridge.nativePushKey('.'.code)
            NativeBridge.nativePushKey(dirChar.code)
            runModeActive = false
            updateRunButtonStyle()
        } else {
            NativeBridge.nativePushKey(dirChar.code)
        }
    }

    private fun onImeVisibilityChanged(imeOpen: Boolean) {
        if (imeOpen) {
            kbOpeningGraceUntilMs = 0L
            if (!softKeyboardVisible) {
                softKeyboardVisible = true
                applyPadVisibility()
            }
        } else {
            if (SystemClock.uptimeMillis() < kbOpeningGraceUntilMs) {
                return
            }
            if (softKeyboardVisible) {
                softKeyboardVisible = false
                applyPadVisibility()
            }
        }
    }

    private fun hideSoftKeyboard() {
        softKeyboardVisible = false
        kbOpeningGraceUntilMs = 0L
        val imm = getSystemService(Context.INPUT_METHOD_SERVICE) as InputMethodManager
        if (::terminalView.isInitialized) {
            imm.hideSoftInputFromWindow(terminalView.windowToken, 0)
        }
        applyPadVisibility()
    }

    private fun toggleSoftKeyboard() {
        if (softKeyboardVisible) {
            hideSoftKeyboard()
            return
        }
        numpadMode = false
        softKeyboardVisible = true
        kbOpeningGraceUntilMs = SystemClock.uptimeMillis() + 650L
        applyPadVisibility()
        terminalView.requestFocus()
        val imm = getSystemService(Context.INPUT_METHOD_SERVICE) as InputMethodManager
        terminalView.post {
            terminalView.requestFocus()
            imm.showSoftInput(terminalView, InputMethodManager.SHOW_IMPLICIT)
        }
    }

    private fun extractAssetsAndStart(newGame: Boolean) {
        statusOverlay.visibility = View.VISIBLE
        statusOverlay.text = "変愚蛮怒のデータファイルを準備しています..."
        bgExecutor.execute {
            try {
                val libDir = AssetExtractor.ensureLibExtracted(applicationContext)
                extractedLibDir = libDir
                runOnUiThread {
                    statusOverlay.visibility = View.GONE
                    startNativeGame(libDir, currentPlayerName, newGame)
                }
            } catch (e: Exception) {
                runOnUiThread {
                    statusOverlay.visibility = View.VISIBLE
                    statusOverlay.text = "データ展開エラー: ${e.message}"
                }
            }
        }
    }

    private fun startNativeGame(libDir: File, playerName: String, newGame: Boolean) {
        val (cols, rows) = terminalView.getCurrentGridSize()
        applyAutoCombatConfig()
        val ok = NativeBridge.nativeStartGame(
            libPath = libDir.absolutePath,
            playerName = playerName,
            newGame = newGame,
            initialCols = cols.coerceAtLeast(80),
            initialRows = rows.coerceAtLeast(24),
            callback = this
        )
        if (!ok && NativeBridge.nativeGetState() == NativeBridge.STATE_RUNNING) {
            terminalView.postInvalidate()
        }
    }

    private fun showOptionsMenu() {
        stopKeyRepeat()
        val speedLabel = when (repeatSpeedMode) {
            0 -> "遅い"
            2 -> "速い"
            else -> "標準"
        }
        val sizeLabel = when (padSizeMode) {
            0 -> "小"
            2 -> "大"
            else -> "標準"
        }
        val autoModeLabel = if (autoExploreEnabled) "探索+戦闘" else "戦闘のみ"
        val items = arrayOf(
            "オート設定（$autoModeLabel / HP${autoCombatHpPct}%停止）",
            "画面表示 OFF（裏でオート継続・省電力）",
            "徒歩で地上へ帰還（持ち物満杯OK）",
            "上り階段まで移動 (<)",
            "下り階段まで移動 (>)",
            "クイックバー項目の表示設定",
            "セーブして終了 (Ctrl+X)",
            "今すぐセーブ＆自動退避 (Ctrl+S)",
            "退避セーブから復活 / 履歴管理",
            "画面を再描画 (Ctrl+R)",
            "文字サイズを自動フィットにリセット",
            "パッド・テンキーの大きさ（現在: $sizeLabel）",
            "長押し移動の速度（現在: $speedLabel）",
            "セーブデータ選択 / キャラ名変更",
            "操作ヘルプ"
        )

        AlertDialog.Builder(this)
            .setTitle("変愚蛮怒 メニュー")
            .setItems(items) { _, which ->
                when (which) {
                    0 -> showAutoCombatSettingsDialog()
                    1 -> setStealthScreenOff(true)
                    2 -> startAutoReturnToSurface()
                    3 -> startAutoStairs(goUp = true)
                    4 -> startAutoStairs(goUp = false)
                    5 -> showQuickBarCustomizeDialog()
                    6 -> NativeBridge.nativePushKey(NativeBridge.KEY_CTRL_X)
                    7 -> NativeBridge.nativePushKey(NativeBridge.KEY_CTRL_S)
                    8 -> showBackupManagerDialog()
                    9 -> NativeBridge.nativePushKey(NativeBridge.KEY_CTRL_R)
                    10 -> terminalView.resetZoom()
                    11 -> showPadSizeDialog()
                    12 -> showRepeatSpeedDialog()
                    13 -> showSaveSelectorDialog()
                    14 -> showHelpDialog()
                }
            }
            .setNegativeButton("閉じる", null)
            .show()
    }

    private fun showQuickBarCustomizeDialog() {
        val catalog = getQuickBarCatalog()
        val labels = catalog.map { it.menuName }.toTypedArray()
        val checked = BooleanArray(catalog.size) { i ->
            quickBarVisibleIds.contains(catalog[i].id)
        }

        AlertDialog.Builder(this)
            .setTitle("クイックバー表示項目（ON/OFF）")
            .setMultiChoiceItems(labels, checked) { _, which, isChecked ->
                checked[which] = isChecked
            }
            .setPositiveButton("保存") { _, _ ->
                val nextIds = mutableSetOf<String>()
                for (i in catalog.indices) {
                    if (checked[i]) {
                        nextIds.add(catalog[i].id)
                    }
                }
                quickBarVisibleIds = nextIds
                prefs.edit().putStringSet("quick_bar_visible_ids", HashSet(nextIds)).apply()
                rebuildQuickKeyBar()
                showAutoToast("クイックバー表示を更新しました（${nextIds.size}項目）")
            }
            .setNeutralButton("初期設定に戻す") { _, _ ->
                quickBarVisibleIds = getDefaultQuickBarIds()
                prefs.edit().remove("quick_bar_visible_ids").apply()
                rebuildQuickKeyBar()
                showAutoToast("クイックバーをスッキリ初期設定に戻しました")
            }
            .setNegativeButton("キャンセル", null)
            .show()
    }

    private data class SaveBackupEntry(
        val saveName: String,
        val file: File,
        val label: String
    )

    private fun getBackupRootDir(): File? {
        return extractedLibDir?.let { File(it, "save_backup") }
    }

    private fun getLastSaveName(): String {
        val marker = getBackupRootDir()?.let { File(it, ".last_save_name") }
        if (marker != null && marker.isFile) {
            val saved = runCatching { marker.readText().trim() }.getOrDefault("")
            if (saved.isNotEmpty()) {
                return saved
            }
        }
        return currentPlayerName
    }

    private fun findLatestAliveBackup(): Pair<String, File>? {
        val root = getBackupRootDir() ?: return null
        val preferred = getLastSaveName()
        val preferredLatest = File(File(root, preferred), "latest.sav")
        if (preferredLatest.isFile) {
            return Pair(preferred, preferredLatest)
        }
        val fallbackDir = root.listFiles()
            ?.filter { it.isDirectory && File(it, "latest.sav").isFile }
            ?.maxByOrNull { File(it, "latest.sav").lastModified() }
            ?: return null
        return Pair(fallbackDir.name, File(fallbackDir, "latest.sav"))
    }

    private fun listAllSaveBackups(): List<SaveBackupEntry> {
        val root = getBackupRootDir() ?: return emptyList()
        if (!root.isDirectory) return emptyList()
        val fmt = SimpleDateFormat("MM/dd HH:mm:ss", Locale.getDefault())
        val result = mutableListOf<SaveBackupEntry>()

        val charDirs = root.listFiles()?.filter { it.isDirectory } ?: return emptyList()
        for (dir in charDirs) {
            val saveName = dir.name
            val files = dir.listFiles()
                ?.filter { it.isFile && it.name.endsWith(".sav") }
                ?.sortedByDescending { it.lastModified() }
                ?: continue
            for (f in files) {
                val timeStr = fmt.format(Date(f.lastModified()))
                val detail = if (f.name == "latest.sav") {
                    "最新生存データ"
                } else {
                    val parts = f.name.removeSuffix(".sav").split("_")
                    if (parts.size >= 4) "${parts[2]} ${parts[3]}" else f.name.removeSuffix(".sav")
                }
                result.add(
                    SaveBackupEntry(
                        saveName = saveName,
                        file = f,
                        label = "[$saveName] $detail ($timeStr)"
                    )
                )
            }
        }
        return result.sortedWith(
            compareByDescending<SaveBackupEntry> { it.file.name == "latest.sav" }
                .thenByDescending { it.file.lastModified() }
        )
    }

    private fun restoreBackupAndRelaunch(saveName: String, backupFile: File) {
        val libDir = extractedLibDir ?: return
        val saveDir = File(libDir, "save").apply { mkdirs() }
        val targetSave = File(saveDir, saveName)
        try {
            backupFile.copyTo(targetSave, overwrite = true)
            currentPlayerName = saveName
            prefs.edit().putString("player_name", saveName).commit()
            Toast.makeText(this, "「$saveName」の退避データから復元して再起動します", Toast.LENGTH_SHORT).show()
            relaunchApp(newGame = false)
        } catch (e: Exception) {
            Toast.makeText(this, "復元に失敗しました: ${e.message}", Toast.LENGTH_LONG).show()
        }
    }

    private fun showBackupManagerDialog(fromGameEnd: Boolean = false) {
        val backups = listAllSaveBackups()
        if (backups.isEmpty()) {
            AlertDialog.Builder(this)
                .setTitle("退避セーブ管理")
                .setMessage(
                    "まだ退避データがありません。\n\n" +
                        "階段移動（自動セーブ）や Ctrl+S / Ctrl+X で生存セーブを行うと、自動的に別フォルダへ最大10世代退避されます。"
                )
                .setPositiveButton("今すぐセーブ＆退避 (Ctrl+S)") { _, _ ->
                    if (!fromGameEnd) {
                        NativeBridge.nativePushKey(NativeBridge.KEY_CTRL_S)
                    } else {
                        showPostEndOptionsDialog()
                    }
                }
                .setNegativeButton("閉じる") { _, _ ->
                    if (fromGameEnd) showPostEndOptionsDialog()
                }
                .show()
            return
        }

        val labels = backups.map { it.label }.toTypedArray()
        val builder = AlertDialog.Builder(this)
            .setTitle("退避セーブから復元（選択して再起動）")
            .setCancelable(!fromGameEnd)
            .setItems(labels) { _, which ->
                val chosen = backups[which]
                AlertDialog.Builder(this)
                    .setTitle("この時点から復活しますか？")
                    .setMessage(
                        "${chosen.label}\n\n" +
                            "現在のセーブをこの生存退避データで上書きして再起動します。"
                    )
                    .setPositiveButton("復元して再起動") { _, _ ->
                        restoreBackupAndRelaunch(chosen.saveName, chosen.file)
                    }
                    .setNegativeButton("キャンセル") { _, _ ->
                        if (fromGameEnd) showBackupManagerDialog(fromGameEnd = true)
                    }
                    .show()
            }
            .setNegativeButton(if (fromGameEnd) "戻る" else "閉じる") { _, _ ->
                if (fromGameEnd) showPostEndOptionsDialog()
            }

        if (!fromGameEnd) {
            builder.setNeutralButton("今すぐ退避 (Ctrl+S)") { _, _ ->
                NativeBridge.nativePushKey(NativeBridge.KEY_CTRL_S)
            }
        }
        builder.show()
    }

    private fun showPadSizeDialog() {
        val choices = arrayOf("小（コンパクト・横画面向け）", "標準（大きめ・おすすめ）", "大（特大・押しやすさ重視）")
        AlertDialog.Builder(this)
            .setTitle("パッド・テンキーの大きさ")
            .setSingleChoiceItems(choices, padSizeMode) { dialog, which ->
                padSizeMode = which
                prefs.edit().putInt("pad_size", padSizeMode).apply()
                applyPadSize()
                dialog.dismiss()
            }
            .setNegativeButton("キャンセル", null)
            .show()
    }

    private fun showRepeatSpeedDialog() {
        val choices = arrayOf("遅い（安全・誤歩防止）", "標準", "速い（サクサク移動）")
        AlertDialog.Builder(this)
            .setTitle("長押し移動の速度")
            .setSingleChoiceItems(choices, repeatSpeedMode) { dialog, which ->
                repeatSpeedMode = which
                prefs.edit().putInt("repeat_speed", repeatSpeedMode).apply()
                dialog.dismiss()
            }
            .setNegativeButton("キャンセル", null)
            .show()
    }

    private fun showSaveSelectorDialog() {
        val saveDir = extractedLibDir?.let { File(it, "save") }
        val existingSaves = saveDir?.listFiles()
            ?.filter { it.isFile && !it.name.startsWith(".") && it.name != "delete.me" }
            ?.map { it.name }
            ?.sorted()
            ?: emptyList()

        val input = EditText(this).apply {
            setText(currentPlayerName)
            hint = "プレイヤー名 (セーブファイル名)"
            setSingleLine(true)
        }

        val info = if (existingSaves.isEmpty()) {
            "現在のセーブファイルはありません。\n次回起動時のプレイヤー名を指定できます。"
        } else {
            "既存セーブ: ${existingSaves.joinToString(", ")}\n名前を変更して次回起動時に切り替えられます。"
        }

        AlertDialog.Builder(this)
            .setTitle("プレイヤー / セーブ設定")
            .setMessage(info)
            .setView(input)
            .setPositiveButton("保存して次回適用") { _, _ ->
                val name = input.text.toString().trim().ifEmpty { "PLAYER" }
                currentPlayerName = name
                prefs.edit().putString("player_name", name).apply()
                Toast.makeText(
                    this,
                    "プレイヤー名を「$name」に設定しました。Ctrl+Xで終了後に再起動すると反映されます。",
                    Toast.LENGTH_LONG
                ).show()
            }
            .setNegativeButton("キャンセル", null)
            .show()
    }

    private fun showAutoCombatSettingsDialog() {
        stopKeyRepeat()
        val modeLabel = if (autoExploreEnabled) "自動探索＋自動戦闘（おすすめ）" else "自動戦闘のみ（探索は手動）"
        val styleLabel = when (autoCombatStyle) {
            NativeBridge.AUTO_STYLE_MELEE -> "近接のみ"
            NativeBridge.AUTO_STYLE_MACRO_OR_MELEE -> "カスタム遠距離マクロ＋近接"
            else -> "射撃優先＋近接（おすすめ）"
        }
        val multLabel = when (autoMultiplierMode) {
            NativeBridge.AUTO_MULTIPLIER_STOP_ON_SIGHT -> "発見したら即停止"
            NativeBridge.AUTO_MULTIPLIER_IGNORE_DISTANT -> "スルー（隣接のみ迎撃）"
            else -> "最優先で速攻＋3体以上で停止"
        }
        val speedItemLabel = when (autoSpeedMode) {
            NativeBridge.AUTO_SPEED_STAFF_THEN_POTION -> "スピードの杖優先 → 薬"
            NativeBridge.AUTO_SPEED_POTION_THEN_STAFF -> "スピードの薬優先 → 杖"
            NativeBridge.AUTO_SPEED_POTION_ONLY -> "スピードの薬のみ"
            NativeBridge.AUTO_SPEED_STAFF_ONLY -> "スピードの杖のみ"
            else -> "OFF（使わない）"
        }
        val speedLabel = when (autoCombatSpeedMode) {
            0 -> "ゆっくり (180ms)"
            2 -> "速い (45ms)"
            else -> "標準 (95ms)"
        }
        val lootLabel = if (autoLootEnabled) "ON（探索中に拾いに行く）" else "OFF"
        val destroyLabel = if (autoDestroyGoodEquip) "ON（自動破壊する）" else "OFF"
        val macroPreview = if (autoCombatRangedMacro.isBlank()) "未設定" else autoCombatRangedMacro
        val items = arrayOf(
            "動作モード: $modeLabel",
            "アイテム・お金を積極的に拾う: $lootLabel",
            "戦闘スタイル: $styleLabel",
            "戦闘開始時の自動加速: $speedItemLabel",
            "増殖モンスター対策: $multLabel",
            "HP 停止ライン: ${autoCombatHpPct}% 以下で自動停止",
            "オート速度: $speedLabel",
            "武器防具の上質以下を自動破壊: $destroyLabel",
            "遠距離マクロ設定: $macroPreview"
        )

        AlertDialog.Builder(this)
            .setTitle("オートモード設定")
            .setItems(items) { _, which ->
                when (which) {
                    0 -> showAutoModeTypeDialog()
                    1 -> showAutoLootDialog()
                    2 -> showAutoCombatStyleDialog()
                    3 -> showAutoSpeedModeDialog()
                    4 -> showAutoMultiplierModeDialog()
                    5 -> showAutoCombatHpDialog()
                    6 -> showAutoCombatSpeedDialog()
                    7 -> showAutoDestroyGoodEquipDialog()
                    8 -> showAutoCombatMacroDialog()
                }
            }
            .setPositiveButton("閉じる", null)
            .show()
    }

    private fun showAutoSpeedModeDialog() {
        val choices = arrayOf(
            "OFF（使わない・初期設定）",
            "スピードの杖優先 → なければ薬（おすすめ）",
            "スピードの薬優先 → なければ杖",
            "スピードの薬のみ自動使用",
            "スピードの杖のみ自動使用"
        )
        AlertDialog.Builder(this)
            .setTitle("戦闘開始時の自動加速")
            .setSingleChoiceItems(choices, autoSpeedMode) { dialog, which ->
                autoSpeedMode = which.coerceIn(0, 4)
                prefs.edit().putInt("auto_speed_mode", autoSpeedMode).apply()
                NativeBridge.nativeSetAutoSpeedMode(autoSpeedMode)
                val toastText = when (autoSpeedMode) {
                    NativeBridge.AUTO_SPEED_STAFF_THEN_POTION -> "戦闘開始時の自動加速: スピードの杖優先 → 薬"
                    NativeBridge.AUTO_SPEED_POTION_THEN_STAFF -> "戦闘開始時の自動加速: スピードの薬優先 → 杖"
                    NativeBridge.AUTO_SPEED_POTION_ONLY -> "戦闘開始時の自動加速: スピードの薬のみ"
                    NativeBridge.AUTO_SPEED_STAFF_ONLY -> "戦闘開始時の自動加速: スピードの杖のみ"
                    else -> "戦闘開始時の自動加速: OFF"
                }
                showAutoToast(toastText)
                dialog.dismiss()
            }
            .setNegativeButton("戻る") { _, _ -> showAutoCombatSettingsDialog() }
            .show()
    }

    private fun showAutoLootDialog() {
        val choices = arrayOf(
            "ON（見つけたアイテム・お金を積極的に拾いに行く・おすすめ）",
            "OFF（探索中に拾いに行かない）"
        )
        val currentIdx = if (autoLootEnabled) 0 else 1
        AlertDialog.Builder(this)
            .setTitle("アイテム・お金を積極的に拾う")
            .setSingleChoiceItems(choices, currentIdx) { dialog, which ->
                autoLootEnabled = (which == 0)
                prefs.edit().putBoolean("auto_loot", autoLootEnabled).apply()
                NativeBridge.nativeSetAutoLootEnabled(autoLootEnabled)
                showAutoToast(
                    if (autoLootEnabled) "アイテム・お金の積極回収 ON"
                    else "アイテム・お金の積極回収 OFF"
                )
                dialog.dismiss()
            }
            .setNegativeButton("戻る") { _, _ -> showAutoCombatSettingsDialog() }
            .show()
    }

    private fun showAutoMultiplierModeDialog() {
        val choices = arrayOf(
            "発見したら即オート停止（扉閉め・範囲攻撃・撤退を手動判断）",
            "追いかけずスルー（隣接時のみ迎撃・3体以上で自動停止）",
            "最優先で速攻処理＋3体以上で自動停止（おすすめ・ジリ貧防止）"
        )
        AlertDialog.Builder(this)
            .setTitle("増殖モンスター対策")
            .setSingleChoiceItems(choices, autoMultiplierMode) { dialog, which ->
                autoMultiplierMode = which
                prefs.edit().putInt("auto_multiplier_mode", autoMultiplierMode).apply()
                NativeBridge.nativeSetAutoMultiplierMode(autoMultiplierMode)
                dialog.dismiss()
            }
            .setNegativeButton("戻る") { _, _ -> showAutoCombatSettingsDialog() }
            .show()
    }

    private fun showAutoDestroyGoodEquipDialog() {
        val choices = arrayOf(
            "ON（上質・並・壊れ・呪いの武器防具を自動破壊）",
            "OFF（自動破壊しない）"
        )
        val currentIdx = if (autoDestroyGoodEquip) 0 else 1
        AlertDialog.Builder(this)
            .setTitle("武器防具の上質以下を自動破壊")
            .setSingleChoiceItems(choices, currentIdx) { dialog, which ->
                autoDestroyGoodEquip = (which == 0)
                prefs.edit().putBoolean("auto_destroy_good_equip", autoDestroyGoodEquip).apply()
                NativeBridge.nativeSetAutoDestroyGoodEquip(
                    enabled = autoDestroyGoodEquip,
                    sweepNow = autoDestroyGoodEquip
                )
                showAutoToast(
                    if (autoDestroyGoodEquip) "武器防具の上質以下を自動破壊 ON（次の行動時に整理します）"
                    else "武器防具の上質以下を自動破壊 OFF"
                )
                dialog.dismiss()
            }
            .setNeutralButton("今すぐ所持品を整理") { _, _ ->
                autoDestroyGoodEquip = true
                prefs.edit().putBoolean("auto_destroy_good_equip", true).apply()
                NativeBridge.nativeSetAutoDestroyGoodEquip(enabled = true, sweepNow = true)
                showAutoToast("次の行動時に上質以下の武器防具を一括破壊します")
            }
            .setNegativeButton("戻る") { _, _ -> showAutoCombatSettingsDialog() }
            .show()
    }

    private fun showAutoModeTypeDialog() {
        val choices = arrayOf(
            "自動探索＋自動戦闘（おすすめ・未探索エリアと扉を巡回し敵を自動撃破）",
            "自動戦闘のみ（探索は手動・視界内の敵を倒したら自動終了）"
        )
        val currentIdx = if (autoExploreEnabled) 0 else 1
        AlertDialog.Builder(this)
            .setTitle("オート動作モード")
            .setSingleChoiceItems(choices, currentIdx) { dialog, which ->
                autoExploreEnabled = (which == 0)
                prefs.edit().putBoolean("auto_explore", autoExploreEnabled).apply()
                applyAutoCombatConfig()
                updateAutoCombatButtonStyle()
                dialog.dismiss()
            }
            .setNegativeButton("戻る") { _, _ -> showAutoCombatSettingsDialog() }
            .show()
    }

    private fun showAutoCombatStyleDialog() {
        val choices = arrayOf(
            "近接のみ（視界内の敵へ接近して殴る）",
            "射撃優先＋近接（弓と矢弾があれば射撃、隣接時は殴る）",
            "遠距離マクロ＋近接（設定した魔法/技マクロで攻撃、隣接時は殴る）"
        )
        AlertDialog.Builder(this)
            .setTitle("自動戦闘スタイル")
            .setSingleChoiceItems(choices, autoCombatStyle) { dialog, which ->
                autoCombatStyle = which
                prefs.edit().putInt("auto_style", autoCombatStyle).apply()
                applyAutoCombatConfig()
                dialog.dismiss()
                if (which == NativeBridge.AUTO_STYLE_MACRO_OR_MELEE && autoCombatRangedMacro.isBlank()) {
                    showAutoCombatMacroDialog()
                }
            }
            .setNegativeButton("戻る") { _, _ -> showAutoCombatSettingsDialog() }
            .show()
    }

    private fun showAutoCombatHpDialog() {
        val values = intArrayOf(40, 50, 60, 70, 80)
        val labels = arrayOf(
            "40% 以下で停止（攻め重視）",
            "50% 以下で停止",
            "60% 以下で停止（標準・おすすめ）",
            "70% 以下で停止（慎重）",
            "80% 以下で停止（安全最優先）"
        )
        val currentIdx = values.indexOf(autoCombatHpPct).let { if (it >= 0) it else 2 }
        AlertDialog.Builder(this)
            .setTitle("HP 安全停止ライン")
            .setSingleChoiceItems(labels, currentIdx) { dialog, which ->
                autoCombatHpPct = values[which]
                prefs.edit().putInt("auto_hp_pct", autoCombatHpPct).apply()
                applyAutoCombatConfig()
                dialog.dismiss()
            }
            .setNegativeButton("戻る") { _, _ -> showAutoCombatSettingsDialog() }
            .show()
    }

    private fun showAutoCombatSpeedDialog() {
        val labels = arrayOf(
            "ゆっくり (180ms / 状況を確認しやすい)",
            "標準 (95ms / バランス重視)",
            "速い (45ms / サクサク探索＆殲滅)"
        )
        AlertDialog.Builder(this)
            .setTitle("オート速度")
            .setSingleChoiceItems(labels, autoCombatSpeedMode) { dialog, which ->
                autoCombatSpeedMode = which
                prefs.edit().putInt("auto_speed", autoCombatSpeedMode).apply()
                applyAutoCombatConfig()
                dialog.dismiss()
            }
            .setNegativeButton("戻る") { _, _ -> showAutoCombatSettingsDialog() }
            .show()
    }

    private fun showAutoCombatMacroDialog() {
        val input = EditText(this).apply {
            setText(autoCombatRangedMacro)
            hint = "例: m1a5 または m1a*t"
            setSingleLine(true)
        }
        val desc = "遠距離の敵に使うキー列を入力してください。\n" +
            "実行前に最寄りの射線上の敵を自動ターゲットするため、末尾に「5」や「*t」を付けるとそのまま撃てます。\n" +
            "特殊記法: \\e=ESC, \\r=Enter, \\s=Space, ^X=Ctrl+X\n" +
            "例: 魔法書1のaを撃つ → m1a5"

        AlertDialog.Builder(this)
            .setTitle("カスタム遠距離マクロ")
            .setMessage(desc)
            .setView(input)
            .setPositiveButton("保存") { _, _ ->
                autoCombatRangedMacro = input.text.toString().trim()
                prefs.edit().putString("auto_macro", autoCombatRangedMacro).apply()
                applyAutoCombatConfig()
                showAutoToast(
                    if (autoCombatRangedMacro.isBlank()) "遠距離マクロをクリアしました"
                    else "遠距離マクロを保存しました: $autoCombatRangedMacro"
                )
            }
            .setNegativeButton("キャンセル", null)
            .show()
    }

    private fun showHelpDialog() {
        val msg = """
            【オート探索＆自動戦闘（AUTO）】
            ・上部の「AUTO」またはクイックバーの「⚡ オート探索」を押すと、ダンジョン内の未探索エリア・閉じた扉・見つけたアイテムやお金（自動破壊対象は除外）を自動で回収・探索し、敵を見つけたら自動で戦闘します。
            ・上部の「画面OFF」またはクイックバーの「🌑 画面OFF」を押すと、オート探索を裏で動かしたまま画面全体を真っ黒（省電力・最低輝度）に隠せます。画面をダブルタップ（または戻るキー）すると、オートを止めずにすぐ再表示できます。
            ・クイックバーの「↑上階段」「↓下階段」（または Menu）を押すと、発見済みの最寄り上り階段(<)／下り階段(>)まで自動で安全移動します（到着後は手動で < / > を押して移動）。
            ・クイックバーの「🏠 徒歩帰還」（または Menu → 徒歩で地上へ帰還）を押すと、持ち物が満杯のままでもアイテム回収を省いて上り階段を探して自動で登り続け、地上まで一気に徒歩帰還します（HP低下・衰弱・確認画面では安全停止）。
            ・敵を倒すと自動で探索を再開し、その階の探索が終わると自動停止します（ワーグ殲滅・ランダムクエスト等の討伐クエスト階では、クエスト達成対象を最優先で追跡・扉開放・罠解除・隠し扉探索・瓦礫掘削しながら積極的に討伐します）。
            ・増殖する敵（シラミ・スライム・カビ等）は標準で最優先で速攻処理し、3体以上になったらジリ貧になる前に自動停止します（設定から発見即停止／スルーにも変更可）。
            ・「Menu → オート設定 → 戦闘開始時の自動加速」を ON にすると、敵との戦闘開始時に未加速なら所持している「スピードの杖」や「スピードの薬」を自動使用します（!q / !u / !* の銘入り品は保護）。
            ・以下の条件で自動的に安全停止します:
              1. HPが設定ライン（初期値 60%）以下になった時
              2. 空腹・持ち物満杯・盲目／混乱／幻覚・明かり切れの時
              3. 増殖モンスターが3体以上に増えた時・確認プロンプトが出た時・手動操作時
            ・「AUTO」ボタンを長押し、または「Menu → オート設定」から動作モード・戦闘スタイル・自動加速・増殖対策・HPライン・速度を変更できます。

            【自動破壊（初期設定 ON）】
            ・無価値な死体・骨・がらくた等（簡易自動破壊）と、鑑定／簡易鑑定済みの「上質以下（上質・並・壊れ・呪い）」の武器・防具を自動で破壊します。
            ・装備中・価値のある品・未鑑定品・賞金首の死体/骨・種族/職業の専用品・未開封の箱・高級（エゴ）・特別（アーティファクト）・レア装備・!k 銘入り品は保護されます。
            ・「Menu → オート設定 → 武器防具の上質以下を自動破壊」やゲーム内オプション（= → 8）から調整できます。

            【基本操作】
            ・左下の8方向パッドはタップで1歩、押しっぱなしで連続移動します（メニューから速度・サイズ変更可）。
            ・8方向パッドにはテンキー数字(1〜9)も併記しているため、そのまま数字選択にも使えます。
            ・「123」ボタンで専用の数字テンキー（0〜9・00・*・削除・決定）へワンタップ切替できます。
            ・画面タップで Space（メッセージ送り/決定）、スワイプでも8方向移動できます。
            ・「↵ 決定/Menu」で変愚蛮怒の統一コマンドメニューを開けます。
            ・「走る (.)」を押してから方向を選ぶとダッシュします。
            ・「KB」ボタンでソフトキーボードを開き、日本語の名前入力や任意のキー入力ができます。
            ・戻るボタンは ESC（キャンセル）として動作します。

            【セーブ自動退避（死亡対策）】
            ・階段移動（自動セーブ）や Ctrl+S / Ctrl+X のたびに生存セーブが別フォルダへ自動退避されます（最大10世代）。
            ・死亡してゲームが終わっても「生存データから再開」または「Menu → 退避セーブから復活」で死ぬ前の時点から復活できます。
        """.trimIndent()

        AlertDialog.Builder(this)
            .setTitle("操作ヘルプ")
            .setMessage(msg)
            .setPositiveButton("OK", null)
            .show()
    }

    override fun onFrameUpdated(termIndex: Int) {
        terminalView.notifyNativeFrameUpdated(termIndex)
    }

    override fun onGameLog(message: String) {
        if (message.isBlank()) return
        runOnUiThread {
            showAutoToast(message)
        }
    }

    override fun onAutoModeChanged(enabled: Boolean, reason: String) {
        runOnUiThread {
            autoCombatActive = enabled
            updateAutoCombatButtonStyle()
            if (reason.isNotBlank()) {
                showAutoToast(reason)
            }
        }
    }

    private fun relaunchApp(newGame: Boolean) {
        stopKeyRepeat()
        prefs.edit().putBoolean("pending_new_game", newGame).commit()
        val intent = packageManager.getLaunchIntentForPackage(packageName)?.apply {
            addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TASK)
        }
        if (intent != null) {
            startActivity(intent)
        }
        finish()
        Process.killProcess(Process.myPid())
    }

    override fun onGameEnded(message: String) {
        runOnUiThread {
            stopKeyRepeat()
            if (stealthScreenOff) {
                setStealthScreenOff(false)
            }
            autoCombatActive = false
            updateAutoCombatButtonStyle()
            if (isFinishing || isDestroyed) return@runOnUiThread

            val latestBackup = findLatestAliveBackup()
            val baseMsg = if (message.isBlank() || message == "shutdown") {
                "ゲームを終了しました。"
            } else {
                "ゲームを終了しました:\n$message"
            }

            if (latestBackup != null) {
                val (saveName, backupFile) = latestBackup
                val fmt = SimpleDateFormat("MM/dd HH:mm:ss", Locale.getDefault())
                val timeStr = fmt.format(Date(backupFile.lastModified()))
                val msgWithBackup = "$baseMsg\n\n" +
                    "直前の生存セーブ退避データが残っています:\n" +
                    "[$saveName] ($timeStr)\n" +
                    "死亡後でも「生存データから再開」で復活できます。"

                AlertDialog.Builder(this)
                    .setTitle("変愚蛮怒")
                    .setMessage(msgWithBackup)
                    .setCancelable(false)
                    .setPositiveButton("生存データから再開") { _, _ ->
                        restoreBackupAndRelaunch(saveName, backupFile)
                    }
                    .setNeutralButton("履歴 / 新規") { _, _ ->
                        showPostEndOptionsDialog()
                    }
                    .setNegativeButton("アプリ終了") { _, _ ->
                        finish()
                        Process.killProcess(Process.myPid())
                    }
                    .show()
            } else {
                AlertDialog.Builder(this)
                    .setTitle("変愚蛮怒")
                    .setMessage(baseMsg)
                    .setCancelable(false)
                    .setPositiveButton("もう一度起動") { _, _ ->
                        relaunchApp(newGame = false)
                    }
                    .setNeutralButton("新規キャラ") { _, _ ->
                        relaunchApp(newGame = true)
                    }
                    .setNegativeButton("アプリ終了") { _, _ ->
                        finish()
                        Process.killProcess(Process.myPid())
                    }
                    .show()
            }
        }
    }

    private fun showPostEndOptionsDialog() {
        val options = arrayOf(
            "退避履歴から選んで復元",
            "そのまま起動（通常の再起動）",
            "新規キャラクターで開始",
            "アプリ終了"
        )
        AlertDialog.Builder(this)
            .setTitle("再開方法を選択")
            .setCancelable(false)
            .setItems(options) { _, which ->
                when (which) {
                    0 -> showBackupManagerDialog(fromGameEnd = true)
                    1 -> relaunchApp(newGame = false)
                    2 -> relaunchApp(newGame = true)
                    3 -> {
                        finish()
                        Process.killProcess(Process.myPid())
                    }
                }
            }
            .show()
    }

    @Deprecated("Deprecated in Java")
    override fun onBackPressed() {
        // 画面OFF中は戻るキーで画面再表示のみ行う（オート探索は止めない）
        if (stealthScreenOff) {
            setStealthScreenOff(false)
            return
        }
        // ソフトキーボード表示中はキーボードを閉じてテンキー・パッドを復帰させる
        if (softKeyboardVisible) {
            hideSoftKeyboard()
            return
        }
        // 戻るキーはローグライクで頻用する ESC に割り当てる
        if (NativeBridge.nativeGetState() == NativeBridge.STATE_RUNNING) {
            NativeBridge.nativePushKey(NativeBridge.KEY_ESC)
        } else {
            super.onBackPressed()
        }
    }

    override fun onKeyDown(keyCode: Int, event: KeyEvent): Boolean {
        if (keyCode == KeyEvent.KEYCODE_BACK) {
            onBackPressed()
            return true
        }
        if (stealthScreenOff) {
            if (keyCode == KeyEvent.KEYCODE_VOLUME_UP ||
                keyCode == KeyEvent.KEYCODE_VOLUME_DOWN ||
                keyCode == KeyEvent.KEYCODE_VOLUME_MUTE
            ) {
                return super.onKeyDown(keyCode, event)
            }
            return true
        }
        if (terminalView.handleKeyDown(keyCode, event)) {
            return true
        }
        return super.onKeyDown(keyCode, event)
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (hasFocus && stealthScreenOff) {
            applyStealthSystemBars(hide = true)
        }
    }

    override fun onPause() {
        stopKeyRepeat()
        if (softKeyboardVisible) {
            hideSoftKeyboard()
        }
        if (stealthScreenOff) {
            setStealthScreenOff(false)
        }
        if (autoCombatActive) {
            NativeBridge.nativeSetAutoCombat(false)
        }
        super.onPause()
    }

    override fun onDestroy() {
        stopKeyRepeat()
        hideAutoBanner()
        hideStealthHintRunnable?.let { repeatHandler.removeCallbacks(it) }
        hideStealthHintRunnable = null
        if (isFinishing) {
            NativeBridge.nativeRequestShutdown()
        }
        bgExecutor.shutdownNow()
        super.onDestroy()
    }

    private fun dp(value: Int): Int {
        return (value * resources.displayMetrics.density + 0.5f).toInt()
    }
}
