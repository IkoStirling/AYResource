#pragma once

#include <AYIO/PathSafety.h>
#include <AYResource/IConverter.h>
#include <nlohmann/json.hpp>

#include <array>
#include <cmath>
#include <unordered_set>

namespace ayt::resource::detail {

inline nlohmann::json writeModelNodes(const std::vector<ConversionResult::ModelNode>& nodes)
{
    auto result = nlohmann::json::array();
    for (const auto& node : nodes) {
        result.push_back({
            {"name", node.name},
            {"parent", node.parent},
            {"position", {node.position.x, node.position.y, node.position.z}},
            {"rotation", {node.rotation.x, node.rotation.y, node.rotation.z, node.rotation.w}},
            {"scale", {node.scale.x, node.scale.y, node.scale.z}},
            {"mesh", node.meshPath}
        });
    }
    return result;
}

inline bool readModelNodes(const nlohmann::json& value, ConversionResult& conversion)
{
    if (!value.is_array() || value.empty()) return false;
    std::unordered_set<std::string> remainingMeshes;
    std::string meshRole;
    for (const auto& resource : conversion.resources) {
        if (resource.type != "Mesh") continue;
        if (resource.role != "StaticMesh" && resource.role != "SkinnedMesh") return false;
        if (!meshRole.empty() && resource.role != meshRole) return false;
        meshRole = resource.role;
        if (!remainingMeshes.insert(resource.path).second) return false;
    }
    if (remainingMeshes.empty()) return false;

    for (const auto& entry : value) {
        ConversionResult::ModelNode node;
        node.name = entry.at("name").get<std::string>();
        if (node.name.empty() || node.name.find('\0') != std::string::npos) return false;
        const auto& parent = entry.at("parent");
        if (!parent.is_number_integer()) return false;
        const auto parentIndex = parent.get<std::int64_t>();
        if (parentIndex < -1 || parentIndex >= static_cast<std::int64_t>(conversion.modelNodes.size())) {
            return false;
        }
        node.parent = static_cast<std::int32_t>(parentIndex);
        const auto position = entry.at("position").get<std::array<float, 3>>();
        const auto rotation = entry.at("rotation").get<std::array<float, 4>>();
        const auto scale = entry.at("scale").get<std::array<float, 3>>();
        for (const auto scalar : {position[0], position[1], position[2],
                                  rotation[0], rotation[1], rotation[2], rotation[3],
                                  scale[0], scale[1], scale[2]}) {
            if (!std::isfinite(scalar)) return false;
        }
        const float rotationNorm = rotation[0] * rotation[0] + rotation[1] * rotation[1]
            + rotation[2] * rotation[2] + rotation[3] * rotation[3];
        if (std::abs(rotationNorm - 1.0f) > 1.0e-3f) return false;
        node.position = {position[0], position[1], position[2]};
        node.rotation = {rotation[0], rotation[1], rotation[2], rotation[3]};
        node.scale = {scale[0], scale[1], scale[2]};
        node.meshPath = entry.at("mesh").get<std::string>();
        if (!node.meshPath.empty()
            && (!ayt::io::path::isPortableRelative(node.meshPath)
                || remainingMeshes.erase(node.meshPath) != 1)) {
            return false;
        }
        conversion.modelNodes.push_back(std::move(node));
    }
    return remainingMeshes.empty();
}

} // namespace ayt::resource::detail
