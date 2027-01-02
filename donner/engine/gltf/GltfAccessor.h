#pragma once
/// @file

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "donner/base/json/JsonValue.h"
#include "donner/engine/gltf/GltfError.h"
#include "donner/engine/gltf/GltfLimits.h"
#include "donner/engine/gltf/GltfTypes.h"

namespace donner::engine::details {

/// Validated raw glTF buffer storage.
struct ParsedBuffer {
  std::vector<std::uint8_t> bytes;
};

/// Validated glTF bufferView slice metadata.
struct ParsedBufferView {
  std::size_t bufferIndex = 0u;
  std::size_t byteOffset = 0u;
  std::size_t byteLength = 0u;
  std::size_t byteStride = 0u;
};

/// Validated glTF sparse accessor override metadata.
struct ParsedSparse {
  std::size_t count = 0u;
  std::size_t indicesBufferView = 0u;
  std::size_t indicesByteOffset = 0u;
  std::uint32_t indicesComponentType = 0u;
  std::size_t valuesBufferView = 0u;
  std::size_t valuesByteOffset = 0u;
};

/// Validated glTF accessor metadata.
struct ParsedAccessor {
  std::optional<std::size_t> bufferViewIndex;
  std::size_t byteOffset = 0u;
  std::uint32_t componentType = 0u;
  std::uint32_t componentSize = 0u;
  std::uint32_t numComponents = 0u;
  std::size_t count = 0u;
  bool normalized = false;
  std::optional<ParsedSparse> sparse;
};

/// Binary buffers, bufferViews, and accessors parsed from one glTF 2.0 document.
struct GltfBinaryState {
  std::vector<ParsedBuffer> buffers;
  std::vector<ParsedBufferView> bufferViews;
  std::vector<ParsedAccessor> accessors;
};

/// Parses and validates `buffers`, `bufferViews`, and `accessors` against \p options.limits.
[[nodiscard]] std::optional<GltfError> ParseBinaryResources(
    const donner::json::JsonValue& root, std::optional<std::span<const std::uint8_t>> glbBinChunk,
    const GltfLoadOptions& options, GltfBinaryState& outState);

/// Returns a bounded view of bufferView \p bufferViewIndex, or an error if out of range.
[[nodiscard]] std::optional<std::span<const std::uint8_t>> GetBufferViewSpan(
    const GltfBinaryState& state, std::size_t bufferViewIndex);

/// Reads an accessor as tightly packed floats (`count * expectedComponents`), applying sparse data.
[[nodiscard]] std::optional<GltfError> ReadAccessorAsFloats(const GltfBinaryState& state,
                                                            std::size_t accessorIndex,
                                                            std::uint32_t expectedComponents,
                                                            bool allowNormalizedInt,
                                                            std::vector<float>& out);

/// Reads a `SCALAR` unsigned integer index accessor, rejecting any index `>= maxVertexCount`.
[[nodiscard]] std::optional<GltfError> ReadAccessorAsIndices(const GltfBinaryState& state,
                                                             std::size_t accessorIndex,
                                                             std::size_t maxVertexCount,
                                                             std::vector<std::uint32_t>& out);

/// Reads a `VEC4` `UNSIGNED_BYTE` or `UNSIGNED_SHORT` skinning joint accessor.
[[nodiscard]] std::optional<GltfError> ReadAccessorAsJoints(
    const GltfBinaryState& state, std::size_t accessorIndex,
    std::vector<std::array<std::uint16_t, 4>>& out);

/// Reads a `MAT4` `FLOAT` accessor (used for skin `inverseBindMatrices`).
[[nodiscard]] std::optional<GltfError> ReadAccessorAsMat4s(const GltfBinaryState& state,
                                                           std::size_t accessorIndex,
                                                           std::vector<Mat4f>& out);

}  // namespace donner::engine::details
