#pragma once

// The filter rules between settings.json, the settings tab and the scan worker.
// The file and the tab hold a roll limit in the numbers the tooltip shows; the
// matcher compares the values the game stores. Pure functions, driven by the tests.

#include "TabletBonusCatalog.h"
#include "TabletRanges.h"
#include "TabletRules.h"

#include <algorithm>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace TabletHelper {

// The rules as the scan worker compares them: every roll limit in stored values.
inline std::vector<TabletHelperConfig::TypeConfig> WithStoredLimits(std::vector<TabletHelperConfig::TypeConfig> types,
                                                                    const TabletRanges& ranges) {
    for (auto& t : types)
        for (auto& [id, limit] : t.valueFilters)
            if (const ModRange* r = ranges.For(id)) limit = StoredLimit(limit, *r);
    return types;
}

// What DropUnusableRules took out of loaded rules.
struct DroppedRules {
    int bonuses = 0;  // ids the type's bonus list does not have
    int limits = 0;   // limits of such an id, or of a bonus with one fixed value
};

// Takes out of loaded rules what the settings tab cannot show and no tablet can
// meet: a bonus the type's list does not have (a hand-edited file, one written by
// another version) made its whole rule reject every tablet, and so does a limit on
// a bonus that no longer rolls. The ids that stay are spelled as the list has them.
inline DroppedRules DropUnusableRules(std::vector<TabletHelperConfig::TypeConfig>& types, const TabletRanges& ranges) {
    DroppedRules dropped;
    for (auto& t : types) {
        auto keepKnown = [&](std::vector<std::string>& ids) {
            std::vector<std::string> kept;
            int unknown = 0;
            for (const auto& id : ids) {
                const Bonus* b = FindBonus(t.key, id);
                if (!b) ++unknown;
                else if (std::find(kept.begin(), kept.end(), b->Id) == kept.end()) kept.push_back(b->Id);
            }
            ids = std::move(kept);
            return unknown;
        };
        dropped.bonuses += keepKnown(t.selectedBonusIds);
        keepKnown(t.requiredBonusIds);  // a subset of the selected ones, counted there

        std::unordered_map<std::string, TabletHelperConfig::ValueRange> limits;
        for (const auto& [id, limit] : t.valueFilters) {
            const Bonus* b = FindBonus(t.key, id);
            if (b && ranges.For(*b)) limits.try_emplace(b->Id, limit);
            else ++dropped.limits;
        }
        t.valueFilters = std::move(limits);
    }
    return dropped;
}

}  // namespace TabletHelper
