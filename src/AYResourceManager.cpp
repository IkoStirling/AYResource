#include "AYResource/ResourceManager.h"
#include "AYResource/ResourceRegistry.h"
#include "AYResource/ResourceBootstrap.h"
#include "AYResource/LooseDependency.h"
#include "AYResource/assetsImpl/Material.h"
#include "AYResource/assetsImpl/Texture.h"
#include "AYStorage/IStorageDatabase.h"
#include "AYStorage/IPackageReader.h"
#include <AYIO/Path.h>
#include <AYIO/File.h>
#include <AYLog.h>
#include <cassert>
#include <algorithm>
#include <unordered_set>
#include <cstdio>
#include <string>
#include <filesystem>
#include <limits>
#include <stdexcept>

namespace ayt::resource {
void ResourceManager::setDebugCaptureEnabled(bool enabled){std::lock_guard<std::mutex> lock(_loadsMutex);_debugCapture=enabled;if(!enabled){_debugProgress.clear();_debugReloads.clear();}}
void ResourceManager::clearDebugHistory(){std::lock_guard<std::mutex> lock(_loadsMutex);_debugProgress.clear();_debugReloads.clear();}
void ResourceManager::_recordDebugProgress(const std::string& path,float progress) noexcept {
    try{const auto normalized=ayt::io::path::normalize(path);std::lock_guard<std::mutex> lock(_loadsMutex);if(_debugCapture && (_debugProgress.size()<512 || _debugProgress.contains(normalized)))_debugProgress[normalized]=progress;}catch(...){}
}
ResourceManager::DebugSnapshot ResourceManager::debugSnapshot() const {
    DebugSnapshot result;result.cache=_cache.stats();result.resident=_cache.snapshotStrong();
    std::unordered_set<std::string> residentPaths;for(const auto& entry:result.resident)residentPaths.insert(entry.path);
    if(result.resident.size()>512){result.dropped+=result.resident.size()-512;result.resident.resize(512);}
    std::lock_guard<std::mutex> lock(_loadsMutex);result.reloads=_debugReloads;
    std::vector<std::string> paths;paths.reserve(_loadStates.size());for(const auto& [path,state]:_loadStates)paths.push_back(path);std::sort(paths.begin(),paths.end());
    for(const auto& path:paths){if(result.loads.size()==512){++result.dropped;continue;}const auto state=_loadStates.at(path);const auto progress=_debugProgress.find(path);
        result.loads.push_back({path,state,state==ResourceLoadState::Ready?1.f:progress==_debugProgress.end()?-1.f:progress->second,state==ResourceLoadState::Failed && residentPaths.contains(path)});}
    return result;
}


namespace {

std::string normalizeResourcePath(const std::string& path)
{
    return path.empty() ? path : ayt::io::path::normalize(path);
}

// ProjectBuild publishes portable '/' keys; older CookShip databases used
// native Windows separators. Cache identity stays native, database lookup
// accepts both representations without falling through to source files.
auto databaseRecord(ayt::storage::IStorageDatabase& database,std::string path) {
    auto record=database.getResource(path);
    if(record) return record;
    std::replace(path.begin(),path.end(),'\\','/');
    record=database.getResource(path);
    if(record) return record;
    std::replace(path.begin(),path.end(),'/','\\');
    return database.getResource(path);
}

} // namespace

ResourceManager::ResourceManager()
    : _cache(ResourceCache::Config{})
    , _db(ayt::storage::IStorageDatabase::create(":memory:"))
    , _hotReloadWatcher()
{
    // P2: Manager owns L2 invalidate; user callback is post-reload notify.
    _hotReloadWatcher.setOnFileChanged([this](const std::string& path) {
        _handleHotReload(path);
    });
}

ResourceManager::~ResourceManager() {
    _asyncLoader.stopAndDrain();
}
bool ResourceManager::hasDatabaseResource(const std::string& logicalPath) const {
    std::lock_guard lock(_loadsMutex);
    return _db && _db->isOpen() && databaseRecord(*_db,normalizeResourcePath(logicalPath)).has_value();
}

void ResourceManager::setDatabase(std::unique_ptr<ayt::storage::IStorageDatabase> db) {
    std::lock_guard lock(_loadsMutex);
    _db.swap(db);
    _dbBaseDir.clear();
}

bool ResourceManager::openDatabase(const std::string& dbPath) {
    if (dbPath.empty()) {
        return false;
    }
    auto db = ayt::storage::IStorageDatabase::open(dbPath);
    if (!db || !db->isOpen()) {
        return false;
    }
    auto baseDir = ayt::io::path::directory(normalizeResourcePath(dbPath));
    {
        std::scoped_lock lock(_loadsMutex, _paksMutex);
        if (!_loadingPaths.empty()) {
            return false;
        }
        _hotReloadWatcher.unwatchAll();
        _cache.clear();
        _resourceTypes.clear();
        _loadStates.clear();
        _debugProgress.clear();
        _openedPaks.clear();
        if (_openPaksLru) _openPaksLru->clear();
        _db.swap(db);
        _dbBaseDir = std::move(baseDir);
    }
    return true;
}

ResourceManager& ResourceManager::instance() {
    static ResourceManager instance;
    return instance;
}

std::shared_ptr<ayt::storage::IPackageReader> ResourceManager::_getOrOpenPak(const std::string& pakPath) {
    if (pakPath.empty()) {
        return nullptr;
    }

    std::string resolved = pakPath;
    if (!ayt::io::path::isAbsolute(resolved) && !_dbBaseDir.empty()) {
        resolved = ayt::io::path::join(_dbBaseDir, resolved);
    }
    resolved = normalizeResourcePath(resolved);

    {
        std::lock_guard<std::mutex> lock(_paksMutex);
        auto it = _openedPaks.find(resolved);
        if (it != _openedPaks.end()) {
            if (_openPaksLru) {
                _openPaksLru->touch(resolved);
            }
            return it->second;
        }
    }

    auto reader = ayt::storage::IPackageReader::open(resolved);
    if (!reader) {
        return nullptr;
    }

    std::lock_guard<std::mutex> lock(_paksMutex);
    // Double-check after re-acquiring the lock: another thread may
    // have opened the same pak in between. Prefer the existing entry.
    auto it = _openedPaks.find(resolved);
    if (it != _openedPaks.end()) {
        if (_openPaksLru) {
            _openPaksLru->touch(resolved);
        }
        return it->second;
    }

    if (!_openPaksLru) {
        _openPaksLru = std::make_unique<OpenPaksLru>();
    }
    // F3.3: cap the open-pak count via LRU eviction. When the cap is
    // reached, the next insertion drops the least-recently-touched
    // pak's reader (closes its file descriptor).
    if (_openPaksCap > 0 && _openedPaks.size() >= _openPaksCap) {
        const std::string evictPath = _openPaksLru->evictOldestExcept(resolved);
        if (!evictPath.empty()) {
            _openedPaks.erase(evictPath);
        }
    }
    _openPaksLru->touch(resolved);
    _openedPaks[resolved] = std::move(reader);
    return _openedPaks[resolved];
}

void ResourceManager::setOpenPaksCap(size_t cap) {
    std::lock_guard<std::mutex> lock(_paksMutex);
    _openPaksCap = cap;
    while (_openPaksCap > 0 && _openedPaks.size() > _openPaksCap) {
        const std::string victim = _openPaksLru->evictOldestExcept({});
        if (victim.empty()) break;
        _openedPaks.erase(victim);
    }
}

size_t ResourceManager::openPaksCount() const {
    std::lock_guard<std::mutex> lock(_paksMutex);
    return _openedPaks.size();
}

bool ResourceManager::invalidatePak(const std::string& pakPath) {
    std::lock_guard<std::mutex> lock(_paksMutex);
    if (pakPath.empty()) {
        const size_t n = _openedPaks.size();
        _openedPaks.clear();
        if (_openPaksLru) {
            _openPaksLru->clear();
        }
        return n > 0;
    }
    std::string resolved = pakPath;
    if (!ayt::io::path::isAbsolute(resolved) && !_dbBaseDir.empty()) {
        resolved = ayt::io::path::join(_dbBaseDir, resolved);
    }
    resolved = normalizeResourcePath(resolved);
    auto it = _openedPaks.find(resolved);
    if (it == _openedPaks.end()) {
        return false;
    }
    _openedPaks.erase(it);
    if (_openPaksLru) {
        _openPaksLru->forget(resolved);
    }
    return true;
}

void ResourceManager::preloadResourcesWithTag(const std::string& tag, const std::string& category) {
    if (!_db || !_db->isOpen()) return;

    for (const auto& path : _db->findByTag(tag, category)) {
        _loadInternal(path);
    }
}

std::shared_ptr<IResource> ResourceManager::_loadFromDatabase(const std::string& filepath) {
    if (!_db || !_db->isOpen()) {
        return nullptr;
    }

    const std::string path = normalizeResourcePath(filepath);
    auto record = databaseRecord(*_db,path);
    if (!record) {
        return nullptr;
    }

    auto type = record->type;
    auto loader = ResourceRegistry::createLoader(type);
    if (!loader) {
        return nullptr;
    }

    std::shared_ptr<IResource> resource;
    if (!record->inPackage.empty()) {
        auto pkg = _getOrOpenPak(record->inPackage);
        if (!pkg) {
            return nullptr;
        }
        auto data = pkg->read(record->path);
        if (data.empty()) {
            // Try forward-slash entry keys (cross-platform cook artifacts).
            std::string alt = record->path;
            for (char& c : alt) {
                if (c == '\\') {
                    c = '/';
                }
            }
            if (alt != record->path) {
                data = pkg->read(alt);
            }
        }
        if (data.empty()) {
            return nullptr;
        }
        resource = loader->loadFromBinary(data.data(), data.size());
    } else {
        const auto diskPath = ayt::io::path::isAbsolute(path) || _dbBaseDir.empty()
            ? path : ayt::io::path::join(_dbBaseDir, path);
        resource = loader->load(diskPath);
    }

    if (resource) {
        _cache.putStrong(path, resource);
        {
            std::lock_guard<std::mutex> lock(_loadsMutex);
            _resourceTypes[path] = type;
        }
    }
    return resource;
}

void ResourceManager::_loadLooseDependencies(const std::string& filepath) {
    for (const std::string& rawDep : collectLooseDependencies(filepath)) {
        const std::string depPath = normalizeResourcePath(rawDep);
        bool depInFlight = false;
        {
            std::lock_guard<std::mutex> lock(_loadsMutex);
            depInFlight = _loadingPaths.count(depPath) != 0;
        }
        if (depPath.empty() || _cache.contains(depPath) || depInFlight) {
            continue;
        }
        if (!_loadInternal(depPath)) {
            (void)_installPlaceholder(depPath);
        }
    }
}

void ResourceManager::_loadIntrinsicDependencies(const std::string& filepath,
                                                 const IResource& resource) {
    for (const std::string& rawDep : collectIntrinsicDependencies(filepath, resource)) {
        const std::string depPath = normalizeResourcePath(rawDep);
        bool depInFlight = false;
        {
            std::lock_guard<std::mutex> lock(_loadsMutex);
            depInFlight = _loadingPaths.count(depPath) != 0;
        }
        if (depPath.empty() || _cache.contains(depPath) || depInFlight) {
            continue;
        }
        if (!_loadInternal(depPath)) {
            std::fprintf(stderr,
                         "[ResourceManager] dependency load failed '%s' (owner '%s'); "
                         "installing placeholder\n",
                         depPath.c_str(), filepath.c_str());
            (void)_installPlaceholder(depPath);
        }
    }
}

void ResourceManager::_onResourceLoaded(const std::string& filepath,
                                        std::shared_ptr<IResource> resource) {
    {
        std::lock_guard<std::mutex> lock(_loadsMutex);
        _loadStates[filepath] = ResourceLoadState::Ready;
    }
    if (resource) {
        _loadIntrinsicDependencies(filepath, *resource);
    }
    if (autoWatchLoadedResources()) {
        watchResource(filepath);
    }
}

void ResourceManager::_handleHotReload(const std::string& filepath) {
    try{std::lock_guard<std::mutex> lock(_loadsMutex);if(_debugCapture){if(_debugReloads.size()==64)_debugReloads.erase(_debugReloads.begin());_debugReloads.push_back({++_debugReloadSequence,filepath});}}catch(...){}
    const std::string path = normalizeResourcePath(filepath);
    if (path.empty()) {
        return;
    }

    std::fprintf(stderr, "[ResourceManager] hot-reload L2 '%s'\n", path.c_str());

    // Evict stale L2 instance (handles re-fetch via ResourceHandle::get).
    unloadResource(path);

    // Eager reload so dependents / L3 see fresh data on the same tick.
    std::shared_ptr<IResource> reloaded = _loadInternal(path);
    if (!reloaded) {
        (void)_installPlaceholder(path);
    }

    (void)_notifyResourceChanged(path);
}

std::shared_ptr<IResource> ResourceManager::_installPlaceholder(const std::string& filepath) {
    const std::string path = normalizeResourcePath(filepath);
    if (path.empty()) {
        return nullptr;
    }
    if (auto existing = _cache.get(path)) {
        {
            std::lock_guard<std::mutex> lock(_loadsMutex);
            _loadStates[path] = ResourceLoadState::Failed;
        }
        return existing;
    }

    const std::string type = ResourceRegistry::getTypeFromPath(path);
    std::shared_ptr<IResource> placeholder;
    if (type == "Texture") {
        auto tex = std::make_shared<Texture>();
        // Magenta 1×1 — visible “missing texture” sentinel for L3 bind.
        tex->createSolidColor(1, 1, 255, 0, 255, 255);
        placeholder = tex;
    } else if (type == "Material") {
        auto mat = std::make_shared<Material>();
        mat->createDefault();
        placeholder = mat;
    } else {
        // F3.5: previously swallowed silently — game ran with a missing
        // placeholder and rendered as a black material forever. Now
        // routed through AYLog so cook + game both see it on the
        // ResourceManager channel.
        ayt::log::warn("[ResourceManager] _installPlaceholder no template for type '%s' (path '%s')",
                       type.c_str(), path.c_str());
        {
            std::lock_guard<std::mutex> lock(_loadsMutex);
            _loadStates[path] = ResourceLoadState::Failed;
        }
        return nullptr;
    }

    _cache.put(path, placeholder);
    {
        std::lock_guard<std::mutex> lock(_loadsMutex);
        _resourceTypes[path] = type;
        _loadStates[path] = ResourceLoadState::Failed;
    }
    return placeholder;
}

std::shared_ptr<IResource> ResourceManager::_loadInternal(const std::string& filepath) {
    const std::string path = normalizeResourcePath(filepath);
    if (path.empty()) {
        return nullptr;
    }
    if (auto existing = _cache.get(path)) {
        return existing;
    }

    const auto caller = std::this_thread::get_id();
    std::promise<std::shared_ptr<IResource>> completion;
    {
        std::unique_lock lock(_loadsMutex);
        const auto pending = _loadingPaths.find(path);
        if (pending != _loadingPaths.end()) {
            // Follow outstanding waits so mutually dependent worker loads cannot deadlock.
            auto owner = pending->second.owner;
            for (;;) {
                if (owner == caller) return nullptr;
                auto waiting = _waitingOn.find(owner);
                if (waiting == _waitingOn.end()) break;
                owner = waiting->second;
            }
            auto result = pending->second.result;
            _waitingOn[caller] = pending->second.owner;
            lock.unlock();
            auto resource = result.get();
            lock.lock();
            _waitingOn.erase(caller);
            return resource;
        }
        if (auto cached = _cache.get(path)) return cached;
        _loadingPaths.emplace(path, PendingLoad{caller, completion.get_future().share()});
        _loadStates[path] = ResourceLoadState::Loading;
        _debugProgress.erase(path);
    }
    std::shared_ptr<IResource> result;
    try {
        result = _loadUncached(path);
    } catch (...) {
        std::lock_guard lock(_loadsMutex);
        _loadStates[path] = ResourceLoadState::Failed;
    }
    {
        std::lock_guard lock(_loadsMutex);
        completion.set_value(result);
        _loadingPaths.erase(path);
    }
    return result;
}

std::shared_ptr<IResource> ResourceManager::_loadUncached(const std::string& path) {
    if (!areLoadersInitialized()) {
        initializeLoaders();
    }

    std::shared_ptr<IResource> resource;

    if (_db && _db->isOpen()) {
        auto record = databaseRecord(*_db,path);
        if (record) {
            auto deps = _db->getLoadOrder(record->path);
            for (const auto& dep : deps) {
                const std::string depPath = normalizeResourcePath(dep);
                bool depInFlight = false;
                {
                    std::lock_guard<std::mutex> lock(_loadsMutex);
                    depInFlight = _loadingPaths.count(depPath) != 0;
                }
                if (!_cache.contains(depPath) && !depInFlight) {
                    if (auto depRes = _loadFromDatabase(depPath)) {
                        {
                            std::lock_guard<std::mutex> lock(_loadsMutex);
                            _loadStates[depPath] = ResourceLoadState::Ready;
                        }
                        (void)depRes;
                    } else if (auto looseDep = _loadInternal(depPath)) {
                        (void)looseDep;
                    } else {
                        (void)_installPlaceholder(depPath);
                    }
                }
            }
            resource = _loadFromDatabase(path);
            if (resource) {
                _onResourceLoaded(path, resource);
                return resource;
            }
            // P4: DB/pak miss → fall through to loose disk path.
            std::fprintf(stderr,
                         "[ResourceManager] DB/pak load failed '%s'; trying loose file\n",
                         path.c_str());
        }
    }

    _loadLooseDependencies(path);

    resource = ResourceRegistry::loadByPath(path);
    if (resource) {
        _cache.put(path, resource);
        const std::string type = ResourceRegistry::getTypeFromPath(path);
        if (!type.empty()) {
            {
                std::lock_guard<std::mutex> lock(_loadsMutex);
                _resourceTypes[path] = type;
            }
        }
        _onResourceLoaded(path, resource);
    } else {
        {
            std::lock_guard<std::mutex> lock(_loadsMutex);
            _loadStates[path] = ResourceLoadState::Failed;
        }
    }

    return resource;
}

void ResourceManager::unloadResource(const std::string& filepath) {
    const std::string path = normalizeResourcePath(filepath);
    _cache.remove(path);
    {
        std::lock_guard<std::mutex> lock(_loadsMutex);
        _resourceTypes.erase(path);
        _loadStates.erase(path);
    }
}

void ResourceManager::reloadResource(const std::string& filepath) {
    const std::string path = normalizeResourcePath(filepath);
    if (auto resource = _cache.get(path)) {
        resource->reload(path);
    }
}

bool ResourceManager::refreshPublishedResources(const std::vector<std::string>& paths, std::string* error)
{
    return _refreshPublishedResources(paths, error, nullptr);
}

ResourceRefreshReport ResourceManager::refreshPublishedResourcesWithReport(
    const std::vector<std::string>& paths)
{
    ResourceRefreshReport report;
    report.cpuRefreshed = _refreshPublishedResources(paths, &report.error, &report);
    if (!report.cpuRefreshed) report.paths.clear();
    return report;
}

bool ResourceManager::_refreshPublishedResources(const std::vector<std::string>& paths,
                                                 std::string* error, ResourceRefreshReport* report)
{
    struct Replacement
    {
        std::string path;
        std::shared_ptr<IResource> resource;
    };
    std::vector<std::string> normalized;
    std::vector<Replacement> replacements;
    try
    {
        std::unordered_set<std::string> seen;
        std::unordered_set<std::string> physicalTargets;
        const auto physicalPath = [](const std::string& path) {
            std::error_code pathError;
            const auto canonical =
                std::filesystem::weakly_canonical(std::filesystem::u8path(path), pathError);
            if (pathError)
                return std::string{};
            const auto utf8 = canonical.generic_u8string();
            return normalizeResourcePath(
                std::string(reinterpret_cast<const char*>(utf8.data()), utf8.size()));
        };
        const auto identity = [](std::string path) {
#if defined(_WIN32)
            for (auto& byte : path)
                if (byte >= 'A' && byte <= 'Z')
                    byte += 'a' - 'A';
#endif
            return path;
        };
        const auto append = [&](const std::string& path) {
            if (!path.empty() && seen.insert(path).second)
                normalized.push_back(path);
        };
        for (const auto& requested : paths)
        {
            if (requested.empty())
                continue;
            append(normalizeResourcePath(requested));
            const auto physical = physicalPath(requested);
            if (!physical.empty())
            {
                append(physical);
                physicalTargets.insert(identity(physical));
            }
        }
        // A project recipe may already use the physical spelling while L2/L3
        // were loaded through a junction. Snapshot known keys under the lock,
        // then perform filesystem work without holding it. Virtual/package
        // keys are not rewritten. Previously loaded aliases still need an L3
        // notification after L2 eviction; discovery itself does not load them.
        std::vector<std::string> known;
        {
            std::lock_guard<std::mutex> lock(_loadsMutex);
            known.reserve(_resourceTypes.size());
            for (const auto& [path, type] : _resourceTypes)
                known.push_back(path);
        }
        std::sort(known.begin(), known.end());
        for (const auto& path : known)
        {
            if (seen.contains(path) || !std::filesystem::u8path(path).is_absolute())
                continue;
            if (physicalTargets.contains(identity(physicalPath(path))))
                append(path);
        }
        for (const auto& path : normalized)
        {
            const auto previous = _cache.get(path);
            if (!previous)
                continue;
            const auto loaded = ResourceRegistry::loadByPath(path);
            if (!loaded || !loaded->isLoaded())
            {
                if (error)
                    *error = "published resource could not be decoded: " + path;
                return false;
            }
            for (const auto& tag : previous->getTags())
                loaded->addTag(tag);
            replacements.push_back({path, loaded});
        }
        if (report) report->paths.resize(normalized.size());
    }
    catch (const std::exception& failure)
    {
        if (error)
            *error = failure.what();
        return false;
    }
    for (const auto& replacement : replacements)
    {
        _cache.replace(replacement.path, replacement.resource);
        std::lock_guard<std::mutex> lock(_loadsMutex);
        _resourceTypes[replacement.path] = replacement.resource->getType();
        _loadStates[replacement.path] = ResourceLoadState::Ready;
    }
    // Every resident L2 replacement is visible before any observer uploads L3.
    for (size_t index = 0; index < normalized.size(); ++index)
    {
        auto result = _notifyResourceChanged(normalized[index]);
        if (report) report->paths[index] = std::move(result);
    }
    if (error)
        error->clear();
    return true;
}

void ResourceManager::unloadAll() {
    _hotReloadWatcher.unwatchAll();
    _cache.clear();
    {
        std::lock_guard<std::mutex> lock(_loadsMutex);
        _resourceTypes.clear();
        _loadStates.clear();
    }
    {
        std::lock_guard<std::mutex> lock(_paksMutex);
        _openedPaks.clear();
    }
    // Keep _db / _dbBaseDir — ship mount survives unloadAll (tests reset via setDatabase).
}

void ResourceManager::tagResource(const std::string& filepath, const ResourceTag& tag) {
    if (auto resource = _cache.get(normalizeResourcePath(filepath))) {
        resource->addTag(tag);
    }
}

void ResourceManager::untagResource(const std::string& filepath, const ResourceTag& tag) {
    if (auto resource = _cache.get(normalizeResourcePath(filepath))) {
        resource->removeTag(tag);
    }
}

void ResourceManager::unloadTagged(const ResourceTag& tag) {
    for (const auto& [path, resource] : _cache.snapshotLive()) {
        if (resource->hasTag(tag)) {
            unloadResource(path);
        }
    }
}

void ResourceManager::unloadTaggedCategory(const std::string& category) {
    for (const auto& [path, resource] : _cache.snapshotLive()) {
        if (std::ranges::any_of(resource->getTags(), [&](const ResourceTag& tag) {
                return tag.category == category;
            })) {
            unloadResource(path);
        }
    }
}

void ResourceManager::setCacheConfig(const ResourceCache::Config& config) {
    // F3.4: previously did placement-new on the non-trivially-destructible
    // member, which is UB if any other thread is reading the cache at
    // the moment the destructor runs. Now delegated to ResourceCache::rebuild
    // which holds the cache's internal mutex for the full reset.
    _cache.rebuild(config);
}

void ResourceManager::trimCache() {
    _cache.trimToConfig();
}

void ResourceManager::savePersistentCache(const std::string& path) {
    if (path.empty()) {
        return;
    }
    // P3: persist a lightweight residency index (paths already on disk/pak).
    // Format: line-oriented, versioned.
    //   AYCACHE 1
    //   <path>\t<type>\t<sizeInBytes>
    std::string out = "AYCACHE 1\n";
    for (const auto& entry : _cache.snapshotStrong()) {
        out += entry.path;
        out += '\t';
        out += entry.type;
        out += '\t';
        out += std::to_string(entry.sizeInBytes);
        out += '\n';
    }
    (void)ayt::io::File::writeAllText(path, out);
}

void ResourceManager::loadPersistentCache(const std::string& path) {
    if (path.empty() || !ayt::io::File::exists(path)) {
        return;
    }
    const std::string text = ayt::io::File::readAllText(path);
    if (text.size() < 8 || text.compare(0, 8, "AYCACHE ") != 0) {
        return;
    }

    // Disable auto-watch during bulk preload to avoid watch storms.
    const bool prevWatch = _autoWatchLoaded.exchange(false, std::memory_order_relaxed);

    size_t pos = 0;
    // Skip header line.
    const size_t nl = text.find('\n', pos);
    if (nl == std::string::npos) {
        setAutoWatchLoadedResources(prevWatch);
        return;
    }
    pos = nl + 1;

    while (pos < text.size()) {
        size_t end = text.find('\n', pos);
        if (end == std::string::npos) {
            end = text.size();
        }
        std::string line = text.substr(pos, end - pos);
        pos = end + 1;
        if (line.empty() || line[0] == '#') {
            continue;
        }
        const size_t t1 = line.find('\t');
        if (t1 == std::string::npos) {
            continue;
        }
        const std::string assetPath = line.substr(0, t1);
        if (!assetPath.empty()) {
            (void)_loadInternal(assetPath);
        }
    }

    setAutoWatchLoadedResources(prevWatch);
}

void ResourceManager::watchResource(const std::string& filepath) {
    _hotReloadWatcher.watch(normalizeResourcePath(filepath));
}

void ResourceManager::unwatchResource(const std::string& filepath) {
    _hotReloadWatcher.unwatch(normalizeResourcePath(filepath));
}

void ResourceManager::setOnHotReload(HotReloadWatcher::FileChangeCallback callback) {
    _userHotReloadCb = std::move(callback);
    _refreshObserver = {};
    _refreshConsumer.clear();
    _refreshObserverToken = 0;
}

uint64_t ResourceManager::setRefreshObserver(std::string consumer, RefreshObserver callback)
{
    if (!callback) {
        setOnHotReload({});
        return 0;
    }
    if (_refreshObserverSequence == std::numeric_limits<uint64_t>::max())
        throw std::overflow_error("resource refresh observer token exhausted");
    if (consumer.size() > 128) consumer.resize(128);
    _refreshObserver = std::move(callback);
    _refreshConsumer = std::move(consumer);
    _userHotReloadCb = {};
    _refreshObserverToken = ++_refreshObserverSequence;
    return _refreshObserverToken;
}

bool ResourceManager::clearRefreshObserver(uint64_t token)
{
    if (!token || token != _refreshObserverToken) return false;
    setOnHotReload({});
    return true;
}

ResourcePathRefresh ResourceManager::_notifyResourceChanged(const std::string& path)
{
    ResourcePathRefresh result;
    result.path = path;
    result.outcomes.reserve(64);
    try {
        // Keep the executing functor alive even when it replaces/clears the
        // slot from inside the callback. No lock spans arbitrary user code.
        const auto observer = _refreshObserver;
        const auto legacy = _userHotReloadCb;
        result.consumer = observer ? _refreshConsumer : legacy ? "legacy" : "";
        if (observer) {
            result.outcomes = observer(path);
            if (result.outcomes.size() > 64) {
                result.outcomes.resize(64);
                result.outcomes.back() = {ResourceRefreshState::Failed, {}, 0, 0,
                    "consumer returned more than 64 outcomes; complete state is unconfirmed"};
            }
            if (result.outcomes.empty())
                result.outcomes.push_back({ResourceRefreshState::Unconfirmed, {}, 0, 0,
                    "consumer returned no outcomes"});
        } else if (legacy) {
            legacy(path);
            result.outcomes.push_back({ResourceRefreshState::Unconfirmed, {}, 0, 0,
                "legacy observer has no result acknowledgement"});
        } else {
            result.outcomes.push_back({ResourceRefreshState::NotHandled, {}, 0, 0,
                "no consumer registered"});
        }
    } catch (const std::exception& failure) {
        result.outcomes.clear();
        result.outcomes.push_back({ResourceRefreshState::Failed, {}, 0, 0, failure.what()});
    } catch (...) {
        result.outcomes.clear();
        result.outcomes.push_back({ResourceRefreshState::Failed, {}, 0, 0,
            "consumer raised an unknown exception; complete state is unconfirmed"});
    }
    for (auto& outcome : result.outcomes) {
        if (static_cast<unsigned>(outcome.state) > static_cast<unsigned>(ResourceRefreshState::Failed))
            outcome = {ResourceRefreshState::Failed, {}, 0, 0, "consumer returned an invalid outcome state"};
        if (outcome.variant.size() > 128) outcome.variant.resize(128);
        if (outcome.diagnostic.size() > 1024) outcome.diagnostic.resize(1024);
    }
    return result;
}

void ResourceManager::setAutoWatchLoadedResources(bool enabled) {
    _autoWatchLoaded.store(enabled, std::memory_order_relaxed);
}

void ResourceManager::setHotReloadDebounceSeconds(float seconds) {
    _hotReloadWatcher.setDebounceSeconds(seconds);
}

void ResourceManager::setHotReloadPollIntervalSeconds(float seconds) {
    _hotReloadWatcher.setPollInterval(seconds);
}

void ResourceManager::update(float deltaTime) {
    _hotReloadWatcher.update();
    _asyncLoader.update(deltaTime);
    _cache.tick(deltaTime);
}

size_t ResourceManager::getMemoryUsage() const {
    return _cache.memoryUsage();
}

size_t ResourceManager::getResourceCount() const {
    return _cache.strongCount();
}

CacheStats ResourceManager::getCacheStats() const {
    return _cache.stats();
}

bool ResourceManager::isLoaded(const std::string& filepath) const {
    const std::string path = normalizeResourcePath(filepath);
    auto r = _cache.get(path);
    return r && r->isLoaded();
}

std::shared_ptr<IResource> ResourceManager::getResource(const std::string& filepath) {
    return _cache.get(normalizeResourcePath(filepath));
}

ResourceLoadState ResourceManager::getLoadState(const std::string& filepath) const {
    const std::string path = normalizeResourcePath(filepath);
    std::lock_guard<std::mutex> lock(_loadsMutex);
    const auto it = _loadStates.find(path);
    if (it == _loadStates.end()) {
        return ResourceLoadState::NotLoaded;
    }
    return it->second;
}

bool ResourceManager::hasLoadFailed(const std::string& filepath) const {
    return getLoadState(filepath) == ResourceLoadState::Failed;
}

} // namespace ayt::resource
