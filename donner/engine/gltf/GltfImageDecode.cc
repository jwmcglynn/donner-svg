#include "donner/engine/gltf/GltfImageDecode.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <variant>

#include "donner/base/encoding/JpegDecoder.h"
#include "donner/base/encoding/PngDecoder.h"

namespace donner::engine::details {
namespace {

enum class ImageFormat : std::uint8_t {
  Unknown,
  Png,
  Jpeg,
};

ImageFormat SniffImageFormat(std::span<const std::uint8_t> bytes) {
  static constexpr std::array<std::uint8_t, 8> kPngSig = {0x89u, 'P',   'N',   'G',
                                                          0x0Du, 0x0Au, 0x1Au, 0x0Au};
  if (bytes.size() >= kPngSig.size()) {
    bool isPng = true;
    for (std::size_t i = 0u; i < kPngSig.size(); ++i) {
      if (bytes[i] != kPngSig[i]) {
        isPng = false;
        break;
      }
    }
    if (isPng) {
      return ImageFormat::Png;
    }
  }
  if (bytes.size() >= 3u && bytes[0] == 0xFFu && bytes[1] == 0xD8u && bytes[2] == 0xFFu) {
    return ImageFormat::Jpeg;
  }
  return ImageFormat::Unknown;
}

std::optional<GltfError> CheckImageBudget(std::uint32_t width, std::uint32_t height,
                                          const GltfLimits& limits, std::size_t totalDecodedBytes,
                                          std::size_t& outRgbaBytes) {
  if (width == 0u || height == 0u) {
    return GltfError{GltfError::Code::InvalidImage, "Image has zero dimension"};
  }
  if (width > limits.maxImageDimension || height > limits.maxImageDimension) {
    return GltfError{GltfError::Code::LimitExceeded, "Image dimension exceeds maxImageDimension"};
  }
  const std::uint64_t pixels =
      static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height);
  if (pixels > std::numeric_limits<std::uint64_t>::max() / 4u) {
    return GltfError{GltfError::Code::LimitExceeded, "Image RGBA byte count overflows"};
  }
  const std::uint64_t rgbaBytes = pixels * 4u;
  if (rgbaBytes > limits.maxImageDecodedBytes) {
    return GltfError{GltfError::Code::LimitExceeded,
                     "Image decoded bytes exceed maxImageDecodedBytes"};
  }
  if (rgbaBytes > limits.maxTotalImageDecodedBytes ||
      totalDecodedBytes > limits.maxTotalImageDecodedBytes - static_cast<std::size_t>(rgbaBytes)) {
    return GltfError{GltfError::Code::LimitExceeded,
                     "Total decoded image bytes exceed maxTotalImageDecodedBytes"};
  }
  outRgbaBytes = static_cast<std::size_t>(rgbaBytes);
  return std::nullopt;
}

std::optional<GltfError> DecodePngImage(std::span<const std::uint8_t> encoded,
                                        const GltfLimits& limits, std::size_t& totalDecodedBytes,
                                        GltfImage& outImage) {
  const auto sizeRes = donner::PngDecoder::ReadSize(encoded);
  if (std::holds_alternative<donner::PngDecoder::Error>(sizeRes)) {
    return GltfError{GltfError::Code::ImageDecodeFailed, "PNG header validation failed"};
  }
  const auto size = std::get<donner::PngDecoder::Size>(sizeRes);
  std::size_t rgbaBytes = 0u;
  if (auto err = CheckImageBudget(size.width, size.height, limits, totalDecodedBytes, rgbaBytes)) {
    return err;
  }
  std::vector<std::uint8_t> rgba(rgbaBytes);
  if (donner::PngDecoder::Decode(encoded, rgba).has_value()) {
    return GltfError{GltfError::Code::ImageDecodeFailed, "PNG pixel decode failed"};
  }
  outImage.width = size.width;
  outImage.height = size.height;
  outImage.rgba = std::move(rgba);
  totalDecodedBytes += rgbaBytes;
  return std::nullopt;
}

std::optional<GltfError> DecodeJpegImage(std::span<const std::uint8_t> encoded,
                                         const GltfLimits& limits, std::size_t& totalDecodedBytes,
                                         GltfImage& outImage) {
  const auto headerRes = donner::JpegDecoder::ReadHeader(encoded);
  if (std::holds_alternative<donner::JpegDecoder::Error>(headerRes)) {
    return GltfError{GltfError::Code::ImageDecodeFailed, "JPEG header validation failed"};
  }
  const auto header = std::get<donner::JpegDecoder::Header>(headerRes);
  std::size_t rgbaBytes = 0u;
  if (auto err =
          CheckImageBudget(header.width, header.height, limits, totalDecodedBytes, rgbaBytes)) {
    return err;
  }
  // INVARIANT: Cap JPEG working memory proportionally to the admitted per-image RGBA budget.
  const std::uint64_t maxWorkingBytes =
      static_cast<std::uint64_t>(limits.maxImageDecodedBytes) * 4u + 4u * 1024u * 1024u;
  if (header.workingBytes > maxWorkingBytes) {
    return GltfError{GltfError::Code::LimitExceeded,
                     "JPEG decoder working memory exceeds image budget"};
  }
  std::vector<std::uint8_t> rgba(rgbaBytes);
  if (donner::JpegDecoder::Decode(encoded, rgba, maxWorkingBytes).has_value()) {
    return GltfError{GltfError::Code::ImageDecodeFailed, "JPEG pixel decode failed"};
  }
  outImage.width = header.width;
  outImage.height = header.height;
  outImage.rgba = std::move(rgba);
  totalDecodedBytes += rgbaBytes;
  return std::nullopt;
}

}  // namespace

std::optional<GltfError> DecodeGltfImageBytes(std::span<const std::uint8_t> encoded,
                                              std::string_view declaredMimeType,
                                              const GltfLoadOptions& options,
                                              std::size_t& totalDecodedBytes, GltfImage& outImage) {
  const ImageFormat format = SniffImageFormat(encoded);
  if (format == ImageFormat::Unknown) {
    return GltfError{GltfError::Code::InvalidImage, "Unsupported or unrecognized image format"};
  }
  const std::string_view detectedMime = (format == ImageFormat::Png) ? "image/png" : "image/jpeg";
  if (!declaredMimeType.empty() && declaredMimeType != detectedMime) {
    return GltfError{GltfError::Code::InvalidImage, "Image mimeType does not match encoded bytes"};
  }
  outImage.mimeType = std::string(detectedMime);

  if (!options.decodeImages) {
    outImage.encodedBytes.assign(encoded.begin(), encoded.end());
    return std::nullopt;
  }
  if (format == ImageFormat::Png) {
    return DecodePngImage(encoded, options.limits, totalDecodedBytes, outImage);
  }
  return DecodeJpegImage(encoded, options.limits, totalDecodedBytes, outImage);
}

}  // namespace donner::engine::details
