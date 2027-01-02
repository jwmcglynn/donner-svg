#pragma once
/// @file

#include <cstdint>
#include <filesystem>
#include <optional>
#include <variant>
#include <vector>

#include "donner/engine/gltf/GltfError.h"
#include "donner/engine/gltf/GltfTypes.h"

namespace donner::engine {

/// Result type returned when serializing a glTF 2.0 binary container (GLB).
using GlbWriteResult = std::variant<std::vector<std::uint8_t>, GltfError>;

/**
 * Serializes \ref GltfAsset, \ref GltfMesh, or \ref GltfPrimitive values to glTF 2.0 binary
 * (`.glb`) containers.
 */
class GltfWriter {
public:
  /**
   * Serializes a complete \ref GltfAsset into a self-contained GLB 2.0 byte buffer.
   *
   * Meshes, materials, textures, samplers, images (PNG/JPEG encoded bytes or RGBA8 pixels encoded
   * as lossless PNG), scene graph nodes, skins, and animations are packed into the JSON and BIN
   * chunks.
   *
   * @param asset Asset to serialize.
   * @return GLB byte buffer on success, or \ref GltfError if the asset contains invalid references
   *   or non-finite values.
   */
  [[nodiscard]] static GlbWriteResult WriteGlb(const GltfAsset& asset);

  /**
   * Convenience wrapper that packs a single \ref GltfMesh (with optional \ref GltfMaterial) into a
   * GLB 2.0 byte buffer.
   *
   * @param mesh Mesh to serialize.
   * @param material Optional material applied to primitives without a material index.
   * @return GLB byte buffer on success, or \ref GltfError on failure.
   */
  [[nodiscard]] static GlbWriteResult WriteMeshGlb(const GltfMesh& mesh,
                                                   const GltfMaterial* material = nullptr);

  /**
   * Convenience wrapper that packs a single \ref GltfPrimitive into a GLB 2.0 byte buffer.
   *
   * @param primitive Triangle primitive to serialize.
   * @param name Optional mesh/node name.
   * @param material Optional material.
   * @return GLB byte buffer on success, or \ref GltfError on failure.
   */
  [[nodiscard]] static GlbWriteResult WritePrimitiveGlb(const GltfPrimitive& primitive,
                                                        std::string name = {},
                                                        const GltfMaterial* material = nullptr);

  /**
   * Serializes \p asset to GLB and writes it to \p path on disk.
   *
   * @param path Output file path.
   * @param asset Asset to write.
   * @return `std::nullopt` on success, or \ref GltfError on failure.
   */
  [[nodiscard]] static std::optional<GltfError> WriteGlbFile(const std::filesystem::path& path,
                                                             const GltfAsset& asset);

  /**
   * Encodes tightly packed RGBA8 pixels into an uncompressed, spec-compliant PNG file.
   *
   * @param width Image width in pixels (must be > 0).
   * @param height Image height in pixels (must be > 0).
   * @param rgba Pixel buffer of exactly `width * height * 4` bytes.
   * @return PNG bytes on success, or \ref GltfError on invalid dimensions.
   */
  [[nodiscard]] static GlbWriteResult EncodeRgbaPng(std::uint32_t width, std::uint32_t height,
                                                    const std::vector<std::uint8_t>& rgba);
};

}  // namespace donner::engine
