#pragma once

// Per-mod roll ranges: the bounds of the min/max value fields of the bonus filter
// and how a limit typed there compares with the value the game stores.
//
// The ranges are compiled in (TabletRanges.generated.h, from the game's own data),
// so the plugin needs no data file. An optional config/tablet_mod_ranges.json next
// to the DLL overrides single entries after a patch, in the numbers the tooltip
// shows. It needs "version": 2: the file upstream releases shipped has none, holds
// the ranges of an old patch and is not used.
//
// Keyed by normalised mod id. Only a mod that rolls has an entry.

#include "TabletBonusCatalog.h"
#include "TabletRanges.generated.h"
#include "TabletRules.h"
#include "TabletTypes.h"
#include "../lib/nlohmann/json.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <unordered_map>
#include <utility>

namespace TabletHelper {

struct ModRange {
    int min = 0;  // as the tooltip shows it
    int max = 0;
    RangeUnit unit = RangeUnit::Flat;
    bool negated = false;  // stored with the other sign ("20% reduced" is -20)
    int divisor = 1;       // stored this many times larger
};

inline ModRange ShownRange(const RangeSeed& s) {
    ModRange r{s.min, s.max, s.unit, s.negated, s.divisor};
    if (s.negated) {
        r.min = -s.max;
        r.max = -s.min;
    }
    r.min /= s.divisor;
    r.max /= s.divisor;
    return r;
}

// A limit in shown numbers as the matcher compares it, in stored ones. 0 stays "no
// limit"; a turned-over sign swaps the ends.
inline TabletHelperConfig::ValueRange StoredLimit(const TabletHelperConfig::ValueRange& shown, const ModRange& r) {
    if (r.negated) return {-shown.max * r.divisor, -shown.min * r.divisor};
    return {shown.min * r.divisor, shown.max * r.divisor};
}

// What the value fields accept: 0 (no limit) always, and up to four times the known
// roll on each side it has, as a patch may raise the rolls.
inline TabletHelperConfig::ValueRange FieldBounds(const ModRange& r) {
    return {r.min < 0 ? r.min * 4 : 0, (std::max)(r.max, 1) * 4};
}

class TabletRanges {
public:
    static constexpr int kOverrideVersion = 2;

    // Built-in table, then the optional override file. Never throws. Returns a
    // one-line English summary for the log (the Diagnostics card words the counts
    // in the program language).
    std::string Load(const std::filesystem::path& pluginDir) {
        m_ranges.clear();
        m_overrides = 0;
        for (const auto& s : kRangeSeeds) m_ranges[NormalizeIdentifier(s.id)] = ShownRange(s);
        std::string summary = "Tablet Helper: " + std::to_string(BuiltInCount()) + " built-in mod ranges";
        const std::string note = LoadOverrides(pluginDir / "config" / "tablet_mod_ranges.json");
        return summary + (note.empty() ? "." : note);
    }

    std::size_t BuiltInCount() const { return kRangeSeeds.size(); }
    int OverrideCount() const { return m_overrides; }

    // The range of a bonus, nullptr when it does not roll.
    const ModRange* For(const Bonus& b) const { return Find(b.NormId, b.NormIdStripped); }
    const ModRange* For(const std::string& id) const {
        const std::string n = NormalizeIdentifier(id);
        return Find(n, StripTrailingDigits(n));
    }

private:
    const ModRange* Find(const std::string& normId, const std::string& stripped) const {
        auto it = m_ranges.find(normId);
        if (it == m_ranges.end()) it = m_ranges.find(stripped);
        return it == m_ranges.end() ? nullptr : &it->second;
    }

    // Returns what the log line says about the file, "" when there is none.
    std::string LoadOverrides(const std::filesystem::path& path) {
        std::error_code ec;
        if (!std::filesystem::is_regular_file(path, ec)) return {};
        try {
            std::ifstream in(path, std::ios::binary);
            const nlohmann::json j = nlohmann::json::parse(in, nullptr, /*allow_exceptions=*/false);
            if (!j.is_object() || !j.contains("mods") || !j["mods"].is_array())
                return "; config/tablet_mod_ranges.json could not be read and is not used.";
            if (!j.contains("version") || j["version"] != kOverrideVersion)
                return "; config/tablet_mod_ranges.json is from an older version of the plugin and is not used.";
            // The same id may appear twice: the entries are merged into the widest
            // range, so a value field never refuses a roll the game can produce.
            std::unordered_map<std::string, ModRange> fileRanges;
            for (const auto& e : j["mods"]) {
                if (!e.is_object() || !e.contains("id") || !e["id"].is_string()) continue;
                const std::string id = NormalizeIdentifier(e["id"].get<std::string>());
                if (id.empty()) continue;
                // How the game stores the value stays as built in: the file only knows
                // what the tooltip shows.
                const ModRange* known = For(id);
                ModRange r = known ? *known : ModRange{};
                r.min = Bounded(e, "min");
                r.max = Bounded(e, "max");
                if (r.max < r.min) std::swap(r.min, r.max);
                if (e.contains("unit") && e["unit"].is_string()) {
                    const std::string unit = e["unit"].get<std::string>();
                    r.unit = unit == "percent" ? RangeUnit::Percent : unit == "seconds" ? RangeUnit::Seconds : RangeUnit::Flat;
                }
                const auto [it, added] = fileRanges.emplace(id, r);
                if (added) continue;
                it->second.min = (std::min)(it->second.min, r.min);
                it->second.max = (std::max)(it->second.max, r.max);
            }
            for (const auto& [id, r] : fileRanges) {
                if (r.min == r.max) m_ranges.erase(id);  // a fixed value has nothing to limit
                else m_ranges[id] = r;
            }
            m_overrides = static_cast<int>(fileRanges.size());
            return ", " + std::to_string(m_overrides) + " overridden by config/tablet_mod_ranges.json.";
        } catch (...) {
            return "; config/tablet_mod_ranges.json could not be read and is not used.";
        }
    }

    static int Bounded(const nlohmann::json& e, const char* key) {
        return TabletHelperConfig::detail::ReadInt(e, key, 0, -TabletHelperConfig::kValueFieldLimit,
                                                   TabletHelperConfig::kValueFieldLimit);
    }

    std::unordered_map<std::string, ModRange> m_ranges;
    int m_overrides = 0;
};

}  // namespace TabletHelper
