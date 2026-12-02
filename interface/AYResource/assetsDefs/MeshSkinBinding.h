#pragma once

#include "AYResource/assetsDefs/IMesh.h"

#include <array>
#include <cmath>
#include <cstring>
#include <optional>

namespace ayt::resource {

// The optional SBSP chunk stores one row-major affine matrix from this mesh's
// bind coordinates to the skeleton's reference mesh. To skin in mesh space,
// apply its inverse on the left and this matrix on the right of the joint pose.
inline constexpr UInt32 kMeshSkinBindingChunk = 0x50534253u; // 'SBSP'
using MeshSkinBindingPayload = std::array<Float32, 16>;

inline std::optional<ayt::math::Float4x4>
decodeMeshSkinBinding(const void* data, UInt32 size)
{
    if (data == nullptr || size != sizeof(MeshSkinBindingPayload)) return std::nullopt;
    MeshSkinBindingPayload values{};
    std::memcpy(values.data(), data, sizeof(values));
    for (const Float32 value : values) {
        if (!std::isfinite(value)) return std::nullopt;
    }
    if (values[12] != 0.0f || values[13] != 0.0f || values[14] != 0.0f
        || values[15] != 1.0f) return std::nullopt;
    const ayt::math::Float4x4 matrix(values.data());
    const auto inverse = matrix.inverse();
    const auto identity = matrix * inverse;
    for (int row = 0; row < 4; ++row) {
        for (int column = 0; column < 4; ++column) {
            const float expected = row == column ? 1.0f : 0.0f;
            if (!std::isfinite(identity(row, column))
                || std::abs(identity(row, column) - expected) > 1e-4f) return std::nullopt;
        }
    }
    return matrix;
}

inline std::optional<ayt::math::Float4x4> meshSkinBinding(const IMesh& mesh)
{
    for (UInt32 index = 0; index < mesh.getExtensionCount(); ++index) {
        const auto* extension = mesh.getExtension(index);
        if (extension != nullptr && extension->type == kMeshSkinBindingChunk) {
            return decodeMeshSkinBinding(extension->data, extension->size);
        }
    }
    return std::nullopt;
}

} // namespace ayt::resource
