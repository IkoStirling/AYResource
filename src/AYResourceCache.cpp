#include "AYResource/ResourceCache.h"
#include "AYResource/IResource.h"

#include <algorithm>

namespace ayt::resource
{

ResourceCache::ResourceCache(const Config& config)
    : _config(config)
{
}

bool ResourceCache::_overBudgetUnlocked(size_t additionalBytes, bool inserting) const
{
    return _strongCache.size() > _config.maxResourceCount
        || (inserting && _strongCache.size() == _config.maxResourceCount)
        || _memoryUsage > _config.maxMemoryBytes
        || additionalBytes > _config.maxMemoryBytes - _memoryUsage;
}

void ResourceCache::_promoteUnlocked(const std::string& path,
                                     std::shared_ptr<IResource> resource)
{
    if (!resource) {
        return;
    }
    if (_strongCache.find(path) != _strongCache.end()) {
        _strongAccounting.at(path).lastUsed = ++_currentTime;
        return;
    }

    const size_t bytes = resource->sizeInBytes();
    while (_config.enableLRU && _overBudgetUnlocked(bytes, true)) {
        if (_strongCache.empty()) {
            break;
        }
        _evictLRU();
    }

    const auto accounting = _strongAccounting.emplace(
        path, StrongAccounting{++_currentTime, bytes}).first;
    try {
        _strongCache.emplace(path, resource);
    } catch (...) {
        _strongAccounting.erase(accounting);
        throw;
    }
    _memoryUsage += bytes;
    _weakCache[path] = std::weak_ptr<IResource>(resource);
    _graceCache.erase(path);
}

std::shared_ptr<IResource> ResourceCache::_takeStrongUnlocked(const std::string& path)
{
    auto it = _strongCache.find(path);
    if (it == _strongCache.end()) {
        return {};
    }

    auto resource = std::move(it->second);
    const auto accounting = _strongAccounting.find(path);
    _memoryUsage -= accounting->second.bytes;
    _strongAccounting.erase(accounting);
    _strongCache.erase(it);
    return resource;
}

void ResourceCache::_demoteToGraceUnlocked(const std::string& path)
{
    auto resource = _takeStrongUnlocked(path);
    if (!resource) {
        return;
    }

    // Keep weak for true resurrection if an external shared_ptr still lives.
    _weakCache[path] = std::weak_ptr<IResource>(resource);

    const float grace = _config.weakGraceSeconds;
    if (grace > 0.0f && resource) {
        GraceEntry entry;
        entry.resource = std::move(resource);
        entry.expireAt = std::chrono::steady_clock::now()
            + std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                  std::chrono::duration<float>(grace));
        _graceCache[path] = std::move(entry);
    }
}

void ResourceCache::_expireGraceUnlocked()
{
    const auto now = std::chrono::steady_clock::now();
    for (auto it = _graceCache.begin(); it != _graceCache.end();) {
        if (it->second.expireAt <= now) {
            const std::string path = it->first;
            it = _graceCache.erase(it);
            // Drop weak if nobody else holds the resource.
            auto wit = _weakCache.find(path);
            if (wit != _weakCache.end() && wit->second.expired()) {
                _weakCache.erase(wit);
            }
        } else {
            ++it;
        }
    }
}

void ResourceCache::put(const std::string& path, std::shared_ptr<IResource> resource)
{
    std::lock_guard<std::mutex> lock(_mutex);
    if (_strongCache.find(path) != _strongCache.end()) {
        return;
    }
    _promoteUnlocked(path, std::move(resource));
}

void ResourceCache::replace(const std::string& path, std::shared_ptr<IResource> resource)
{
    if (!resource) return;
    std::lock_guard<std::mutex> lock(_mutex);
    (void)_takeStrongUnlocked(path);
    _weakCache.erase(path);
    _graceCache.erase(path);
    _promoteUnlocked(path, std::move(resource));
}

std::shared_ptr<IResource> ResourceCache::get(const std::string& path)
{
    std::lock_guard<std::mutex> lock(_mutex);

    if (auto it = _strongCache.find(path); it != _strongCache.end()) {
        _strongAccounting.at(path).lastUsed = ++_currentTime;
        ++_hitCount;
        return it->second;
    }

    if (auto git = _graceCache.find(path); git != _graceCache.end()) {
        auto resource = git->second.resource;
        _graceCache.erase(git);
        _promoteUnlocked(path, resource);
        ++_resurrectCount;
        ++_hitCount;
        return resource;
    }

    if (auto wit = _weakCache.find(path); wit != _weakCache.end()) {
        if (auto resource = wit->second.lock()) {
            _promoteUnlocked(path, resource);
            ++_resurrectCount;
            ++_hitCount;
            return resource;
        }
        _weakCache.erase(wit);
    }

    ++_missCount;
    return nullptr;
}

std::shared_ptr<IResource> ResourceCache::get(const std::string& path) const
{
    std::lock_guard<std::mutex> lock(_mutex);
    auto it = _strongCache.find(path);
    if (it != _strongCache.end()) {
        return it->second;
    }
    auto git = _graceCache.find(path);
    if (git != _graceCache.end()) {
        return git->second.resource;
    }
    auto wit = _weakCache.find(path);
    if (wit != _weakCache.end()) {
        return wit->second.lock();
    }
    return nullptr;
}

void ResourceCache::remove(const std::string& path)
{
    std::lock_guard<std::mutex> lock(_mutex);
    (void)_takeStrongUnlocked(path);
    _graceCache.erase(path);
    _weakCache.erase(path);
}

bool ResourceCache::contains(const std::string& path) const
{
    std::lock_guard<std::mutex> lock(_mutex);
    if (_strongCache.find(path) != _strongCache.end()) {
        return true;
    }
    if (_graceCache.find(path) != _graceCache.end()) {
        return true;
    }
    auto wit = _weakCache.find(path);
    return wit != _weakCache.end() && !wit->second.expired();
}

void ResourceCache::putStrong(const std::string& path, std::shared_ptr<IResource> resource)
{
    put(path, std::move(resource));
}

std::shared_ptr<IResource> ResourceCache::getStrong(const std::string& path)
{
    return get(path);
}

std::shared_ptr<IResource> ResourceCache::tryGetStrong(const std::string& path)
{
    return get(path);
}

void ResourceCache::trimToConfig()
{
    std::lock_guard<std::mutex> lock(_mutex);
    while (_overBudgetUnlocked(0, false) && !_strongCache.empty()) {
        _evictLRU();
    }
}

void ResourceCache::clear()
{
    std::lock_guard<std::mutex> lock(_mutex);
    _strongCache.clear();
    _weakCache.clear();
    _graceCache.clear();
    _strongAccounting.clear();
    _memoryUsage = 0;
}

// F3.4: drop the previous ResourceManager-level placement-new
// destructor-then-construct pair. That code was UB under concurrent
// reads. We hold the internal mutex for the full reset; the only
// concurrent reader that can bypass it is the legacy getStrongCache()
// accessor. A reset evicts all current residency while preserving live
// handle registrations.
void ResourceCache::rebuild(const Config& config)
{
    std::lock_guard<std::mutex> lock(_mutex);
    _config = config;
    _strongCache.clear();
    _weakCache.clear();
    _graceCache.clear();
    _strongAccounting.clear();
    _memoryUsage = 0;
    _hitCount = 0;
    _missCount = 0;
    _resurrectCount = 0;
    _currentTime = 0;
}

void ResourceCache::tick(float /*deltaTime*/)
{
    std::lock_guard<std::mutex> lock(_mutex);
    _expireGraceUnlocked();
}

void ResourceCache::_evictLRU()
{
    if (_strongCache.empty()) {
        return;
    }

    auto oldest = _strongAccounting.cend();
    for (auto current = _strongAccounting.cbegin(); current != _strongAccounting.cend(); ++current) {
        if (!_handleCount.contains(current->first) &&
            (oldest == _strongAccounting.cend() || current->second.lastUsed < oldest->second.lastUsed)) {
            oldest = current;
        }
    }

    if (oldest == _strongAccounting.cend()) {
        oldest = std::min_element(_strongAccounting.cbegin(), _strongAccounting.cend(),
            [](const auto& left, const auto& right) {
                return left.second.lastUsed < right.second.lastUsed;
            });
    }

    if (oldest != _strongAccounting.cend()) {
        // P3: demote to grace/weak instead of hard-erasing the weak entry.
        const std::string oldestPath = oldest->first;
        _demoteToGraceUnlocked(oldestPath);
    }
}

void ResourceCache::registerHandle(const std::string& path)
{
    std::lock_guard<std::mutex> lock(_mutex);
    _handleCount[path]++;
}

void ResourceCache::unregisterHandle(const std::string& path)
{
    std::lock_guard<std::mutex> lock(_mutex);
    auto it = _handleCount.find(path);
    if (it == _handleCount.end()) {
        return;
    }
    if (it->second > 1) {
        --it->second;
        return;
    }
    _handleCount.erase(it);
    // Last handle dropped → short grace window for resurrection.
    if (_strongCache.find(path) != _strongCache.end()) {
        _demoteToGraceUnlocked(path);
    }
}

size_t ResourceCache::getHandleCount(const std::string& path) const
{
    std::lock_guard<std::mutex> lock(_mutex);
    auto it = _handleCount.find(path);
    return (it != _handleCount.end()) ? it->second : 0;
}

size_t ResourceCache::memoryUsage() const
{
    std::lock_guard<std::mutex> lock(_mutex);
    return _memoryUsage;
}

size_t ResourceCache::strongCount() const
{
    std::lock_guard<std::mutex> lock(_mutex);
    return _strongCache.size();
}

size_t ResourceCache::weakCount() const
{
    std::lock_guard<std::mutex> lock(_mutex);
    return _weakCache.size();
}

size_t ResourceCache::graceCount() const
{
    std::lock_guard<std::mutex> lock(_mutex);
    return _graceCache.size();
}

CacheStats ResourceCache::stats() const
{
    std::lock_guard<std::mutex> lock(_mutex);
    CacheStats s;
    s.memoryBytes = _memoryUsage;
    s.memoryBudget = _config.maxMemoryBytes;
    s.strongCount = _strongCache.size();
    s.weakCount = _weakCache.size();
    s.graceCount = _graceCache.size();
    s.hitCount = _hitCount;
    s.missCount = _missCount;
    s.resurrectCount = _resurrectCount;
    return s;
}

std::vector<ResourceCache::SnapshotEntry> ResourceCache::snapshotStrong() const
{
    std::lock_guard<std::mutex> lock(_mutex);
    std::vector<SnapshotEntry> out;
    out.reserve(_strongCache.size());
    for (const auto& [path, resource] : _strongCache) {
        SnapshotEntry e;
        e.path = path;
        e.type = resource ? resource->getType() : std::string{};
        e.sizeInBytes = resource ? resource->sizeInBytes() : 0;
        out.push_back(std::move(e));
    }
    return out;
}

std::vector<std::pair<std::string, std::shared_ptr<IResource>>> ResourceCache::snapshotLive() const
{
    std::lock_guard lock(_mutex);
    std::vector<std::pair<std::string, std::shared_ptr<IResource>>> snapshot;
    snapshot.reserve(_weakCache.size());
    for (const auto& [path, weak] : _weakCache) {
        if (auto resource = weak.lock()) {
            snapshot.emplace_back(path, std::move(resource));
        }
    }
    return snapshot;
}

} // namespace ayt::resource
