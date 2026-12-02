#include "AYResource/Loader/MaterialFile.h"
#include "AYResource/Loader/MaterialLoader.h"
#include <cstring>
#include <limits>

namespace ayt::resource
{

// ===== Material 文件头 (多材质格式) =====
#pragma pack(push, 1)
struct MaterialFileHeader {
    UInt32 magic;              // 'AYMT'
    UInt16 version;            // v2 permits String, v3 adds a 32-bit count after this header
    UInt8  flags;              // 标志
    UInt8  materialCount;       // 材质数量
    UInt32 totalSize;         // 后续所有材质数据的总大小
};
#pragma pack(pop)

bool MaterialFile::saveToBinary(std::vector<UInt8>& outData) const {
    constexpr size_t maxField = (std::numeric_limits<UInt32>::max)();
    constexpr size_t maxLegacyCount = (std::numeric_limits<UInt8>::max)();
    if (_materials.empty() || _materials.size() > maxField) return false;

    // 计算总大小
    size_t totalMaterialsSize = 0;
    std::vector<std::vector<UInt8>> allMatData;
    allMatData.reserve(_materials.size());

    for (const auto& mat : _materials) {
        std::vector<UInt8> matData;
        if (!mat || !mat->saveToMaterialData(matData) ||
            matData.size() > maxField - totalMaterialsSize) {
            return false;
        }
        totalMaterialsSize += matData.size();
        allMatData.push_back(std::move(matData));
    }

    const bool extendedCount = _materials.size() > maxLegacyCount;
    const size_t headerSize = sizeof(MaterialFileHeader) + (extendedCount ? sizeof(UInt32) : 0);
    if (totalMaterialsSize > outData.max_size() - headerSize) return false;
    const size_t totalSize = headerSize + totalMaterialsSize;
    outData.resize(totalSize);

    // 写入 Header
    MaterialFileHeader header;
    std::memset(&header, 0, sizeof(header));
    header.magic = 0x544D5941;  // 'AYMT'
    header.version = extendedCount ? 3 : 2;
    header.flags = 0;
    header.materialCount = extendedCount ? 0 : static_cast<UInt8>(_materials.size());
    header.totalSize = static_cast<UInt32>(totalMaterialsSize);

    UInt8* ptr = outData.data();
    std::memcpy(ptr, &header, sizeof(header));
    ptr += sizeof(header);
    if (extendedCount) {
        const auto count = static_cast<UInt32>(_materials.size());
        std::memcpy(ptr, &count, sizeof(count));
        ptr += sizeof(count);
    }

    // 写入每个材质数据段
    for (size_t i = 0; i < allMatData.size(); i++) {
        const auto& matData = allMatData[i];
        std::memcpy(ptr, matData.data(), matData.size());
        ptr += matData.size();
    }

    return true;
}

bool MaterialFile::loadFromBinary(const void* data, size_t size) {
    if (!data || size < sizeof(MaterialFileHeader)) {
        return false;
    }

    const UInt8* ptr = static_cast<const UInt8*>(data);
    const MaterialFileHeader* header = reinterpret_cast<const MaterialFileHeader*>(ptr);

    if (header->magic != 0x544D5941
        || header->version < 1 || header->version > 3) {
        return false;
    }

    ptr += sizeof(MaterialFileHeader);
    size_t remaining = size - sizeof(MaterialFileHeader);
    UInt32 count = header->materialCount;
    if (header->version == 3) {
        if (count != 0 || remaining < sizeof(count)) return false;
        std::memcpy(&count, ptr, sizeof(count));
        ptr += sizeof(count);
        remaining -= sizeof(count);
    }
    // Even the legacy entry uses at least three lengths and a parameter count.
    constexpr size_t minMaterialBytes = 16;
    if (remaining != header->totalSize || count == 0 || count > remaining / minMaterialBytes) {
        return false;
    }

    std::vector<std::shared_ptr<Material>> materials;
    for (UInt32 i = 0; i < count; i++) {
        auto mat = std::make_shared<Material>();
        if (!mat->loadFromMaterialData(ptr, remaining)) {
            return false;
        }
        const size_t consumed = mat->getMaterialDataSize();
        if (consumed == 0 || consumed > remaining) {
            return false;
        }
        materials.push_back(std::move(mat));
        ptr += consumed;
        remaining -= consumed;
    }

    if (remaining != 0) return false;
    _materials = std::move(materials);
    return true;
}

size_t MaterialFile::sizeInBytes() const {
    size_t total = sizeof(MaterialFileHeader);
    if (_materials.size() > (std::numeric_limits<UInt8>::max)()) total += sizeof(UInt32);
    for (const auto& mat : _materials) {
        total += mat->getMaterialDataSize();
    }
    return total;
}

} // namespace ayt::resource
