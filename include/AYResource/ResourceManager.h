#pragma once
#include <algorithm>
#include <atomic>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <functional>
#include <future>
#include <thread>
#include <cstdint>
#include "AYResource/IResource.h"
#include "AYResource/ResourceHandle.h"
#include "AYResource/ResourceCache.h"
#include "AYResource/ResourceRegistry.h"
#include "AYStorage/IStorageDatabase.h"
#include "AYStorage/IPackageReader.h"
#include "AYResource/AsyncLoader.h"
#include "AYResource/HotReloadWatcher.h"
#include "AYResource/ResourceRefresh.h"
#include <AYIO/Path.h>

namespace ayt::resource
{

// F3.3: small LRU for the open-pak reader map. Reset on every touch()
// and pops the oldest entry when evictOldestExcept() is called. Tracks
// only ordering — the actual lookup is still _openedPaks.find().
class OpenPaksLru {
public:
    void touch(const std::string& key) {
        auto it = std::find(_order.begin(), _order.end(), key);
        if (it != _order.end()) {
            _order.erase(it);
        }
        _order.push_back(key);
    }

    void forget(const std::string& key) {
        auto it = std::find(_order.begin(), _order.end(), key);
        if (it != _order.end()) {
            _order.erase(it);
        }
    }

    std::string evictOldestExcept(const std::string& keep) {
        for (auto it = _order.begin(); it != _order.end(); ++it) {
            if (*it != keep) {
                const std::string victim = *it;
                _order.erase(it);
                return victim;
            }
        }
        return {};
    }

    void clear() { _order.clear(); }

private:
    std::vector<std::string> _order;
};

// P1: unified load lifecycle for Manager-owned paths.
// Failed may still have a placeholder in cache (magenta tex / default mat).
enum class ResourceLoadState : uint8_t {
    NotLoaded = 0,
    Loading = 1,
    Ready = 2,
    Failed = 3,
};

// ============================================================
// ResourceManager - 单例资源管理器
// ============================================================
class ResourceManager {
public:
    ResourceManager(const ResourceManager&) = delete;
    ResourceManager& operator=(const ResourceManager&) = delete;

    // ===== Singleton =====
    static ResourceManager& instance();

    // ===== Synchronous loading =====
    /**
     * @brief Resolves, loads, caches, and type-checks one resource synchronously.
     * @tparam T Requested resource interface or concrete type.
     * @param filepath Project-relative loose or cooked resource path.
     * @return Shared ownership of the cached resource, or nullptr when the path
     * is invalid, loading fails, or the loaded resource is not compatible with T.
     * @ownership
     * The returned shared_ptr keeps the CPU resource alive independently of
     * cache residency. Renderer/GPU objects have a separate lifetime.
     * @threading
     * The call blocks its caller while loaders and dependencies run. Do not
     * issue a re-entrant or concurrent load of the same path; use loadAsync for
     * scheduled background work.
     * @failure
     * A cached placeholder can still be returned for a path whose state is
     * Failed. Use getLoadState() or hasLoadFailed() when failure matters.
     */
    template<typename T, typename... Args>
    std::shared_ptr<T> load(const std::string& filepath, Args&&...) {
        auto resource = _loadInternal(filepath);
        return std::dynamic_pointer_cast<T>(resource);
    }

    // ===== Async loading with progress (P3: no extra cast thread) =====
    /**
     * @brief Schedules a typed resource load on the configured task scheduler.
     * @tparam T Requested resource interface or concrete type.
     * @param filepath Project-relative loose or cooked resource path.
     * @param callback Optional completion callback receiving the typed result.
     * @param onProgress Optional progress callback receiving values from queued
     * through completion.
     * @return Shared future that is always satisfied with a resource or nullptr.
     * @ownership
     * The future, callback, and cache share ownership of the resulting CPU
     * resource; GPU-side lifetime remains the renderer's responsibility.
     * @threading
     * The initial progress notification runs on the calling thread. Loading,
     * later progress notifications, and completion run on a scheduler worker;
     * marshal engine-state mutations back to their owning Host phase.
     * A request made from a callback while the manager drains receives nullptr
     * on the calling thread.
     * @failure
     * Cancellation and type mismatch complete with nullptr. A failed load
     * may return a cached placeholder and still emits a failed outcome.
     * Inspect getLoadState() to distinguish a placeholder in the result.
     */
    template<typename T, typename... Args>
    std::shared_future<std::shared_ptr<T>> loadAsync(
        const std::string& filepath,
        std::function<void(std::shared_ptr<T>)> callback = {},
        std::function<void(const std::string& path, float progress)> onProgress = {}
    ) {
        auto typedPromise = std::make_shared<std::promise<std::shared_ptr<T>>>();
        std::shared_future<std::shared_ptr<T>> typedFuture(typedPromise->get_future());

        (void)_asyncLoader.loadAsync(
            filepath,
            [callback, typedPromise](std::shared_ptr<IResource> resource) {
                auto typed = std::dynamic_pointer_cast<T>(resource);
                try {
                    typedPromise->set_value(typed);
                } catch (const std::future_error&) {
                }
                if (callback) {
                    callback(typed);
                }
            },
            [this,onProgress=std::move(onProgress)](const std::string& path,float progress) {
                _recordDebugProgress(path,progress);
                if(onProgress)onProgress(path,progress);
            });

        return typedFuture;
    }

    // Legacy overload without progress (for backward compatibility)
    template<typename T, typename... Args>
    std::shared_future<std::shared_ptr<T>> loadAsync(
        const std::string& filepath,
        std::function<void(std::shared_ptr<T>)> callback
    ) {
        return loadAsync<T>(filepath, std::move(callback), nullptr);
    }

    // ===== Handle creation =====
    template<typename T>
    std::shared_ptr<ResourceHandle<T>> createHandle(const std::string& filepath);

    // ===== Unload/Reload =====
    // L2-only: removes cache residency. Does NOT notify L3 / setOnHotReload.
    // GPU handles remain valid until Renderer destroy* or hot-reload refresh.
    // See docs/ownership-contracts.md (P6).
    void unloadResource(const std::string& filepath);
    void reloadResource(const std::string& filepath);

    /// Refresh a successfully published authoring batch on the submission
    /// thread. Stage replacements for resident L2 objects before replacing any
    /// cache entry, then notify the existing L3 hot-reload observer for every
    /// path. An L2 decode failure preserves all prior cache entries and sends
    /// no notifications. Unloaded paths remain demand-loaded. Files have
    /// already been published by the caller. This bool describes CPU refresh,
    /// not consumer/GPU success. Observer exceptions are contained; use the
    /// reporting entry when consumer acknowledgement matters.
    /// Refreshes reported loose paths and their canonical physical spelling,
    /// including previously loaded absolute loose aliases of those files even
    /// after L2 eviction. Discovery does not eagerly reload evicted CPU objects;
    /// observers may demand-load them. Explicit unload forgets the alias key.
    /// Cache identity and package/virtual key rules remain unchanged.
    bool refreshPublishedResources(const std::vector<std::string>& paths,
                                   std::string* error = nullptr);
    /// Advanced authoring boundary, on the submission owner thread only.
    /// Preserves refreshPublishedResources' CPU transaction and reports each
    /// consumer outcome separately. CPU failure sends no notifications; consumer
    /// rejection never rolls back already published files or CPU replacements.
    /// Legacy void observers are Unconfirmed. Observer exceptions are Failed,
    /// with no claim that the consumer retained or updated all of its state.
    ResourceRefreshReport refreshPublishedResourcesWithReport(
        const std::vector<std::string>& paths);
    void unloadAll();

    // ===== Tag management (owner thread) =====
    /// Identify a resident resource using the same normalized path as load().
    void tagResource(const std::string& filepath, const ResourceTag& tag);
    void untagResource(const std::string& filepath, const ResourceTag& tag);
    /// Evict resources matching the full tag while preserving existing borrowers.
    void unloadTagged(const ResourceTag& tag);
    /// Evict resources with a tag in the category, regardless of its name.
    void unloadTaggedCategory(const std::string& category);

    // ===== LRU management =====
    void setCacheConfig(const ResourceCache::Config& config);
    /// Demote under budget; does NOT notify L3 (same contract as unload*).
    void trimCache();

    // ===== Persistent cache =====
    void savePersistentCache(const std::string& path);
    void loadPersistentCache(const std::string& path);

    // ===== Hot reload (P2) =====
    void watchResource(const std::string& filepath);
    void unwatchResource(const std::string& filepath);
    /// Invoked after L2 invalidate+reload for a changed path (L3 / game hooks).
    /// This is the only automatic L2→L3 sync path (Renderer: onResourceFileChanged).
    /// Not called from unload*/trimCache.
    void setOnHotReload(HotReloadWatcher::FileChangeCallback callback);
    using RefreshObserver = std::function<std::vector<ResourceConsumerRefresh>(const std::string&)>;
    /// Replace the same single observer slot used by setOnHotReload. Returns
    /// a registration token, or zero for an empty callback. Owner-thread only;
    /// callback replacement during a notification affects subsequent paths.
    /// The callback is copied before invocation. Returned diagnostics are
    /// bounded to 1024 bytes, variant labels to 128, and outcomes to 64/path.
    uint64_t setRefreshObserver(std::string consumer, RefreshObserver callback);
    /// Clear only if token still owns the current slot. Never clears a later
    /// legacy or reporting registration. Not a concurrency/lifetime fence.
    bool clearRefreshObserver(uint64_t token);
    /// When true (default), successful loads auto-watch the loose file path.
    void setAutoWatchLoadedResources(bool enabled);
    bool autoWatchLoadedResources() const { return _autoWatchLoaded.load(std::memory_order_relaxed); }
    /// Hot-reload quiet window (default ~0.1s). Tests may set 0.
    void setHotReloadDebounceSeconds(float seconds);
    void setHotReloadPollIntervalSeconds(float seconds);

    // ===== Update loop =====
    void update(float deltaTime);

    struct DebugLoad {std::string path;ResourceLoadState state=ResourceLoadState::NotLoaded;float progress=-1;bool cachedOnFailure=false;};
    struct DebugReload {uint64_t sequence=0;std::string path;};
    struct DebugSnapshot {CacheStats cache;std::vector<ResourceCache::SnapshotEntry> resident;std::vector<DebugLoad> loads;std::vector<DebugReload> reloads;size_t dropped=0;};
    /// Optional progress/reload capture; state/cache queries never load or promote resources.
    void setDebugCaptureEnabled(bool enabled);
    void clearDebugHistory();
    /// Owned rows (512 each), copied under separate cache/load locks; no globally atomic point.
    /// progress=-1 is unknown; cachedOnFailure denotes cache presence, not placeholder type.
    DebugSnapshot debugSnapshot() const;
    // ===== Stats =====
    size_t getMemoryUsage() const;
    size_t getResourceCount() const;
    bool isLoaded(const std::string& filepath) const;
    std::shared_ptr<IResource> getResource(const std::string& filepath);
    CacheStats getCacheStats() const;

    // ===== P1 load state / placeholders =====
    ResourceLoadState getLoadState(const std::string& filepath) const;
    /// True when the path failed to load (placeholder may still be cached).
    bool hasLoadFailed(const std::string& filepath) const;

    // Expose cache for internal use
    ResourceCache& cache() { return _cache; }

    // Expose storage database (includes dependency management)
    ayt::storage::IStorageDatabase& storage() { return *_db; }
    /// Internal resolver metadata query; safe when no database is mounted.
    bool hasDatabaseResource(const std::string& logicalPath) const;

    // ===== Database injection (for testing) =====
    /// Replace the test database on the owner thread after draining loads.
    void setDatabase(std::unique_ptr<ayt::storage::IStorageDatabase> db);

    // ===== P4 ship mount =====
    /// Open a cooked resources.db and prefer DB/pak loads. Pak paths in
    /// `in_package` that are relative are resolved against the DB directory.
    /// Call on the owner thread. A successful mount evicts old cache entries.
    /// If a resource load is in progress, retain the old mount and return false.
    bool openDatabase(const std::string& dbPath);

    // ===== Package management =====
    /// @brief Preload resources with specific tag (e.g., "AlwaysLoaded")
    void preloadResourcesWithTag(const std::string& tag, const std::string& category = "");

    // ===== F3.3: cap + invalidate pak reader cache =====
    /// Drop a single pak reader from the LRU cache (file descriptor
    /// released). Safe to call while other loads are in flight; the
    /// next _getOrOpenPak will reopen. Pass empty string to drop all.
    /// Returns true if a reader was actually removed.
    bool invalidatePak(const std::string& pakPath = {});
    /// Cap the open-pak count. 0 = unlimited (legacy default).
    /// Enforces the limit immediately, evicting least-recently-used cached
    /// readers first. In-flight loads can retain their own reader references.
    void setOpenPaksCap(size_t cap);
    size_t openPaksCount() const;

private:
    ResourceManager();
    ~ResourceManager();

    friend class AsyncLoader;
    friend struct ResourceManagerTests;  // For unit tests

    std::shared_ptr<IResource> _loadUncached(const std::string& path);
    std::shared_ptr<IResource> _loadInternal(const std::string& filepath);
    std::shared_ptr<IResource> _loadInternal(const std::string& filepath, bool& dependencyCycle);
    void _loadDependency(const std::string& owner, const std::string& dependency);
    void _loadLooseDependencies(const std::string& filepath);
    void _loadIntrinsicDependencies(const std::string& filepath, const IResource& resource);
    void _onResourceLoaded(const std::string& filepath, std::shared_ptr<IResource> resource);
    std::shared_ptr<IResource> _installPlaceholder(const std::string& filepath);
    void _handleHotReload(const std::string& filepath);
    ResourcePathRefresh _notifyResourceChanged(const std::string& path);
    bool _refreshPublishedResources(const std::vector<std::string>& paths,
                                    std::string* error, ResourceRefreshReport* report);
    std::shared_ptr<ayt::storage::IPackageReader> _getOrOpenPak(const std::string& pakPath);
    std::shared_ptr<IResource> _loadFromDatabase(const std::string& filepath);

    void _recordDebugProgress(const std::string& path,float progress) noexcept;
    bool _debugCapture=false;
    std::unordered_map<std::string,float> _debugProgress;
    uint64_t _debugReloadSequence=0;
    std::vector<DebugReload> _debugReloads;
    ResourceCache _cache;
    std::unique_ptr<ayt::storage::IStorageDatabase> _db;
    // F1.4: _openedPaks and _resourceTypes were mutated without
    // synchronization. _paksMutex guards the pak-reader map; the
    // resource-types map's reads remain on the singleton's call
    // path (single-threaded for now) and gain the same lock only
    // when written from a load worker.
    mutable std::mutex _paksMutex;
    std::unordered_map<std::string, std::shared_ptr<ayt::storage::IPackageReader>> _openedPaks;
    // CM-5 (2026-08-12): guards _loadingPaths / _loadStates / _resourceTypes.
    // The F1.4 comment above promised these maps "gain the same lock when
    // written from a load worker" — the lock was never applied, and the
    // async pool runs _loadInternal on N threads concurrently, so the
    // unlocked mutations were a data race (heap corruption surfacing as
    // crashes in unrelated later tests). Lock scopes are tiny — each map
    // op only; never hold across an actual load (which would serialize
    // the async pool).
    mutable std::mutex _loadsMutex;
    // F3.3: cap + LRU for the pak reader map. 0 = unlimited.
    size_t _openPaksCap = 0;
    std::unique_ptr<OpenPaksLru> _openPaksLru;
    AsyncLoader _asyncLoader;
    HotReloadWatcher _hotReloadWatcher;
    std::unordered_map<std::string, std::string> _resourceTypes;
    std::unordered_map<std::string, ResourceLoadState> _loadStates;
    // Guards recursive dep loads against cycles (mesh→mat→…→mesh).
    struct PendingLoad {
        std::thread::id owner;
        std::shared_future<std::shared_ptr<IResource>> result;
    };
    std::unordered_map<std::string, PendingLoad> _loadingPaths;
    std::unordered_map<std::thread::id, std::thread::id> _waitingOn;
    HotReloadWatcher::FileChangeCallback _userHotReloadCb;
    RefreshObserver _refreshObserver;
    std::string _refreshConsumer;
    uint64_t _refreshObserverToken = 0;
    uint64_t _refreshObserverSequence = 0;
    std::atomic<bool> _autoWatchLoaded{true};
    // Directory containing the opened ship DB (for relative pak resolution).
    std::string _dbBaseDir;
};

template<typename T>
std::shared_ptr<ResourceHandle<T>> ResourceManager::createHandle(const std::string& filepath) {
    // P1/P2: Normalize so handle path matches cache keys used by _loadInternal /
    // hot-reload eviction (otherwise Handle sticks to a stale duplicate entry).
    const std::string path =
        filepath.empty() ? filepath : ayt::io::path::normalize(filepath);
    auto loaderCb = [this](const std::string& p) -> std::shared_ptr<IResource> {
        return _loadInternal(p);
    };

    return std::make_shared<ResourceHandle<T>>(path, &_cache, std::move(loaderCb), true);
}

} // namespace ayt::resource
