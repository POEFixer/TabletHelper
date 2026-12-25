#pragma once

// Match engine: given the filter rules and a parsed tablet, decide whether to
// highlight it, in which colour, and which of the selected bonuses it carries.
//
// A tablet is tested against two scopes: its own type's rule and the "All types"
// rule (ConfigAccepts, TabletMatch.h). The own type's colour wins when both accept.
// Unknown-type tablets are never highlighted.
//
// When reading modifiers is switched off, the uses-left and bonus filters are
// ignored and every enabled type is highlighted by type. When reading is on but
// this tablet's modifiers have not been read yet, a scope with filters waits
// (no highlight) instead of flashing a match that the read may withdraw.

#include "TabletMatch.h"

#include <string_view>
#include <utility>
#include <vector>

namespace TabletHelper {

// The part of the settings the scan worker needs, copied on every change.
struct FilterConfig {
    bool readMods = true;
    std::vector<TabletHelperConfig::TypeConfig> types;  // the active profile

    const TabletHelperConfig::TypeConfig* Find(std::string_view key) const {
        for (const auto& t : types)
            if (t.key == key) return &t;
        return nullptr;
    }
};

struct Evaluation {
    bool matched = false;
    float color[4] = {1.f, 1.f, 1.f, 1.f};    // the winning scope's colour
    const char* typeKey = TypeKeys::Unknown;  // static string
    int usesLeft = -1;                        // -1 = not read
    std::vector<const Bonus*> bonuses;        // matched selected bonuses, required ones first

    bool operator==(const Evaluation&) const = default;
};

inline const char* StaticTypeKey(std::string_view key) {
    for (const char* k : kRealTypeKeys)
        if (key == k) return k;
    return TypeKeys::Unknown;
}

inline Evaluation EvaluateTablet(const FilterConfig& f, const ParsedTablet& t) {
    Evaluation e;
    e.typeKey = StaticTypeKey(t.typeKey);
    if (!IsRealType(t.typeKey)) return e;
    // The badge needs reading too: a tablet read before it was switched off shows none.
    e.usesLeft = (f.readMods && t.modsRead) ? t.usesLeft : -1;

    const auto* own = f.Find(t.typeKey);
    const auto* glob = f.Find(TypeKeys::Global);
    std::vector<const Bonus*> ownMatched, globMatched;
    const bool ownOk = own && own->enabled && ConfigAccepts(*own, t, f.readMods, t.typeKey, &ownMatched);
    const bool globOk = !ownOk && glob && glob->enabled &&
                        ConfigAccepts(*glob, t, f.readMods, TypeKeys::Global, &globMatched);
    if (!ownOk && !globOk) return e;

    e.matched = true;
    const float* src = ownOk ? own->color : glob->color;
    for (int i = 0; i < 4; ++i) e.color[i] = src[i];
    e.bonuses = ownOk ? std::move(ownMatched) : std::move(globMatched);
    return e;
}

}  // namespace TabletHelper
