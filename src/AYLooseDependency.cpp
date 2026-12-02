#include "AYResource/LooseDependency.h"
#include "LooseDependencySidecar.h"
#include <AYAssetFormat/AssetFormat.h>

#include "AYResource/AssetPath.h"
#include "AYResource/assetsDefs/IMesh.h"
#include "AYResource/assetsDefs/IMaterial.h"
#include "AYResource/assetsDefs/ITilemap.h"
#include "AYResource/IntermediateAsset.h"
#include "AYResource/assetsImpl/Material.h"

#include <AYIO/File.h>
#include <AYIO/Path.h>

namespace ayt::resource
{

namespace detail {

bool matchesDependencyOwner(const std::string& assetPath, const std::string& refPath)
{
    if (refPath.empty()) return false;
    const std::string normAsset = ayt::io::path::normalize(assetPath);
    const std::string normRef = ayt::io::path::normalize(refPath);
    if (normAsset == normRef) {
        return true;
    }
    if (normRef.empty() || normRef == "." || ayt::io::path::isAbsolute(normRef) ||
        normAsset.size() <= normRef.size()) {
        return false;
    }
    const auto offset = normAsset.size() - normRef.size();
    const char separator = normAsset[offset - 1];
    return (separator == '/' || separator == '\\') &&
           normAsset.compare(offset, normRef.size(), normRef) == 0;
}

std::vector<ConversionResult::Dependency> readDependencySidecar(const std::string& assetPath)
{
    const auto& format = ayt::asset_format::describe(ayt::asset_format::Id::ImportDependency);
    const std::string canonical = looseDependencySidecarPath(assetPath);
    if (ayt::io::File::exists(canonical)) {
        return ConversionResult::fromJson(ayt::io::File::readAllText(canonical)).dependencies;
    }
    const std::string stem = canonical.substr(0, canonical.size() - format.suffix.size());
    for (const auto alias : format.readAliases) {
        std::string existing = stem;
        existing += alias;
        if (ayt::io::File::exists(existing)) {
            return ConversionResult::fromJson(ayt::io::File::readAllText(existing)).dependencies;
        }
    }
    return {};
}

} // namespace detail

namespace {

bool isTextureParamType(MaterialParamType type)
{
    return type == MaterialParamType::Texture2D
        || type == MaterialParamType::Texture3D
        || type == MaterialParamType::TextureCube;
}

void pushUniqueResolved(std::vector<std::string>& out,
                        const std::string& assetPath,
                        const char* ref)
{
    if (ref == nullptr || ref[0] == '\0') {
        return;
    }
    const std::string resolved = resolveAssetPath(assetPath, ref);
    if (resolved.empty()) {
        return;
    }
    for (const std::string& existing : out) {
        if (existing == resolved) {
            return;
        }
    }
    out.push_back(resolved);
}

} // namespace

std::string looseDependencySidecarPath(const std::string& assetPath)
{
    const std::string dir = ayt::io::path::directory(assetPath);
    const std::string stem = ayt::io::path::stem(assetPath);
    if (!dir.empty() && dir != ".") {
        return ayt::io::path::join(dir, ayt::asset_format::appendSuffix(stem, ayt::asset_format::Id::ImportDependency));
    }
    return ayt::asset_format::appendSuffix(stem, ayt::asset_format::Id::ImportDependency);
}

std::vector<std::string> collectLooseDependencies(const std::string& assetPath)
{
    std::vector<std::string> resolved;
    for (const auto& dep : detail::readDependencySidecar(assetPath)) {
        if (detail::matchesDependencyOwner(assetPath, dep.from)) {
            pushUniqueResolved(resolved, assetPath, dep.to.c_str());
        }
    }
    return resolved;
}

std::vector<std::string> collectIntrinsicDependencies(const std::string& assetPath,
                                                      const IResource& resource)
{
    std::vector<std::string> resolved;

    if (const auto* mesh = dynamic_cast<const IMesh*>(&resource)) {
        const UInt32 slotCount = mesh->getMaterialSlotCount();
        for (UInt32 i = 0; i < slotCount; ++i) {
            pushUniqueResolved(resolved, assetPath, mesh->getMaterialSlot(i));
        }
        return resolved;
    }

    if (const auto* material = dynamic_cast<const IMaterial*>(&resource)) {
        // Concrete Material exposes forEachParameter; IMaterial only has named getters.
        if (const auto* concrete = dynamic_cast<const Material*>(material)) {
            concrete->forEachParameter([&](const char* name, MaterialParamType type) {
                if (!isTextureParamType(type)) {
                    return;
                }
                pushUniqueResolved(resolved, assetPath, concrete->getTexture(name));
            });
        }
        return resolved;
    }

    if (const auto* tilemap = dynamic_cast<const ITilemap*>(&resource)) {
        const UInt32 atlasCount = tilemap->getAtlasCount();
        const TilemapAtlasEntry* atlases = tilemap->getAtlasEntries();
        if (atlasCount > 0u && atlases == nullptr) {
            return resolved;
        }
        for (UInt32 i = 0u; i < atlasCount; ++i) {
            pushUniqueResolved(resolved, assetPath, atlases[i].sourcePath);
        }
        return resolved;
    }

    (void)assetPath;
    return resolved;
}

} // namespace ayt::resource
