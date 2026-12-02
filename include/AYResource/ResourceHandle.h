#pragma once
#include <memory>
#include <string>
#include <functional>
#include <utility>

#include "AYResource/ResourceCache.h"

namespace ayt::resource
{

class IResource;

// ============================================================
// ResourceHandle - 延迟加载句柄（带引用计数）
// ============================================================
//
// P1 Reference Counting:
// - ResourceHandle 在创建时向 ResourceCache 注册
// - ResourceCache 跟踪每个资源路径的 handle 数量
// - 有 active handles 的资源受 LRU 保护，不会被 eviction
// - 当所有 handles 被销毁后，资源变为可驱逐状态
//
// 使用方式:
//   auto handle = rm.createHandle<IMesh>("player.aymesh");
//   auto mesh = handle->get();  // 获取资源（如果未加载则加载）
//   // handle 销毁时，自动减少引用计数
//
template<typename T>
class ResourceHandle : public std::enable_shared_from_this<ResourceHandle<T>> {
public:
    using Ptr = std::shared_ptr<ResourceHandle<T>>;
    using WPtr = std::weak_ptr<ResourceHandle<T>>;
    using LoadCallback = std::function<std::shared_ptr<IResource>(const std::string& path)>;

    ResourceHandle(const std::string& _path, ResourceCache* cache, LoadCallback loader, bool lazyLoad = true);
    /// Value copies register their own pin with the cache.
    ResourceHandle(const ResourceHandle& other);
    ResourceHandle& operator=(const ResourceHandle& other);
    ~ResourceHandle();

    // Force load if not loaded
    std::shared_ptr<T> get();

    // Check if loaded
    bool isLoaded() const {
        return resource != nullptr && resource->isLoaded();
    }

    // Get path
    const std::string& getPath() const { return path; }

    // Set load callback (for deferred callback setting)
    void setOnLoaded(std::function<void(std::shared_ptr<T>)> callback) {
        onLoaded = callback;
    }

    // Conversion to shared_ptr<T>
    std::shared_ptr<T> operator->() { return get(); }
    std::shared_ptr<T> operator*() { return get(); }

private:
    void loadNow();

    std::string path;
    ResourceCache* cache = nullptr;  // Pointer to manager's cache (not owned)
    LoadCallback loaderCallback;     // Callback to load resource if not in cache
    bool lazyLoad = true;
    std::shared_ptr<T> resource;
    std::function<void(std::shared_ptr<T>)> onLoaded;
};

// Forward declaration
class ResourceManager;

// ============================================================
// ResourceHandle - Template Implementation
// ============================================================

template<typename T>
ResourceHandle<T>::ResourceHandle(const std::string& _path, ResourceCache* _cache, LoadCallback _loader, bool _lazyLoad)
    : path(_path)
    , cache(_cache)
    , loaderCallback(std::move(_loader))
    , lazyLoad(_lazyLoad)
{
    if (cache) {
        cache->registerHandle(path);
    }
}

template<typename T>
ResourceHandle<T>::ResourceHandle(const ResourceHandle& other)
    : std::enable_shared_from_this<ResourceHandle<T>>()
    , path(other.path)
    , cache(other.cache)
    , loaderCallback(other.loaderCallback)
    , lazyLoad(other.lazyLoad)
    , resource(other.resource)
    , onLoaded(other.onLoaded)
{
    if (cache) {
        cache->registerHandle(path);
    }
}

template<typename T>
ResourceHandle<T>& ResourceHandle<T>::operator=(const ResourceHandle& other)
{
    if (this != &other) {
        ResourceHandle copy(other);
        using std::swap;
        swap(path, copy.path);
        swap(cache, copy.cache);
        swap(loaderCallback, copy.loaderCallback);
        swap(lazyLoad, copy.lazyLoad);
        swap(resource, copy.resource);
        swap(onLoaded, copy.onLoaded);
    }
    return *this;
}

template<typename T>
ResourceHandle<T>::~ResourceHandle() {
    if (cache) {
        cache->unregisterHandle(path);
    }
}

template<typename T>
std::shared_ptr<T> ResourceHandle<T>::get() {
    if (cache) {
        auto current = cache->get(path);
        if (current) {
            auto typed = std::dynamic_pointer_cast<T>(current);
            if (typed != resource) {
                resource = typed;
                if (typed && onLoaded) onLoaded(typed);
            }
            return typed;
        }
        resource.reset();
    }
    if (!resource) loadNow();
    return resource;
}

template<typename T>
void ResourceHandle<T>::loadNow() {
    if (resource || !loaderCallback) return;
    resource = std::dynamic_pointer_cast<T>(loaderCallback(path));
    if (!resource) return;
    if (cache) cache->putStrong(path, resource);
    if (onLoaded) onLoaded(resource);
}

} // namespace ayt::resource
