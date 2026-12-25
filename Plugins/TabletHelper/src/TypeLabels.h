#pragma once

// The names only Tablet Helper draws: the rule table's (the eight tablet types and
// "All types") and the three-letter labels of small cells.

#include "TabletTypes.h"

#include <string_view>

namespace TabletHelper {

// Key of a rule's name in the settings tab: the type's, or "All types".
inline const char* RuleNameKey(std::string_view key) {
    return key == TypeKeys::Global ? Key("type_name_global") : TypeNameKey(key);
}

// Key of the three-letter label used when the short name does not fit the cell;
// nullptr for a type without one (drawn as "?").
inline const char* TypeAbbreviationKey(std::string_view key) {
    if (key == TypeKeys::Irradiated) return Key("type_abbr_irradiated");
    if (key == TypeKeys::Breach)     return Key("type_abbr_breach");
    if (key == TypeKeys::Delirium)   return Key("type_abbr_delirium");
    if (key == TypeKeys::Expedition) return Key("type_abbr_expedition");
    if (key == TypeKeys::Abyss)      return Key("type_abbr_abyss");
    if (key == TypeKeys::Ritual)     return Key("type_abbr_ritual");
    if (key == TypeKeys::Overseer)   return Key("type_abbr_overseer");
    if (key == TypeKeys::Temple)     return Key("type_abbr_temple");
    return nullptr;
}

}  // namespace TabletHelper
