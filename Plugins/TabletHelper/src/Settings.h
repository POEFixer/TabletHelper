#pragma once

// Tablet Helper settings: plugin-owned JSON at <plugin>/config/settings.json, the
// same file and keys upstream releases wrote, so existing setups load unchanged.
//
// Load never throws and every key is read on its own with a type check: one
// damaged value keeps its default instead of aborting the rest of the file.
// Save writes a temporary file and swaps it in, so a crash mid-write cannot leave
// a truncated settings file.
//
// Model: display options shared by every profile, plus named filter profiles,
// each holding one block per tablet type and the cross-type "All types" block.

#include "common/FileUtil.h"
#include "TabletRules.h"
#include "../lib/nlohmann/json.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <string>
#include <vector>

namespace TabletHelperConfig {

// Control bounds: the single source shared by the settings tab and Load (the rules'
// own bounds are in TabletRules.h).
inline constexpr int   kBorderThicknessMin = 1;
inline constexpr int   kBorderThicknessMax = 8;
inline constexpr float kLabelScaleMin      = 0.5f;
inline constexpr float kLabelScaleMax      = 2.0f;
inline constexpr int   kLabelBgAlphaMin    = 0;
inline constexpr int   kLabelBgAlphaMax    = 255;
inline constexpr int   kScanIntervalMinMs  = 50;
inline constexpr int   kScanIntervalMaxMs  = 1000;

enum class HighlightMode { Border = 0, Cross = 1, Star = 2 };
enum class LabelTextMode { White = 0, TypeColor = 1 };

namespace detail {

inline float ReadFloat(const nlohmann::json& j, const char* key, float fallback, float lo, float hi) {
    const auto it = j.find(key);
    if (it == j.end() || !it->is_number()) return fallback;
    const double v = it->get<double>();
    if (!std::isfinite(v)) return fallback;
    return std::clamp(static_cast<float>(std::clamp(v, -1.0e9, 1.0e9)), lo, hi);
}
}  // namespace detail

inline constexpr int         kMaxProfiles       = 32;
inline constexpr std::size_t kMaxProfileNameLen = 63;

// One complete set of per-type rules; a player can keep one per strategy.
struct Profile {
    std::string name = "Default";
    std::vector<TypeConfig> types = DefaultTypes();

    bool operator==(const Profile&) const = default;
};

// Cuts a UTF-8 string to at most maxBytes without splitting a character.
inline std::string TruncateUtf8(std::string s, std::size_t maxBytes) {
    if (s.size() <= maxBytes) return s;
    std::size_t n = maxBytes;
    while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) --n;
    s.resize(n);
    return s;
}

struct Settings {
    bool  showLabel = true;
    bool  showUsesLeft = false;
    bool  showMatchedBonuses = false;
    HighlightMode highlightMode = HighlightMode::Border;
    LabelTextMode labelTextMode = LabelTextMode::TypeColor;
    bool  labelBackground = true;
    bool  labelOutline = true;
    int   labelBackgroundAlpha = 170;
    int   borderThickness = 3;
    float labelScale = 1.0f;
    int   scanIntervalMs = 150;
    // Reads each tablet's modifiers (uses left, bonuses). Off = highlight by type
    // only; the uses-left and bonus filters are then ignored.
    bool  readMods = true;

    // Never empty (defaults and Load guarantee one profile).
    std::vector<Profile> profiles = {Profile{}};
    int activeProfile = 0;

    std::vector<TypeConfig>& ActiveTypes() {
        if (profiles.empty()) profiles.push_back(Profile{});
        if (activeProfile < 0 || activeProfile >= static_cast<int>(profiles.size())) activeProfile = 0;
        return profiles[static_cast<size_t>(activeProfile)].types;
    }
    const std::vector<TypeConfig>& ActiveTypes() const {
        static const std::vector<TypeConfig> kDefaults = DefaultTypes();
        if (profiles.empty()) return kDefaults;
        const int idx = (activeProfile >= 0 && activeProfile < static_cast<int>(profiles.size())) ? activeProfile : 0;
        return profiles[static_cast<size_t>(idx)].types;
    }

    // A profile name not used yet: base, "base 2", "base 3", ...
    std::string UniqueProfileName(const std::string& base) const {
        auto taken = [&](const std::string& n) {
            for (const auto& p : profiles)
                if (p.name == n) return true;
            return false;
        };
        const std::string root = TruncateUtf8(base.empty() ? std::string("Profile") : base, kMaxProfileNameLen - 4);
        if (!taken(root)) return root;
        for (int i = 2; i < 1000; ++i) {
            std::string n = root + " " + std::to_string(i);
            if (!taken(n)) return n;
        }
        return root;
    }

    static std::filesystem::path SettingsPath(const std::filesystem::path& pluginDir) {
        return pluginDir / "config" / "settings.json";
    }

    // The defaults stay when the file is missing, cannot be read or is not a JSON
    // object; the last is copied to settings.json.corrupt at once.
    PfIo::LoadStatus Load(const std::filesystem::path& pluginDir) {
        const auto path = SettingsPath(pluginDir);
        try {
            std::string text;
            const PfIo::ReadStatus read = PfIo::ReadTextFileChecked(path, text);
            if (read == PfIo::ReadStatus::Missing) return PfIo::LoadStatus::Missing;
            if (read == PfIo::ReadStatus::Unreadable) return PfIo::LoadStatus::Unreadable;
            const nlohmann::json j = nlohmann::json::parse(text, nullptr, /*allow_exceptions=*/false);
            if (!j.is_object()) {
                PfIo::KeepCopy(path, L".corrupt");
                return PfIo::LoadStatus::Corrupt;
            }

            // "enabled" / "overlay_enabled" of upstream files double the host's own
            // Enabled switch: ignored.
            showLabel = detail::ReadBool(j, "show_label", showLabel);
            showUsesLeft = detail::ReadBool(j, "show_uses_left", showUsesLeft);
            showMatchedBonuses = detail::ReadBool(j, "show_matched_bonuses", showMatchedBonuses);
            labelBackground = detail::ReadBool(j, "label_background", labelBackground);
            labelOutline = detail::ReadBool(j, "label_outline", labelOutline);
            readMods = detail::ReadBool(j, "read_mods", readMods);
            labelBackgroundAlpha = detail::ReadInt(j, "label_background_alpha", labelBackgroundAlpha,
                                                   kLabelBgAlphaMin, kLabelBgAlphaMax);
            borderThickness = detail::ReadInt(j, "border_thickness", borderThickness,
                                              kBorderThicknessMin, kBorderThicknessMax);
            labelScale = detail::ReadFloat(j, "label_scale", labelScale, kLabelScaleMin, kLabelScaleMax);
            scanIntervalMs = detail::ReadInt(j, "scan_interval_ms", scanIntervalMs,
                                             kScanIntervalMinMs, kScanIntervalMaxMs);
            highlightMode = static_cast<HighlightMode>(
                detail::ReadInt(j, "highlight_mode", static_cast<int>(highlightMode), 0, 2));
            labelTextMode = static_cast<LabelTextMode>(
                detail::ReadInt(j, "label_text_mode", static_cast<int>(labelTextMode), 0, 1));

            // Profiles: [{name, types:[...]}], each type list rebuilt from
            // DefaultTypes() and overlaid by key. A v1.0 file has a root-level
            // "types" array instead: it becomes the single "Default" profile.
            std::vector<Profile> loaded;
            if (const auto pit = j.find("profiles"); pit != j.end() && pit->is_array()) {
                for (const auto& pj : *pit) {
                    if (!pj.is_object()) continue;
                    Profile p;
                    if (const auto n = pj.find("name"); n != pj.end() && n->is_string()) {
                        std::string name = TruncateUtf8(n->get<std::string>(), kMaxProfileNameLen);
                        if (!name.empty()) p.name = std::move(name);
                    }
                    if (const auto t = pj.find("types"); t != pj.end()) ApplyTypeOverrides(p.types, *t);
                    loaded.push_back(std::move(p));
                    if (static_cast<int>(loaded.size()) >= kMaxProfiles) break;
                }
            } else if (const auto t = j.find("types"); t != j.end()) {
                Profile p;
                ApplyTypeOverrides(p.types, *t);
                loaded.push_back(std::move(p));
            }
            if (loaded.empty()) loaded.push_back(Profile{});
            profiles = std::move(loaded);
            activeProfile = detail::ReadInt(j, "active_profile", 0, 0, static_cast<int>(profiles.size()) - 1);
            return PfIo::LoadStatus::Loaded;
        } catch (...) {
            // Unexpected content: keep what was read so far, never propagate.
            if (profiles.empty()) profiles.push_back(Profile{});
            PfIo::KeepCopy(path, L".corrupt");
            return PfIo::LoadStatus::Corrupt;
        }
    }

    bool Save(const std::filesystem::path& pluginDir) const {
        try {
            if (pluginDir.empty()) return false;
            nlohmann::json j;
            j["show_label"] = showLabel;
            j["show_uses_left"] = showUsesLeft;
            j["show_matched_bonuses"] = showMatchedBonuses;
            j["label_background"] = labelBackground;
            j["label_outline"] = labelOutline;
            j["read_mods"] = readMods;
            j["label_background_alpha"] = labelBackgroundAlpha;
            j["border_thickness"] = borderThickness;
            j["label_scale"] = labelScale;
            j["scan_interval_ms"] = scanIntervalMs;
            j["highlight_mode"] = static_cast<int>(highlightMode);
            j["label_text_mode"] = static_cast<int>(labelTextMode);

            nlohmann::json parr = nlohmann::json::array();
            for (const auto& p : profiles) {
                nlohmann::json pj;
                pj["name"] = p.name;
                pj["types"] = SerializeTypes(p.types);
                parr.push_back(std::move(pj));
            }
            j["profiles"] = std::move(parr);
            j["active_profile"] = activeProfile;

            return PfIo::WriteTextFileAtomic(SettingsPath(pluginDir),
                                             j.dump(2, ' ', false, nlohmann::json::error_handler_t::replace));
        } catch (...) {
            return false;  // disk or serialisation failure must not cross the C ABI
        }
    }
};

}  // namespace TabletHelperConfig
