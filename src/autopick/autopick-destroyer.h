#pragma once

class ItemEntity;
class PlayerType;
void auto_destroy_item(PlayerType *player_ptr, ItemEntity *o_ptr, int autopick_idx);
#ifdef __ANDROID__
bool will_android_auto_destroy_item(PlayerType *player_ptr, ItemEntity *o_ptr, int autopick_idx);
#endif
