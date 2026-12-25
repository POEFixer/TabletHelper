// Tablet Helper - POEFixer plugin (SDK v6).
// Originally created by Omer Faruk ARPA (GPL-3.0); maintained by POEFixer.

#include "TabletHelperPlugin.h"   // PluginSDK.h
#include "lang_en.generated.h"    // the embedded English: once per DLL, after PluginSDK.h

#include "../../../POEFixer/imgui/imgui.h"

#include <algorithm>
#include <cstring>
#include <iterator>

// Plugin info: the host checks it before CreatePlugin; the publish tool reads it.
POEFIXER_PLUGIN_INFO(
    "TabletHelper",
    "Tablet Helper",
    "1.5.0",
    "Omer Faruk ARPA, POEFixer",
    "Highlights Precursor Tablets in your inventory, stash, guild stash and merchant windows, coloured by type and filtered by bonuses, roll values and uses left.")

namespace TabletHelper {
const char* EnglishText(const char* key) {
    if (!key) return "";
    // kPluginLangEn is sorted by key (tools/plugin_i18n/gen.py).
    const auto* begin = std::begin(kPluginLangEn);
    const auto* end = std::end(kPluginLangEn);
    const auto* it = std::lower_bound(begin, end, key, [](const PluginSDK::I18n::Entry& e, const char* k) {
        return std::strcmp(e.key, k) < 0;
    });
    return (it != end && std::strcmp(it->key, key) == 0) ? it->text : key;
}
} // namespace TabletHelper

TabletHelperPlugin::~TabletHelperPlugin() {
    // The host normally calls OnDisable first; this covers an unload without it.
    if (m_worker) m_worker->Stop();
}

void TabletHelperPlugin::OnEnable(bool /*isGameAttached*/) {
    if (!HostCompatible()) {
        ctx()->Log.Error("Tablet Helper: this POEFixer version is not compatible with the plugin; it stays inactive.");
        return;
    }
    if (ctx()->ImGuiContext) ImGui::SetCurrentContext(static_cast<ImGuiContext*>(ctx()->ImGuiContext));

    ctx()->Log.Info(m_ranges.Load(DirectoryPath()).c_str());
    // An edit no write has taken yet is newer than the file.
    SaveIfDue(true);
    if (!m_saveDirty) LoadSettings();

    if (!m_worker) m_worker = std::make_unique<TabletHelper::TabletWorker>(ctx());
    PushFilter();
    m_worker->Start();
    m_renderer.Reset();
    m_running = true;
}

void TabletHelperPlugin::OnDisable() {
    m_running = false;
    if (m_worker) m_worker->Stop();
    m_renderer.Reset();
    SaveIfDue(true);
}

void TabletHelperPlugin::SaveSettings() { SaveIfDue(true); }

void TabletHelperPlugin::LoadSettings() {
    TabletHelperConfig::Settings loaded;
    const PfIo::LoadStatus status = loaded.Load(DirectoryPath());
    const bool retried = m_saveGuard.ShouldRetryLoad();
    // Enabled again: the settings in memory are the file's last good state.
    if (m_loaded && !m_saveGuard.Holding() && status != PfIo::LoadStatus::Loaded) return;
    if (status == PfIo::LoadStatus::Unreadable) {
        m_nextLoadTry = Clock::now() + std::chrono::seconds(1);
        if (m_loaded) return;  // still locked, the defaults stay in use
        ctx()->Log.Warn("Tablet Helper: config/settings.json exists but could not be opened (another program may hold it). "
                        "The defaults are used and the file is left as it is; it is read again every second.");
    } else if (status == PfIo::LoadStatus::Corrupt) {
        ctx()->Log.Warn("Tablet Helper: config/settings.json is not valid JSON; the defaults are used. A copy was kept as "
                        "settings.json.corrupt, and nothing is saved until a setting is changed.");
    } else if (retried) {
        ctx()->Log.Info("Tablet Helper: config/settings.json could be read now; its settings are in use.");
    }
    m_settings = std::move(loaded);
    m_saveGuard.OnLoad(status);
    m_loaded = true;
    m_filterDirty = true;
    CleanLoadedRules();
}

void TabletHelperPlugin::PumpSettingsFile() {
    if (m_saveGuard.ShouldRetryLoad() && Clock::now() >= m_nextLoadTry) LoadSettings();
    SaveIfDue(false);
}

void TabletHelperPlugin::MarkChanged() {
    m_saveGuard.OnUserChange();
    m_filterDirty = true;
    m_saveDirty = true;
    m_saveDue = Clock::now() + std::chrono::seconds(1);
}

void TabletHelperPlugin::CleanLoadedRules() {
    TabletHelper::DroppedRules dropped;
    for (auto& profile : m_settings.profiles) {
        const auto d = TabletHelper::DropUnusableRules(profile.types, m_ranges);
        dropped.bonuses += d.bonuses;
        dropped.limits += d.limits;
    }
    if (dropped.bonuses == 0 && dropped.limits == 0) return;
    ctx()->Log.Info(("Tablet Helper: removed " + std::to_string(dropped.bonuses) + " unknown bonuses and " +
                     std::to_string(dropped.limits) + " roll limits without a range from the saved rules.").c_str());
    MarkChanged();
}

void TabletHelperPlugin::PushFilter() {
    m_filterDirty = false;
    if (!m_worker) return;
    auto f = std::make_shared<TabletHelper::FilterConfig>();
    f->readMods = m_settings.readMods;
    f->types = TabletHelper::WithStoredLimits(m_settings.ActiveTypes(), m_ranges);
    m_worker->SetFilter(std::move(f), m_settings.scanIntervalMs);
}

void TabletHelperPlugin::SaveIfDue(bool force) {
    if (!m_loaded || !m_saveDirty) return;
    if (!force && Clock::now() < m_saveDue) return;
    const auto dir = DirectoryPath();
    if (m_saveGuard.PrepareWrite(TabletHelperConfig::Settings::SettingsPath(dir)) && m_settings.Save(dir)) {
        m_saveDirty = false;
        m_saveFailing = false;
        return;
    }
    // The edit stays due: tried again here, at the host's autosave and at disable or exit.
    m_saveDue = Clock::now() + std::chrono::seconds(5);
    if (!m_saveFailing)
        ctx()->Log.Warn("Tablet Helper: could not write config/settings.json (another program may hold it, or the folder is "
                        "write-protected); it is tried again every few seconds.");
    m_saveFailing = true;
}

void TabletHelperPlugin::DrawUI() {
    if (!m_running || !m_worker || !ctx()->ImGuiContext) return;
    ImGui::SetCurrentContext(static_cast<ImGuiContext*>(ctx()->ImGuiContext));
    PumpSettingsFile();
    if (m_filterDirty) PushFilter();

    // Cheap host scalars only; the worker does the reading.
    const bool active = ctx()->Game.IsInGame() && ctx()->Game.IsForeground();
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    const uint64_t area = ctx()->Game.GetAreaChangeCounter();
    m_worker->Heartbeat(active, display.x, display.y, area);
    if (!active) return;

    const auto frame = m_worker->Latest();
    if (!frame || frame->areaCounter != area || frame->items.empty()) return;
    // Over the game normally; behind the POEFixer window while it is open, so the
    // highlights never cover the menu.
    ImDrawList* dl = ctx()->Game.IsMenuVisible() ? ImGui::GetBackgroundDrawList() : ImGui::GetForegroundDrawList();
    m_renderer.Draw(dl, frame, m_settings);
}

extern "C" PLUGIN_API PluginSDK::Plugin* CreatePlugin() { return new TabletHelperPlugin(); }
extern "C" PLUGIN_API void DestroyPlugin(PluginSDK::Plugin* p) { delete p; }
