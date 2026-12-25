#pragma once

// The shop windows. The host reads the open tab of a "Buy or Sell" window and the tabs
// of the player's own merchant (Manage Shop) only for a plugin that asks for them by
// id, and never lists them with the other inventories, because a click there buys or
// unlists an item. This plugin only draws. Pure functions, driven by the tests.

#include "../../../POEFixer/plugin_sdk/PluginSDK.h"

#include <string_view>

namespace TabletHelper {

inline bool IsShopInventoryId(int id) {
    return id == PSDK_INVENTORY_ID_NPC_SHOP || PluginSDK::IsMerchantTabInventoryId(id);
}

// Ask again this often: the host keeps reading a shop for 5 s after the last request.
inline constexpr long long kShopRequestMs = 1000;
inline constexpr long long kShopInterestMs = 5000;

// A stash tab, by the host's name for it: the player's own tabs have no name of their
// own ("Inventory_<id>"), the guild's is "GuildStash1".
inline bool IsStashInventoryName(std::string_view name) {
    return name.starts_with("Inventory_") || name.starts_with("GuildStash");
}

struct ShopRequest {
    bool npcShop = false;
    bool merchantTabs = false;
};

// Which shops to ask the host for now. A shop window opens the backpack beside it, so
// nothing is asked while no item window is open. While someone asks, the host reads
// every merchant tab the player has shown again at each scan, whether it is on screen
// or not, so those are asked for only where the merchant stands (the hideout) and not
// while the stash takes the shop's place on the screen.
inline ShopRequest ShopsToAsk(bool itemWindowOpen, bool stashOpen, bool townOrHideout, long long msSinceLastRequest) {
    if (!itemWindowOpen || msSinceLastRequest < kShopRequestMs) return {};
    return {true, townOrHideout && !stashOpen};
}

}  // namespace TabletHelper
