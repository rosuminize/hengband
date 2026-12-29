package org.hengband.android

object NativeBridge {
    const val CELL_WIDE_FLAG: Int = 0x40000000
    const val CELL_WIDE_TRAIL: Int = -1

    const val STATE_IDLE: Int = 0
    const val STATE_STARTING: Int = 1
    const val STATE_RUNNING: Int = 2
    const val STATE_ENDED: Int = 3

    const val KEY_BACKSPACE: Int = 0x08
    const val KEY_TAB: Int = 0x09
    const val KEY_ENTER: Int = 0x0D
    const val KEY_CTRL_P: Int = 0x10
    const val KEY_CTRL_R: Int = 0x12
    const val KEY_CTRL_S: Int = 0x13
    const val KEY_CTRL_X: Int = 0x18
    const val KEY_ESC: Int = 0x1B
    const val KEY_SPACE: Int = 0x20

    const val AUTO_STYLE_MELEE: Int = 0
    const val AUTO_STYLE_SHOOT_OR_MELEE: Int = 1
    const val AUTO_STYLE_MACRO_OR_MELEE: Int = 2

    const val AUTO_MULTIPLIER_STOP_ON_SIGHT: Int = 0
    const val AUTO_MULTIPLIER_IGNORE_DISTANT: Int = 1
    const val AUTO_MULTIPLIER_BURST_OR_STOP: Int = 2

    const val AUTO_SPEED_OFF: Int = 0
    const val AUTO_SPEED_STAFF_THEN_POTION: Int = 1
    const val AUTO_SPEED_POTION_THEN_STAFF: Int = 2
    const val AUTO_SPEED_POTION_ONLY: Int = 3
    const val AUTO_SPEED_STAFF_ONLY: Int = 4

    init {
        System.loadLibrary("hengband_android")
    }

    interface Callback {
        fun onFrameUpdated(termIndex: Int)
        fun onGameEnded(message: String)
        fun onGameLog(message: String)
        fun onAutoModeChanged(enabled: Boolean, reason: String)
    }

    @JvmStatic
    external fun nativeStartGame(
        libPath: String,
        playerName: String,
        newGame: Boolean,
        initialCols: Int,
        initialRows: Int,
        callback: Callback
    ): Boolean

    @JvmStatic
    external fun nativePushKey(keyCode: Int)

    @JvmStatic
    external fun nativePushText(text: String)

    @JvmStatic
    external fun nativeRequestResize(termIndex: Int, cols: Int, rows: Int)

    @JvmStatic
    external fun nativeRequestShutdown()

    @JvmStatic
    external fun nativeSetAutoCombat(enabled: Boolean)

    @JvmStatic
    external fun nativeStartAutoStairs(goUp: Boolean)

    @JvmStatic
    external fun nativeStartAutoReturnToSurface()

    @JvmStatic
    external fun nativeIsAutoCombatEnabled(): Boolean

    @JvmStatic
    external fun nativeConfigureAutoCombat(
        autoExplore: Boolean,
        style: Int,
        hpThresholdPct: Int,
        delayMs: Int,
        rangedMacro: String
    )

    @JvmStatic
    external fun nativeSetAutoDestroyGoodEquip(enabled: Boolean, sweepNow: Boolean)

    @JvmStatic
    external fun nativeSetAutoMultiplierMode(mode: Int)

    @JvmStatic
    external fun nativeSetAutoLootEnabled(enabled: Boolean)

    @JvmStatic
    external fun nativeSetAutoSpeedMode(mode: Int)

    @JvmStatic
    external fun nativeGetState(): Int

    @JvmStatic
    external fun nativeGetTermInfo(termIndex: Int, outInfo: IntArray): Boolean

    @JvmStatic
    external fun nativeCopyTermBuffer(termIndex: Int, outCells: IntArray, outColors: IntArray): Boolean
}
