#include "donner/editor/ai_import/AiImageEncode.h"

#include <zlib.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "donner/base/encoding/Base64.h"
#include "donner/editor/ai_import/AiColor.h"

namespace donner::editor::ai_import {
namespace {

constexpr std::array<uint8_t, 8> kPngSignature = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};

void AppendBe32(std::vector<uint8_t>* out, std::uint32_t value) {
  out->push_back(static_cast<uint8_t>((value >> 24u) & 0xFFu));
  out->push_back(static_cast<uint8_t>((value >> 16u) & 0xFFu));
  out->push_back(static_cast<uint8_t>((value >> 8u) & 0xFFu));
  out->push_back(static_cast<uint8_t>(value & 0xFFu));
}

void AppendPngChunk(std::vector<uint8_t>* out, const char type[4],
                    std::span<const uint8_t> payload) {
  AppendBe32(out, static_cast<std::uint32_t>(payload.size()));
  const std::size_t typeStart = out->size();
  out->insert(out->end(), type, type + 4);
  out->insert(out->end(), payload.begin(), payload.end());
  const uLong crc =
      crc32(crc32(0L, Z_NULL, 0), out->data() + typeStart, static_cast<uInt>(4u + payload.size()));
  AppendBe32(out, static_cast<std::uint32_t>(crc));
}

Expected<std::vector<uint8_t>, AiImportError> BuildMinimalPng(std::size_t width, std::size_t height,
                                                              uint8_t colorType,
                                                              std::span<const uint8_t> pixels,
                                                              std::size_t channels,
                                                              std::size_t maxBytes) {
  if (channels == 0u || width > std::numeric_limits<std::size_t>::max() / channels) {
    return Unexpected(
        AiImportError{AiImportErrorCode::LimitExceeded, "PNG row width overflow", 0u});
  }
  const std::size_t rowBytes = width * channels;
  if (rowBytes == std::numeric_limits<std::size_t>::max() ||
      height > std::numeric_limits<std::size_t>::max() / (1u + rowBytes)) {
    return Unexpected(
        AiImportError{AiImportErrorCode::LimitExceeded, "PNG buffer size overflow", 0u});
  }
  const std::size_t rawLen = height * (1u + rowBytes);
  std::vector<uint8_t> scanlines;
  scanlines.reserve(rawLen);
  for (std::size_t y = 0u; y < height; ++y) {
    scanlines.push_back(0u);
    const std::size_t off = y * rowBytes;
    scanlines.insert(scanlines.end(), pixels.data() + off, pixels.data() + off + rowBytes);
  }
  if (scanlines.size() > std::numeric_limits<uLong>::max()) {
    return Unexpected(
        AiImportError{AiImportErrorCode::LimitExceeded, "PNG buffer exceeds zlib limit", 0u});
  }
  const uLong bound = compressBound(static_cast<uLong>(scanlines.size()));
  std::vector<uint8_t> compressed(static_cast<std::size_t>(bound));
  uLongf compLen = bound;
  if (compress2(compressed.data(), &compLen, scanlines.data(), static_cast<uLong>(scanlines.size()),
                Z_DEFAULT_COMPRESSION) != Z_OK) {
    return Unexpected(
        AiImportError{AiImportErrorCode::DecompressionFailed, "Failed to encode raster PNG", 0u});
  }
  compressed.resize(static_cast<std::size_t>(compLen));
  constexpr std::size_t kPngFramingBytes = 57u;
  if (maxBytes < kPngFramingBytes || compressed.size() > maxBytes - kPngFramingBytes) {
    return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                    "Encoded PNG image exceeds size limit", 0u});
  }
  std::vector<uint8_t> png(kPngSignature.begin(), kPngSignature.end());
  std::vector<uint8_t> ihdr;
  ihdr.reserve(13u);
  AppendBe32(&ihdr, static_cast<std::uint32_t>(width));
  AppendBe32(&ihdr, static_cast<std::uint32_t>(height));
  ihdr.insert(ihdr.end(), {8u, colorType, 0u, 0u, 0u});
  AppendPngChunk(&png, "IHDR", ihdr);
  AppendPngChunk(&png, "IDAT", compressed);
  AppendPngChunk(&png, "IEND", {});
  return png;
}

std::optional<std::int64_t> ResolvePositiveInt(const PdfDocument& doc, const PdfDict& dict,
                                               std::string_view key) {
  const PdfValue* val = dict.find(key);
  if (val == nullptr) {
    return std::nullopt;
  }
  auto r = doc.resolve(*val);
  if (!r || !r->asInt() || *r->asInt() <= 0) {
    return std::nullopt;
  }
  return *r->asInt();
}

Expected<std::pair<std::size_t, std::size_t>, AiImportError> ReadImageDimensions(
    const PdfDocument& doc, const PdfDict& dict, const AiImportLimits& limits) {
  const auto w = ResolvePositiveInt(doc, dict, "Width");
  const auto h = ResolvePositiveInt(doc, dict, "Height");
  if (!w.has_value() || !h.has_value()) {
    return Unexpected(
        AiImportError{AiImportErrorCode::MalformedPdf, "Invalid image XObject dimensions", 0u});
  }
  const std::uint64_t uw = static_cast<std::uint64_t>(*w);
  const std::uint64_t uh = static_cast<std::uint64_t>(*h);
  if (uw > limits.maxImageDimension || uh > limits.maxImageDimension ||
      uw > limits.maxImagePixels / uh) {
    return Unexpected(
        AiImportError{AiImportErrorCode::LimitExceeded, "Image XObject exceeds pixel limits", 0u});
  }
  return std::make_pair(static_cast<std::size_t>(uw), static_cast<std::size_t>(uh));
}

bool HasSupportedBitsPerComponent(const PdfDocument& doc, const PdfDict& dict, bool isJpeg) {
  const PdfValue* bpcVal = dict.find("BitsPerComponent");
  if (bpcVal == nullptr) {
    return isJpeg;
  }
  auto resolved = doc.resolve(*bpcVal);
  return resolved && resolved->asInt() && *resolved->asInt() == 8;
}

std::optional<std::vector<uint8_t>> ConvertCmykToRgbPixels(std::span<const uint8_t> raw,
                                                           std::size_t pixels) {
  if (pixels > raw.size() / 4u || pixels > std::numeric_limits<std::size_t>::max() / 3u) {
    return std::nullopt;
  }
  std::vector<uint8_t> rgb;
  rgb.reserve(pixels * 3u);
  for (std::size_t i = 0u; i < pixels; ++i) {
    const std::size_t o = i * 4u;
    const RgbColor c =
        CmykToRgb(raw[o] / 255.0, raw[o + 1u] / 255.0, raw[o + 2u] / 255.0, raw[o + 3u] / 255.0);
    rgb.push_back(static_cast<uint8_t>(c.r * 255.0 + 0.5));
    rgb.push_back(static_cast<uint8_t>(c.g * 255.0 + 0.5));
    rgb.push_back(static_cast<uint8_t>(c.b * 255.0 + 0.5));
  }
  return rgb;
}

std::optional<std::vector<uint8_t>> ExpandIndexedPixels(const AiColorSpace& cs,
                                                        std::span<const uint8_t> raw,
                                                        std::size_t pixels,
                                                        const AiImportLimits& limits) {
  if (raw.size() < pixels || pixels > std::numeric_limits<std::size_t>::max() / 3u) {
    return std::nullopt;
  }
  std::vector<uint8_t> rgb;
  rgb.reserve(pixels * 3u);
  for (std::size_t i = 0u; i < pixels; ++i) {
    const double idx = static_cast<double>(raw[i]);
    const RgbColor c = EvaluateColor(cs, std::span<const double>(&idx, 1u), limits);
    rgb.push_back(static_cast<uint8_t>(c.r * 255.0 + 0.5));
    rgb.push_back(static_cast<uint8_t>(c.g * 255.0 + 0.5));
    rgb.push_back(static_cast<uint8_t>(c.b * 255.0 + 0.5));
  }
  return rgb;
}

bool Base64DataUriFits(std::size_t prefixLen, std::size_t payloadLen, std::size_t maxBytes) {
  if (maxBytes < prefixLen || payloadLen > std::numeric_limits<std::size_t>::max() - 2u) {
    return false;
  }
  return (payloadLen + 2u) / 3u <= (maxBytes - prefixLen) / 4u;
}

Expected<std::optional<std::string>, AiImportError> WrapPngDataUri(
    Expected<std::vector<uint8_t>, AiImportError> png, std::size_t maxBytes) {
  if (!png) {
    return Unexpected(png.error());
  }
  constexpr std::string_view kPrefix = "data:image/png;base64,";
  if (!Base64DataUriFits(kPrefix.size(), png->size(), maxBytes)) {
    return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                    "Encoded PNG data URI exceeds size limit", 0u});
  }
  std::string uri = std::string(kPrefix) + EncodeBase64Data(*png);
  return std::optional<std::string>{std::move(uri)};
}

Expected<std::optional<std::string>, AiImportError> EncodeDirectRasterAsPng(
    std::size_t width, std::size_t height, uint8_t colorType, std::size_t channels,
    std::span<const uint8_t> raw, std::size_t maxBytes, std::vector<AiImportWarning>* warnings) {
  const std::size_t pixels = width * height;
  if (pixels > raw.size() / channels) {
    warnings->push_back(AiImportWarning{"Skipped truncated image XObject."});
    return std::optional<std::string>{std::nullopt};
  }
  return WrapPngDataUri(BuildMinimalPng(width, height, colorType,
                                        raw.subspan(0u, pixels * channels), channels, maxBytes),
                        maxBytes);
}

Expected<std::optional<std::string>, AiImportError> EncodeRawRasterAsPng(
    std::size_t width, std::size_t height, const AiColorSpace& cs, std::span<const uint8_t> raw,
    const AiImportLimits& limits, std::vector<AiImportWarning>* warnings) {
  if (cs.kind == AiColorSpaceKind::DeviceGray || cs.kind == AiColorSpaceKind::CalGray) {
    return EncodeDirectRasterAsPng(width, height, 0u, 1u, raw, limits.maxImageBytes, warnings);
  }
  if (cs.kind == AiColorSpaceKind::DeviceRGB || cs.kind == AiColorSpaceKind::CalRGB) {
    return EncodeDirectRasterAsPng(width, height, 2u, 3u, raw, limits.maxImageBytes, warnings);
  }
  const std::size_t pixels = width * height;
  std::optional<std::vector<uint8_t>> rgb;
  if (cs.kind == AiColorSpaceKind::DeviceCMYK) {
    rgb = ConvertCmykToRgbPixels(raw, pixels);
  } else if (cs.kind == AiColorSpaceKind::Indexed) {
    rgb = ExpandIndexedPixels(cs, raw, pixels, limits);
  }
  if (!rgb.has_value()) {
    warnings->push_back(AiImportWarning{"Skipped image XObject with unsupported color space."});
    return std::optional<std::string>{std::nullopt};
  }
  return WrapPngDataUri(BuildMinimalPng(width, height, 2u, *rgb, 3u, limits.maxImageBytes),
                        limits.maxImageBytes);
}

Expected<std::optional<std::string>, AiImportError> WrapJpegDataUri(
    std::span<const uint8_t> bytes, std::size_t maxBytes, std::vector<AiImportWarning>* warnings) {
  if (bytes.size() > maxBytes) {
    return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                    "JPEG image XObject exceeds size limit", 0u});
  }
  if (bytes.size() < 2u || bytes[0] != 0xFFu || bytes[1] != 0xD8u) {
    warnings->push_back(AiImportWarning{"Skipped malformed JPEG image XObject."});
    return std::optional<std::string>{std::nullopt};
  }
  constexpr std::string_view kPrefix = "data:image/jpeg;base64,";
  if (!Base64DataUriFits(kPrefix.size(), bytes.size(), maxBytes)) {
    return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                    "Encoded JPEG data URI exceeds size limit", 0u});
  }
  std::string uri = std::string(kPrefix) + EncodeBase64Data(bytes);
  return std::optional<std::string>{std::move(uri)};
}

}  // namespace

Expected<std::optional<std::string>, AiImportError> EncodeImageXObjectDataUri(
    const PdfDocument& doc, const PdfStream& stream, const PdfDict& resources,
    const AiImportLimits& limits, std::vector<AiImportWarning>* warnings) {
  auto dims = ReadImageDimensions(doc, stream.dict, limits);
  if (!dims) {
    return Unexpected(dims.error());
  }
  bool isJpeg = false;
  auto bytes = doc.decodeStreamForImage(stream, &isJpeg);
  if (!bytes) {
    warnings->push_back(AiImportWarning{"Skipped image XObject: " + bytes.error().message});
    return std::optional<std::string>{std::nullopt};
  }
  if (!HasSupportedBitsPerComponent(doc, stream.dict, isJpeg)) {
    warnings->push_back(AiImportWarning{"Skipped image XObject with unsupported bit depth."});
    return std::optional<std::string>{std::nullopt};
  }
  if (isJpeg) {
    return WrapJpegDataUri(*bytes, limits.maxImageBytes, warnings);
  }
  const PdfValue* csVal = stream.dict.find("ColorSpace");
  if (csVal == nullptr) {
    warnings->push_back(AiImportWarning{"Skipped image XObject missing /ColorSpace."});
    return std::optional<std::string>{std::nullopt};
  }
  auto cs = ParseColorSpace(doc, *csVal, resources);
  if (!cs) {
    warnings->push_back(AiImportWarning{"Skipped image XObject: " + cs.error().message});
    return std::optional<std::string>{std::nullopt};
  }
  return EncodeRawRasterAsPng(dims->first, dims->second, *cs, *bytes, limits, warnings);
}

}  // namespace donner::editor::ai_import
