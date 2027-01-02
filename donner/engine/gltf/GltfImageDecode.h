#pragma once
/// @file

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

#include "donner/engine/gltf/GltfError.h"
#include "donner/engine/gltf/GltfLimits.h"
#include "donner/engine/gltf/GltfTypes.h"

namespace donner::engine::details {

/**
 * Validates and optionally decodes an embedded or sibling PNG/JPEG image using Donner's decoders.
 *
 * Enforces `maxImageDimension`, `maxImageDecodedBytes`, and cumulative `maxTotalImageDecodedBytes`
 * strictly before allocating the RGBA pixel buffer.
 *
 * @param encoded Raw encoded image bytes (PNG or JPEG).
 * @param declaredMimeType Optional glTF `mimeType` field (validated when non-empty).
 * @param options Load options containing image limits and decode toggle.
 * @param[in,out] totalDecodedBytes Running total of decoded RGBA bytes across the asset.
 * @param[out] outImage Populated image fields (`mimeType`, `width`, `height`, `rgba` or
 *   `encodedBytes`).
 * @return `std::nullopt` on success, or \ref GltfError on rejection or decode failure.
 */
[[nodiscard]] std::optional<GltfError> DecodeGltfImageBytes(std::span<const std::uint8_t> encoded,
                                                            std::string_view declaredMimeType,
                                                            const GltfLoadOptions& options,
                                                            std::size_t& totalDecodedBytes,
                                                            GltfImage& outImage);

}  // namespace donner::engine::details
