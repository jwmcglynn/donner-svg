#pragma once
/// @file

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string_view>
#include <variant>
#include <vector>

#include "donner/engine/gltf/GltfError.h"
#include "donner/engine/gltf/GltfLimits.h"

namespace donner::engine::details {

/// Result of reading raw bytes from a file or glTF URI.
using ByteLoadResult = std::variant<std::vector<std::uint8_t>, GltfError>;

/**
 * Reads a regular file from disk while enforcing \p maxBytes before allocating the buffer.
 *
 * @param path File path to read.
 * @param maxBytes Maximum number of bytes accepted.
 * @return File contents on success, or \ref GltfError on I/O failure or limit violation.
 */
[[nodiscard]] ByteLoadResult ReadBoundedRegularFile(const std::filesystem::path& path,
                                                    std::size_t maxBytes);

/**
 * Resolves a glTF buffer or image URI into raw bytes.
 *
 * Supports `data:` URIs under \p maxBytes. Refuses all network/file/absolute/traversal URIs.
 * Relative file paths are accepted only when `options.allowExternalFiles` is true and
 * `options.baseDirectory` is non-empty, and are opened strictly within `options.baseDirectory`
 * without following symlinks.
 *
 * @param uri URI string from the glTF JSON.
 * @param options Load options specifying external-file policy and base directory.
 * @param maxBytes Maximum decoded byte length allowed for this resource.
 * @return Decoded bytes on success, or \ref GltfError on refusal or I/O error.
 */
[[nodiscard]] ByteLoadResult LoadGltfUriBytes(std::string_view uri, const GltfLoadOptions& options,
                                              std::size_t maxBytes);

}  // namespace donner::engine::details
