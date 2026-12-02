#include "AYResource/Loader/AnimationLoader.h"
#include <AYAssetFormat/AssetFormat.h>
#include <filesystem>
#include <fstream>

namespace ayt::resource
{

AnimationLoader::AnimationLoader() = default;

bool AnimationLoader::canLoad(const std::string& path) const {
    return ayt::asset_format::matchesPath(path, ayt::asset_format::Id::Animation);
}

std::shared_ptr<IResource> AnimationLoader::load(const std::string& path) {
    constexpr auto mode = std::ios::binary | std::ios::ate;
    std::ifstream file;
    try {
        file.open(std::filesystem::u8path(path), mode);
    } catch (const std::filesystem::filesystem_error&) {
        // Preserve callers that pass the platform's legacy narrow path.
        file.open(path, mode);
    }
    if (!file) {
        return nullptr;
    }

    const auto length = file.tellg();
    if (length <= 0) {
        return nullptr;
    }
    std::vector<UInt8> data(static_cast<size_t>(length));
    file.seekg(0, std::ios::beg);
    if (!file.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(data.size()))) {
        return nullptr;
    }

    return loadFromBinary(data.data(), data.size());
}

std::shared_ptr<IResource> AnimationLoader::loadFromBinary(const void* data, size_t size) {
    auto animation = std::make_shared<Animation>();
    if (!animation->loadFromBinary(data, size)) {
        return nullptr;
    }
    return animation;
}

std::shared_ptr<IResource> AnimationLoader::loadAsync(const std::string& path,
    std::function<void(std::shared_ptr<IResource>)> callback) {
    auto animation = load(path);
    if (callback) {
        callback(animation);
    }
    return animation;
}

} // namespace ayt::resource
