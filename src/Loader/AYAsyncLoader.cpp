#include "AYResource/AsyncLoader.h"
#include "AYResource/ResourceManager.h"

#include "AYTask/ITaskScheduler.h"
#include "AYTask/LambdaTask.h"

#include <AYEventSystem/EventBus.h>
#include <AYEventSystem/Events/ResourceEvents.h>

#include <functional>
#include <cstdio>
#include <utility>

namespace ayt::resource
{

namespace {

template<class Callback, class... Args>
void notify(const Callback& callback, Args&&... args) noexcept {
    if (!callback) return;
    try {
        callback(std::forward<Args>(args)...);
    } catch (...) {
        std::fprintf(stderr, "[AsyncLoader] Resource callback threw an exception\n");
    }
}

uint64_t pathHandle(const std::string& path)
{
    return static_cast<uint64_t>(std::hash<std::string>{}(path));
}

void postLoadOutcome(const std::string& path,
                     bool loaded,
                     bool cancelled)
{
    auto& bus = ayt::event::EventBus::instance();
    const uint64_t handle = pathHandle(path);
    if (loaded && !cancelled) {
        bus.post(ayt::event::ResourceLoadCompleteEvent{
            handle,
            /*refCount=*/1,
            /*ok=*/true});
        return;
    }
    // Cancel or load failure — Failed + Complete(ok=false) so dependents
    // that only listen to Complete still see a terminal signal.
    bus.post(ayt::event::ResourceLoadFailedEvent{
        handle,
        cancelled ? 1 : 2});
    bus.post(ayt::event::ResourceLoadCompleteEvent{
        handle,
        /*refCount=*/0,
        /*ok=*/false});
}

} // namespace

AsyncLoader::AsyncLoader()
    : AsyncLoader(ayt::task::ITaskScheduler::defaultScheduler())
{
}

AsyncLoader::AsyncLoader(ayt::task::ITaskScheduler& scheduler)
    : _scheduler(&scheduler)
{
    // Load completions can post during static shutdown. The EventBus must
    // outlive this loader even when the first load runs on a worker.
    (void)ayt::event::EventBus::instance();
}

AsyncLoader::~AsyncLoader()
{
    stopAndDrain();
}

std::shared_future<std::shared_ptr<IResource>> AsyncLoader::loadAsync(
    const std::string& path,
    std::function<void(std::shared_ptr<IResource>)> callback,
    ProgressCallback onProgress)
{
    auto load = std::make_shared<LoadTask>();
    load->path = path;
    load->callback = std::move(callback);
    load->onProgress = std::move(onProgress);

    auto future = std::shared_future<std::shared_ptr<IResource>>(load->promise.get_future());

    notify(load->onProgress, path, 0.0f);

    // NOTE: Do not call ITask::cancel() — LambdaTask skips execute() body when
    // cancelled, which would leave the promise unsatisfied. Cancellation is
    // cooperative via LoadTask::cancelled only.
    auto ayTask = std::unique_ptr<ayt::task::ITask>(ayt::task::makeTask([load]() {
        auto complete = [&](std::shared_ptr<IResource> resource, float progress,
                            bool loadFailed = false) {
            const bool cancelled = load->cancelled.load(std::memory_order_acquire);
            try {
                load->promise.set_value(resource);
            } catch (const std::future_error&) {
            }
            load->completed.store(true, std::memory_order_release);
            notify(load->onProgress, load->path, progress);
            postLoadOutcome(load->path, resource && !loadFailed, cancelled);
            notify(load->callback, std::move(resource));
        };

        notify(load->onProgress, load->path, 0.2f);

        if (load->cancelled.load(std::memory_order_acquire)) {
            complete(nullptr, 0.0f);
            return;
        }

        auto& manager = ResourceManager::instance();
        auto resource = manager._loadInternal(load->path);

        if (load->cancelled.load(std::memory_order_acquire)) {
            complete(nullptr, 0.0f);
            return;
        }

        complete(std::move(resource), 1.0f, manager.hasLoadFailed(load->path));
    }, "AYResource.AsyncLoad"));

    ayt::task::ITask* submitted = nullptr;
    {
        std::lock_guard<std::mutex> lock(_mutex);
        if (!_stopping) {
            _inflight.push_back(Inflight{load, ayTask.get()});
            submitted = ayTask.release();
        }
    }

    if (submitted) {
        _scheduler->submit(submitted);
    } else {
        load->promise.set_value(nullptr);
        notify(load->callback, std::shared_ptr<IResource>{});
    }
    return future;
}

std::shared_future<std::shared_ptr<IResource>> AsyncLoader::loadAsync(
    const std::string& path,
    std::function<void(std::shared_ptr<IResource>)> callback)
{
    return loadAsync(path, std::move(callback), nullptr);
}

void AsyncLoader::update(float /*deltaTime*/)
{
    std::lock_guard<std::mutex> lock(_mutex);
    reapCompletedUnlocked();
}

void AsyncLoader::cancel(const std::string& path)
{
    std::lock_guard<std::mutex> lock(_mutex);
    for (auto& entry : _inflight) {
        if (entry.load && entry.load->path == path) {
            entry.load->cancelled.store(true, std::memory_order_release);
        }
    }
}

void AsyncLoader::cancelAll()
{
    std::lock_guard<std::mutex> lock(_mutex);
    for (auto& entry : _inflight) {
        if (entry.load) {
            entry.load->cancelled.store(true, std::memory_order_release);
        }
    }
}

size_t AsyncLoader::pendingCount() const
{
    std::lock_guard<std::mutex> lock(_mutex);
    size_t n = 0;
    for (const auto& entry : _inflight) {
        if (entry.load && !entry.load->completed.load(std::memory_order_acquire)) {
            ++n;
        }
    }
    return n;
}

bool AsyncLoader::isLoading(const std::string& path) const
{
    std::lock_guard<std::mutex> lock(_mutex);
    for (const auto& entry : _inflight) {
        if (entry.load && entry.load->path == path
            && !entry.load->completed.load(std::memory_order_acquire)) {
            return true;
        }
    }
    return false;
}

void AsyncLoader::reapCompletedUnlocked()
{
    for (auto it = _inflight.begin(); it != _inflight.end();) {
        if (it->ayTask && it->ayTask->isComplete()) {
            delete it->ayTask;
            it->ayTask = nullptr;
            it = _inflight.erase(it);
        } else {
            ++it;
        }
    }
}

void AsyncLoader::stopAndDrain()
{
    std::vector<Inflight> toWait;
    {
        std::lock_guard<std::mutex> lock(_mutex);
        _stopping = true;
        for (auto& entry : _inflight) {
            entry.load->cancelled.store(true, std::memory_order_release);
        }
        toWait.swap(_inflight);
    }

    for (const auto& entry : toWait) {
        _scheduler->wait(entry.ayTask);
        delete entry.ayTask;
    }
}

} // namespace ayt::resource
