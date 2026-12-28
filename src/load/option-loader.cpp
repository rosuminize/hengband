#include "load/option-loader.h"
#include "cmd-io/cmd-gameoption.h"
#include "game-option/cheat-options.h"
#include "game-option/option-flags.h"
#include "game-option/special-options.h"
#include "load/angband-version-comparer.h"
#include "load/load-util.h"
#include "load/load-zangband.h"
#include "system/angband.h"
#include "util/bit-flags-calculator.h"
#include "world/world.h"
#ifdef __ANDROID__
#include "game-option/option-types-table.h"
#include "io/files-util.h"
#include <filesystem>
#include <fstream>
#include <string_view>
#endif

/*!
 * @brief ゲームオプションを読み込む / Read options (ignore most pre-2.8.0 options)
 * @details
 * Note that the normal options are now stored as a set of 256 bit flags,
 * plus a set of 256 bit masks to indicate which bit flags were defined
 * at the time the savefile was created.  This will allow new options
 * to be added, and old options to be removed, at any time, without
 * hurting old savefiles.
 *
 * The window options are stored in the same way, but note that each
 * window gets 32 options, and their order is fixed by certain defines.
 */
void rd_options()
{
    strip_bytes(16);

    if (loading_savefile_version_is_older_than(9)) {
        auto b = rd_byte();
        delay_factor = b * b * b;
    } else {
        delay_factor = rd_s32b();
    }

    hitpoint_warn = rd_byte();

    if (h_older_than(1, 7, 0, 0)) {
        mana_warn = 2;
    } else {
        mana_warn = rd_byte();
    }

    auto c = rd_u16b();

    if (c & 0x0002) {
        AngbandWorld::get_instance().wizard = true;
    }

    cheat_peek = any_bits(c, 0x0100);
    cheat_hear = any_bits(c, 0x0200);
    cheat_room = any_bits(c, 0x0400);
    cheat_xtra = any_bits(c, 0x0800);
    cheat_know = any_bits(c, 0x1000);
    cheat_live = any_bits(c, 0x2000);
    cheat_save = any_bits(c, 0x4000);
    cheat_diary_output = any_bits(c, 0x8000);
    cheat_turn = any_bits(c, 0x0080);
    cheat_sight = any_bits(c, 0x0040);
    cheat_immortal = any_bits(c, 0x0020);

    autosave_l = rd_bool();
    autosave_t = rd_bool();
    autosave_freq = rd_s16b();

    uint32_t flag[8]{};
    for (auto n = 0; n < MAX_WINDOW_ENTITIES; n++) {
        flag[n] = rd_u32b();
    }

    uint32_t mask[8]{};
    for (auto n = 0; n < MAX_WINDOW_ENTITIES; n++) {
        mask[n] = rd_u32b();
    }

    for (auto n = 0; n < MAX_WINDOW_ENTITIES; n++) {
        for (auto i = 0; i < 32; i++) {
            if (none_bits(mask[n], 1U << i) || none_bits(g_option_masks[n], 1U << i)) {
                continue;
            }

            auto &option_flag = g_option_flags[n];
            if (flag[n] & (1UL << i)) {
                option_flag |= (1UL << i);
            } else {
                option_flag &= ~(1UL << i);
            }
        }
    }

    if (h_older_than(0, 4, 5)) {
        load_zangband_options();
    }

#ifdef __ANDROID__
    {
        const auto save_name = savefile.empty() ? std::string("PLAYER") : savefile.filename().string();
        const auto marker_dir = ANGBAND_DIR / "save_backup" / save_name;
        const auto marker_path = marker_dir / ".migrated_android_opts_v5";
        std::error_code ec;
        if (!std::filesystem::exists(marker_path, ec)) {
            for (const auto &option : option_info) {
                const std::string_view name(option.text);
                if (name == "always_pickup" || name == "center_player" || name == "center_running") {
                    g_option_flags[option.flag_position] |= (1UL << option.offset);
                }
            }
            autosave_l = true;
            std::filesystem::create_directories(marker_dir, ec);
            std::ofstream ofs(marker_path, std::ios::trunc);
            if (ofs) {
                ofs << "1\n";
            }
        }

        const auto marker_v8 = marker_dir / ".migrated_android_opts_v8";
        if (!std::filesystem::exists(marker_v8, ec)) {
            for (const auto &option : option_info) {
                const std::string_view name(option.text);
                if (name == "destroy_feeling" || name == "destroy_identify") {
                    g_option_flags[option.flag_position] |= (1UL << option.offset);
                }
            }
            std::filesystem::create_directories(marker_dir, ec);
            std::ofstream ofs(marker_v8, std::ios::trunc);
            if (ofs) {
                ofs << "1\n";
            }
        }

        const auto marker_v10 = marker_dir / ".migrated_android_opts_v10";
        if (!std::filesystem::exists(marker_v10, ec)) {
            for (const auto &option : option_info) {
                const std::string_view name(option.text);
                if (name == "destroy_items") {
                    g_option_flags[option.flag_position] |= (1UL << option.offset);
                }
            }
            std::filesystem::create_directories(marker_dir, ec);
            std::ofstream ofs(marker_v10, std::ios::trunc);
            if (ofs) {
                ofs << "1\n";
            }
        }
    }
#endif

    extract_option_vars();

    decltype(g_window_flags) savefile_window_flags;
    for (auto &window_flag : savefile_window_flags) {
        rd_FlagGroup_bytes(window_flag, rd_byte, 4);
    }

    decltype(g_window_masks) savefile_window_masks;
    for (auto &window_mask : savefile_window_masks) {
        rd_FlagGroup_bytes(window_mask, rd_byte, 4);
    }

    for (auto n = 0; n < MAX_WINDOW_ENTITIES; n++) {
        const auto window_mask = g_window_masks[n] & savefile_window_masks[n];
        g_window_flags[n] = savefile_window_flags[n] & window_mask;
    }
}
