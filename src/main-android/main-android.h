#pragma once

/*!
 * @file main-android.h
 * @brief Android ネイティブフロントエンドの公開インタフェース
 */

#include <cstdint>
#include <string_view>

namespace hengband_android {

constexpr int ANDROID_TERM_COUNT = 4;
constexpr int32_t CELL_WIDE_FLAG = 0x40000000;
constexpr int32_t CELL_WIDE_TRAIL = -1;

enum class GameState : int {
    IDLE = 0,
    STARTING = 1,
    RUNNING = 2,
    ENDED = 3,
};

enum class AutoCombatStyle : int {
    MELEE_ONLY = 0,
    SHOOT_OR_MELEE = 1,
    MACRO_OR_MELEE = 2,
};

enum class AutoMultiplierMode : int {
    STOP_ON_SIGHT = 0,
    IGNORE_DISTANT = 1,
    BURST_OR_STOP = 2,
};

enum class AutoTask : int {
    NORMAL = 0,
    STAIRS_UP = 1,
    STAIRS_DOWN = 2,
    RETURN_TO_SURFACE = 3,
};

enum class AutoSpeedMode : int {
    OFF = 0,
    STAFF_THEN_POTION = 1,
    POTION_THEN_STAFF = 2,
    POTION_ONLY = 3,
    STAFF_ONLY = 4,
};

bool is_android_auto_destroy_good_equip_enabled();
bool consume_android_auto_destroy_sweep_request(bool in_dungeon);

} // namespace hengband_android
