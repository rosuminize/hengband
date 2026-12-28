/*!
 * @brief 自動破壊の実行
 */

#include "autopick/autopick-destroyer.h"
#include "autopick/autopick-methods-table.h"
#include "autopick/autopick-util.h"
#include "core/disturbance.h"
#include "flavor/flavor-describer.h"
#include "game-option/auto-destruction-options.h"
#include "game-option/input-options.h"
#include "object-enchant/item-feeling.h"
#include "object-enchant/object-ego.h"
#include "object-hook/hook-expendable.h"
#include "object-hook/hook-weapon.h"
#include "object/object-mark-types.h"
#include "object/object-value.h"
#include "object/tval-types.h"
#include "perception/object-perception.h"
#include "player-base/player-class.h"
#include "player-base/player-race.h"
#include "player-info/race-types.h"
#include "sv-definition/sv-other-types.h"
#include "sv-definition/sv-wand-types.h"
#include "system/deferred-update-requests.h"
#include "system/item/item-entity.h"
#include "system/monrace/monrace-definition.h"
#include "system/player-type-definition.h"
#include "util/string-processor.h"
#include "view/display-messages.h"
#include <fmt/format.h>
#ifdef __ANDROID__
#include "main-android/main-android.h"
#endif

#ifdef __ANDROID__
namespace {

bool is_android_good_or_lower_equip(ItemEntity *o_ptr)
{
    if (o_ptr == nullptr || !o_ptr->is_valid()) {
        return false;
    }

    // 武器・防具のみ対象（矢弾・指輪・アミュレット・光源・消耗品等は対象外）
    if (!o_ptr->is_weapon() && !o_ptr->is_protector()) {
        return false;
    }

    // !k / !* の破壊防止銘があるアイテムは保護する
    if (o_ptr->inscription && (o_ptr->inscription->find("!k") != std::string::npos || o_ptr->inscription->find("!*") != std::string::npos)) {
        return false;
    }

    // レアベース装備（ドラゴン・スケールメイル、エルフのクローク、カオス・ブレード等）は保護する
    if (o_ptr->is_rare()) {
        return false;
    }

    if (!can_player_destroy_object(o_ptr)) {
        return false;
    }

    if (o_ptr->is_known()) {
        // 鑑定済み: アーティファクト・エゴ・鍛冶強化品以外の通常品（上質・並・呪い・壊れ）を破壊
        return o_ptr->is_nameless();
    }

    if (o_ptr->has_identification_flag(IdentificationFlag::SENSE)) {
        // 簡易鑑定済み: 上質・並・壊れている・呪われているを破壊（高級/特別/呪われていない等は保護）
        switch (o_ptr->feeling) {
        case FEEL_GOOD:
        case FEEL_AVERAGE:
        case FEEL_BROKEN:
        case FEEL_CURSED:
            return true;
        default:
            return false;
        }
    }

    return false;
}

} // namespace
#endif

/*!
 * @brief クラス依存のアイテム破壊を調べる
 * @param player_ptr プレイヤーへの参照ポインタ
 * @param o_ptr アイテムへの参照ポインタ
 * @return 特別なクラス、かつそのクラス特有のアイテムであればFALSE、それ以外はTRUE
 */
static bool is_leave_special_item(PlayerType *player_ptr, ItemEntity *o_ptr)
{
    if (!leave_special) {
        return true;
    }

    PlayerClass pc(player_ptr);
    const auto &bi_key = o_ptr->bi_key;
    const auto tval = bi_key.tval();
    if (PlayerRace(player_ptr).equals(PlayerRaceType::BALROG)) {
        if (o_ptr->is_corpse() && o_ptr->get_monrace().is_human()) {
            return false;
        }
    }
    if (pc.equals(PlayerClassType::ARCHER)) {
        if ((tval == ItemKindType::FLAVOR_SKELETON) || (bi_key == BaseitemKey(ItemKindType::MONSTER_REMAINS, SV_SKELETON))) {
            return false;
        }
    }
    if (pc.equals(PlayerClassType::NINJA)) {
        if (tval == ItemKindType::LITE && o_ptr->ego_idx == EgoType::LITE_DARKNESS && o_ptr->is_known()) {
            return false;
        }
    }
    if (pc.is_tamer()) {
        if (bi_key == BaseitemKey(ItemKindType::WAND, SV_WAND_HEAL_MONSTER) && o_ptr->is_aware()) {
            return false;
        }
    }

    return true;
}

/*!
 * @brief Automatically destroy items in this grid.
 */
static bool is_opt_confirm_destroy(PlayerType *player_ptr, ItemEntity *o_ptr)
{
    if (!destroy_items) {
        return false;
    }

    if (leave_worth) {
        if (o_ptr->calc_price() > 0) {
            return false;
        }
    }

    if (leave_equip) {
        if (o_ptr->is_weapon_armour_ammo()) {
            return false;
        }
    }

    const auto tval = o_ptr->bi_key.tval();
    if (leave_chest) {
        if ((tval == ItemKindType::CHEST) && o_ptr->pval) {
            return false;
        }
    }

    if (leave_wanted) {
        if (o_ptr->is_bounty()) {
            return false;
        }
    }

    if (leave_corpse) {
        if (tval == ItemKindType::MONSTER_REMAINS) {
            return false;
        }
    }

    if (leave_junk) {
        if (o_ptr->is_junk()) {
            return false;
        }
    }

    if (!is_leave_special_item(player_ptr, o_ptr)) {
        return false;
    }

    if (tval == ItemKindType::GOLD) {
        return false;
    }

#ifdef __ANDROID__
    if (o_ptr->inscription && (o_ptr->inscription->find("!k") != std::string::npos || o_ptr->inscription->find("!*") != std::string::npos)) {
        return false;
    }
#endif

    return true;
}

#ifdef __ANDROID__
bool will_android_auto_destroy_item(PlayerType *player_ptr, ItemEntity *o_ptr, int autopick_idx)
{
    bool destroy = false;
    if (is_opt_confirm_destroy(player_ptr, o_ptr)) {
        destroy = true;
    }

    if (autopick_idx >= 0 && !(autopick_list[autopick_idx].action.has(AutopickMethod::AUTODESTROY))) {
        destroy = false;
    }

    if (!always_pickup) {
        if (autopick_idx >= 0 && (autopick_list[autopick_idx].action.has(AutopickMethod::AUTODESTROY))) {
            destroy = true;
        }
    }

    if (!destroy && hengband_android::is_android_auto_destroy_good_equip_enabled() && is_android_good_or_lower_equip(o_ptr)) {
        if (autopick_idx < 0 || autopick_list[autopick_idx].action.has_none_of({ AutopickMethod::AUTOPICK, AutopickMethod::QUERY_AUTOPICK })) {
            destroy = true;
        }
    }

    return destroy;
}
#endif

void auto_destroy_item(PlayerType *player_ptr, ItemEntity *o_ptr, int autopick_idx)
{
#ifdef __ANDROID__
    const bool destroy = will_android_auto_destroy_item(player_ptr, o_ptr, autopick_idx);
#else
    bool destroy = false;
    if (is_opt_confirm_destroy(player_ptr, o_ptr)) {
        destroy = true;
    }

    if (autopick_idx >= 0 && !(autopick_list[autopick_idx].action.has(AutopickMethod::AUTODESTROY))) {
        destroy = false;
    }

    if (!always_pickup) {
        if (autopick_idx >= 0 && (autopick_list[autopick_idx].action.has(AutopickMethod::AUTODESTROY))) {
            destroy = true;
        }
    }
#endif

    if (!destroy) {
        return;
    }

    disturb(player_ptr, false, false);
    if (!can_player_destroy_object(o_ptr)) {
        const auto item_name = describe_flavor(player_ptr, *o_ptr, 0);
        msg_print(_("{}は破壊不能だ。", "You cannot auto-destroy {}."), item_name);
        return;
    }

    autopick_last_destroyed_object = o_ptr->clone();
    o_ptr->marked.set(OmType::AUTODESTROY);
    DeferredUpdateRequests::get_instance().set_flag(InventoryArrangementFlag::AUTO_DESTRUCTION);
}
