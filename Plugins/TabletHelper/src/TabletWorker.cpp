#include "TabletWorker.h"

#include <algorithm>
#include <unordered_set>
#include <utility>

namespace TabletHelper {

namespace {

// Read the host's scan this long after requesting it (one host worker cycle; at most half
// the scan interval): reading in the same tick returns the PREVIOUS scan.
constexpr int kReadDelayMs = 60;
// Scan cadence floor while no inventory or stash grid is drawn: enough to notice
// a panel opening, without asking the host for a full scan every 150 ms in maps.
constexpr int kIdleIntervalMs = 300;
// Without a DrawUI heartbeat for this long the worker stops scanning.
constexpr int64_t kHeartbeatTimeoutMs = 400;

int64_t SteadyMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

long long MsSince(std::chrono::steady_clock::time_point now, std::chrono::steady_clock::time_point then) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(now - then).count();
}

// An inventory on screen right now: a special tab or a shop, whose items carry their own
// rectangles, or a uniform grid the host measured.
bool OnScreen(const PluginSDK::Inventory& inv, float displayW, float displayH) {
    return HasItemRects(inv) || GridDrawn(inv, displayW, displayH);
}

}  // namespace

void TabletWorker::Start() {
    if (m_thread.joinable()) return;
    {
        std::lock_guard<std::mutex> lk(m_wakeMutex);
        m_stop = false;
    }
    ResetState();
    m_thread = std::thread(&TabletWorker::Loop, this);
}

void TabletWorker::Stop() {
    {
        std::lock_guard<std::mutex> lk(m_wakeMutex);
        m_stop = true;
    }
    m_wakeCv.notify_all();
    if (m_thread.joinable()) m_thread.join();
    ResetState();
}

void TabletWorker::ResetState() {
    m_cache.Clear();
    m_visible.clear();
    m_cacheArea = 0;
    m_areaUnconfirmed = false;
    m_evaluatedRev = ~0ull;
    m_requestPending = false;
    m_itemWindowOpen = false;
    m_stashOpen = false;
    m_publishedEmpty = true;
    std::lock_guard<std::mutex> lk(m_outMutex);
    m_frame.reset();
    m_stats = WorkerStats{};
}

void TabletWorker::SetFilter(std::shared_ptr<const FilterConfig> filter, int scanIntervalMs) {
    {
        std::lock_guard<std::mutex> lk(m_inMutex);
        m_filter = std::move(filter);
        ++m_filterRev;
    }
    m_scanIntervalMs.store(scanIntervalMs, std::memory_order_relaxed);
    m_wakeCv.notify_all();
}

void TabletWorker::Heartbeat(bool active, float displayW, float displayH, uint64_t areaCounter) {
    m_displayW.store(displayW, std::memory_order_relaxed);
    m_displayH.store(displayH, std::memory_order_relaxed);
    m_area.store(areaCounter, std::memory_order_relaxed);
    m_lastBeatMs.store(SteadyMs(), std::memory_order_relaxed);
    m_active.store(active, std::memory_order_release);
}

std::shared_ptr<const Frame> TabletWorker::Latest() const {
    std::lock_guard<std::mutex> lk(m_outMutex);
    return m_frame;
}

WorkerStats TabletWorker::Stats() const {
    std::lock_guard<std::mutex> lk(m_outMutex);
    return m_stats;
}

void TabletWorker::Loop() {
    for (;;) {
        bool active = false;
        if (Stopping()) return;
        // This is the plugin's own thread: the host's SEH bridge only guards
        // host -> plugin calls. A structured fault or a C++ exception here would
        // end the whole program, so every tick is guarded twice and a faulting
        // tick only costs this pass.
        const int r = TickSEH(this);
        if (r == 0) {
            {
                std::lock_guard<std::mutex> lk(m_outMutex);
                ++m_stats.faults;
            }
            m_cache.Clear();
            m_visible.clear();
            m_requestPending = false;
            m_faultBackoffUntil = Clock::now() + std::chrono::seconds(1);
        }
        active = m_active.load(std::memory_order_acquire) &&
                 SteadyMs() - m_lastBeatMs.load(std::memory_order_relaxed) < kHeartbeatTimeoutMs;
        std::unique_lock<std::mutex> lk(m_wakeMutex);
        if (m_stop) return;
        m_wakeCv.wait_for(lk, std::chrono::milliseconds(active ? 10 : 50));
    }
}

bool TabletWorker::Stopping() {
    std::lock_guard<std::mutex> lk(m_wakeMutex);
    return m_stop;
}

// SEH layer: no locals that need unwinding (C2712), it only forwards.
int TabletWorker::TickSEH(TabletWorker* self) {
    __try {
        return self->TickGuarded();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

int TabletWorker::TickGuarded() {
    try {
        Tick();
        return 1;
    } catch (...) {
        return 0;
    }
}

void TabletWorker::PublishEmpty(uint64_t area) {
    auto frame = std::make_shared<Frame>();
    frame->areaCounter = area;
    std::lock_guard<std::mutex> lk(m_outMutex);
    m_frame = std::move(frame);
    m_stats.visibleTablets = 0;
    m_stats.highlighted = 0;
    m_stats.pendingReads = 0;
    m_stats.itemWindowOpen = false;
    m_publishedEmpty = true;
}

void TabletWorker::Tick() {
    const auto now = Clock::now();
    if (now < m_faultBackoffUntil) return;

    const bool active = m_active.load(std::memory_order_acquire) &&
                        SteadyMs() - m_lastBeatMs.load(std::memory_order_relaxed) < kHeartbeatTimeoutMs;
    const uint64_t area = m_area.load(std::memory_order_relaxed);
    if (!active) {
        // Not in game, game in the background, plugin overlay not drawn: stop scanning
        // and drop the last result. m_visible goes too: rules changed meanwhile are
        // evaluated over it before the next read, which would show stale places on
        // return. The readings in m_cache are kept.
        m_requestPending = false;
        m_visible.clear();
        m_itemWindowOpen = false;
        m_stashOpen = false;
        if (!m_publishedEmpty) PublishEmpty(area);
        return;
    }

    if (area != m_cacheArea) {
        // A new area re-creates every item entity: cached addresses would point
        // at other items.
        m_cache.Clear();
        m_visible.clear();
        m_cacheArea = area;
        m_areaUnconfirmed = true;
        m_requestPending = false;
        PublishEmpty(area);
    }

    std::shared_ptr<const FilterConfig> filter;
    uint64_t rev = 0;
    {
        std::lock_guard<std::mutex> lk(m_inMutex);
        filter = m_filter;
        rev = m_filterRev;
    }
    if (!filter || !m_ctx) return;

    int interval = std::clamp(m_scanIntervalMs.load(std::memory_order_relaxed), 50, 1000);
    if (!m_itemWindowOpen) interval = (std::max)(interval, kIdleIntervalMs);
    const int readDelay = (std::min)(kReadDelayMs, interval / 2);
    const auto sinceRequest = MsSince(now, m_lastRequest);

    if (!m_requestPending && sinceRequest >= interval) {
        RequestScan(now);
        m_lastRequest = now;
        m_requestPending = true;
        return;
    }
    if (m_requestPending && sinceRequest >= readDelay) {
        m_requestPending = false;
        ReadPass(now, *filter, m_displayW.load(std::memory_order_relaxed), m_displayH.load(std::memory_order_relaxed));
        EvaluateAndPublish(*filter, area);
        m_evaluatedRev = rev;
        return;
    }
    if (rev != m_evaluatedRev) {
        // Rules changed: re-evaluate the last read at once (no new scan needed).
        EvaluateAndPublish(*filter, area);
        m_evaluatedRev = rev;
    }
}

// Only flags the host worker; returns at once.
void TabletWorker::RequestScan(Clock::time_point now) {
    const long long sinceShops = MsSince(now, m_lastShopRequest);
    if (m_itemWindowOpen && sinceShops >= kShopRequestMs) {
        const ShopRequest ask = ShopsToAsk(m_itemWindowOpen, m_stashOpen, m_ctx->Game.IsTownOrHideout(), sinceShops);
        // The shops first: the host notes who asked, and the full scan right after takes
        // the pending request's place and reads them with everything else. The other way
        // round the shop's own scan would leave the other windows without a new reading.
        if (ask.npcShop) m_ctx->Inventory.Scan(PSDK_INVENTORY_ID_NPC_SHOP);
        if (ask.merchantTabs) {
            m_ctx->Inventory.Scan(PSDK_INVENTORY_ID_MERCHANT_TAB_FIRST);
            m_lastMerchantRequest = now;
        }
        m_lastShopRequest = now;
    }
    m_ctx->Inventory.Scan(-1);
}

void TabletWorker::AppendShops(Clock::time_point now, std::vector<PluginSDK::Inventory>& inventories) const {
    auto append = [&](int id) {
        PluginSDK::InventorySnapshot shop = m_ctx->Inventory.ReadSnapshot(id);
        // Every item of a shop on screen has its own rectangle.
        if (shop.Ready && shop.AreaChangeCounter == m_cacheArea && HasItemRects(shop.Value))
            inventories.push_back(std::move(shop.Value));
        return shop.Supported;
    };
    if (MsSince(now, m_lastShopRequest) > kShopInterestMs) return;
    if (!append(PSDK_INVENTORY_ID_NPC_SHOP)) return;  // an older host
    if (MsSince(now, m_lastMerchantRequest) > kShopInterestMs) return;
    for (int k = 0; k < PSDK_INVENTORY_ID_MERCHANT_TAB_COUNT; ++k) append(PSDK_INVENTORY_ID_MERCHANT_TAB_FIRST + k);
}

bool TabletWorker::ReadingOfThisArea(const std::vector<PluginSDK::Inventory>& inventories, float displayW, float displayH) {
    // The host keeps its last reading across an area change until a scan replaces it,
    // and the first scans of an area can take longer than the read delay. One drawn
    // inventory read in this area proves the scan ran: it dropped every rectangle it
    // did not measure itself.
    if (!m_areaUnconfirmed) return true;
    bool drawn = false;
    for (const auto& inv : inventories) {
        if (!OnScreen(inv, displayW, displayH)) continue;
        drawn = true;
        const PluginSDK::InventorySnapshot snapshot = m_ctx->Inventory.ReadSnapshot(inv.InventoryId);
        if (!snapshot.Supported || (snapshot.Ready && snapshot.AreaChangeCounter == m_cacheArea)) {
            m_areaUnconfirmed = false;
            return true;
        }
    }
    return !drawn;  // nothing on screen: nothing to misplace
}

void TabletWorker::ReadPass(Clock::time_point now, const FilterConfig& filter, float displayW, float displayH) {
    const auto t0 = Clock::now();
    std::vector<PluginSDK::Inventory> inventories = m_ctx->Inventory.GetAll();
    if (!ReadingOfThisArea(inventories, displayW, displayH)) {
        m_itemWindowOpen = true;  // a window is open: the next scan comes at the fast pace
        return;
    }
    AppendShops(now, inventories);

    struct Found {
        ScreenRect rect;
        TabletCache::Entry* entry;
    };
    std::vector<Found> found;
    bool windowOpen = false, stashOpen = false;
    m_cache.BeginPass(now);
    for (const auto& inv : inventories) {
        const bool itemRects = HasItemRects(inv);
        const bool grid = GridDrawn(inv, displayW, displayH);
        if (!itemRects && !grid) continue;  // not drawn now (closed panel, other tab, remembered entry)
        windowOpen = true;
        if (!stashOpen) stashOpen = IsStashInventoryName(m_ctx->Inventory.GetName(inv.InventoryId));
        m_cache.Drawn(inv);
        for (const auto& item : inv.Items) {
            if (item.Address == 0 || !LooksLikeTablet(item.Path, item.BaseTypeName)) continue;
            if (const auto rect = ResolveItemRect(inv, item, itemRects, grid, displayW, displayH)) {
                if (TabletCache::Entry* entry = m_cache.OnScreen(inv.InventoryId, item)) found.push_back({*rect, entry});
            } else {
                m_cache.OffScreen(inv.InventoryId, item);
            }
        }
    }

    uint64_t reads = 0, failures = 0;
    int pending = 0;
    if (filter.readMods) {
        std::vector<TabletCache::Entry*> onScreen;
        onScreen.reserve(found.size());
        for (const Found& f : found) onScreen.push_back(f.entry);
        for (TabletCache::Entry* entry : m_cache.ReadsDue(onScreen)) {
            // The host waits and tries again on an item the game is updating: a stop (the
            // plugin turned off, the program closing) does not sit out a whole pass.
            if (Stopping()) break;
            ++reads;
            if (!m_cache.Store(*entry, m_ctx->Inventory.ReadItemMods(entry->address))) ++failures;
        }
        for (const TabletCache::Entry* entry : onScreen)
            if (!entry->parsed->modsRead) ++pending;
    }

    std::vector<Visible> visible;
    visible.reserve(found.size());
    for (const Found& f : found) visible.push_back(Visible{f.rect, f.entry->parsed});
    m_cache.EndPass();

    m_visible = std::move(visible);
    m_itemWindowOpen = windowOpen;
    m_stashOpen = stashOpen;

    const double ms = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
    std::lock_guard<std::mutex> lk(m_outMutex);
    ++m_stats.passes;
    m_stats.modReads += reads;
    m_stats.modReadFailures += failures;
    m_stats.lastPassMs = ms;
    m_stats.peakPassMs = (std::max)(m_stats.peakPassMs, ms);
    m_stats.visibleTablets = static_cast<int>(m_visible.size());
    m_stats.pendingReads = pending;
    m_stats.cachedTablets = static_cast<int>(m_cache.Size());
    m_stats.itemWindowOpen = windowOpen;
}

void TabletWorker::EvaluateAndPublish(const FilterConfig& filter, uint64_t area) {
    auto frame = std::make_shared<Frame>();
    frame->areaCounter = area;
    frame->items.reserve(m_visible.size());
    for (const auto& v : m_visible) {
        if (!v.parsed) continue;
        Evaluation e = EvaluateTablet(filter, *v.parsed);
        if (!e.matched) continue;
        frame->items.push_back(TabletDraw{v.rect, std::move(e)});
    }
    const int highlighted = static_cast<int>(frame->items.size());
    std::lock_guard<std::mutex> lk(m_outMutex);
    if (!m_frame || m_frame->areaCounter != area || m_frame->items != frame->items) m_frame = std::move(frame);
    m_stats.highlighted = highlighted;
    m_publishedEmpty = false;
}

std::string TabletWorker::BuildModDump(const PluginSDK::Context* ctx, int maxItems) {
    std::string s = "[Tablet Helper] tablet modifier dump\n";
    if (!ctx) return s + "no host context\n";
    const auto inventories = ctx->Inventory.GetAll();
    std::unordered_set<uintptr_t> seen;
    int dumped = 0;
    for (const auto& inv : inventories) {
        for (const auto& item : inv.Items) {
            if (dumped >= maxItems) return s + "\n...(item cap reached)\n";
            if (item.Address == 0 || !LooksLikeTablet(item.Path, item.BaseTypeName)) continue;
            if (!seen.insert(item.Address).second) continue;
            const auto mods = ctx->Inventory.ReadItemMods(item.Address);
            AppendModDump(s, ++dumped, item, mods, ctx->Inventory);
        }
    }
    if (dumped == 0) s += "no tablets listed: open a stash tab or inventory with tablets first.\n";
    return s;
}

}  // namespace TabletHelper
