#pragma once
/// @file

#include <cstdint>
#include <filesystem>
#include <span>
#include <variant>

#include "donner/engine/gltf/GltfError.h"
#include "donner/engine/gltf/GltfLimits.h"
#include "donner/engine/gltf/GltfTypes.h"

namespace donner::engine {

/// Result type returned by \ref GltfImporter loading functions.
using GltfLoadResult = std::variant<GltfAsset, GltfError>;

/**
 * Importer for untrusted glTF 2.0 (`.gltf`) and binary glTF (`.glb`) assets.
 *
 * Enforces every size and count cap in \ref GltfLimits before taking memory, checks buffer views,
 * accessors, and sparse overrides for integer overflow and range bounds, refuses external URLs,
 * and decodes embedded PNG/JPEG images using Donner's image decoders.
 */
class GltfImporter {
public:
  /**
   * Loads a glTF 2.0 JSON document or GLB 2.0 binary container from memory.
   *
   * Automatically detects GLB via the `glTF` magic prefix (`0x46546C67`) and otherwise parses the
   * input as UTF-8 glTF JSON.
   *
   * @param bytes Raw `.glb` or `.gltf` bytes.
   * @param options Limits, external-file policy, normal generation, and image decoding options.
   * @return Loaded \ref GltfAsset on success, or \ref GltfError on rejection.
   */
  [[nodiscard]] static GltfLoadResult LoadFromBytes(std::span<const std::uint8_t> bytes,
                                                    const GltfLoadOptions& options = {});

  /**
   * Loads a `.gltf` or `.glb` file from disk under \p options.limits.
   *
   * When `options.allowExternalFiles` is true and `options.baseDirectory` is empty, the parent
   * directory of \p path is used as the sandboxed base directory for sibling `.bin`/image files.
   *
   * @param path Path to the `.gltf` or `.glb` file.
   * @param options Limits and loading options.
   * @return Loaded \ref GltfAsset on success, or \ref GltfError on failure.
   */
  [[nodiscard]] static GltfLoadResult LoadFromFile(const std::filesystem::path& path,
                                                   const GltfLoadOptions& options = {});
};

}  // namespace donner::engine
