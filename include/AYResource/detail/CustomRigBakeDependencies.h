#pragma once

#include <AYAssetFormat/AssetFormat.h>
#include <AYIO/File.h>
#include <AYIO/PathSafety.h>
#include <nlohmann/json.hpp>

#include <filesystem>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace ayt::resource::detail {

// Cooked scene imports describe forward clip/mask links on the skeleton
// and reverse skeleton links on each mesh. Explicit non-imported dependencies
// can also be supplied by the bake caller.
inline bool discoverCustomRigDependencies(
    const std::filesystem::path& skeleton, std::vector<std::filesystem::path>& dependencies,
    std::string& error)
{
    namespace fs = std::filesystem;
    using ayt::asset_format::Id;
    using ayt::asset_format::matchesPath;
    using Json = nlohmann::json;
    auto skeletonSidecar = skeleton;
    skeletonSidecar.replace_extension(".dep");
    try {
        if (!fs::exists(skeletonSidecar)) return true;
        const auto load = [](const fs::path& sidecar) {
            return Json::parse(ayt::io::File::readAllText(sidecar.string()));
        };
        const Json skeletonMetadata = load(skeletonSidecar);
        std::string sourceKey;
        fs::path root;
        for (const auto& resource : skeletonMetadata.at("resources")) {
            const auto key = resource.value("path", std::string{});
            if (resource.value("type", std::string{}) != "Skeleton"
                || !ayt::io::path::isPortableRelative(key)) continue;
            const fs::path relative = fs::u8path(key);
            fs::path candidate = skeleton;
            for (const auto& component : relative) {
                (void)component;
                candidate = candidate.parent_path();
            }
            if ((candidate / relative).lexically_normal() != skeleton.lexically_normal()) continue;
            if (!sourceKey.empty()) throw std::runtime_error("Ambiguous skeleton sidecar identity.");
            sourceKey = key;
            root = candidate;
        }
        if (sourceKey.empty()) throw std::runtime_error("No matching skeleton identity in its sidecar.");
        std::set<fs::path> found;
        for (const auto& link : skeletonMetadata.at("dependencies")) {
            if (link.value("from", std::string{}) != sourceKey) continue;
            const auto to = link.value("to", std::string{});
            if (!matchesPath(to, Id::Animation) && !matchesPath(to, Id::SkeletonMask)) continue;
            if (!ayt::io::path::isPortableRelative(to))
                throw std::runtime_error("Skeleton dependency is not a portable asset path.");
            found.insert((root / fs::u8path(to)).lexically_normal());
        }
        for (const auto& entry : fs::recursive_directory_iterator(root)) {
            if (!entry.is_regular_file() || !matchesPath(entry.path().string(), Id::Mesh)) continue;
            auto sidecar = entry.path();
            sidecar.replace_extension(".dep");
            if (!fs::is_regular_file(sidecar)) continue;
            const auto meshKey = entry.path().lexically_relative(root).generic_string();
            const auto metadata = load(sidecar);
            for (const auto& link : metadata.at("dependencies")) {
                if (link.value("from", std::string{}) == meshKey
                    && link.value("to", std::string{}) == sourceKey) {
                    found.insert(entry.path().lexically_normal());
                    break;
                }
            }
        }
        dependencies.assign(found.begin(), found.end());
        return true;
    } catch (const std::exception& failure) {
        error = "Could not resolve custom skeleton dependency closure: " + std::string(failure.what());
        return false;
    }
}

} // namespace ayt::resource::detail
