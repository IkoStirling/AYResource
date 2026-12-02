#pragma once

#include <assimp/IOStream.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace ayt::resource::detail {
namespace gltf_input {

using Json = nlohmann::json;

inline std::optional<size_t> indexOf(const Json& item, const char* key, size_t count)
{
    if (!item.is_object()) return std::nullopt;
    const auto value = item.find(key);
    if (value == item.end() || !value->is_number_unsigned()) return std::nullopt;
    const auto index = value->get<uint64_t>();
    return index < count ? std::optional<size_t>(static_cast<size_t>(index)) : std::nullopt;
}

inline bool distinguishSkins(Json& document)
{
    if (!document.is_object()) return false;
    const auto nodes = document.find("nodes");
    const auto meshes = document.find("meshes");
    const auto skins = document.find("skins");
    if (nodes == document.end() || !nodes->is_array()
        || meshes == document.end() || !meshes->is_array()
        || skins == document.end() || !skins->is_array() || skins->empty()) {
        return false;
    }

    const size_t sourceMeshCount = meshes->size();
    // Assimp assigns skin data to aiMesh. Give every distinct mesh/skin pair
    // its own declaration while sharing all accessors and buffers.
    std::unordered_set<size_t> seenMeshes;
    std::map<std::pair<size_t, size_t>, size_t> variants;
    std::unordered_set<size_t> usedSkins;
    bool changed = false;
    for (auto& node : *nodes) {
        const auto mesh = indexOf(node, "mesh", sourceMeshCount);
        if (!mesh) continue;
        const auto skin = indexOf(node, "skin", skins->size());
        if (skin) usedSkins.insert(*skin);
        if (!skin && node.contains("skin")) continue; // Leave invalid references for Assimp.
        auto [variant, inserted] = variants.emplace(
            std::pair{*mesh, skin.value_or(skins->size())}, *mesh);
        if (inserted && !seenMeshes.insert(*mesh).second) {
            variant->second = meshes->size();
            const Json declaration = (*meshes)[*mesh];
            meshes->push_back(declaration);
        }
        if (variant->second != *mesh) {
            node["mesh"] = variant->second;
            changed = true;
        }
    }

    // aiBone, animation tracks and the current cooked skeleton use names.
    // Rename only ambiguous source names that participate in joint lookup.
    // Node indices in hierarchies, skins and animation channels stay intact.
    std::unordered_set<size_t> joints;
    for (const size_t skin : usedSkins) {
        const auto& source = (*skins)[skin];
        if (!source.is_object()) continue;
        const auto list = source.find("joints");
        if (list == source.end() || !list->is_array()) continue;
        for (const auto& entry : *list) {
            if (entry.is_number_unsigned() && entry.get<uint64_t>() < nodes->size()) {
                joints.insert(entry.get<size_t>());
            }
        }
    }
    const auto nodeName = [](const Json& node) -> std::string {
        if (!node.is_object()) return {};
        const auto name = node.find("name");
        return name != node.end() && name->is_string() ? name->get<std::string>() : std::string{};
    };
    std::unordered_map<std::string, size_t> nameCounts;
    for (const auto& node : *nodes) ++nameCounts[nodeName(node)];
    std::unordered_set<std::string> jointCollisions;
    for (const auto joint : joints) {
        const auto name = nodeName((*nodes)[joint]);
        if (!name.empty() && nameCounts[name] > 1u) jointCollisions.insert(name);
    }
    for (size_t i = 0; i < nodes->size(); ++i) {
        auto& node = (*nodes)[i];
        const auto name = nodeName(node);
        if (!jointCollisions.contains(name) && !(name.empty() && joints.contains(i))) continue;
        std::string unique = name.size() < 900u ? name : std::string{};
        unique += "__ay_gltf_node_" + std::to_string(i);
        while (nameCounts.contains(unique)) unique.push_back('_');
        nameCounts.emplace(unique, 1u);
        node["name"] = std::move(unique);
        changed = true;
    }
    return changed;
}

inline uint32_t readU32(const char* bytes)
{
    const auto* input = reinterpret_cast<const unsigned char*>(bytes);
    return uint32_t(input[0]) | (uint32_t(input[1]) << 8u)
        | (uint32_t(input[2]) << 16u) | (uint32_t(input[3]) << 24u);
}

inline void appendU32(std::string& output, uint32_t value)
{
    for (unsigned shift = 0; shift < 32u; shift += 8u) {
        output.push_back(static_cast<char>((value >> shift) & 0xffu));
    }
}

struct Overlay {
    std::string prefix;
    size_t originalTail = 0;
};

inline std::optional<Overlay> makeOverlay(Assimp::IOStream& source, bool glb,
                                          std::size_t& authoredRootCount)
{
    const size_t fileSize = source.FileSize();
    size_t jsonSize = fileSize;
    constexpr size_t headerSize = 20u;
    if (glb) {
        std::array<char, headerSize> header{};
        constexpr uint32_t jsonChunk = 0x4e4f534au;
        if (source.Read(header.data(), 1u, header.size()) != header.size()
            || std::memcmp(header.data(), "glTF", 4u) != 0
            || readU32(header.data() + 4u) != 2u
            || readU32(header.data() + 8u) != fileSize
            || readU32(header.data() + 16u) != jsonChunk) {
            return std::nullopt;
        }
        jsonSize = readU32(header.data() + 12u);
        if (jsonSize > fileSize - headerSize || jsonSize % 4u != 0u) return std::nullopt;
    }
    std::string json(jsonSize, '\0');
    if (source.Read(json.data(), 1u, json.size()) != json.size()) return std::nullopt;
    auto document = Json::parse(json, nullptr, false);
    if (!document.is_object()) return std::nullopt;
    const auto scenes = document.find("scenes");
    if (scenes != document.end() && scenes->is_array() && !scenes->empty()) {
        const auto scene = indexOf(document, "scene", scenes->size());
        if (scene || !document.contains("scene")) {
            const auto& active = (*scenes)[scene.value_or(0)];
            if (active.is_object()) {
                const auto roots = active.find("nodes");
                if (roots != active.end() && roots->is_array()) authoredRootCount = roots->size();
            }
        }
    }
    if (!distinguishSkins(document)) return std::nullopt;

    auto serial = document.dump();
    if (!glb) return Overlay{std::move(serial), fileSize};
    serial.append((4u - serial.size() % 4u) % 4u, ' ');
    const size_t tail = headerSize + jsonSize;
    const size_t tailSize = fileSize - tail;
    if (serial.size() > (std::numeric_limits<uint32_t>::max)() - headerSize - tailSize) {
        return std::nullopt;
    }
    std::string replacement("glTF");
    appendU32(replacement, 2u);
    appendU32(replacement, static_cast<uint32_t>(headerSize + serial.size() + tailSize));
    appendU32(replacement, static_cast<uint32_t>(serial.size()));
    appendU32(replacement, 0x4e4f534au);
    replacement += serial;
    return Overlay{std::move(replacement), tail};
}

// Stream only the rewritten JSON prefix from memory. A GLB's BIN and other
// chunks still come from the original stream, regardless of their size.
class OverlayStream final : public Assimp::IOStream {
public:
    OverlayStream(std::unique_ptr<Assimp::IOStream> source, std::shared_ptr<const Overlay> overlay)
        : _source(std::move(source)), _overlay(std::move(overlay)),
          _size(_overlay->prefix.size() + _source->FileSize() - _overlay->originalTail) {}

    size_t Read(void* destination, size_t size, size_t count) override {
        if (!size) return 0u;
        size_t remaining = std::min(count, (_size - _position) / size) * size;
        auto* out = static_cast<char*>(destination);
        const size_t start = _position;
        if (remaining && _position < _overlay->prefix.size()) {
            const size_t bytes = std::min(remaining, _overlay->prefix.size() - _position);
            std::memcpy(out, _overlay->prefix.data() + _position, bytes);
            _position += bytes;
            remaining -= bytes;
            out += bytes;
        }
        if (remaining) {
            const size_t offset = _overlay->originalTail + _position - _overlay->prefix.size();
            if (_source->Seek(offset, aiOrigin_SET) == aiReturn_SUCCESS) {
                _position += _source->Read(out, 1u, remaining);
            }
        }
        return (_position - start) / size;
    }
    size_t Write(const void*, size_t, size_t) override { return 0; }
    aiReturn Seek(size_t offset, aiOrigin origin) override {
        if (origin == aiOrigin_SET && offset <= _size) {
            _position = offset;
        } else if (origin == aiOrigin_CUR && offset <= _size - _position) {
            _position += offset;
        } else if (origin == aiOrigin_CUR && size_t(0) - offset <= _position) {
            _position -= size_t(0) - offset;
        } else if (origin == aiOrigin_END && size_t(0) - offset <= _size) {
            _position = _size - (size_t(0) - offset);
        } else {
            return aiReturn_FAILURE;
        }
        return aiReturn_SUCCESS;
    }
    size_t Tell() const override { return _position; }
    size_t FileSize() const override { return _size; }
    void Flush() override {}

private:
    std::unique_ptr<Assimp::IOStream> _source;
    std::shared_ptr<const Overlay> _overlay;
    size_t _size;
    size_t _position = 0u;
};

} // namespace gltf_input
} // namespace ayt::resource::detail
