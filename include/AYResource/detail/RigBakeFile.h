#pragma once

#include <AYStorage/Guid.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

namespace ayt::resource::detail {

inline std::filesystem::path rigNativePath(std::string_view path)
{
    try {
        return std::filesystem::u8path(path.begin(), path.end());
    } catch (const std::filesystem::filesystem_error&) {
        // Retain compatibility for callers using a legacy platform path.
        return std::filesystem::path(std::string(path));
    }
}

inline std::string rigPathUtf8(const std::filesystem::path& path)
{
    const auto value = path.generic_u8string();
    return {value.begin(), value.end()};
}

inline std::vector<std::uint8_t> readRigFile(const std::filesystem::path& path)
{
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    const auto length = input.tellg();
    if (length <= 0) return {};
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(length));
    input.seekg(0);
    if (!input.read(reinterpret_cast<char*>(bytes.data()),
                    static_cast<std::streamsize>(bytes.size()))) return {};
    return bytes;
}

inline ayt::math::FGuid rigFileGuid(const std::filesystem::path& path)
{
    const auto bytes = readRigFile(path);
    return bytes.empty() ? ayt::math::FGuid{}
        : ayt::storage::Guid::computeFromData(bytes.data(), bytes.size());
}

} // namespace ayt::resource::detail
