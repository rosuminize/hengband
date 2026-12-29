/*!
 * @file main-android.cpp
 * @brief Android 向けネイティブ端末フロントエンドおよび JNI ブリッジ実装
 */

#include "main-android/main-android.h"
#include "autopick/autopick-destroyer.h"
#include "autopick/autopick-finder.h"
#include "autopick/autopick-util.h"
#include "core/asking-player.h"
#include "core/game-play.h"
#include "game-option/input-options.h"
#include "game-option/runtime-arguments.h"
#include "inventory/inventory-object.h"
#include "inventory/inventory-slot-types.h"
#include "io/files-util.h"
#include "io/input-context.h"
#include "locale/character-encoding.h"
#include "locale/multibyte-char.h"
#include "main/angband-initializer.h"
#include "monster-race/race-misc-flags.h"
#include "monster/monster-timed-effects.h"
#include "object/object-info.h"
#include "object/object-mark-types.h"
#include "object/tval-types.h"
#include "player/digestion-processor.h"
#include "player/player-status-flags.h"
#include "player/process-name.h"
#include "sv-definition/sv-bow-types.h"
#include "sv-definition/sv-potion-types.h"
#include "sv-definition/sv-staff-types.h"
#include "system/angband.h"
#include "system/dungeon/dungeon-definition.h"
#include "system/dungeon/quest-definition.h"
#include "system/dungeon/quest-list.h"
#include "system/enums/terrain/terrain-characteristics.h"
#include "system/floor/floor-info.h"
#include "system/gamevalue.h"
#include "system/grid-type-definition.h"
#include "system/item/item-entity.h"
#include "system/monrace/monrace-definition.h"
#include "system/monster-entity.h"
#include "system/player-type-definition.h"
#include "system/system-variables.h"
#include "system/terrain/terrain-definition.h"
#include "target/projection-path-calculator.h"
#include "target/target.h"
#include "term/gameterm.h"
#include "term/term-color-types.h"
#include "term/z-term.h"
#include "term/z-util.h"
#include "timed-effect/timed-effects.h"
#include "util/angband-files.h"
#include "util/int-char-converter.h"
#include "util/string-processor.h"
#include "view/display-messages.h"
#include "world/world.h"

#include <android/log.h>
#include <jni.h>
#include <pthread.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <exception>
#include <filesystem>
#include <memory>
#include <mutex>
#include <queue>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <variant>
#include <vector>

namespace {

constexpr const char *LOG_TAG = "HengbandNative";

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

constexpr int ANDROID_KEY_QUEUE_SIZE = 1024;
constexpr size_t GAME_THREAD_STACK_SIZE = 8 * 1024 * 1024;

enum class PendingAutoAction : int {
    NONE = 0,
    FIRE_AMMO = 1,
    AIM_TARGET = 2,
    OPEN_DOOR_DIR = 3,
    USE_ITEM = 4,
};

struct AndroidQuitException : public std::exception {
    std::string message;
    explicit AndroidQuitException(std::string msg)
        : message(std::move(msg))
    {
    }
    const char *what() const noexcept override
    {
        return message.c_str();
    }
};

struct TermSnapshot {
    int cols = TERM_DEFAULT_COLS;
    int rows = TERM_DEFAULT_ROWS;
    int cursor_x = 0;
    int cursor_y = 0;
    bool cursor_visible = false;
    uint64_t revision = 0;
    std::vector<int32_t> cells;
    std::vector<int32_t> colors;
};

struct ResizeRequest {
    bool pending = false;
    int cols = TERM_DEFAULT_COLS;
    int rows = TERM_DEFAULT_ROWS;
};

struct GameLaunchArgs {
    std::string lib_path;
    std::string player_name;
    bool new_game = false;
    int initial_cols = TERM_DEFAULT_COLS;
    int initial_rows = TERM_DEFAULT_ROWS;
};

struct AndroidFrontendState {
    JavaVM *jvm = nullptr;
    jobject callback_global = nullptr;
    jmethodID on_frame_updated_mid = nullptr;
    jmethodID on_game_ended_mid = nullptr;
    jmethodID on_game_log_mid = nullptr;
    jmethodID on_auto_mode_changed_mid = nullptr;

    std::atomic<int> game_state{ static_cast<int>(hengband_android::GameState::IDLE) };
    std::atomic<bool> shutdown_requested{ false };

    // 自動探索・自動戦闘モード設定・状態
    std::atomic<bool> auto_combat_enabled{ false };
    std::atomic<bool> auto_combat_reset_requested{ false };
    std::atomic<bool> auto_explore_enabled{ true };
    std::atomic<bool> auto_loot_enabled{ true };
    std::atomic<bool> auto_destroy_good_equip{ true };
    std::atomic<int> auto_destroy_sweep_mode{ 1 }; // 0=none, 1=sweep in dungeon, 2=sweep immediately
    std::atomic<int> auto_multiplier_mode{ static_cast<int>(hengband_android::AutoMultiplierMode::BURST_OR_STOP) };
    std::atomic<int> auto_speed_mode{ static_cast<int>(hengband_android::AutoSpeedMode::OFF) };
    std::atomic<int> auto_task{ static_cast<int>(hengband_android::AutoTask::NORMAL) };
    std::atomic<int> auto_combat_style{ static_cast<int>(hengband_android::AutoCombatStyle::SHOOT_OR_MELEE) };
    std::atomic<int> auto_combat_hp_pct{ 60 };
    std::atomic<int> auto_combat_delay_ms{ 95 };
    std::mutex auto_config_mutex;
    std::string auto_ranged_macro;

    // ゲームスレッド専用のオート進行状態
    PendingAutoAction pending_auto_action = PendingAutoAction::NONE;
    char pending_ammo_label = '\0';
    char pending_open_dir = '\0';
    char pending_item_label = '\0';
    int auto_speed_staff_tries = 0;
    int auto_speed_potion_tries = 0;
    GAME_TURN last_auto_turn = -1;
    int auto_stall_count = 0;
    int auto_macro_stall_count = 0;
    int auto_stairs_start_hp = -1;
    GAME_TURN auto_explore_floor_turn = -1;
    std::unordered_map<int, int> auto_door_tries;
    std::unordered_set<int> auto_skipped_doors;
    std::unordered_map<int, int> auto_trap_tries;
    std::unordered_set<int> auto_skipped_traps;
    std::unordered_map<int, int> auto_search_tries;
    std::unordered_set<int> auto_searched_spots;
    std::unordered_map<int, int> auto_rubble_tries;
    std::unordered_set<int> auto_skipped_rubble;
    std::unordered_set<OBJECT_IDX> auto_ignored_o_idx;
    std::vector<GAME_TURN> auto_tile_last_seen;
    int auto_seen_h = 0;
    int auto_seen_w = 0;
    GAME_TURN auto_patrol_epoch = -1;
    int auto_patrol_sweeps = 0;
    bool auto_started_in_active_quest = false;
    bool auto_return_started_underground = false;
    std::deque<int> auto_explore_recent_pos;
    PRICE auto_explore_last_au = -1;
    int auto_explore_last_weight = -1;

    pthread_t game_thread{};
    bool game_thread_started = false;

    std::array<term_type, hengband_android::ANDROID_TERM_COUNT> terms;

    std::mutex snapshot_mutex;
    std::array<TermSnapshot, hengband_android::ANDROID_TERM_COUNT> snapshots;

    std::mutex input_mutex;
    std::condition_variable input_cv;
    std::deque<char> input_queue;
    std::array<ResizeRequest, hengband_android::ANDROID_TERM_COUNT> resize_requests;
};

AndroidFrontendState g_state;

int32_t decode_utf8_codepoint(std::string_view sv)
{
    if (sv.empty()) {
        return ' ';
    }

    const auto b0 = static_cast<unsigned char>(sv[0]);
    if (b0 < 0x80) {
        return static_cast<int32_t>(b0);
    }

    if ((b0 & 0xE0) == 0xC0 && sv.size() >= 2) {
        return ((b0 & 0x1F) << 6) | (static_cast<unsigned char>(sv[1]) & 0x3F);
    }

    if ((b0 & 0xF0) == 0xE0 && sv.size() >= 3) {
        return ((b0 & 0x0F) << 12) | ((static_cast<unsigned char>(sv[1]) & 0x3F) << 6) | (static_cast<unsigned char>(sv[2]) & 0x3F);
    }

    if ((b0 & 0xF8) == 0xF0 && sv.size() >= 4) {
        return ((b0 & 0x07) << 18) | ((static_cast<unsigned char>(sv[1]) & 0x3F) << 12) | ((static_cast<unsigned char>(sv[2]) & 0x3F) << 6) | (static_cast<unsigned char>(sv[3]) & 0x3F);
    }

    return '?';
}

int32_t attr_to_argb(TERM_COLOR attr)
{
    const auto idx = static_cast<uint8_t>(attr & 0x0F);
    const auto r = static_cast<int32_t>(angband_color_table[idx][1]);
    const auto g = static_cast<int32_t>(angband_color_table[idx][2]);
    const auto b = static_cast<int32_t>(angband_color_table[idx][3]);
    return static_cast<int32_t>(0xFF000000U | (static_cast<uint32_t>(r) << 16) | (static_cast<uint32_t>(g) << 8) | static_cast<uint32_t>(b));
}

JNIEnv *get_jni_env(bool &attached_here)
{
    attached_here = false;
    if (g_state.jvm == nullptr) {
        return nullptr;
    }

    JNIEnv *env = nullptr;
    const auto res = g_state.jvm->GetEnv(reinterpret_cast<void **>(&env), JNI_VERSION_1_6);
    if (res == JNI_OK) {
        return env;
    }

    if (res == JNI_EDETACHED) {
        JavaVMAttachArgs args{ JNI_VERSION_1_6, "HengbandGameThread", nullptr };
        if (g_state.jvm->AttachCurrentThread(&env, &args) == JNI_OK) {
            attached_here = true;
            return env;
        }
    }

    return nullptr;
}

void notify_frame_updated(int term_index)
{
    if (g_state.callback_global == nullptr || g_state.on_frame_updated_mid == nullptr) {
        return;
    }

    bool attached = false;
    JNIEnv *env = get_jni_env(attached);
    if (env == nullptr) {
        return;
    }

    env->CallVoidMethod(g_state.callback_global, g_state.on_frame_updated_mid, static_cast<jint>(term_index));
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
    }

    if (attached) {
        g_state.jvm->DetachCurrentThread();
    }
}

void notify_game_log(std::string_view message)
{
    if (g_state.callback_global == nullptr || g_state.on_game_log_mid == nullptr) {
        return;
    }

    bool attached = false;
    JNIEnv *env = get_jni_env(attached);
    if (env == nullptr) {
        return;
    }

    const std::string msg_str(message);
    jstring jmsg = env->NewStringUTF(msg_str.c_str());
    if (jmsg != nullptr) {
        env->CallVoidMethod(g_state.callback_global, g_state.on_game_log_mid, jmsg);
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
        }
        env->DeleteLocalRef(jmsg);
    }

    if (attached) {
        g_state.jvm->DetachCurrentThread();
    }
}

void notify_game_ended(std::string_view message)
{
    if (g_state.callback_global == nullptr || g_state.on_game_ended_mid == nullptr) {
        return;
    }

    bool attached = false;
    JNIEnv *env = get_jni_env(attached);
    if (env == nullptr) {
        return;
    }

    const std::string msg_str(message);
    jstring jmsg = env->NewStringUTF(msg_str.c_str());
    if (jmsg != nullptr) {
        env->CallVoidMethod(g_state.callback_global, g_state.on_game_ended_mid, jmsg);
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
        }
        env->DeleteLocalRef(jmsg);
    }

    if (attached) {
        g_state.jvm->DetachCurrentThread();
    }
}

void notify_auto_mode_changed(bool enabled, std::string_view reason)
{
    if (g_state.callback_global == nullptr || g_state.on_auto_mode_changed_mid == nullptr) {
        return;
    }

    bool attached = false;
    JNIEnv *env = get_jni_env(attached);
    if (env == nullptr) {
        return;
    }

    const std::string reason_str(reason);
    jstring jreason = env->NewStringUTF(reason_str.c_str());
    if (jreason != nullptr) {
        env->CallVoidMethod(
            g_state.callback_global,
            g_state.on_auto_mode_changed_mid,
            enabled ? JNI_TRUE : JNI_FALSE,
            jreason);
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
        }
        env->DeleteLocalRef(jreason);
    }

    if (attached) {
        g_state.jvm->DetachCurrentThread();
    }
}

void reset_auto_combat_runtime_state()
{
    g_state.pending_auto_action = PendingAutoAction::NONE;
    g_state.pending_ammo_label = '\0';
    g_state.pending_open_dir = '\0';
    g_state.pending_item_label = '\0';
    g_state.auto_speed_staff_tries = 0;
    g_state.auto_speed_potion_tries = 0;
    g_state.last_auto_turn = -1;
    g_state.auto_stall_count = 0;
    g_state.auto_macro_stall_count = 0;
    g_state.auto_stairs_start_hp = -1;
    g_state.auto_door_tries.clear();
    g_state.auto_skipped_doors.clear();
    g_state.auto_trap_tries.clear();
    g_state.auto_skipped_traps.clear();
    g_state.auto_search_tries.clear();
    g_state.auto_searched_spots.clear();
    g_state.auto_rubble_tries.clear();
    g_state.auto_skipped_rubble.clear();
    g_state.auto_ignored_o_idx.clear();
    g_state.auto_tile_last_seen.clear();
    g_state.auto_seen_h = 0;
    g_state.auto_seen_w = 0;
    g_state.auto_patrol_epoch = -1;
    g_state.auto_patrol_sweeps = 0;
    g_state.auto_started_in_active_quest = false;
    g_state.auto_return_started_underground = false;
    g_state.auto_explore_recent_pos.clear();
    g_state.auto_explore_last_au = -1;
    g_state.auto_explore_last_weight = -1;
}

void stop_auto_combat(std::string_view reason, bool on_game_thread)
{
    if (on_game_thread) {
        reset_auto_combat_runtime_state();
    }
    g_state.auto_task.store(static_cast<int>(hengband_android::AutoTask::NORMAL));
    const bool was_enabled = g_state.auto_combat_enabled.exchange(false);
    g_state.input_cv.notify_all();
    if (was_enabled) {
        notify_auto_mode_changed(false, reason);
    }
}

char delta_to_dir_char(int dy, int dx)
{
    const int sy = (dy > 0) ? 1 : (dy < 0 ? -1 : 0);
    const int sx = (dx > 0) ? 1 : (dx < 0 ? -1 : 0);
    if (sy == -1 && sx == -1) return '7';
    if (sy == -1 && sx == 0) return '8';
    if (sy == -1 && sx == 1) return '9';
    if (sy == 0 && sx == -1) return '4';
    if (sy == 0 && sx == 1) return '6';
    if (sy == 1 && sx == -1) return '1';
    if (sy == 1 && sx == 0) return '2';
    if (sy == 1 && sx == 1) return '3';
    return '5';
}

std::string expand_macro_sequence(std::string_view raw)
{
    std::string out;
    out.reserve(raw.size());
    for (size_t i = 0; i < raw.size(); ++i) {
        const char ch = raw[i];
        if (ch == '\\' && i + 1 < raw.size()) {
            const char next = raw[++i];
            switch (next) {
            case 'e':
            case 'E':
                out.push_back(ESCAPE);
                break;
            case 'r':
            case 'n':
                out.push_back('\r');
                break;
            case 's':
                out.push_back(' ');
                break;
            case 't':
                out.push_back('\t');
                break;
            case '\\':
                out.push_back('\\');
                break;
            default:
                out.push_back(next);
                break;
            }
        } else if (ch == '^' && i + 1 < raw.size()) {
            const char next = raw[++i];
            if ((next >= 'a' && next <= 'z') || (next >= 'A' && next <= 'Z')) {
                out.push_back(static_cast<char>(KTRL(next)));
            } else {
                out.push_back(next);
            }
        } else {
            out.push_back(ch);
        }
    }
    return out;
}

bool find_auto_shoot_setup(char &out_ammo_label, int &out_bow_range)
{
    if (p_ptr == nullptr || p_ptr->tval_ammo == ItemKindType::NONE) {
        return false;
    }

    const auto &bow_item = p_ptr->inventory[INVEN_BOW];
    if (!bow_item || !bow_item->is_valid()) {
        return false;
    }

    const auto tval = bow_item->bi_key.tval();
    const auto sval = bow_item->bi_key.sval();
    if (tval == ItemKindType::NONE || sval == SV_CRIMSON || sval == SV_HARP) {
        return false;
    }

    for (const auto slot : INVEN_PACK_SLOTS) {
        const auto &item = p_ptr->inventory[slot];
        if (!item || !item->is_valid()) {
            continue;
        }
        if (item->bi_key.tval() != p_ptr->tval_ammo) {
            continue;
        }
        if (item->inscription && (item->inscription->find("!f") != std::string::npos || item->inscription->find("!*") != std::string::npos)) {
            continue;
        }

        int tmul = bow_item->get_arrow_magnification();
        if (p_ptr->xtra_might) {
            ++tmul;
        }
        int range = 13 + (tmul * 100) / 80;
        if (bow_item->is_cross_bow()) {
            range -= 4;
        }
        out_bow_range = std::clamp(range, 5, MAX_PLAYER_SIGHT);
        out_ammo_label = index_to_label(slot);
        return true;
    }

    return false;
}

bool find_auto_speed_potion_label(char &out_label)
{
    if (p_ptr == nullptr) {
        return false;
    }

    for (const auto slot : INVEN_PACK_SLOTS) {
        const auto &item = p_ptr->inventory[slot];
        if (!item || !item->is_valid() || !item->is_aware()) {
            continue;
        }
        if (item->bi_key.tval() != ItemKindType::POTION || item->bi_key.sval() != SV_POTION_SPEED) {
            continue;
        }
        if (item->inscription
            && (item->inscription->find("!q") != std::string::npos
                || item->inscription->find("!*") != std::string::npos)) {
            continue;
        }
        out_label = index_to_label(slot);
        return true;
    }

    return false;
}

bool find_auto_speed_staff_label(char &out_label)
{
    if (p_ptr == nullptr) {
        return false;
    }

    char fallback_label = '\0';
    for (const auto slot : INVEN_PACK_SLOTS) {
        const auto &item = p_ptr->inventory[slot];
        if (!item || !item->is_valid() || !item->is_aware()) {
            continue;
        }
        if (item->bi_key.tval() != ItemKindType::STAFF || item->bi_key.sval() != SV_STAFF_SPEED) {
            continue;
        }
        if (item->inscription
            && (item->inscription->find("!u") != std::string::npos
                || item->inscription->find("!Z") != std::string::npos
                || item->inscription->find("!*") != std::string::npos)) {
            continue;
        }
        if (item->is_known()) {
            if (item->pval > 0) {
                out_label = index_to_label(slot);
                return true;
            }
            continue;
        }
        if (item->has_not_identification_flag(IdentificationFlag::EMPTY) && fallback_label == '\0') {
            fallback_label = index_to_label(slot);
        }
    }

    if (fallback_label != '\0') {
        out_label = fallback_label;
        return true;
    }

    return false;
}

bool try_auto_use_speed_item(const FloorType &floor, std::string &out_keys)
{
    const auto mode = static_cast<hengband_android::AutoSpeedMode>(g_state.auto_speed_mode.load());
    if (mode == hengband_android::AutoSpeedMode::OFF || p_ptr == nullptr || floor.inside_arena) {
        return false;
    }

    if (p_ptr->effects()->acceleration().is_active()) {
        return false;
    }

    const auto try_staff = [&]() -> bool {
        if (g_state.auto_speed_staff_tries >= 2) {
            return false;
        }
        char label = '\0';
        if (!find_auto_speed_staff_label(label)) {
            return false;
        }
        ++g_state.auto_speed_staff_tries;
        g_state.pending_auto_action = PendingAutoAction::USE_ITEM;
        g_state.pending_item_label = label;
        out_keys = rogue_like_commands ? "Z" : "u";
        return true;
    };

    const auto try_potion = [&]() -> bool {
        if (g_state.auto_speed_potion_tries >= 1) {
            return false;
        }
        char label = '\0';
        if (!find_auto_speed_potion_label(label)) {
            return false;
        }
        ++g_state.auto_speed_potion_tries;
        g_state.pending_auto_action = PendingAutoAction::USE_ITEM;
        g_state.pending_item_label = label;
        out_keys = "q";
        return true;
    };

    switch (mode) {
    case hengband_android::AutoSpeedMode::STAFF_THEN_POTION:
        return try_staff() || try_potion();
    case hengband_android::AutoSpeedMode::POTION_THEN_STAFF:
        return try_potion() || try_staff();
    case hengband_android::AutoSpeedMode::POTION_ONLY:
        return try_potion();
    case hengband_android::AutoSpeedMode::STAFF_ONLY:
        return try_staff();
    case hengband_android::AutoSpeedMode::OFF:
    default:
        return false;
    }
}

bool is_multiplier_monster(const MonsterEntity &m)
{
    return m.get_apparent_monrace().misc_flags.has(MonsterMiscType::MULTIPLY);
}

bool is_quest_target_monster(const FloorType &floor, const MonsterEntity &m)
{
    if (!m.is_valid() || !m.is_hostile() || m.is_riding()) {
        return false;
    }
    const auto qid = floor.get_quest_id();
    if (qid == QuestId::NONE) {
        return false;
    }
    const auto &quest = QuestList::get_instance().get_quest(qid);
    if (quest.status != QuestStatusType::TAKEN) {
        return false;
    }
    switch (quest.type) {
    case QuestKindType::KILL_LEVEL:
    case QuestKindType::RANDOM:
        return m.r_idx == quest.r_idx;
    case QuestKindType::KILL_ALL:
    case QuestKindType::KILL_NUMBER:
    case QuestKindType::TOWER:
        return true;
    default:
        return false;
    }
}

bool is_auto_rubble(const Grid &grid)
{
    const auto &t = grid.get_terrain(TerrainKind::MIMIC);
    return t.flags.has_all_of({ TerrainCharacteristics::CAN_DIG, TerrainCharacteristics::TUNNEL, TerrainCharacteristics::STONE })
        && t.flags.has_not(TerrainCharacteristics::WALL)
        && t.flags.has_not(TerrainCharacteristics::PERMANENT);
}

bool is_auto_passable_tile(const FloorType &floor, const Pos2D &pos)
{
    if (!floor.contains(pos, FloorBoundary::OUTER_WALL_EXCLUSIVE)) {
        return false;
    }

    const auto &grid = floor.get_grid(pos);
    if (floor.is_underground() && !(grid.info & (CAVE_KNOWN | CAVE_VIEW | CAVE_MARK))) {
        return false;
    }

    // 視認している非敵対・無視中のモンスターがいるマスは通過不可とする
    // （視界外のモンスターや敵対モンスターで1マス通路の探索経路が分断されないようにする）
    if (grid.has_monster()) {
        const auto &m = floor.m_list[grid.m_idx];
        if (m.is_valid() && m.ml) {
            const auto mult_mode = static_cast<hengband_android::AutoMultiplierMode>(g_state.auto_multiplier_mode.load());
            const bool ignored_mult = (mult_mode == hengband_android::AutoMultiplierMode::IGNORE_DISTANT && is_multiplier_monster(m));
            if (!m.is_hostile() || ignored_mult) {
                return false;
            }
        }
    }

    const auto &terrain = grid.get_terrain();
    if (terrain.flags.has_any_of({ TerrainCharacteristics::WALL, TerrainCharacteristics::CAN_DIG })) {
        return false;
    }

    if (terrain.flags.has(TerrainCharacteristics::DOOR) && grid.mimic > 0) {
        return false;
    }

    if (terrain.flags.has_not(TerrainCharacteristics::MOVE)) {
        if (!terrain.flags.has(TerrainCharacteristics::CAN_FLY) || !p_ptr->levitation) {
            return false;
        }
    }

    if (!grid.is_hidden() && terrain.flags.has(TerrainCharacteristics::TRAP)) {
        return false;
    }

    if (terrain.flags.has_all_of({ TerrainCharacteristics::WATER, TerrainCharacteristics::DEEP }) && !p_ptr->levitation) {
        return false;
    }

    if (terrain.flags.has(TerrainCharacteristics::LAVA) && !p_ptr->levitation && !has_resist_fire(p_ptr)) {
        return false;
    }

    return true;
}

char find_bfs_approach_dir(
    const FloorType &floor, const Pos2D &p_pos, bool awake_only,
    bool multiplier_only = false, bool skip_multipliers = false,
    bool quest_target_only = false)
{
    constexpr int RADIUS = 24;
    constexpr int SIZE = RADIUS * 2 + 1;
    std::array<char, SIZE * SIZE> first_dir{};

    struct Node {
        int dy;
        int dx;
    };
    std::queue<Node> q;

    const auto to_idx = [](int dy, int dx) -> int {
        return (dy + RADIUS) * SIZE + (dx + RADIUS);
    };

    first_dir[to_idx(0, 0)] = '5';

    // 斜め・上下左右の8方向
    constexpr int DIRS[8][2] = {
        { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 },
        { -1, -1 }, { -1, 1 }, { 1, -1 }, { 1, 1 }
    };

    const auto is_goal = [&](const Pos2D &pos) -> bool {
        if (!floor.contains(pos, FloorBoundary::OUTER_WALL_EXCLUSIVE)) {
            return false;
        }
        const auto &grid = floor.get_grid(pos);
        if (!grid.has_monster()) {
            return false;
        }
        const auto &m = floor.m_list[grid.m_idx];
        if (!m.is_valid() || !m.ml || !m.is_hostile() || m.is_riding() || m.is_mimicry()) {
            return false;
        }
        if (m.cdis > MAX_PLAYER_SIGHT) {
            return false;
        }
        if (awake_only && m.has_timed_effect(MonsterTimedEffect::SLEEP)) {
            return false;
        }
        const bool is_mult = is_multiplier_monster(m);
        if (multiplier_only && !is_mult) {
            return false;
        }
        if (skip_multipliers && is_mult) {
            return false;
        }
        if (quest_target_only && !is_quest_target_monster(floor, m)) {
            return false;
        }
        return true;
    };

    for (const auto &d : DIRS) {
        const int ny = d[0];
        const int nx = d[1];
        const Pos2D npos(p_pos.y + ny, p_pos.x + nx);
        const char dir_ch = delta_to_dir_char(ny, nx);
        if (is_goal(npos)) {
            return dir_ch;
        }
        if (is_auto_passable_tile(floor, npos)) {
            first_dir[to_idx(ny, nx)] = dir_ch;
            q.push({ ny, nx });
        }
    }

    while (!q.empty()) {
        const auto cur = q.front();
        q.pop();
        const char root_dir = first_dir[to_idx(cur.dy, cur.dx)];

        for (const auto &d : DIRS) {
            const int ny = cur.dy + d[0];
            const int nx = cur.dx + d[1];
            if (ny < -RADIUS || ny > RADIUS || nx < -RADIUS || nx > RADIUS) {
                continue;
            }
            const int nidx = to_idx(ny, nx);
            if (first_dir[nidx] != '\0') {
                continue;
            }

            const Pos2D npos(p_pos.y + ny, p_pos.x + nx);
            if (is_goal(npos)) {
                return root_dir;
            }
            if (is_auto_passable_tile(floor, npos)) {
                first_dir[nidx] = root_dir;
                q.push({ ny, nx });
            }
        }
    }

    return '\0';
}

struct AutoExploreResult {
    enum class Kind {
        NONE,
        DARK_BLOCKED,
        MOVE,
        OPEN_DOOR,
        DISARM_TRAP,
        SEARCH_HERE,
        DIG_RUBBLE,
    };
    Kind kind = Kind::NONE;
    char dir = '\0';
    int door_key = 0;
};

bool has_discovered_down_stairs(const FloorType &floor)
{
    for (int y = 1; y < floor.height - 1; ++y) {
        for (int x = 1; x < floor.width - 1; ++x) {
            const auto &g = floor.get_grid(Pos2D(y, x));
            if (floor.is_underground() && !(g.info & (CAVE_KNOWN | CAVE_MARK | CAVE_VIEW))) {
                continue;
            }
            if (g.has(TerrainCharacteristics::STAIRS) && g.has(TerrainCharacteristics::DOWN_STAIRS)) {
                return true;
            }
        }
    }
    return false;
}

bool try_open_or_bash_door(const FloorType &floor, int door_key, char dir, std::string &out_keys)
{
    g_state.auto_explore_recent_pos.clear();
    const int tries = ++g_state.auto_door_tries[door_key];
    if (tries > 14) {
        g_state.auto_skipped_doors.insert(door_key);
        return false;
    }

    const int dy = door_key / 512;
    const int dx = door_key % 512;
    bool should_bash = false;
    if (floor.contains(Pos2D(dy, dx), FloorBoundary::OUTER_WALL_EXCLUSIVE)) {
        const auto &terrain = floor.get_grid(Pos2D(dy, dx)).get_terrain();
        // 固く閉ざされた扉（OPENなし）は初回から体当たり、鍵扉は3回解錠失敗後に体当たりする
        if (terrain.flags.has(TerrainCharacteristics::BASH)
            && (terrain.flags.has_not(TerrainCharacteristics::OPEN) || tries > 3)) {
            should_bash = true;
        }
    }

    if (should_bash) {
        g_state.pending_auto_action = PendingAutoAction::OPEN_DOOR_DIR;
        g_state.pending_open_dir = dir;
        out_keys = std::string(1, rogue_like_commands ? 'f' : 'B');
        return true;
    }

    if (easy_open) {
        out_keys = std::string(1, dir);
        return true;
    }

    g_state.pending_auto_action = PendingAutoAction::OPEN_DOOR_DIR;
    g_state.pending_open_dir = dir;
    out_keys = "o";
    return true;
}

bool has_unexplored_neighbor(const FloorType &floor, const Pos2D &pos)
{
    constexpr int DIRS[8][2] = {
        { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 },
        { -1, -1 }, { -1, 1 }, { 1, -1 }, { 1, 1 }
    };
    for (const auto &d : DIRS) {
        const Pos2D adj(pos.y + d[0], pos.x + d[1]);
        if (!floor.contains(adj, FloorBoundary::OUTER_WALL_EXCLUSIVE)) {
            continue;
        }
        if (!(floor.get_grid(adj).info & CAVE_KNOWN)) {
            return true;
        }
    }
    return false;
}

AutoExploreResult find_auto_explore_step(const FloorType &floor, const Pos2D &p_pos)
{
    const int h = floor.height;
    const int w = floor.width;
    if (h <= 2 || w <= 2 || !floor.contains(p_pos, FloorBoundary::OUTER_WALL_EXCLUSIVE)) {
        return {};
    }

    std::vector<char> first_dir(static_cast<size_t>(h) * static_cast<size_t>(w), '\0');
    const auto idx_of = [w](int y, int x) -> size_t {
        return static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x);
    };

    constexpr int DIRS[8][2] = {
        { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 },
        { -1, -1 }, { -1, 1 }, { 1, -1 }, { 1, 1 }
    };

    std::queue<Pos2D> q;
    first_dir[idx_of(p_pos.y, p_pos.x)] = '5';
    q.push(p_pos);

    bool has_dark_adjacent = false;

    while (!q.empty()) {
        const auto cur = q.front();
        q.pop();
        const bool is_origin = (cur == p_pos);
        const char root_dir = first_dir[idx_of(cur.y, cur.x)];

        for (const auto &d : DIRS) {
            const Pos2D npos(cur.y + d[0], cur.x + d[1]);
            if (!floor.contains(npos, FloorBoundary::OUTER_WALL_EXCLUSIVE)) {
                continue;
            }

            const auto &ngrid = floor.get_grid(npos);

            // 未探索タイルに隣接する既知通行可能マス＝探索フロンティア
            if (!(ngrid.info & CAVE_KNOWN)) {
                if (!is_origin) {
                    return { AutoExploreResult::Kind::MOVE, root_dir, 0 };
                }
                if (p_ptr->cur_lite <= 0) {
                    return { AutoExploreResult::Kind::DARK_BLOCKED, '\0', 0 };
                }
                has_dark_adjacent = true;
                continue;
            }

            // 奥に未探索領域がある閉じた扉は自動開放・体当たり対象にする
            if (ngrid.is_closed_door(true)) {
                const int door_key = npos.y * 512 + npos.x;
                if (!g_state.auto_skipped_doors.contains(door_key) && has_unexplored_neighbor(floor, npos)) {
                    if (is_origin) {
                        return {
                            AutoExploreResult::Kind::OPEN_DOOR,
                            delta_to_dir_char(npos.y - p_pos.y, npos.x - p_pos.x),
                            door_key
                        };
                    }
                    return { AutoExploreResult::Kind::MOVE, root_dir, door_key };
                }
                continue;
            }

            const size_t nidx = idx_of(npos.y, npos.x);
            if (first_dir[nidx] != '\0') {
                continue;
            }

            if (is_auto_passable_tile(floor, npos)) {
                first_dir[nidx] = is_origin ? delta_to_dir_char(d[0], d[1]) : root_dir;
                q.push(npos);
            }
        }
    }

    if (has_dark_adjacent) {
        return { AutoExploreResult::Kind::DARK_BLOCKED, '\0', 0 };
    }
    return {};
}

// 1マス通路を塞ぐ見えている罠の奥に未探索エリア／未開放扉がある場合、その罠を解除しに行く
AutoExploreResult find_auto_trap_disarm_step(const FloorType &floor, const Pos2D &p_pos)
{
    const int h = floor.height;
    const int w = floor.width;
    if (h <= 2 || w <= 2 || !floor.contains(p_pos, FloorBoundary::OUTER_WALL_EXCLUSIVE)) {
        return {};
    }

    const size_t total = static_cast<size_t>(h) * static_cast<size_t>(w);
    std::vector<char> first_dir(total, '\0');
    std::vector<int> first_trap(total, 0);
    const auto idx_of = [w](int y, int x) -> size_t {
        return static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x);
    };

    constexpr int DIRS[8][2] = {
        { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 },
        { -1, -1 }, { -1, 1 }, { 1, -1 }, { 1, 1 }
    };

    std::queue<Pos2D> q;
    first_dir[idx_of(p_pos.y, p_pos.x)] = '5';
    q.push(p_pos);

    while (!q.empty()) {
        const auto cur = q.front();
        q.pop();
        const bool is_origin = (cur == p_pos);
        const size_t cidx = idx_of(cur.y, cur.x);
        const char root_dir = first_dir[cidx];
        const int root_trap = first_trap[cidx];

        for (const auto &d : DIRS) {
            const Pos2D npos(cur.y + d[0], cur.x + d[1]);
            if (!floor.contains(npos, FloorBoundary::OUTER_WALL_EXCLUSIVE)) {
                continue;
            }

            const auto &ngrid = floor.get_grid(npos);

            if (root_trap != 0) {
                if (!(ngrid.info & CAVE_KNOWN)
                    || (ngrid.is_closed_door(true) && has_unexplored_neighbor(floor, npos))) {
                    const int ty = root_trap / 512;
                    const int tx = root_trap % 512;
                    if (std::max(std::abs(ty - p_pos.y), std::abs(tx - p_pos.x)) == 1) {
                        return {
                            AutoExploreResult::Kind::DISARM_TRAP,
                            delta_to_dir_char(ty - p_pos.y, tx - p_pos.x),
                            root_trap
                        };
                    }
                    return { AutoExploreResult::Kind::MOVE, root_dir, root_trap };
                }
            }

            const size_t nidx = idx_of(npos.y, npos.x);
            if (first_dir[nidx] != '\0') {
                continue;
            }

            const char step_dir = is_origin ? delta_to_dir_char(d[0], d[1]) : root_dir;
            if (is_auto_passable_tile(floor, npos)) {
                first_dir[nidx] = step_dir;
                first_trap[nidx] = root_trap;
                q.push(npos);
                continue;
            }

            if ((ngrid.info & CAVE_KNOWN) && !ngrid.is_hidden()
                && ngrid.has(TerrainCharacteristics::TRAP)
                && ngrid.has(TerrainCharacteristics::DISARM)
                && !ngrid.has_monster()) {
                const int trap_key = npos.y * 512 + npos.x;
                if (!g_state.auto_skipped_traps.contains(trap_key)) {
                    first_dir[nidx] = step_dir;
                    first_trap[nidx] = (root_trap != 0) ? root_trap : trap_key;
                    q.push(npos);
                }
            }
        }
    }

    return {};
}

// 通路や出入口を塞ぐ瓦礫 (:) の奥に未探索の床・扉等がある場合、瓦礫を掘って進む
AutoExploreResult find_auto_rubble_dig_step(const FloorType &floor, const Pos2D &p_pos)
{
    const int h = floor.height;
    const int w = floor.width;
    if (h <= 2 || w <= 2 || !floor.contains(p_pos, FloorBoundary::OUTER_WALL_EXCLUSIVE)) {
        return {};
    }

    const size_t total = static_cast<size_t>(h) * static_cast<size_t>(w);
    std::vector<char> first_dir(total, '\0');
    std::vector<int> first_rubble(total, 0);
    const auto idx_of = [w](int y, int x) -> size_t {
        return static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x);
    };

    constexpr int DIRS[8][2] = {
        { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 },
        { -1, -1 }, { -1, 1 }, { 1, -1 }, { 1, 1 }
    };

    std::queue<Pos2D> q;
    first_dir[idx_of(p_pos.y, p_pos.x)] = '5';
    q.push(p_pos);

    while (!q.empty()) {
        const auto cur = q.front();
        q.pop();
        const bool is_origin = (cur == p_pos);
        const size_t cidx = idx_of(cur.y, cur.x);
        const char root_dir = first_dir[cidx];
        const int root_rubble = first_rubble[cidx];

        for (const auto &d : DIRS) {
            const Pos2D npos(cur.y + d[0], cur.x + d[1]);
            if (!floor.contains(npos, FloorBoundary::OUTER_WALL_EXCLUSIVE)) {
                continue;
            }

            const auto &ngrid = floor.get_grid(npos);

            if (root_rubble != 0) {
                const bool unexplored_non_wall = !(ngrid.info & CAVE_KNOWN)
                    && ngrid.get_terrain().flags.has_not(TerrainCharacteristics::WALL);
                const bool unexplored_door = ngrid.is_closed_door(true) && has_unexplored_neighbor(floor, npos);
                if (unexplored_non_wall || unexplored_door) {
                    const int ry = root_rubble / 512;
                    const int rx = root_rubble % 512;
                    if (std::max(std::abs(ry - p_pos.y), std::abs(rx - p_pos.x)) == 1) {
                        return {
                            AutoExploreResult::Kind::DIG_RUBBLE,
                            delta_to_dir_char(ry - p_pos.y, rx - p_pos.x),
                            root_rubble
                        };
                    }
                    return { AutoExploreResult::Kind::MOVE, root_dir, root_rubble };
                }
            }

            const size_t nidx = idx_of(npos.y, npos.x);
            if (first_dir[nidx] != '\0') {
                continue;
            }

            const char step_dir = is_origin ? delta_to_dir_char(d[0], d[1]) : root_dir;
            if (is_auto_passable_tile(floor, npos)) {
                first_dir[nidx] = step_dir;
                first_rubble[nidx] = root_rubble;
                q.push(npos);
                continue;
            }

            if ((ngrid.info & (CAVE_KNOWN | CAVE_MARK | CAVE_VIEW)) && is_auto_rubble(ngrid)) {
                const int rubble_key = npos.y * 512 + npos.x;
                if (!g_state.auto_skipped_rubble.contains(rubble_key)) {
                    first_dir[nidx] = step_dir;
                    first_rubble[nidx] = (root_rubble != 0) ? root_rubble : rubble_key;
                    q.push(npos);
                }
            }
        }
    }

    return {};
}

// 下り階段が未発見のとき、行き止まり通路の先端で隠し扉を探索 (s) する
AutoExploreResult find_auto_dead_end_search_step(const FloorType &floor, const Pos2D &p_pos)
{
    const int h = floor.height;
    const int w = floor.width;
    if (h <= 2 || w <= 2 || !floor.contains(p_pos, FloorBoundary::OUTER_WALL_EXCLUSIVE)) {
        return {};
    }

    const auto is_dead_end = [&](const Pos2D &pos) -> bool {
        const auto &grid = floor.get_grid(pos);
        if (grid.is_room()) {
            return false;
        }
        constexpr int CARD[4][2] = { { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 } };
        int open_neighbors = 0;
        int wall_neighbors = 0;
        for (const auto &d : CARD) {
            const Pos2D adj(pos.y + d[0], pos.x + d[1]);
            if (!floor.contains(adj, FloorBoundary::OUTER_WALL_EXCLUSIVE)) {
                ++wall_neighbors;
                continue;
            }
            const auto &ag = floor.get_grid(adj);
            const auto &at = ag.get_terrain();
            if (at.flags.has(TerrainCharacteristics::MOVE) || ag.is_closed_door(true)) {
                ++open_neighbors;
            } else {
                ++wall_neighbors;
            }
        }
        return open_neighbors <= 1 && wall_neighbors >= 3;
    };

    const int origin_key = p_pos.y * 512 + p_pos.x;
    if (is_dead_end(p_pos) && !g_state.auto_searched_spots.contains(origin_key)) {
        return { AutoExploreResult::Kind::SEARCH_HERE, '5', origin_key };
    }

    std::vector<char> first_dir(static_cast<size_t>(h) * static_cast<size_t>(w), '\0');
    const auto idx_of = [w](int y, int x) -> size_t {
        return static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x);
    };

    constexpr int DIRS[8][2] = {
        { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 },
        { -1, -1 }, { -1, 1 }, { 1, -1 }, { 1, 1 }
    };

    std::queue<Pos2D> q;
    first_dir[idx_of(p_pos.y, p_pos.x)] = '5';
    q.push(p_pos);

    while (!q.empty()) {
        const auto cur = q.front();
        q.pop();
        const bool is_origin = (cur == p_pos);
        const char root_dir = first_dir[idx_of(cur.y, cur.x)];

        for (const auto &d : DIRS) {
            const Pos2D npos(cur.y + d[0], cur.x + d[1]);
            if (!floor.contains(npos, FloorBoundary::OUTER_WALL_EXCLUSIVE)) {
                continue;
            }

            const size_t nidx = idx_of(npos.y, npos.x);
            if (first_dir[nidx] != '\0') {
                continue;
            }

            if (!is_auto_passable_tile(floor, npos)) {
                continue;
            }

            const char step_dir = is_origin ? delta_to_dir_char(d[0], d[1]) : root_dir;
            const int spot_key = npos.y * 512 + npos.x;
            if (is_dead_end(npos) && !g_state.auto_searched_spots.contains(spot_key)) {
                return { AutoExploreResult::Kind::MOVE, step_dir, spot_key };
            }

            first_dir[nidx] = step_dir;
            q.push(npos);
        }
    }

    return {};
}

void sync_auto_floor_state(const FloorType &floor)
{
    if (floor.generated_turn == g_state.auto_explore_floor_turn) {
        return;
    }
    g_state.auto_explore_floor_turn = floor.generated_turn;
    g_state.auto_door_tries.clear();
    g_state.auto_skipped_doors.clear();
    g_state.auto_trap_tries.clear();
    g_state.auto_skipped_traps.clear();
    g_state.auto_search_tries.clear();
    g_state.auto_searched_spots.clear();
    g_state.auto_rubble_tries.clear();
    g_state.auto_skipped_rubble.clear();
    g_state.auto_ignored_o_idx.clear();
    g_state.auto_tile_last_seen.clear();
    g_state.auto_seen_h = 0;
    g_state.auto_seen_w = 0;
    g_state.auto_patrol_epoch = -1;
    g_state.auto_patrol_sweeps = 0;
    g_state.auto_started_in_active_quest = false;
    g_state.auto_explore_recent_pos.clear();
    g_state.auto_explore_last_au = -1;
    g_state.auto_explore_last_weight = -1;
}

bool is_combat_quest_active_on_floor(const FloorType &floor)
{
    const auto qid = floor.get_quest_id();
    if (qid == QuestId::NONE) {
        return false;
    }
    const auto &quest = QuestList::get_instance().get_quest(qid);
    if (quest.status != QuestStatusType::TAKEN) {
        return false;
    }
    return quest.type != QuestKindType::FIND_EXIT;
}

bool is_kill_quest_active_on_floor(const FloorType &floor)
{
    const auto qid = floor.get_quest_id();
    if (qid == QuestId::NONE) {
        return false;
    }
    const auto &quest = QuestList::get_instance().get_quest(qid);
    if (quest.status != QuestStatusType::TAKEN) {
        return false;
    }
    return quest.type == QuestKindType::KILL_LEVEL
        || quest.type == QuestKindType::RANDOM
        || quest.type == QuestKindType::KILL_ALL
        || quest.type == QuestKindType::KILL_NUMBER
        || quest.type == QuestKindType::TOWER;
}

struct QuestTargetCounts {
    int alive_on_floor = 0;
    int remaining_kills = 0;
};

QuestTargetCounts get_active_quest_target_counts(const FloorType &floor)
{
    QuestTargetCounts out{};
    const auto qid = floor.get_quest_id();
    if (qid == QuestId::NONE) {
        return out;
    }
    const auto &quest = QuestList::get_instance().get_quest(qid);
    if (quest.status != QuestStatusType::TAKEN) {
        return out;
    }

    for (short m_idx = 1; m_idx < floor.m_max; ++m_idx) {
        if (is_quest_target_monster(floor, floor.m_list[m_idx])) {
            ++out.alive_on_floor;
        }
    }

    switch (quest.type) {
    case QuestKindType::KILL_LEVEL:
    case QuestKindType::RANDOM:
        out.remaining_kills = std::max(1, quest.max_num - quest.cur_num);
        break;
    case QuestKindType::KILL_NUMBER:
        out.remaining_kills = std::max(1, quest.num_mon - quest.cur_num);
        break;
    case QuestKindType::KILL_ALL:
    case QuestKindType::TOWER:
        out.remaining_kills = out.alive_on_floor;
        break;
    default:
        break;
    }

    return out;
}

bool is_auto_homing_floor(const FloorType &floor, const Pos2D &pos, bool is_origin)
{
    if (!floor.contains(pos, FloorBoundary::OUTER_WALL_EXCLUSIVE)) {
        return false;
    }

    const auto &grid = floor.get_grid(pos);
    // 隣接マスが未照明・未記憶なら暗闇での盲目移動を避ける
    if (is_origin && floor.is_underground() && !(grid.info & (CAVE_KNOWN | CAVE_VIEW | CAVE_MARK))) {
        return false;
    }

    if (grid.has_monster()) {
        const auto &m = floor.m_list[grid.m_idx];
        if (m.is_valid() && m.ml) {
            const auto mult_mode = static_cast<hengband_android::AutoMultiplierMode>(g_state.auto_multiplier_mode.load());
            const bool ignored_mult = (mult_mode == hengband_android::AutoMultiplierMode::IGNORE_DISTANT && is_multiplier_monster(m));
            if (!m.is_hostile() || ignored_mult) {
                return false;
            }
        }
    }

    if (grid.is_hidden_door() || grid.is_closed_door(true)) {
        return false;
    }

    const auto &terrain = grid.get_terrain();
    if (terrain.flags.has_any_of({ TerrainCharacteristics::WALL, TerrainCharacteristics::CAN_DIG })) {
        return false;
    }

    if (terrain.flags.has_not(TerrainCharacteristics::MOVE)) {
        if (!terrain.flags.has(TerrainCharacteristics::CAN_FLY) || !p_ptr->levitation) {
            return false;
        }
    }

    if (!grid.is_hidden() && terrain.flags.has(TerrainCharacteristics::TRAP)) {
        return false;
    }

    if (terrain.flags.has_all_of({ TerrainCharacteristics::WATER, TerrainCharacteristics::DEEP }) && !p_ptr->levitation) {
        return false;
    }

    if (terrain.flags.has(TerrainCharacteristics::LAVA) && !p_ptr->levitation && !has_resist_fire(p_ptr)) {
        return false;
    }

    return true;
}

// アクティブな討伐クエストの対象モンスター（ワーグ／ランダムクエストボス／殲滅対象等）へ最短経路で積極的に向かう
// allow_obstacles=false: 通常床と閉じた扉のみ / allow_obstacles=true: 罠解除・隠し扉探索・瓦礫掘削も経路に含める
AutoExploreResult find_auto_quest_target_step(const FloorType &floor, const Pos2D &p_pos, bool allow_obstacles)
{
    const int h = floor.height;
    const int w = floor.width;
    if (h <= 2 || w <= 2 || !floor.contains(p_pos, FloorBoundary::OUTER_WALL_EXCLUSIVE)) {
        return {};
    }

    const auto mult_mode = static_cast<hengband_android::AutoMultiplierMode>(g_state.auto_multiplier_mode.load());
    const bool skip_distant_mult = (mult_mode == hengband_android::AutoMultiplierMode::IGNORE_DISTANT);

    const size_t total = static_cast<size_t>(h) * static_cast<size_t>(w);
    std::vector<char> first_dir(total, '\0');
    std::vector<AutoExploreResult::Kind> first_kind(total, AutoExploreResult::Kind::NONE);
    std::vector<int> first_key(total, 0);
    const auto idx_of = [w](int y, int x) -> size_t {
        return static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x);
    };

    constexpr int DIRS[8][2] = {
        { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 },
        { -1, -1 }, { -1, 1 }, { 1, -1 }, { 1, 1 }
    };

    std::queue<Pos2D> q;
    const size_t origin_idx = idx_of(p_pos.y, p_pos.x);
    first_dir[origin_idx] = '5';
    first_kind[origin_idx] = AutoExploreResult::Kind::MOVE;
    q.push(p_pos);

    while (!q.empty()) {
        const auto cur = q.front();
        q.pop();
        const bool is_origin = (cur == p_pos);
        const size_t cidx = idx_of(cur.y, cur.x);
        const char root_dir = first_dir[cidx];
        const auto root_kind = first_kind[cidx];
        const int root_key = first_key[cidx];

        for (const auto &d : DIRS) {
            const Pos2D npos(cur.y + d[0], cur.x + d[1]);
            if (!floor.contains(npos, FloorBoundary::OUTER_WALL_EXCLUSIVE)) {
                continue;
            }

            const size_t nidx = idx_of(npos.y, npos.x);
            if (first_dir[nidx] != '\0') {
                continue;
            }

            const auto &ngrid = floor.get_grid(npos);
            const char step_dir = is_origin ? delta_to_dir_char(d[0], d[1]) : root_dir;

            if (ngrid.has_monster()) {
                const auto &m = floor.m_list[ngrid.m_idx];
                if (is_quest_target_monster(floor, m)) {
                    if (!skip_distant_mult || !is_multiplier_monster(m)) {
                        if (is_origin) {
                            return { AutoExploreResult::Kind::MOVE, step_dir, 0 };
                        }
                        return { root_kind, step_dir, root_key };
                    }
                }
            }

            if (is_auto_homing_floor(floor, npos, is_origin)) {
                first_dir[nidx] = step_dir;
                first_kind[nidx] = is_origin ? AutoExploreResult::Kind::MOVE : root_kind;
                first_key[nidx] = is_origin ? 0 : root_key;
                q.push(npos);
                continue;
            }

            // 閉じた扉は自動開放・体当たりで突破
            if (ngrid.is_closed_door(true)) {
                const int door_key = npos.y * 512 + npos.x;
                if (!g_state.auto_skipped_doors.contains(door_key)) {
                    first_dir[nidx] = step_dir;
                    first_kind[nidx] = is_origin ? AutoExploreResult::Kind::OPEN_DOOR : root_kind;
                    first_key[nidx] = is_origin ? door_key : root_key;
                    q.push(npos);
                }
                continue;
            }

            if (!allow_obstacles) {
                continue;
            }

            // 障害物突破ルート1: 見えている解除可能な罠
            if (!ngrid.is_hidden() && ngrid.has(TerrainCharacteristics::TRAP) && ngrid.has(TerrainCharacteristics::DISARM)) {
                const int trap_key = npos.y * 512 + npos.x;
                if (!g_state.auto_skipped_traps.contains(trap_key)) {
                    first_dir[nidx] = step_dir;
                    first_kind[nidx] = is_origin ? AutoExploreResult::Kind::DISARM_TRAP : root_kind;
                    first_key[nidx] = is_origin ? trap_key : root_key;
                    q.push(npos);
                }
                continue;
            }

            // 障害物突破ルート2: 隠し扉（隣接時に s で発見して開ける）
            if (ngrid.is_hidden_door()) {
                const int spot_key = npos.y * 512 + npos.x;
                if (!g_state.auto_searched_spots.contains(spot_key)) {
                    first_dir[nidx] = step_dir;
                    first_kind[nidx] = is_origin ? AutoExploreResult::Kind::SEARCH_HERE : root_kind;
                    first_key[nidx] = is_origin ? spot_key : root_key;
                    q.push(npos);
                }
                continue;
            }

            // 障害物突破ルート3: 瓦礫（隣接時に掘削して通る）
            if (is_auto_rubble(ngrid)) {
                const int rubble_key = npos.y * 512 + npos.x;
                if (!g_state.auto_skipped_rubble.contains(rubble_key)) {
                    first_dir[nidx] = step_dir;
                    first_kind[nidx] = is_origin ? AutoExploreResult::Kind::DIG_RUBBLE : root_kind;
                    first_key[nidx] = is_origin ? rubble_key : root_key;
                    q.push(npos);
                }
                continue;
            }
        }
    }

    return {};
}

void update_auto_seen_tiles(const FloorType &floor, const Pos2D &p_pos, GAME_TURN now)
{
    const int h = floor.height;
    const int w = floor.width;
    if (h <= 2 || w <= 2) {
        return;
    }

    const size_t total = static_cast<size_t>(h) * static_cast<size_t>(w);
    if (g_state.auto_seen_h != h || g_state.auto_seen_w != w || g_state.auto_tile_last_seen.size() != total) {
        g_state.auto_tile_last_seen.assign(total, -1);
        g_state.auto_seen_h = h;
        g_state.auto_seen_w = w;
    }

    for (int y = 1; y < h - 1; ++y) {
        const size_t row_off = static_cast<size_t>(y) * static_cast<size_t>(w);
        for (int x = 1; x < w - 1; ++x) {
            const auto &g = floor.get_grid({ y, x });
            if ((g.info & CAVE_VIEW) && (g.info & (CAVE_LITE | CAVE_GLOW | CAVE_MNLT)) && !(g.info & CAVE_MNDK)) {
                g_state.auto_tile_last_seen[row_off + static_cast<size_t>(x)] = now;
            }
        }
    }

    if (floor.contains(p_pos, FloorBoundary::OUTER_WALL_EXCLUSIVE)) {
        g_state.auto_tile_last_seen[static_cast<size_t>(p_pos.y) * static_cast<size_t>(w) + static_cast<size_t>(p_pos.x)] = now;
    }
}

// アクティブなクエスト階で、テレパシー／感知等で既に居場所が見えている敵へ直接向かう
AutoExploreResult find_auto_detected_enemy_step(const FloorType &floor, const Pos2D &p_pos)
{
    const int h = floor.height;
    const int w = floor.width;
    if (h <= 2 || w <= 2 || !floor.contains(p_pos, FloorBoundary::OUTER_WALL_EXCLUSIVE)) {
        return {};
    }

    const auto mult_mode = static_cast<hengband_android::AutoMultiplierMode>(g_state.auto_multiplier_mode.load());
    const bool skip_distant_mult = (mult_mode == hengband_android::AutoMultiplierMode::IGNORE_DISTANT);

    const size_t total = static_cast<size_t>(h) * static_cast<size_t>(w);
    std::vector<char> first_dir(total, '\0');
    std::vector<int> first_door(total, 0);
    const auto idx_of = [w](int y, int x) -> size_t {
        return static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x);
    };

    constexpr int DIRS[8][2] = {
        { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 },
        { -1, -1 }, { -1, 1 }, { 1, -1 }, { 1, 1 }
    };

    std::queue<Pos2D> q;
    first_dir[idx_of(p_pos.y, p_pos.x)] = '5';
    q.push(p_pos);

    while (!q.empty()) {
        const auto cur = q.front();
        q.pop();
        const bool is_origin = (cur == p_pos);
        const size_t cidx = idx_of(cur.y, cur.x);
        const char root_dir = first_dir[cidx];
        const int root_door = first_door[cidx];

        for (const auto &d : DIRS) {
            const Pos2D npos(cur.y + d[0], cur.x + d[1]);
            if (!floor.contains(npos, FloorBoundary::OUTER_WALL_EXCLUSIVE)) {
                continue;
            }

            const size_t nidx = idx_of(npos.y, npos.x);
            if (first_dir[nidx] != '\0') {
                continue;
            }

            const auto &ngrid = floor.get_grid(npos);
            const char step_dir = is_origin ? delta_to_dir_char(d[0], d[1]) : root_dir;

            if (ngrid.has_monster()) {
                const auto &m = floor.m_list[ngrid.m_idx];
                if (m.is_valid() && m.ml && m.is_hostile() && !m.is_riding() && !m.is_mimicry()) {
                    if (!skip_distant_mult || !is_multiplier_monster(m)) {
                        if (root_door != 0) {
                            return { AutoExploreResult::Kind::OPEN_DOOR, step_dir, root_door };
                        }
                        return { AutoExploreResult::Kind::MOVE, step_dir, 0 };
                    }
                }
                continue;
            }

            if (is_auto_passable_tile(floor, npos)) {
                first_dir[nidx] = step_dir;
                first_door[nidx] = root_door;
                q.push(npos);
                continue;
            }

            if ((ngrid.info & (CAVE_KNOWN | CAVE_MARK | CAVE_VIEW)) && ngrid.is_closed_door(true)) {
                const int door_key = npos.y * 512 + npos.x;
                if (!g_state.auto_skipped_doors.contains(door_key)) {
                    first_dir[nidx] = step_dir;
                    first_door[nidx] = is_origin ? door_key : root_door;
                    q.push(npos);
                }
            }
        }
    }

    return {};
}

// アクティブなクエスト階で、周囲が既知でも残っている未開放の閉じた扉を開けに行く
AutoExploreResult find_auto_any_closed_door_step(const FloorType &floor, const Pos2D &p_pos)
{
    const int h = floor.height;
    const int w = floor.width;
    if (h <= 2 || w <= 2 || !floor.contains(p_pos, FloorBoundary::OUTER_WALL_EXCLUSIVE)) {
        return {};
    }

    std::vector<char> first_dir(static_cast<size_t>(h) * static_cast<size_t>(w), '\0');
    const auto idx_of = [w](int y, int x) -> size_t {
        return static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x);
    };

    constexpr int DIRS[8][2] = {
        { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 },
        { -1, -1 }, { -1, 1 }, { 1, -1 }, { 1, 1 }
    };

    std::queue<Pos2D> q;
    first_dir[idx_of(p_pos.y, p_pos.x)] = '5';
    q.push(p_pos);

    while (!q.empty()) {
        const auto cur = q.front();
        q.pop();
        const bool is_origin = (cur == p_pos);
        const char root_dir = first_dir[idx_of(cur.y, cur.x)];

        for (const auto &d : DIRS) {
            const Pos2D npos(cur.y + d[0], cur.x + d[1]);
            if (!floor.contains(npos, FloorBoundary::OUTER_WALL_EXCLUSIVE)) {
                continue;
            }

            const auto &ngrid = floor.get_grid(npos);
            if ((ngrid.info & (CAVE_KNOWN | CAVE_MARK | CAVE_VIEW)) && ngrid.is_closed_door(true)) {
                const int door_key = npos.y * 512 + npos.x;
                if (!g_state.auto_skipped_doors.contains(door_key)) {
                    if (is_origin) {
                        return {
                            AutoExploreResult::Kind::OPEN_DOOR,
                            delta_to_dir_char(npos.y - p_pos.y, npos.x - p_pos.x),
                            door_key
                        };
                    }
                    return { AutoExploreResult::Kind::MOVE, root_dir, door_key };
                }
                continue;
            }

            const size_t nidx = idx_of(npos.y, npos.x);
            if (first_dir[nidx] != '\0') {
                continue;
            }

            if (is_auto_passable_tile(floor, npos)) {
                first_dir[nidx] = is_origin ? delta_to_dir_char(d[0], d[1]) : root_dir;
                q.push(npos);
            }
        }
    }

    return {};
}

// アクティブなクエスト階で、今回の巡回エポック以降まだ視認していない部屋・通路を巡回する
AutoExploreResult find_auto_quest_patrol_step(const FloorType &floor, const Pos2D &p_pos, GAME_TURN epoch)
{
    const int h = floor.height;
    const int w = floor.width;
    const size_t total = static_cast<size_t>(h) * static_cast<size_t>(w);
    if (h <= 2 || w <= 2 || !floor.contains(p_pos, FloorBoundary::OUTER_WALL_EXCLUSIVE)
        || g_state.auto_tile_last_seen.size() != total) {
        return {};
    }

    std::vector<char> first_dir(total, '\0');
    const auto idx_of = [w](int y, int x) -> size_t {
        return static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x);
    };

    constexpr int DIRS[8][2] = {
        { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 },
        { -1, -1 }, { -1, 1 }, { 1, -1 }, { 1, 1 }
    };

    std::queue<Pos2D> q;
    first_dir[idx_of(p_pos.y, p_pos.x)] = '5';
    q.push(p_pos);

    while (!q.empty()) {
        const auto cur = q.front();
        q.pop();
        const bool is_origin = (cur == p_pos);
        const char root_dir = first_dir[idx_of(cur.y, cur.x)];

        for (const auto &d : DIRS) {
            const Pos2D npos(cur.y + d[0], cur.x + d[1]);
            if (!floor.contains(npos, FloorBoundary::OUTER_WALL_EXCLUSIVE)) {
                continue;
            }

            const size_t nidx = idx_of(npos.y, npos.x);
            if (first_dir[nidx] != '\0') {
                continue;
            }

            if (!is_auto_passable_tile(floor, npos)) {
                continue;
            }

            const char step_dir = is_origin ? delta_to_dir_char(d[0], d[1]) : root_dir;
            if (g_state.auto_tile_last_seen[nidx] < epoch) {
                return { AutoExploreResult::Kind::MOVE, step_dir, 0 };
            }

            first_dir[nidx] = step_dir;
            q.push(npos);
        }
    }

    return {};
}

bool is_auto_pickup_target_item(const FloorType &floor, OBJECT_IDX o_idx)
{
    if (o_idx <= 0 || static_cast<size_t>(o_idx) >= floor.o_list.size()) {
        return false;
    }
    if (g_state.auto_ignored_o_idx.contains(o_idx)) {
        return false;
    }

    const auto &item_ptr = floor.o_list[o_idx];
    if (!item_ptr || !item_ptr->is_valid()) {
        return false;
    }

    auto *o_ptr = item_ptr.get();
    if (!o_ptr->marked.has(OmType::FOUND)) {
        return false;
    }

    // お金（ゴールド）はインベントリ枠を消費せず必ず拾えるので最優先で回収対象にする
    if (o_ptr->bi_key.tval() == ItemKindType::GOLD) {
        return true;
    }

    if (o_ptr->marked.has_any_of({ OmType::AUTODESTROY, OmType::NO_QUERY })) {
        return false;
    }

    const int autopick_idx = find_autopick_list(p_ptr, o_ptr);
    if (will_android_auto_destroy_item(p_ptr, o_ptr, autopick_idx)) {
        return false;
    }

    if (autopick_idx >= 0) {
        const auto &act = autopick_list[autopick_idx].action;
        if (act.has(AutopickMethod::AUTODESTROY)) {
            return false;
        }
        if (act.has(AutopickMethod::NOT_AUTOPICK) && !always_pickup) {
            return false;
        }
    }

    if (!always_pickup) {
        if (autopick_idx < 0 || autopick_list[autopick_idx].action.has_none_of({ AutopickMethod::AUTOPICK, AutopickMethod::QUERY_AUTOPICK })) {
            return false;
        }
    }

    if (!check_store_item_to_inventory(p_ptr, o_ptr)) {
        return false;
    }

    return true;
}

bool has_auto_pickup_loot(const FloorType &floor, const Pos2D &pos)
{
    const auto &grid = floor.get_grid(pos);
    if (grid.o_idx_list.empty()) {
        return false;
    }
    for (const auto o_idx : grid.o_idx_list) {
        if (is_auto_pickup_target_item(floor, o_idx)) {
            return true;
        }
    }
    return false;
}

// 発見済みのアイテム・お金を安全な経路（必要なら閉じた扉も開放）で積極的に拾いに行く
// max_dist > 0 のときは近場のドロップ回収のみに限定する（討伐クエスト中の遠回り防止）
AutoExploreResult find_auto_loot_step(const FloorType &floor, const Pos2D &p_pos, int max_dist)
{
    const int h = floor.height;
    const int w = floor.width;
    if (h <= 2 || w <= 2 || !floor.contains(p_pos, FloorBoundary::OUTER_WALL_EXCLUSIVE)) {
        return {};
    }

    const size_t total = static_cast<size_t>(h) * static_cast<size_t>(w);
    std::vector<char> first_dir(total, '\0');
    std::vector<int> first_door(total, 0);
    std::vector<int> dist(total, -1);
    const auto idx_of = [w](int y, int x) -> size_t {
        return static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x);
    };

    constexpr int DIRS[8][2] = {
        { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 },
        { -1, -1 }, { -1, 1 }, { 1, -1 }, { 1, 1 }
    };

    std::queue<Pos2D> q;
    const size_t origin_idx = idx_of(p_pos.y, p_pos.x);
    first_dir[origin_idx] = '5';
    dist[origin_idx] = 0;
    q.push(p_pos);

    while (!q.empty()) {
        const auto cur = q.front();
        q.pop();
        const bool is_origin = (cur == p_pos);
        const size_t cidx = idx_of(cur.y, cur.x);
        const char root_dir = first_dir[cidx];
        const int root_door = first_door[cidx];
        const int cur_dist = dist[cidx];
        if (max_dist > 0 && cur_dist >= max_dist) {
            continue;
        }

        for (const auto &d : DIRS) {
            const Pos2D npos(cur.y + d[0], cur.x + d[1]);
            if (!floor.contains(npos, FloorBoundary::OUTER_WALL_EXCLUSIVE)) {
                continue;
            }

            const size_t nidx = idx_of(npos.y, npos.x);
            if (first_dir[nidx] != '\0') {
                continue;
            }

            const char step_dir = is_origin ? delta_to_dir_char(d[0], d[1]) : root_dir;
            if (is_auto_passable_tile(floor, npos)) {
                if (has_auto_pickup_loot(floor, npos)) {
                    if (root_door != 0) {
                        return { AutoExploreResult::Kind::OPEN_DOOR, step_dir, root_door };
                    }
                    return { AutoExploreResult::Kind::MOVE, step_dir, 0 };
                }
                first_dir[nidx] = step_dir;
                first_door[nidx] = root_door;
                dist[nidx] = cur_dist + 1;
                q.push(npos);
                continue;
            }

            const auto &ngrid = floor.get_grid(npos);
            if ((ngrid.info & (CAVE_KNOWN | CAVE_MARK | CAVE_VIEW)) && ngrid.is_closed_door(true)) {
                const int door_key = npos.y * 512 + npos.x;
                if (!g_state.auto_skipped_doors.contains(door_key)) {
                    first_dir[nidx] = step_dir;
                    first_door[nidx] = is_origin ? door_key : root_door;
                    dist[nidx] = cur_dist + 1;
                    q.push(npos);
                }
            }
        }
    }

    return {};
}

std::string step_auto_explore(const FloorType &floor, const Pos2D &p_pos, GAME_TURN now)
{
    if (!floor.is_underground()) {
        stop_auto_combat("町や地上では自動探索できません（ダンジョン内で使用）", true);
        return {};
    }

    const auto &effects = *p_ptr->effects();
    if (effects.blindness().is_active()) {
        stop_auto_combat("盲目状態のため自動探索を停止しました", true);
        return {};
    }
    if (effects.confusion().is_active()) {
        stop_auto_combat("混乱状態のため自動探索を停止しました", true);
        return {};
    }
    if (effects.hallucination().is_active()) {
        stop_auto_combat("幻覚状態のため自動探索を停止しました", true);
        return {};
    }
    if (p_ptr->cur_lite <= 0) {
        stop_auto_combat("明かりが切れたため自動探索を停止しました（光源・燃料を確認）", true);
        return {};
    }

    sync_auto_floor_state(floor);

    // 同じ場所の往復（暗闇・忘却ダンジョン・到達不可ループ等）を検知したら安全停止
    int cur_pack_items = 0;
    for (const auto slot : INVEN_PACK_SLOTS) {
        const auto &item = p_ptr->inventory[slot];
        if (item && item->is_valid()) {
            cur_pack_items += item->number;
        }
    }
    if (p_ptr->au != g_state.auto_explore_last_au || cur_pack_items != g_state.auto_explore_last_weight) {
        g_state.auto_explore_last_au = p_ptr->au;
        g_state.auto_explore_last_weight = cur_pack_items;
        g_state.auto_explore_recent_pos.clear();
    }
    const int cur_pos_key = p_pos.y * 512 + p_pos.x;
    if (g_state.auto_explore_recent_pos.empty() || g_state.auto_explore_recent_pos.back() != cur_pos_key) {
        g_state.auto_explore_recent_pos.push_back(cur_pos_key);
        if (g_state.auto_explore_recent_pos.size() > 16) {
            g_state.auto_explore_recent_pos.pop_front();
        }
        int visits = 0;
        for (const int k : g_state.auto_explore_recent_pos) {
            if (k == cur_pos_key) {
                ++visits;
            }
        }
        if (visits >= 4) {
            stop_auto_combat("同じ場所を往復しているため自動探索を停止しました", true);
            return {};
        }
    }

    const bool is_special_floor = floor.is_special();
    const bool has_active_quest = is_combat_quest_active_on_floor(floor);
    const bool has_kill_quest = is_kill_quest_active_on_floor(floor);
    const bool loot_enabled = g_state.auto_loot_enabled.load();

    // フェーズ0a（アイテム・お金の積極回収）:
    // 通常階では見えている最寄りのアイテム・お金を回収、討伐クエスト階では近場(14マス以内)のドロップを回収
    if (loot_enabled) {
        const int loot_range = has_kill_quest ? 14 : 0;
        for (int retry = 0; retry < 8; ++retry) {
            const auto res = find_auto_loot_step(floor, p_pos, loot_range);
            if (res.kind == AutoExploreResult::Kind::MOVE && res.dir != '\0') {
                return std::string(1, res.dir);
            }
            if (res.kind == AutoExploreResult::Kind::OPEN_DOOR && res.dir != '\0') {
                std::string keys;
                if (try_open_or_bash_door(floor, res.door_key, res.dir, keys)) {
                    return keys;
                }
                continue;
            }
            break;
        }
    }

    // フェーズ0b（討伐クエスト階）: 階段出現・達成対象のモンスター（ワーグ／ボス／殲滅対象等）へ積極的に一直線に向かう
    if (has_kill_quest) {
        for (int pass = 0; pass < 2; ++pass) {
            const bool allow_obstacles = (pass == 1);
            for (int retry = 0; retry < 8; ++retry) {
                const auto res = find_auto_quest_target_step(floor, p_pos, allow_obstacles);
                if (res.kind == AutoExploreResult::Kind::MOVE && res.dir != '\0') {
                    return std::string(1, res.dir);
                }
                if (res.kind == AutoExploreResult::Kind::OPEN_DOOR && res.dir != '\0') {
                    std::string keys;
                    if (try_open_or_bash_door(floor, res.door_key, res.dir, keys)) {
                        return keys;
                    }
                    continue;
                }
                if (res.kind == AutoExploreResult::Kind::DISARM_TRAP && res.dir != '\0') {
                    const int tries = ++g_state.auto_trap_tries[res.door_key];
                    if (tries > 8) {
                        g_state.auto_skipped_traps.insert(res.door_key);
                        continue;
                    }
                    g_state.pending_auto_action = PendingAutoAction::OPEN_DOOR_DIR;
                    g_state.pending_open_dir = res.dir;
                    return "D";
                }
                if (res.kind == AutoExploreResult::Kind::SEARCH_HERE) {
                    const int tries = ++g_state.auto_search_tries[res.door_key];
                    if (tries > 12) {
                        g_state.auto_searched_spots.insert(res.door_key);
                        continue;
                    }
                    return "s";
                }
                if (res.kind == AutoExploreResult::Kind::DIG_RUBBLE && res.dir != '\0') {
                    const int tries = ++g_state.auto_rubble_tries[res.door_key];
                    if (tries > 16) {
                        g_state.auto_skipped_rubble.insert(res.door_key);
                        continue;
                    }
                    g_state.pending_auto_action = PendingAutoAction::OPEN_DOOR_DIR;
                    g_state.pending_open_dir = res.dir;
                    return rogue_like_commands ? std::string(1, static_cast<char>(KTRL('t'))) : std::string("T");
                }
                break;
            }
        }
    }

    // フェーズ1: 通常の未探索フロンティア＆閉じた扉（開錠失敗・ジャム扉は体当たりで突破）
    for (int retry = 0; retry < 8; ++retry) {
        const auto res = find_auto_explore_step(floor, p_pos);
        if (res.kind == AutoExploreResult::Kind::MOVE && res.dir != '\0') {
            return std::string(1, res.dir);
        }
        if (res.kind == AutoExploreResult::Kind::OPEN_DOOR && res.dir != '\0') {
            std::string keys;
            if (try_open_or_bash_door(floor, res.door_key, res.dir, keys)) {
                return keys;
            }
            continue;
        }
        if (res.kind == AutoExploreResult::Kind::DARK_BLOCKED) {
            stop_auto_combat("明かりがないため自動探索を停止しました（光源を確認）", true);
            return {};
        }
        break;
    }

    // フェーズ2: 通路を塞ぐ罠の奥に未探索エリアがある場合、罠を解除して進む
    for (int retry = 0; retry < 6; ++retry) {
        const auto res = find_auto_trap_disarm_step(floor, p_pos);
        if (res.kind == AutoExploreResult::Kind::MOVE && res.dir != '\0') {
            return std::string(1, res.dir);
        }
        if (res.kind == AutoExploreResult::Kind::DISARM_TRAP && res.dir != '\0') {
            g_state.auto_explore_recent_pos.clear();
            const int tries = ++g_state.auto_trap_tries[res.door_key];
            if (tries > 8) {
                g_state.auto_skipped_traps.insert(res.door_key);
                continue;
            }
            g_state.pending_auto_action = PendingAutoAction::OPEN_DOOR_DIR;
            g_state.pending_open_dir = res.dir;
            return "D";
        }
        break;
    }

    // フェーズ2b: 通路や出入口を塞ぐ瓦礫 (:) の奥に未探索エリアがある場合、自動で掘って進む
    for (int retry = 0; retry < 6; ++retry) {
        const auto res = find_auto_rubble_dig_step(floor, p_pos);
        if (res.kind == AutoExploreResult::Kind::MOVE && res.dir != '\0') {
            return std::string(1, res.dir);
        }
        if (res.kind == AutoExploreResult::Kind::DIG_RUBBLE && res.dir != '\0') {
            g_state.auto_explore_recent_pos.clear();
            const int tries = ++g_state.auto_rubble_tries[res.door_key];
            if (tries > 16) {
                g_state.auto_skipped_rubble.insert(res.door_key);
                continue;
            }
            g_state.pending_auto_action = PendingAutoAction::OPEN_DOOR_DIR;
            g_state.pending_open_dir = res.dir;
            return rogue_like_commands ? std::string(1, static_cast<char>(KTRL('t'))) : std::string("T");
        }
        break;
    }

    const bool is_deepest_floor = floor.is_underground() && !is_special_floor && (floor.dun_level >= floor.get_dungeon_definition().maxdepth);
    const bool down_stairs_expected = !is_special_floor && !has_active_quest && !is_deepest_floor;

    // 討伐クエスト階でフェーズ0でも到達できる対象がなかった場合、状況を明確に案内して停止
    if (has_kill_quest) {
        const auto counts = get_active_quest_target_counts(floor);
        if (counts.alive_on_floor > 0) {
            stop_auto_combat(
                "クエスト対象(残り" + std::to_string(counts.remaining_kills) + "体)へ到達不可（壁・水・封印部屋等を確認）",
                true);
        } else {
            stop_auto_combat(
                "フロア内にクエスト対象がいません（残り" + std::to_string(counts.remaining_kills) + "体：再入場等で補充）",
                true);
        }
        return {};
    }

    // フェーズ3（その他アクティブなクエスト階：アーティファクト探索等）
    if (has_active_quest) {
        for (int retry = 0; retry < 8; ++retry) {
            const auto res = find_auto_detected_enemy_step(floor, p_pos);
            if (res.kind == AutoExploreResult::Kind::MOVE && res.dir != '\0') {
                return std::string(1, res.dir);
            }
            if (res.kind == AutoExploreResult::Kind::OPEN_DOOR && res.dir != '\0') {
                std::string keys;
                if (try_open_or_bash_door(floor, res.door_key, res.dir, keys)) {
                    return keys;
                }
                continue;
            }
            break;
        }

        for (int retry = 0; retry < 8; ++retry) {
            const auto res = find_auto_any_closed_door_step(floor, p_pos);
            if (res.kind == AutoExploreResult::Kind::MOVE && res.dir != '\0') {
                return std::string(1, res.dir);
            }
            if (res.kind == AutoExploreResult::Kind::OPEN_DOOR && res.dir != '\0') {
                std::string keys;
                if (try_open_or_bash_door(floor, res.door_key, res.dir, keys)) {
                    return keys;
                }
                continue;
            }
            break;
        }

        for (int retry = 0; retry < 6; ++retry) {
            const auto res = find_auto_dead_end_search_step(floor, p_pos);
            if (res.kind == AutoExploreResult::Kind::MOVE && res.dir != '\0') {
                return std::string(1, res.dir);
            }
            if (res.kind == AutoExploreResult::Kind::SEARCH_HERE) {
                const int tries = ++g_state.auto_search_tries[res.door_key];
                if (tries > 4) {
                    g_state.auto_searched_spots.insert(res.door_key);
                    continue;
                }
                return "s";
            }
            break;
        }

        if (g_state.auto_patrol_epoch < 0) {
            g_state.auto_patrol_epoch = now;
        }
        auto patrol = find_auto_quest_patrol_step(floor, p_pos, g_state.auto_patrol_epoch);
        if (patrol.kind == AutoExploreResult::Kind::MOVE && patrol.dir != '\0') {
            return std::string(1, patrol.dir);
        }

        ++g_state.auto_patrol_sweeps;
        if (g_state.auto_patrol_sweeps < 2) {
            g_state.auto_patrol_epoch = now;
            patrol = find_auto_quest_patrol_step(floor, p_pos, g_state.auto_patrol_epoch);
            if (patrol.kind == AutoExploreResult::Kind::MOVE && patrol.dir != '\0') {
                return std::string(1, patrol.dir);
            }
        }

        stop_auto_combat("クエスト目標が見つかりません（隠し扉(s)や瓦礫を確認）", true);
        return {};
    }

    // フェーズ3（通常階）: 下り階段がまだ見つかっていない場合、行き止まり通路の先端で隠し扉を探索 (s)
    if (!has_discovered_down_stairs(floor) && !is_special_floor && !is_deepest_floor) {
        for (int retry = 0; retry < 6; ++retry) {
            const auto res = find_auto_dead_end_search_step(floor, p_pos);
            if (res.kind == AutoExploreResult::Kind::MOVE && res.dir != '\0') {
                return std::string(1, res.dir);
            }
            if (res.kind == AutoExploreResult::Kind::SEARCH_HERE) {
                const int tries = ++g_state.auto_search_tries[res.door_key];
                if (tries > 4) {
                    g_state.auto_searched_spots.insert(res.door_key);
                    continue;
                }
                return "s";
            }
            break;
        }
    }

    if (has_discovered_down_stairs(floor)) {
        stop_auto_combat("探索完了！（↓下階段 で移動できます）", true);
    } else if (is_special_floor) {
        stop_auto_combat("特殊階の探索完了！（↑上階段 で戻れます）", true);
    } else if (is_deepest_floor) {
        stop_auto_combat("最深階の探索完了！（↑上階段 で戻れます）", true);
    } else if (down_stairs_expected) {
        stop_auto_combat("到達範囲を探索完了（下り階段未発見：隠し扉(s)や瓦礫を確認）", true);
    } else {
        stop_auto_combat("この階の探索が完了しました！", true);
    }
    return {};
}

AutoExploreResult find_auto_stairs_step(const FloorType &floor, const Pos2D &p_pos, bool go_up)
{
    const int h = floor.height;
    const int w = floor.width;
    if (h <= 2 || w <= 2 || !floor.contains(p_pos, FloorBoundary::OUTER_WALL_EXCLUSIVE)) {
        return {};
    }

    const auto target_flag = go_up ? TerrainCharacteristics::UP_STAIRS : TerrainCharacteristics::DOWN_STAIRS;
    const size_t total = static_cast<size_t>(h) * static_cast<size_t>(w);
    std::vector<char> first_dir(total, '\0');
    std::vector<int> first_door(total, 0);
    const auto idx_of = [w](int y, int x) -> size_t {
        return static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x);
    };

    constexpr int DIRS[8][2] = {
        { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 },
        { -1, -1 }, { -1, 1 }, { 1, -1 }, { 1, 1 }
    };

    const auto is_target_stairs = [&](const Grid &g) -> bool {
        if (floor.is_underground() && !(g.info & (CAVE_KNOWN | CAVE_MARK | CAVE_VIEW))) {
            return false;
        }
        return g.has(TerrainCharacteristics::STAIRS) && g.has(target_flag);
    };

    std::queue<Pos2D> q;
    first_dir[idx_of(p_pos.y, p_pos.x)] = '5';
    q.push(p_pos);

    while (!q.empty()) {
        const auto cur = q.front();
        q.pop();
        const bool is_origin = (cur == p_pos);
        const size_t cidx = idx_of(cur.y, cur.x);
        const char root_dir = first_dir[cidx];
        const int root_door = first_door[cidx];

        for (const auto &d : DIRS) {
            const Pos2D npos(cur.y + d[0], cur.x + d[1]);
            if (!floor.contains(npos, FloorBoundary::OUTER_WALL_EXCLUSIVE)) {
                continue;
            }

            const size_t nidx = idx_of(npos.y, npos.x);
            if (first_dir[nidx] != '\0') {
                continue;
            }

            const auto &ngrid = floor.get_grid(npos);
            const char step_dir = is_origin ? delta_to_dir_char(d[0], d[1]) : root_dir;

            if (is_target_stairs(ngrid)) {
                if (root_door != 0) {
                    return { AutoExploreResult::Kind::OPEN_DOOR, step_dir, root_door };
                }
                return { AutoExploreResult::Kind::MOVE, step_dir, 0 };
            }

            if (is_auto_passable_tile(floor, npos)) {
                first_dir[nidx] = step_dir;
                first_door[nidx] = root_door;
                q.push(npos);
                continue;
            }

            // 既知の閉じた扉は自動開放・体当たりして通過するルートも探索する
            if ((!floor.is_underground() || (ngrid.info & (CAVE_KNOWN | CAVE_MARK | CAVE_VIEW))) && ngrid.is_closed_door(true)) {
                const int door_key = npos.y * 512 + npos.x;
                if (!g_state.auto_skipped_doors.contains(door_key)) {
                    first_dir[nidx] = step_dir;
                    first_door[nidx] = is_origin ? door_key : root_door;
                    q.push(npos);
                }
            }
        }
    }

    return {};
}

std::string step_auto_stairs(const FloorType &floor, const Pos2D &p_pos, bool go_up)
{
    const auto target_flag = go_up ? TerrainCharacteristics::UP_STAIRS : TerrainCharacteristics::DOWN_STAIRS;
    const auto &cur_grid = floor.get_grid(p_pos);
    if (cur_grid.has(TerrainCharacteristics::STAIRS) && cur_grid.has(target_flag)) {
        stop_auto_combat(
            go_up ? "上り階段に到着しました！（< で上れます）" : "下り階段に到着しました！（> で下りられます）",
            true);
        return {};
    }

    const auto &effects = *p_ptr->effects();
    if (effects.blindness().is_active()) {
        stop_auto_combat("盲目状態のため階段移動を停止しました", true);
        return {};
    }
    if (effects.confusion().is_active()) {
        stop_auto_combat("混乱状態のため階段移動を停止しました", true);
        return {};
    }
    if (effects.hallucination().is_active()) {
        stop_auto_combat("幻覚状態のため階段移動を停止しました", true);
        return {};
    }

    sync_auto_floor_state(floor);

    for (int retry = 0; retry < 8; ++retry) {
        const auto res = find_auto_stairs_step(floor, p_pos, go_up);
        if (res.kind == AutoExploreResult::Kind::MOVE && res.dir != '\0') {
            return std::string(1, res.dir);
        }
        if (res.kind == AutoExploreResult::Kind::OPEN_DOOR && res.dir != '\0') {
            std::string keys;
            if (try_open_or_bash_door(floor, res.door_key, res.dir, keys)) {
                return keys;
            }
            continue;
        }
        break;
    }

    if (go_up) {
        stop_auto_combat("発見済みの上り階段が見つかりません", true);
    } else if (floor.is_special()) {
        stop_auto_combat("このクエスト／特殊階には下り階段がありません", true);
    } else if (is_combat_quest_active_on_floor(floor)) {
        stop_auto_combat("クエスト達成（ボス撃破）後に下り階段が出現します", true);
    } else if (floor.is_underground() && floor.dun_level >= floor.get_dungeon_definition().maxdepth) {
        stop_auto_combat("このダンジョンの最深階のため下り階段はありません", true);
    } else {
        stop_auto_combat("発見済みの下り階段が見つかりません", true);
    }
    return {};
}

// 持ち物満杯でも上り階段を探して自動で登り続け、地上まで徒歩で帰還する
std::string step_auto_return_to_surface(const FloorType &floor, const Pos2D &p_pos)
{
    if (!floor.is_underground()) {
        stop_auto_combat(
            g_state.auto_return_started_underground ? "地上に戻りました！（徒歩帰還完了）" : "すでに地上にいます",
            true);
        return {};
    }

    g_state.auto_return_started_underground = true;

    const auto &cur_grid = floor.get_grid(p_pos);
    if (cur_grid.has(TerrainCharacteristics::STAIRS) && cur_grid.has(TerrainCharacteristics::UP_STAIRS)) {
        g_state.auto_explore_recent_pos.clear();
        return "<";
    }

    const auto &effects = *p_ptr->effects();
    if (effects.blindness().is_active()) {
        stop_auto_combat("盲目状態のため徒歩帰還を停止しました", true);
        return {};
    }
    if (effects.confusion().is_active()) {
        stop_auto_combat("混乱状態のため徒歩帰還を停止しました", true);
        return {};
    }
    if (effects.hallucination().is_active()) {
        stop_auto_combat("幻覚状態のため徒歩帰還を停止しました", true);
        return {};
    }

    sync_auto_floor_state(floor);

    // ステップ1: 既に発見済みの上り階段（上り坑道含む）があれば一直線に向かう
    for (int retry = 0; retry < 8; ++retry) {
        const auto res = find_auto_stairs_step(floor, p_pos, true);
        if (res.kind == AutoExploreResult::Kind::MOVE && res.dir != '\0') {
            return std::string(1, res.dir);
        }
        if (res.kind == AutoExploreResult::Kind::OPEN_DOOR && res.dir != '\0') {
            std::string keys;
            if (try_open_or_bash_door(floor, res.door_key, res.dir, keys)) {
                return keys;
            }
            continue;
        }
        break;
    }

    // ステップ2: 上り階段がまだ見つかっていない階では、アイテム回収をスキップして上り階段探索のみ行う
    if (p_ptr->cur_lite <= 0) {
        stop_auto_combat("明かりが切れたため徒歩帰還を停止しました（光源・燃料を確認）", true);
        return {};
    }

    const int cur_pos_key = p_pos.y * 512 + p_pos.x;
    if (g_state.auto_explore_recent_pos.empty() || g_state.auto_explore_recent_pos.back() != cur_pos_key) {
        g_state.auto_explore_recent_pos.push_back(cur_pos_key);
        if (g_state.auto_explore_recent_pos.size() > 16) {
            g_state.auto_explore_recent_pos.pop_front();
        }
        int visits = 0;
        for (const int k : g_state.auto_explore_recent_pos) {
            if (k == cur_pos_key) {
                ++visits;
            }
        }
        if (visits >= 4) {
            stop_auto_combat("同じ場所を往復しているため徒歩帰還を停止しました", true);
            return {};
        }
    }

    for (int retry = 0; retry < 8; ++retry) {
        const auto res = find_auto_explore_step(floor, p_pos);
        if (res.kind == AutoExploreResult::Kind::MOVE && res.dir != '\0') {
            return std::string(1, res.dir);
        }
        if (res.kind == AutoExploreResult::Kind::OPEN_DOOR && res.dir != '\0') {
            std::string keys;
            if (try_open_or_bash_door(floor, res.door_key, res.dir, keys)) {
                return keys;
            }
            continue;
        }
        if (res.kind == AutoExploreResult::Kind::DARK_BLOCKED) {
            stop_auto_combat("明かりが切れたため徒歩帰還を停止しました（光源・燃料を確認）", true);
            return {};
        }
        break;
    }

    for (int retry = 0; retry < 6; ++retry) {
        const auto res = find_auto_trap_disarm_step(floor, p_pos);
        if (res.kind == AutoExploreResult::Kind::MOVE && res.dir != '\0') {
            return std::string(1, res.dir);
        }
        if (res.kind == AutoExploreResult::Kind::DISARM_TRAP && res.dir != '\0') {
            g_state.auto_explore_recent_pos.clear();
            const int tries = ++g_state.auto_trap_tries[res.door_key];
            if (tries > 8) {
                g_state.auto_skipped_traps.insert(res.door_key);
                continue;
            }
            g_state.pending_auto_action = PendingAutoAction::OPEN_DOOR_DIR;
            g_state.pending_open_dir = res.dir;
            return "D";
        }
        break;
    }

    for (int retry = 0; retry < 6; ++retry) {
        const auto res = find_auto_rubble_dig_step(floor, p_pos);
        if (res.kind == AutoExploreResult::Kind::MOVE && res.dir != '\0') {
            return std::string(1, res.dir);
        }
        if (res.kind == AutoExploreResult::Kind::DIG_RUBBLE && res.dir != '\0') {
            g_state.auto_explore_recent_pos.clear();
            const int tries = ++g_state.auto_rubble_tries[res.door_key];
            if (tries > 16) {
                g_state.auto_skipped_rubble.insert(res.door_key);
                continue;
            }
            g_state.pending_auto_action = PendingAutoAction::OPEN_DOOR_DIR;
            g_state.pending_open_dir = res.dir;
            return rogue_like_commands ? std::string(1, static_cast<char>(KTRL('t'))) : std::string("T");
        }
        break;
    }

    for (int retry = 0; retry < 6; ++retry) {
        const auto res = find_auto_dead_end_search_step(floor, p_pos);
        if (res.kind == AutoExploreResult::Kind::MOVE && res.dir != '\0') {
            return std::string(1, res.dir);
        }
        if (res.kind == AutoExploreResult::Kind::SEARCH_HERE) {
            g_state.auto_explore_recent_pos.clear();
            const int tries = ++g_state.auto_search_tries[res.door_key];
            if (tries > 4) {
                g_state.auto_searched_spots.insert(res.door_key);
                continue;
            }
            return "s";
        }
        break;
    }

    stop_auto_combat("上り階段が見つからないため徒歩帰還を停止しました", true);
    return {};
}

std::string step_auto_combat()
{
    auto &world = AngbandWorld::get_instance();
    if (p_ptr == nullptr || p_ptr->is_dead || !world.character_dungeon || p_ptr->current_floor_ptr == nullptr) {
        stop_auto_combat("ダンジョン内でのみオートモードを使用できます", true);
        return {};
    }

    if (world.is_wild_mode()) {
        stop_auto_combat("広域マップではオートモードを使用できません", true);
        return {};
    }

    const auto task = static_cast<hengband_android::AutoTask>(g_state.auto_task.load());
    const bool is_stairs_task = (task == hengband_android::AutoTask::STAIRS_UP || task == hengband_android::AutoTask::STAIRS_DOWN);
    const bool is_return_task = (task == hengband_android::AutoTask::RETURN_TO_SURFACE);
    const bool is_travel_task = is_stairs_task || is_return_task;
    if (is_travel_task && g_state.auto_stairs_start_hp < 0) {
        g_state.auto_stairs_start_hp = p_ptr->chp;
    }

    // HP低下チェックはメッセージ送り(-more-)中も含めて常に判定する
    // （階段移動・徒歩帰還時は開始時点よりダメージを受けた場合のみ低下判定し、安全な帰還を妨げない）
    const int hp_pct = std::clamp(g_state.auto_combat_hp_pct.load(), 10, 95);
    const bool hp_low = (p_ptr->mhp > 0 && static_cast<long long>(p_ptr->chp) * 100LL <= static_cast<long long>(p_ptr->mhp) * static_cast<long long>(hp_pct));
    if (!is_travel_task && hp_low) {
        stop_auto_combat("HPが " + std::to_string(hp_pct) + "% 以下になったためオートを停止しました", true);
        return {};
    }
    if (is_travel_task && hp_low && p_ptr->chp < g_state.auto_stairs_start_hp) {
        stop_auto_combat(
            is_return_task ? "ダメージを受けHPが低下したため徒歩帰還を停止しました" : "ダメージを受けHPが低下したため階段移動を停止しました",
            true);
        return {};
    }

    const auto &ctx = get_input_context();

    // 1. -続く- (-more-) プロンプトは自動で Space 送り
    if (is_waiting_for_more() || (ctx && ctx->kind == InputKind::MORE)) {
        return " ";
    }

    if (!ctx) {
        stop_auto_combat("入力待ち状態が不明なためオートを停止しました", true);
        return {};
    }

    // 2. 射撃コマンドの矢弾選択ステップ
    if (ctx->kind == InputKind::ITEM && g_state.pending_auto_action == PendingAutoAction::FIRE_AMMO) {
        const auto *item_details = std::get_if<ItemInputDetails>(&ctx->details);
        if (item_details != nullptr && item_details->area == ItemSelectionArea::INVENTORY && g_state.pending_ammo_label != '\0') {
            const char label = g_state.pending_ammo_label;
            g_state.pending_ammo_label = '\0';
            g_state.pending_auto_action = PendingAutoAction::AIM_TARGET;
            return std::string(1, label);
        }
        stop_auto_combat("矢弾の選択画面を処理できないためオートを停止しました", true);
        return {};
    }

    // 2b. 加速アイテム（スピードの薬・杖）の選択ステップ
    if (ctx->kind == InputKind::ITEM && g_state.pending_auto_action == PendingAutoAction::USE_ITEM) {
        const auto *item_details = std::get_if<ItemInputDetails>(&ctx->details);
        if (item_details != nullptr && item_details->area == ItemSelectionArea::INVENTORY && g_state.pending_item_label != '\0') {
            const char label = g_state.pending_item_label;
            g_state.pending_item_label = '\0';
            g_state.pending_auto_action = PendingAutoAction::NONE;
            return std::string(1, label);
        }
        stop_auto_combat("加速アイテムの選択画面を処理できないためオートを停止しました", true);
        return {};
    }

    // 3. 射撃コマンドのターゲット方向入力ステップ
    if (ctx->kind == InputKind::DIRECTION && g_state.pending_auto_action == PendingAutoAction::AIM_TARGET) {
        g_state.pending_auto_action = PendingAutoAction::NONE;
        const auto *dir_details = std::get_if<DirectionInputDetails>(&ctx->details);
        if (dir_details != nullptr && dir_details->has_target) {
            return "5";
        }
        stop_auto_combat("ターゲットを見失ったためオートを停止しました", true);
        return {};
    }

    // 3b. 扉開放コマンドの方向入力ステップ
    if (ctx->kind == InputKind::DIRECTION && g_state.pending_auto_action == PendingAutoAction::OPEN_DOOR_DIR) {
        const char dir = g_state.pending_open_dir;
        g_state.pending_open_dir = '\0';
        g_state.pending_auto_action = PendingAutoAction::NONE;
        if (dir != '\0') {
            return std::string(1, dir);
        }
        stop_auto_combat("扉の方向指定に失敗したためオートを停止しました", true);
        return {};
    }

    // 4. 通常コマンド入力以外の確認画面などでは即座に安全停止
    if (ctx->kind != InputKind::COMMAND) {
        stop_auto_combat("確認またはメニュー画面のためオートを停止しました", true);
        return {};
    }

    g_state.pending_auto_action = PendingAutoAction::NONE;
    g_state.pending_ammo_label = '\0';
    g_state.pending_open_dir = '\0';
    g_state.pending_item_label = '\0';

    if (const auto *cmd_details = std::get_if<CommandInputDetails>(&ctx->details)) {
        if (cmd_details->shopping || cmd_details->item_list.has_value()) {
            stop_auto_combat("店・一覧画面のためオートを停止しました", true);
            return {};
        }
    }

    const auto &floor = *p_ptr->current_floor_ptr;
    const auto p_pos = p_ptr->get_position();
    sync_auto_floor_state(floor);
    update_auto_seen_tiles(floor, p_pos, world.game_turn);

    // 徒歩帰還モードで地上に到着していれば即完了
    if (is_return_task) {
        if (!floor.is_underground()) {
            stop_auto_combat(
                g_state.auto_return_started_underground ? "地上に戻りました！（徒歩帰還完了）" : "すでに地上にいます",
                true);
            return {};
        }
        g_state.auto_return_started_underground = true;
    }

    // 既に踏んだ（または足元に捨てた）のに拾われなかった非ゴールドアイテムは無限往復を防ぐため無視リストへ登録
    if (floor.contains(p_pos, FloorBoundary::OUTER_WALL_EXCLUSIVE)) {
        const auto &cur_grid = floor.get_grid(p_pos);
        for (const auto o_idx : cur_grid.o_idx_list) {
            if (o_idx > 0 && static_cast<size_t>(o_idx) < floor.o_list.size()) {
                const auto &item_ptr = floor.o_list[o_idx];
                if (item_ptr && item_ptr->is_valid() && item_ptr->bi_key.tval() != ItemKindType::GOLD) {
                    g_state.auto_ignored_o_idx.insert(o_idx);
                }
            }
        }
    }

    const bool quest_active_now = is_combat_quest_active_on_floor(floor);
    if (!is_travel_task && quest_active_now) {
        g_state.auto_started_in_active_quest = true;
    }

    // 階段移動モードで既に目的の階段上にいる場合は即完了
    if (is_stairs_task) {
        const bool go_up = (task == hengband_android::AutoTask::STAIRS_UP);
        const auto target_flag = go_up ? TerrainCharacteristics::UP_STAIRS : TerrainCharacteristics::DOWN_STAIRS;
        const auto &cur_grid = floor.get_grid(p_pos);
        if (cur_grid.has(TerrainCharacteristics::STAIRS) && cur_grid.has(target_flag)) {
            stop_auto_combat(
                go_up ? "上り階段に到着しました！（< で上れます）" : "下り階段に到着しました！（> で下りられます）",
                true);
            return {};
        }
    } else if (is_return_task) {
        // 徒歩帰還時は持ち物満杯・通常の空腹を許容し、衰弱レベルのみ安全停止
        if (p_ptr->food < PY_FOOD_WEAK) {
            stop_auto_combat("空腹で衰弱してきたため徒歩帰還を停止しました（食料を確認）", true);
            return {};
        }
    } else {
        // 通常オート時は空腹・持ち物満杯で安全停止
        if (p_ptr->food < PY_FOOD_ALERT) {
            stop_auto_combat("空腹になったためオートを停止しました", true);
            return {};
        }

        if (p_ptr->inven_cnt >= INVEN_PACK) {
            stop_auto_combat("持ち物が満杯のためオートを停止しました", true);
            return {};
        }
    }

    // ターンが進まない状態が続いたら無限ループ防止のため停止
    if (world.game_turn == g_state.last_auto_turn) {
        ++g_state.auto_stall_count;
        if (g_state.auto_stall_count >= 6) {
            stop_auto_combat("行動が進まないためオートを停止しました", true);
            return {};
        }
    } else {
        g_state.last_auto_turn = world.game_turn;
        g_state.auto_stall_count = 0;
        g_state.auto_macro_stall_count = 0;
    }

    struct EnemyCandidate {
        short m_idx = 0;
        int dy = 0;
        int dx = 0;
        int cheb = 0;
        int cdis = 0;
        int hp = 0;
        bool awake = false;
        bool proj = false;
        bool multiplier = false;
        bool quest_target = false;
    };

    std::vector<EnemyCandidate> enemies;
    enemies.reserve(16);
    int visible_multipliers = 0;
    int visible_quest_targets = 0;

    for (short m_idx = 1; m_idx < floor.m_max; ++m_idx) {
        const auto &m = floor.m_list[m_idx];
        if (!m.is_valid() || !m.ml || !m.is_hostile() || m.is_riding() || m.is_mimicry()) {
            continue;
        }
        if (m.cdis > MAX_PLAYER_SIGHT) {
            continue;
        }
        const int dy = m.fy - p_pos.y;
        const int dx = m.fx - p_pos.x;
        const int cheb = std::max(std::abs(dy), std::abs(dx));
        if (cheb <= 0) {
            continue;
        }
        EnemyCandidate cand{};
        cand.m_idx = m_idx;
        cand.dy = dy;
        cand.dx = dx;
        cand.cheb = cheb;
        cand.cdis = m.cdis;
        cand.hp = m.hp;
        cand.awake = !m.has_timed_effect(MonsterTimedEffect::SLEEP);
        cand.proj = (cheb == 1) || projectable(floor, p_pos, m.get_position());
        cand.multiplier = is_multiplier_monster(m);
        cand.quest_target = is_quest_target_monster(floor, m);
        if (cand.multiplier) {
            ++visible_multipliers;
        }
        if (cand.quest_target) {
            ++visible_quest_targets;
        }
        enemies.push_back(cand);
    }

    if (is_travel_task && !enemies.empty() && hp_low) {
        stop_auto_combat(
            is_return_task ? "敵を発見しHPが低いため徒歩帰還を停止しました" : "敵を発見しHPが低いため階段移動を停止しました",
            true);
        return {};
    }

    const auto mult_mode = static_cast<hengband_android::AutoMultiplierMode>(g_state.auto_multiplier_mode.load());
    if (mult_mode == hengband_android::AutoMultiplierMode::STOP_ON_SIGHT && visible_multipliers > 0) {
        stop_auto_combat("増殖モンスターを発見したためオートを停止しました", true);
        return {};
    }

    if (visible_multipliers >= 3) {
        stop_auto_combat("増殖モンスターが " + std::to_string(visible_multipliers) + " 体になったためオートを停止しました", true);
        return {};
    }

    if (mult_mode == hengband_android::AutoMultiplierMode::IGNORE_DISTANT && visible_multipliers > 0) {
        std::erase_if(enemies, [](const EnemyCandidate &e) {
            return e.multiplier && e.cheb > 1;
        });
    }

    if (enemies.empty()) {
        g_state.auto_speed_staff_tries = 0;
        g_state.auto_speed_potion_tries = 0;
        if (is_return_task) {
            return step_auto_return_to_surface(floor, p_pos);
        }
        if (is_stairs_task) {
            return step_auto_stairs(floor, p_pos, task == hengband_android::AutoTask::STAIRS_UP);
        }
        if (g_state.auto_started_in_active_quest && !quest_active_now) {
            if (has_discovered_down_stairs(floor)) {
                stop_auto_combat("クエスト達成！（↓下階段 で進めます）", true);
            } else if (floor.is_special()) {
                stop_auto_combat("クエスト達成！（↑上階段 で戻れます）", true);
            } else {
                stop_auto_combat("クエスト達成！", true);
            }
            return {};
        }
        if (g_state.auto_explore_enabled.load()) {
            return step_auto_explore(floor, p_pos, world.game_turn);
        }
        stop_auto_combat("周囲に敵がいないため自動戦闘を終了しました", true);
        return {};
    }

    // 敵との戦闘が発生したらクエスト巡回カウントと往復履歴をリセット
    g_state.auto_patrol_sweeps = 0;
    g_state.auto_patrol_epoch = -1;
    g_state.auto_explore_recent_pos.clear();
    if (p_ptr->effects()->acceleration().is_active()) {
        g_state.auto_speed_staff_tries = 0;
        g_state.auto_speed_potion_tries = 0;
    }

    const auto style = static_cast<hengband_android::AutoCombatStyle>(g_state.auto_combat_style.load());
    const bool is_afraid = p_ptr->effects()->fear().is_active();
    const bool prefer_mult = (mult_mode == hengband_android::AutoMultiplierMode::BURST_OR_STOP);

    // 優先1: 隣接している敵を近接攻撃（増殖モンスター＞クエスト討伐対象＞起きている敵＞HPが少ない敵）
    const EnemyCandidate *best_adj = nullptr;
    for (const auto &e : enemies) {
        if (e.cheb != 1) {
            continue;
        }
        const bool e_mp = prefer_mult && e.multiplier;
        const bool b_mp = (best_adj != nullptr) && prefer_mult && best_adj->multiplier;
        if (best_adj == nullptr
            || (e_mp != b_mp ? e_mp
                : (e.quest_target != best_adj->quest_target ? e.quest_target
                    : (e.awake != best_adj->awake ? e.awake
                        : (e.hp < best_adj->hp))))) {
            best_adj = &e;
        }
    }

    if (best_adj != nullptr && !is_afraid) {
        std::string speed_keys;
        if (try_auto_use_speed_item(floor, speed_keys)) {
            return speed_keys;
        }
        return std::string(1, delta_to_dir_char(best_adj->dy, best_adj->dx));
    }

    // 優先2: 遠距離攻撃（射撃優先 / カスタム遠距離マクロ。増殖モンスター＞クエスト討伐対象を優先）
    if (style == hengband_android::AutoCombatStyle::SHOOT_OR_MELEE) {
        char ammo_label = '\0';
        int bow_range = 0;
        if (find_auto_shoot_setup(ammo_label, bow_range)) {
            const EnemyCandidate *best_shot = nullptr;
            for (const auto &e : enemies) {
                if (!e.proj || e.cdis > bow_range) {
                    continue;
                }
                const bool e_mp = prefer_mult && e.multiplier;
                const bool b_mp = (best_shot != nullptr) && prefer_mult && best_shot->multiplier;
                if (best_shot == nullptr
                    || (e_mp != b_mp ? e_mp
                        : (e.quest_target != best_shot->quest_target ? e.quest_target
                            : (e.awake != best_shot->awake ? e.awake
                                : (e.cdis != best_shot->cdis ? (e.cdis < best_shot->cdis)
                                    : (e.hp < best_shot->hp)))))) {
                    best_shot = &e;
                }
            }
            if (best_shot != nullptr) {
                std::string speed_keys;
                if (try_auto_use_speed_item(floor, speed_keys)) {
                    return speed_keys;
                }
                Target::set_last_target(Target::create_monster_target(p_ptr, best_shot->m_idx));
                g_state.pending_auto_action = PendingAutoAction::FIRE_AMMO;
                g_state.pending_ammo_label = ammo_label;
                return std::string(1, rogue_like_commands ? 't' : 'f');
            }
        }
    } else if (style == hengband_android::AutoCombatStyle::MACRO_OR_MELEE && g_state.auto_macro_stall_count < 2) {
        std::string raw_macro;
        {
            std::lock_guard<std::mutex> lock(g_state.auto_config_mutex);
            raw_macro = g_state.auto_ranged_macro;
        }
        if (!raw_macro.empty()) {
            const EnemyCandidate *best_proj = nullptr;
            for (const auto &e : enemies) {
                if (!e.proj) {
                    continue;
                }
                const bool e_mp = prefer_mult && e.multiplier;
                const bool b_mp = (best_proj != nullptr) && prefer_mult && best_proj->multiplier;
                if (best_proj == nullptr
                    || (e_mp != b_mp ? e_mp
                        : (e.quest_target != best_proj->quest_target ? e.quest_target
                            : (e.awake != best_proj->awake ? e.awake
                                : (e.cdis != best_proj->cdis ? (e.cdis < best_proj->cdis)
                                    : (e.hp < best_proj->hp)))))) {
                    best_proj = &e;
                }
            }
            if (best_proj != nullptr) {
                const auto expanded = expand_macro_sequence(raw_macro);
                if (!expanded.empty()) {
                    std::string speed_keys;
                    if (try_auto_use_speed_item(floor, speed_keys)) {
                        return speed_keys;
                    }
                    Target::set_last_target(Target::create_monster_target(p_ptr, best_proj->m_idx));
                    ++g_state.auto_macro_stall_count;
                    return expanded;
                }
            }
        }
    }

    if (best_adj != nullptr && is_afraid) {
        stop_auto_combat("恐怖状態で近接攻撃できないため自動戦闘を停止しました", true);
        return {};
    }

    // 優先3: 最も近い視界内の敵に向かって安全に1歩接近（増殖モンスター＞クエスト討伐対象＞その他の敵）
    char approach_dir = '\0';
    const bool skip_mult = (mult_mode == hengband_android::AutoMultiplierMode::IGNORE_DISTANT);
    if (prefer_mult && visible_multipliers > 0) {
        approach_dir = find_bfs_approach_dir(floor, p_pos, true, true, false, false);
        if (approach_dir == '\0') {
            approach_dir = find_bfs_approach_dir(floor, p_pos, false, true, false, false);
        }
    }
    if (approach_dir == '\0' && visible_quest_targets > 0) {
        approach_dir = find_bfs_approach_dir(floor, p_pos, true, false, skip_mult, true);
        if (approach_dir == '\0') {
            approach_dir = find_bfs_approach_dir(floor, p_pos, false, false, skip_mult, true);
        }
    }
    if (approach_dir == '\0') {
        approach_dir = find_bfs_approach_dir(floor, p_pos, true, false, skip_mult, false);
        if (approach_dir == '\0') {
            approach_dir = find_bfs_approach_dir(floor, p_pos, false, false, skip_mult, false);
        }
    }
    if (approach_dir != '\0') {
        std::string speed_keys;
        if (try_auto_use_speed_item(floor, speed_keys)) {
            return speed_keys;
        }
        return std::string(1, approach_dir);
    }

    // 視界内の敵が閉じた扉・壁・水等の向こうで直接近づけない場合、探索・帰還側で継続する
    if (is_return_task) {
        return step_auto_return_to_surface(floor, p_pos);
    }
    if (!is_stairs_task && g_state.auto_explore_enabled.load()) {
        return step_auto_explore(floor, p_pos, world.game_turn);
    }

    stop_auto_combat("敵に近づけないためオートを停止しました", true);
    return {};
}

int find_term_index(const term_type *t)
{
    for (int i = 0; i < hengband_android::ANDROID_TERM_COUNT; ++i) {
        if (&g_state.terms[i] == t) {
            return i;
        }
    }
    return 0;
}

void publish_term_snapshot(term_type *t)
{
    if (t == nullptr || t->scr == nullptr) {
        return;
    }

    const int index = find_term_index(t);
    const int cols = static_cast<int>(t->wid);
    const int rows = static_cast<int>(t->hgt);
    const auto &scr = *t->scr;

    {
        std::lock_guard<std::mutex> lock(g_state.snapshot_mutex);
        auto &snap = g_state.snapshots[index];
        snap.cols = cols;
        snap.rows = rows;
        snap.cursor_x = static_cast<int>(scr.cx);
        snap.cursor_y = static_cast<int>(scr.cy);
        snap.cursor_visible = scr.cv && !scr.cu;

        const size_t total = static_cast<size_t>(cols) * static_cast<size_t>(rows);
        snap.cells.resize(total);
        snap.colors.resize(total);

        for (int y = 0; y < rows; ++y) {
            const auto &row_a = scr.a[y];
            const auto &row_c = scr.c[y];
            const size_t row_offset = static_cast<size_t>(y) * static_cast<size_t>(cols);
            for (int x = 0; x < cols; ++x) {
                const auto &ch = row_c[x];
                const auto attr = row_a[x];
                const int32_t argb = attr_to_argb(attr);
                snap.colors[row_offset + x] = argb;

                if (ch.is_wide_trail()) {
                    snap.cells[row_offset + x] = hengband_android::CELL_WIDE_TRAIL;
                } else if (ch.is_wide_lead()) {
                    const int32_t cp = decode_utf8_codepoint(ch.view());
                    snap.cells[row_offset + x] = cp | hengband_android::CELL_WIDE_FLAG;
                } else {
                    const int32_t cp = decode_utf8_codepoint(ch.view());
                    snap.cells[row_offset + x] = (cp <= 0) ? ' ' : cp;
                }
            }
        }

        ++snap.revision;
    }

    notify_frame_updated(index);
}

void apply_pending_resizes()
{
    std::array<ResizeRequest, hengband_android::ANDROID_TERM_COUNT> pending;
    {
        std::lock_guard<std::mutex> lock(g_state.input_mutex);
        for (int i = 0; i < hengband_android::ANDROID_TERM_COUNT; ++i) {
            if (g_state.resize_requests[i].pending) {
                pending[i] = g_state.resize_requests[i];
                g_state.resize_requests[i].pending = false;
            }
        }
    }

    auto *old_term = game_term;
    for (int i = 0; i < hengband_android::ANDROID_TERM_COUNT; ++i) {
        if (!pending[i].pending) {
            continue;
        }

        const TermSize size{ pending[i].cols, pending[i].rows };
        if (!is_valid_term_size(i, size)) {
            continue;
        }

        auto *t = angband_terms[i];
        if (t == nullptr) {
            continue;
        }

        if (t->wid != size.cols || t->hgt != size.rows) {
            term_activate(t);
            term_resize(size.cols, size.rows);
            publish_term_snapshot(t);
        }
    }

    if (old_term != nullptr) {
        term_activate(old_term);
    }
}

bool drain_one_key_to_term()
{
    std::string batch;
    {
        std::lock_guard<std::mutex> lock(g_state.input_mutex);
        if (g_state.input_queue.empty()) {
            return false;
        }

        const int room = term_key_queue_room();
        if (room <= 0) {
            return false;
        }

        // 1文字または連続入力をまとめて移す（順序を保持するため term_keys_append を使用）
        const size_t count = std::min<size_t>(g_state.input_queue.size(), static_cast<size_t>(room));
        batch.reserve(count);
        for (size_t i = 0; i < count; ++i) {
            batch.push_back(g_state.input_queue.front());
            g_state.input_queue.pop_front();
        }
    }

    if (!batch.empty()) {
        (void)term_keys_append(batch);
        return true;
    }

    return false;
}

errr android_term_xtra(int n, int v)
{
    switch (n) {
    case TERM_XTRA_CLEAR:
    case TERM_XTRA_FRESH:
        publish_term_snapshot(game_term);
        return 0;

    case TERM_XTRA_REACT:
        for (int i = 0; i < hengband_android::ANDROID_TERM_COUNT; ++i) {
            if (angband_terms[i] != nullptr) {
                publish_term_snapshot(angband_terms[i]);
            }
        }
        return 0;

    case TERM_XTRA_FLUSH: {
        std::lock_guard<std::mutex> lock(g_state.input_mutex);
        g_state.input_queue.clear();
        return 0;
    }

    case TERM_XTRA_DELAY:
        if (v > 0) {
            publish_term_snapshot(game_term);
            std::this_thread::sleep_for(std::chrono::milliseconds(v));
        }
        return 0;

    case TERM_XTRA_EVENT: {
        if (g_state.shutdown_requested.load()) {
            throw AndroidQuitException("shutdown");
        }

        apply_pending_resizes();

        if (v == 0) {
            return drain_one_key_to_term() ? 0 : 1;
        }

        // ブロッキング入力待ちに入る前に最新画面を必ず UI へ反映
        publish_term_snapshot(game_term);

        while (true) {
            if (g_state.shutdown_requested.load()) {
                throw AndroidQuitException("shutdown");
            }

            apply_pending_resizes();

            if (drain_one_key_to_term()) {
                return 0;
            }

            if (g_state.auto_combat_enabled.load()) {
                const bool immediate_start = g_state.auto_combat_reset_requested.exchange(false);
                if (immediate_start) {
                    reset_auto_combat_runtime_state();
                } else {
                    int delay_ms = std::clamp(g_state.auto_combat_delay_ms.load(), 20, 1000);
                    if (g_state.pending_auto_action != PendingAutoAction::NONE || is_waiting_for_more()) {
                        delay_ms = std::min(delay_ms, 35);
                    }

                    std::unique_lock<std::mutex> lock(g_state.input_mutex);
                    g_state.input_cv.wait_for(lock, std::chrono::milliseconds(delay_ms), [] {
                        if (g_state.shutdown_requested.load() || !g_state.input_queue.empty() || !g_state.auto_combat_enabled.load()) {
                            return true;
                        }
                        for (const auto &req : g_state.resize_requests) {
                            if (req.pending) {
                                return true;
                            }
                        }
                        return false;
                    });
                }

                if (g_state.shutdown_requested.load()) {
                    throw AndroidQuitException("shutdown");
                }

                apply_pending_resizes();

                if (drain_one_key_to_term()) {
                    return 0;
                }

                if (g_state.auto_combat_enabled.load()) {
                    const auto auto_keys = step_auto_combat();
                    if (!auto_keys.empty()) {
                        (void)term_keys_append(auto_keys);
                        return 0;
                    }
                }
                continue;
            }

            std::unique_lock<std::mutex> lock(g_state.input_mutex);
            g_state.input_cv.wait(lock, [] {
                if (g_state.shutdown_requested.load() || !g_state.input_queue.empty() || g_state.auto_combat_enabled.load()) {
                    return true;
                }
                for (const auto &req : g_state.resize_requests) {
                    if (req.pending) {
                        return true;
                    }
                }
                return false;
            });
        }
    }

    default:
        return 0;
    }
}

void android_plog(std::string_view str)
{
    if (str.empty()) {
        return;
    }

    const auto converted = sys_to_utf8(str);
    const auto msg = converted.value_or(std::string(str));
    LOGW("plog: %s", msg.c_str());
    notify_game_log(msg);
}

void android_quit(std::string_view str)
{
    const auto converted = sys_to_utf8(str);
    const auto msg = converted.value_or(std::string(str));
    LOGI("quit requested: %s", msg.c_str());
    throw AndroidQuitException(msg);
}

void init_android_terms(int main_cols, int main_rows)
{
    const int cols = std::clamp(main_cols, MAIN_TERM_MIN_COLS, TERM_MAX_COLS);
    const int rows = std::clamp(main_rows, MAIN_TERM_MIN_ROWS, TERM_MAX_ROWS);

    ANGBAND_SYS = "android";
    plog_aux = android_plog;
    quit_aux = android_quit;
    core_aux = android_quit;

    for (int i = hengband_android::ANDROID_TERM_COUNT - 1; i >= 0; --i) {
        auto *t = &g_state.terms[i];
        const int w = (i == 0) ? cols : TERM_DEFAULT_COLS;
        const int h = (i == 0) ? rows : TERM_DEFAULT_ROWS;

        term_init(t, w, h, ANDROID_KEY_QUEUE_SIZE);
        t->soft_cursor = true;
        t->never_bored = true;
        t->never_frosh = true;
        t->attr_blank = TERM_WHITE;
        t->char_blank = ' ';
        t->xtra_hook = android_term_xtra;

        term_activate(t);
        angband_terms[i] = t;
        publish_term_snapshot(t);
    }

    term_screen = &g_state.terms[0];
}

void nuke_android_terms()
{
    for (auto it = angband_terms.rbegin(); it != angband_terms.rend(); ++it) {
        auto *term = *it;
        if (term != nullptr) {
            term_nuke(term);
            *it = nullptr;
        }
    }
    term_screen = nullptr;
}

void *game_thread_entry(void *raw_args)
{
    std::unique_ptr<GameLaunchArgs> args(static_cast<GameLaunchArgs *>(raw_args));
    bool attached_to_jvm = false;
    if (g_state.jvm != nullptr) {
        JNIEnv *env = nullptr;
        JavaVMAttachArgs attach_args{ JNI_VERSION_1_6, "HengbandGameThread", nullptr };
        if (g_state.jvm->AttachCurrentThread(&env, &attach_args) == JNI_OK) {
            attached_to_jvm = true;
        }
    }

    auto lib_path = std::move(args->lib_path);
    const auto player_name = std::move(args->player_name);
    const bool new_game = args->new_game;
    const int initial_cols = args->initial_cols;
    const int initial_rows = args->initial_rows;

    LOGI("Starting Hengband game thread. lib=%s, player=%s, new_game=%d, size=%dx%d",
        lib_path.c_str(), player_name.c_str(), new_game ? 1 : 0, initial_cols, initial_rows);

    g_state.game_state.store(static_cast<int>(hengband_android::GameState::STARTING));
    std::string end_message;

    try {
        program_name = "hengband-android";

        if (!lib_path.empty() && lib_path.back() != '/') {
            lib_path.push_back('/');
        }
        init_file_paths(lib_path);

        // 必要な書き込みディレクトリを念のため作成
        std::error_code ec;
        std::filesystem::create_directories(ANGBAND_DIR_APEX, ec);
        std::filesystem::create_directories(ANGBAND_DIR_BONE, ec);
        std::filesystem::create_directories(ANGBAND_DIR_DATA, ec);
        std::filesystem::create_directories(ANGBAND_DIR_SAVE, ec);
        std::filesystem::create_directories(ANGBAND_DIR_USER, ec);

        if (!player_name.empty()) {
            auto normalized = player_name;
#ifdef JP
            normalize_to_ms_characters(normalized);
#endif
            angband_strcpy(p_ptr->name, str_prefix_by_width(normalized, PLAYER_NAME_MAX_WIDTH), sizeof(p_ptr->name));
        } else {
            angband_strcpy(p_ptr->name, "PLAYER", sizeof(p_ptr->name));
        }

        process_player_name(p_ptr, true);
        init_android_terms(initial_cols, initial_rows);

        g_state.game_state.store(static_cast<int>(hengband_android::GameState::RUNNING));

        {
            TermCenteredOffsetSetter tcos(MAIN_TERM_MIN_COLS, MAIN_TERM_MIN_ROWS);
            init_angband(p_ptr, false);
            pause_line(MAIN_TERM_MIN_ROWS - 1);
        }

        play_game(p_ptr, new_game, false);
    } catch (const AndroidQuitException &e) {
        end_message = e.message;
        LOGI("Hengband exited via quit(): %s", end_message.c_str());
    } catch (const std::exception &e) {
        end_message = std::string("Exception: ") + e.what();
        LOGE("Hengband crashed with std::exception: %s", e.what());
    } catch (...) {
        end_message = "Unknown native exception";
        LOGE("Hengband crashed with unknown exception");
    }

    stop_auto_combat("", true);
    nuke_android_terms();
    g_state.game_state.store(static_cast<int>(hengband_android::GameState::ENDED));
    notify_game_ended(end_message);

    if (attached_to_jvm && g_state.jvm != nullptr) {
        g_state.jvm->DetachCurrentThread();
    }
    return nullptr;
}

} // namespace

extern "C" {

JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM *vm, void * /*reserved*/)
{
    g_state.jvm = vm;
    return JNI_VERSION_1_6;
}

JNIEXPORT jboolean JNICALL Java_org_hengband_android_NativeBridge_nativeStartGame(
    JNIEnv *env, jclass /*clazz*/, jstring jLibPath, jstring jPlayerName, jboolean jNewGame,
    jint jCols, jint jRows, jobject jCallback)
{
    const auto state = static_cast<hengband_android::GameState>(g_state.game_state.load());
    if (state == hengband_android::GameState::STARTING || state == hengband_android::GameState::RUNNING) {
        LOGW("nativeStartGame called while game is already running");
        return JNI_FALSE;
    }

    if (g_state.game_thread_started) {
        pthread_join(g_state.game_thread, nullptr);
        g_state.game_thread_started = false;
    }

    if (g_state.callback_global != nullptr) {
        env->DeleteGlobalRef(g_state.callback_global);
        g_state.callback_global = nullptr;
    }

    if (jCallback != nullptr) {
        g_state.callback_global = env->NewGlobalRef(jCallback);
        jclass cbClass = env->GetObjectClass(jCallback);
        g_state.on_frame_updated_mid = env->GetMethodID(cbClass, "onFrameUpdated", "(I)V");
        g_state.on_game_ended_mid = env->GetMethodID(cbClass, "onGameEnded", "(Ljava/lang/String;)V");
        g_state.on_game_log_mid = env->GetMethodID(cbClass, "onGameLog", "(Ljava/lang/String;)V");
        g_state.on_auto_mode_changed_mid = env->GetMethodID(cbClass, "onAutoModeChanged", "(ZLjava/lang/String;)V");
        env->DeleteLocalRef(cbClass);
    }

    std::string lib_path;
    if (jLibPath != nullptr) {
        const char *utf = env->GetStringUTFChars(jLibPath, nullptr);
        if (utf != nullptr) {
            lib_path = utf;
            env->ReleaseStringUTFChars(jLibPath, utf);
        }
    }

    std::string player_name;
    if (jPlayerName != nullptr) {
        const char *utf = env->GetStringUTFChars(jPlayerName, nullptr);
        if (utf != nullptr) {
            player_name = utf;
            env->ReleaseStringUTFChars(jPlayerName, utf);
        }
    }

    {
        std::lock_guard<std::mutex> lock(g_state.input_mutex);
        g_state.input_queue.clear();
        for (auto &req : g_state.resize_requests) {
            req.pending = false;
        }
    }
    g_state.auto_combat_enabled.store(false);
    g_state.auto_combat_reset_requested.store(true);
    g_state.shutdown_requested.store(false);

    auto launch_args = std::make_unique<GameLaunchArgs>(GameLaunchArgs{
        std::move(lib_path),
        std::move(player_name),
        jNewGame == JNI_TRUE,
        static_cast<int>(jCols),
        static_cast<int>(jRows),
    });

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, GAME_THREAD_STACK_SIZE);
    const int rc = pthread_create(&g_state.game_thread, &attr, game_thread_entry, launch_args.get());
    pthread_attr_destroy(&attr);
    if (rc != 0) {
        LOGE("pthread_create failed with error %d", rc);
        return JNI_FALSE;
    }

    launch_args.release();
    g_state.game_thread_started = true;
    return JNI_TRUE;
}

JNIEXPORT void JNICALL Java_org_hengband_android_NativeBridge_nativePushKey(
    JNIEnv * /*env*/, jclass /*clazz*/, jint keyCode)
{
    if (keyCode == 0) {
        return;
    }

    // 手動キー入力があったら自動戦闘を即座に解除する
    if (g_state.auto_combat_enabled.exchange(false)) {
        notify_auto_mode_changed(false, "手動操作により自動戦闘を停止しました");
    }

    {
        std::lock_guard<std::mutex> lock(g_state.input_mutex);
        g_state.input_queue.push_back(static_cast<char>(keyCode & 0xFF));
    }
    g_state.input_cv.notify_all();
}

JNIEXPORT void JNICALL Java_org_hengband_android_NativeBridge_nativePushText(
    JNIEnv *env, jclass /*clazz*/, jstring jText)
{
    if (jText == nullptr) {
        return;
    }

    const char *utf = env->GetStringUTFChars(jText, nullptr);
    if (utf == nullptr) {
        return;
    }

    std::string text(utf);
    env->ReleaseStringUTFChars(jText, utf);

    if (text.empty()) {
        return;
    }

    // 手動テキスト入力があったら自動戦闘を即座に解除する
    if (g_state.auto_combat_enabled.exchange(false)) {
        notify_auto_mode_changed(false, "手動操作により自動戦闘を停止しました");
    }

#ifdef JP
    normalize_to_ms_characters(text);
#endif

    {
        std::lock_guard<std::mutex> lock(g_state.input_mutex);
        for (const char ch : text) {
            if (ch != '\0') {
                g_state.input_queue.push_back(ch);
            }
        }
    }
    g_state.input_cv.notify_all();
}

JNIEXPORT void JNICALL Java_org_hengband_android_NativeBridge_nativeRequestResize(
    JNIEnv * /*env*/, jclass /*clazz*/, jint termIndex, jint cols, jint rows)
{
    if (termIndex < 0 || termIndex >= hengband_android::ANDROID_TERM_COUNT) {
        return;
    }

    {
        std::lock_guard<std::mutex> lock(g_state.input_mutex);
        auto &req = g_state.resize_requests[termIndex];
        req.cols = static_cast<int>(cols);
        req.rows = static_cast<int>(rows);
        req.pending = true;
    }
    g_state.input_cv.notify_all();
}

JNIEXPORT void JNICALL Java_org_hengband_android_NativeBridge_nativeRequestShutdown(
    JNIEnv * /*env*/, jclass /*clazz*/)
{
    g_state.auto_combat_enabled.store(false);
    g_state.shutdown_requested.store(true);
    g_state.input_cv.notify_all();
}

JNIEXPORT void JNICALL Java_org_hengband_android_NativeBridge_nativeSetAutoCombat(
    JNIEnv * /*env*/, jclass /*clazz*/, jboolean jEnabled)
{
    const bool enable = (jEnabled == JNI_TRUE);
    if (!enable) {
        stop_auto_combat("オートモードを停止しました", false);
        return;
    }

    const auto state = static_cast<hengband_android::GameState>(g_state.game_state.load());
    if (state != hengband_android::GameState::RUNNING) {
        notify_auto_mode_changed(false, "ゲーム開始後に使用できます");
        return;
    }

    g_state.auto_task.store(static_cast<int>(hengband_android::AutoTask::NORMAL));
    g_state.auto_combat_reset_requested.store(true);
    g_state.auto_combat_enabled.store(true);
    g_state.input_cv.notify_all();
    notify_auto_mode_changed(true, "");
}

JNIEXPORT void JNICALL Java_org_hengband_android_NativeBridge_nativeStartAutoStairs(
    JNIEnv * /*env*/, jclass /*clazz*/, jboolean jGoUp)
{
    const auto state = static_cast<hengband_android::GameState>(g_state.game_state.load());
    if (state != hengband_android::GameState::RUNNING) {
        notify_auto_mode_changed(false, "ゲーム開始後に使用できます");
        return;
    }

    const bool go_up = (jGoUp == JNI_TRUE);
    g_state.auto_task.store(static_cast<int>(
        go_up ? hengband_android::AutoTask::STAIRS_UP : hengband_android::AutoTask::STAIRS_DOWN));
    g_state.auto_combat_reset_requested.store(true);
    g_state.auto_combat_enabled.store(true);
    g_state.input_cv.notify_all();
    notify_auto_mode_changed(true, go_up ? "上り階段へ移動します" : "下り階段へ移動します");
}

JNIEXPORT void JNICALL Java_org_hengband_android_NativeBridge_nativeStartAutoReturnToSurface(
    JNIEnv * /*env*/, jclass /*clazz*/)
{
    const auto state = static_cast<hengband_android::GameState>(g_state.game_state.load());
    if (state != hengband_android::GameState::RUNNING) {
        notify_auto_mode_changed(false, "ゲーム開始後に使用できます");
        return;
    }

    g_state.auto_task.store(static_cast<int>(hengband_android::AutoTask::RETURN_TO_SURFACE));
    g_state.auto_combat_reset_requested.store(true);
    g_state.auto_combat_enabled.store(true);
    g_state.input_cv.notify_all();
    notify_auto_mode_changed(true, "徒歩で地上へ帰還します（持ち物満杯OK）");
}

JNIEXPORT jboolean JNICALL Java_org_hengband_android_NativeBridge_nativeIsAutoCombatEnabled(
    JNIEnv * /*env*/, jclass /*clazz*/)
{
    return g_state.auto_combat_enabled.load() ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL Java_org_hengband_android_NativeBridge_nativeConfigureAutoCombat(
    JNIEnv *env, jclass /*clazz*/, jboolean jAutoExplore, jint style, jint hpThresholdPct, jint delayMs, jstring jRangedMacro)
{
    g_state.auto_explore_enabled.store(jAutoExplore == JNI_TRUE);
    g_state.auto_combat_style.store(std::clamp(static_cast<int>(style), 0, 2));
    g_state.auto_combat_hp_pct.store(std::clamp(static_cast<int>(hpThresholdPct), 10, 95));
    g_state.auto_combat_delay_ms.store(std::clamp(static_cast<int>(delayMs), 20, 1000));

    std::string macro_str;
    if (jRangedMacro != nullptr) {
        const char *utf = env->GetStringUTFChars(jRangedMacro, nullptr);
        if (utf != nullptr) {
            macro_str = utf;
            env->ReleaseStringUTFChars(jRangedMacro, utf);
        }
    }

    {
        std::lock_guard<std::mutex> lock(g_state.auto_config_mutex);
        g_state.auto_ranged_macro = std::move(macro_str);
    }
}

JNIEXPORT void JNICALL Java_org_hengband_android_NativeBridge_nativeSetAutoDestroyGoodEquip(
    JNIEnv * /*env*/, jclass /*clazz*/, jboolean jEnabled, jboolean jSweepNow)
{
    const bool enable = (jEnabled == JNI_TRUE);
    g_state.auto_destroy_good_equip.store(enable);
    if (enable) {
        if (jSweepNow == JNI_TRUE) {
            g_state.auto_destroy_sweep_mode.store(2);
        } else {
            int expected = 0;
            g_state.auto_destroy_sweep_mode.compare_exchange_strong(expected, 1);
        }
    } else {
        g_state.auto_destroy_sweep_mode.store(0);
    }
}

JNIEXPORT void JNICALL Java_org_hengband_android_NativeBridge_nativeSetAutoMultiplierMode(
    JNIEnv * /*env*/, jclass /*clazz*/, jint mode)
{
    g_state.auto_multiplier_mode.store(std::clamp(static_cast<int>(mode), 0, 2));
}

JNIEXPORT void JNICALL Java_org_hengband_android_NativeBridge_nativeSetAutoLootEnabled(
    JNIEnv * /*env*/, jclass /*clazz*/, jboolean jEnabled)
{
    g_state.auto_loot_enabled.store(jEnabled == JNI_TRUE);
}

JNIEXPORT void JNICALL Java_org_hengband_android_NativeBridge_nativeSetAutoSpeedMode(
    JNIEnv * /*env*/, jclass /*clazz*/, jint mode)
{
    g_state.auto_speed_mode.store(std::clamp(static_cast<int>(mode), 0, 4));
}

JNIEXPORT jint JNICALL Java_org_hengband_android_NativeBridge_nativeGetState(
    JNIEnv * /*env*/, jclass /*clazz*/)
{
    return static_cast<jint>(g_state.game_state.load());
}

JNIEXPORT jboolean JNICALL Java_org_hengband_android_NativeBridge_nativeGetTermInfo(
    JNIEnv *env, jclass /*clazz*/, jint termIndex, jintArray jOutInfo)
{
    if (termIndex < 0 || termIndex >= hengband_android::ANDROID_TERM_COUNT || jOutInfo == nullptr) {
        return JNI_FALSE;
    }

    if (env->GetArrayLength(jOutInfo) < 7) {
        return JNI_FALSE;
    }

    jint info[7]{};
    {
        std::lock_guard<std::mutex> lock(g_state.snapshot_mutex);
        const auto &snap = g_state.snapshots[termIndex];
        info[0] = static_cast<jint>(snap.cols);
        info[1] = static_cast<jint>(snap.rows);
        info[2] = static_cast<jint>(snap.cursor_x);
        info[3] = static_cast<jint>(snap.cursor_y);
        info[4] = snap.cursor_visible ? 1 : 0;
        info[5] = static_cast<jint>(snap.revision & 0xFFFFFFFFULL);
        info[6] = static_cast<jint>((snap.revision >> 32) & 0xFFFFFFFFULL);
    }

    env->SetIntArrayRegion(jOutInfo, 0, 7, info);
    return JNI_TRUE;
}

JNIEXPORT jboolean JNICALL Java_org_hengband_android_NativeBridge_nativeCopyTermBuffer(
    JNIEnv *env, jclass /*clazz*/, jint termIndex, jintArray jOutCells, jintArray jOutColors)
{
    if (termIndex < 0 || termIndex >= hengband_android::ANDROID_TERM_COUNT || jOutCells == nullptr || jOutColors == nullptr) {
        return JNI_FALSE;
    }

    std::lock_guard<std::mutex> lock(g_state.snapshot_mutex);
    const auto &snap = g_state.snapshots[termIndex];
    const jsize needed = static_cast<jsize>(snap.cells.size());
    if (needed <= 0) {
        return JNI_FALSE;
    }

    if (env->GetArrayLength(jOutCells) < needed || env->GetArrayLength(jOutColors) < needed) {
        return JNI_FALSE;
    }

    static_assert(sizeof(jint) == sizeof(int32_t));
    env->SetIntArrayRegion(jOutCells, 0, needed, reinterpret_cast<const jint *>(snap.cells.data()));
    env->SetIntArrayRegion(jOutColors, 0, needed, reinterpret_cast<const jint *>(snap.colors.data()));
    return JNI_TRUE;
}

} // extern "C"

namespace hengband_android {

bool is_android_auto_destroy_good_equip_enabled()
{
    return g_state.auto_destroy_good_equip.load();
}

bool consume_android_auto_destroy_sweep_request(bool in_dungeon)
{
    int mode = g_state.auto_destroy_sweep_mode.load();
    while (mode != 0) {
        if (mode == 1 && !in_dungeon) {
            return false;
        }
        if (g_state.auto_destroy_sweep_mode.compare_exchange_weak(mode, 0)) {
            return true;
        }
    }
    return false;
}

} // namespace hengband_android
