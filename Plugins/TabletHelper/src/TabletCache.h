#pragma once

// What was read from each tablet, kept while the tablet stays the same, and which
// tablets to read (again) in a pass. No host calls: the scan worker feeds it what the
// host lists and what a read returned, so the tests drive it alone.
//
// A kept reading belongs to one item in one place: the entity address, the inventory,
// the cell, the path and the names. The game reuses a freed item's memory at once (a
// tablet moved, rerolled or put into the bench frees its block, and the next one may
// get it), so an address its inventory stops listing is forgotten in that pass. The
// same address can still hold another tablet at the next pass, when both changes fall
// between two passes: only spending currency does that in one step, so a pass that
// finds less currency than the one before reads the tablets on screen again, the old
// reading staying in use until the new one is there. The host's listing names neither
// an item's rarity nor whether it is identified; an unidentified tablet is therefore
// read again from time to time.

#include "ShopInventories.h"
#include "TabletScanner.h"
#include "../../../POEFixer/plugin_sdk/PluginSDK.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace TabletHelper {

class TabletCache {
public:
    using Clock = std::chrono::steady_clock;

    // Modifier reads per pass: a full Tablet stash fills in within about a second.
    static constexpr size_t kReadsPerPass = 40;
    // Of those, repeated ones after currency was spent. Most rolling happens in the
    // backpack, with fewer tablets than this.
    static constexpr size_t kRefreshPerPass = 10;
    // The item may follow the spent currency a little later: read once more after this.
    static constexpr std::chrono::milliseconds kSettle{400};
    static constexpr std::chrono::milliseconds kUnidentifiedReread{1000};
    // A read that failed or came back incomplete is repeated after this long.
    static constexpr std::chrono::milliseconds kRetry{2000};
    // A tablet read this often without its uses is taken as it is (a vendor's gamble
    // stock has no modifiers to read).
    static constexpr int kIncompleteReads = 5;
    // A tablet in a window that is not open is forgotten after this long: long enough
    // to switch stash tabs and back without reading everything again.
    static constexpr std::chrono::milliseconds kForgetAfter{15000};
    static constexpr size_t kMaxTablets = 4000;

    struct Entry {
        uintptr_t address = 0;
        int inventoryId = 0;
        int slotX = 0;
        int slotY = 0;
        std::string path;
        std::string baseType;
        std::string uniqueName;
        std::shared_ptr<const ParsedTablet> parsed;  // never null; type only until read
        bool identified = true;                      // as of the last read
        int incomplete = 0;                          // reads in a row without the uses
        Clock::time_point readAt{};
        Clock::time_point nextRead{};
        Clock::time_point lastSeen{};
        uint64_t pass = 0;
    };

    void Clear() {
        m_entries.clear();
        m_drawn.clear();
        m_currency.clear();
        m_previousCurrency.clear();
        m_currencySpentAt = {};
    }
    size_t Size() const { return m_entries.size(); }

    void BeginPass(Clock::time_point now) {
        m_now = now;
        ++m_pass;
        m_drawn.clear();
        m_previousCurrency.swap(m_currency);
        m_currency.clear();
    }

    // An inventory drawn on screen, before its tablets.
    void Drawn(const PluginSDK::Inventory& inv) {
        m_drawn.push_back(inv.InventoryId);
        if (IsShopInventoryId(inv.InventoryId)) return;  // a vendor's stock is not the player's to spend
        long long& currency = m_currency[inv.InventoryId];
        for (const auto& item : inv.Items)
            if (item.IsCurrency) currency += (std::max)(item.StackCount, 1);
    }

    // A tablet with a place on screen: its entry, a new one when the listing shows
    // another item than the kept one; nullptr when this pass had the item already.
    // Valid until EndPass.
    Entry* OnScreen(int inventoryId, const PluginSDK::InventoryItem& item) {
        Entry& e = m_entries[item.Address];
        if (e.parsed && e.pass == m_pass && e.lastSeen == m_now) return nullptr;
        if (!e.parsed || !Same(e, inventoryId, item)) {
            e = Entry{};
            e.address = item.Address;
            e.inventoryId = inventoryId;
            e.slotX = item.SlotX;
            e.slotY = item.SlotY;
            e.path = item.Path;
            e.baseType = item.BaseTypeName;
            e.uniqueName = item.UniqueName;
            e.parsed = std::make_shared<const ParsedTablet>(ParseTypeOnly(item.Path, item.BaseTypeName));
        }
        e.lastSeen = m_now;
        e.pass = m_pass;
        return &e;
    }

    // A tablet the drawn inventory lists without a place on screen.
    void OffScreen(int inventoryId, const PluginSDK::InventoryItem& item) {
        const auto it = m_entries.find(item.Address);
        if (it != m_entries.end() && Same(it->second, inventoryId, item)) it->second.pass = m_pass;
    }

    // The tablets on screen whose modifiers are to be read now: the unread ones first,
    // then the readings that may be of the tablet's previous state.
    std::vector<Entry*> ReadsDue(const std::vector<Entry*>& onScreen) {
        NoteSpentCurrency();
        std::vector<Entry*> due, refresh;
        Entry* unidentified = nullptr;
        for (Entry* e : onScreen) {
            if (m_now < e->nextRead) continue;
            if (!e->parsed->modsRead) {
                if (due.size() < kReadsPerPass) due.push_back(e);
            } else if (ReadBeforeCurrencySettled(*e)) {
                refresh.push_back(e);
            } else if (!e->identified && m_now - e->readAt >= kUnidentifiedReread &&
                       (!unidentified || e->readAt < unidentified->readAt)) {
                unidentified = e;
            }
        }
        const size_t room = (std::min)(kRefreshPerPass, kReadsPerPass - due.size());
        const size_t count = (std::min)(room, refresh.size());
        std::partial_sort(refresh.begin(), refresh.begin() + static_cast<std::ptrdiff_t>(count), refresh.end(),
                          [](const Entry* a, const Entry* b) { return a->readAt < b->readAt; });
        due.insert(due.end(), refresh.begin(), refresh.begin() + static_cast<std::ptrdiff_t>(count));
        if (unidentified && due.size() < kReadsPerPass) due.push_back(unidentified);
        return due;
    }

    // Takes what a read returned. False: the read failed or is incomplete and is
    // repeated later; an earlier reading stays in use. The host answers "valid" also
    // when the game was updating the item and nothing could be read, but every tablet
    // has the implicit modifier that gives its uses.
    bool Store(Entry& e, const PluginSDK::ItemMods& mods) {
        if (!mods.Valid || mods.ImplicitMods.empty()) {
            if (mods.Valid) ++e.incomplete;
            if (e.parsed->modsRead || !mods.Valid || e.incomplete < kIncompleteReads) {
                e.nextRead = m_now + kRetry;
                return false;
            }
        }
        e.parsed = std::make_shared<const ParsedTablet>(ParseWithMods(e.path, e.baseType, mods));
        e.identified = mods.IsIdentified;
        e.incomplete = 0;
        e.readAt = m_now;
        e.nextRead = {};
        return true;
    }

    // Forgets what this pass did not list: at once in an inventory it saw drawn and in a
    // shop (its items are replaced while the window is closed), elsewhere after a while.
    void EndPass() {
        std::erase_if(m_entries, [&](const auto& kept) {
            const Entry& e = kept.second;
            if (e.pass == m_pass) return false;
            return IsShopInventoryId(e.inventoryId) || m_now - e.lastSeen > kForgetAfter ||
                   std::find(m_drawn.begin(), m_drawn.end(), e.inventoryId) != m_drawn.end();
        });
        if (m_entries.size() > kMaxTablets)
            std::erase_if(m_entries, [&](const auto& kept) { return kept.second.pass != m_pass; });
    }

private:
    static bool Same(const Entry& e, int inventoryId, const PluginSDK::InventoryItem& item) {
        return e.inventoryId == inventoryId && e.slotX == item.SlotX && e.slotY == item.SlotY && e.path == item.Path &&
               e.baseType == item.BaseTypeName && e.uniqueName == item.UniqueName;
    }

    // Less currency than in the pass before, counted over the inventories both saw
    // drawn (another stash tab is no change, and a stack moved between two of them
    // leaves the sum).
    void NoteSpentCurrency() {
        long long before = 0, after = 0;
        for (const auto& [id, count] : m_currency) {
            const auto it = m_previousCurrency.find(id);
            if (it == m_previousCurrency.end()) continue;
            before += it->second;
            after += count;
        }
        if (after < before) m_currencySpentAt = m_now;
    }
    bool ReadBeforeCurrencySettled(const Entry& e) const {
        if (m_currencySpentAt == Clock::time_point{}) return false;
        return e.readAt < m_currencySpentAt ||
               (e.readAt < m_currencySpentAt + kSettle && m_now >= m_currencySpentAt + kSettle);
    }

    std::unordered_map<uintptr_t, Entry> m_entries;
    std::vector<int> m_drawn;  // inventories drawn in this pass
    std::unordered_map<int, long long> m_currency, m_previousCurrency;
    Clock::time_point m_currencySpentAt{};
    Clock::time_point m_now{};
    uint64_t m_pass = 0;
};

}  // namespace TabletHelper
