#include "donner/editor/ai_import/AiImageEncode.h"

#include <zlib.h>

#include <algorithm>
#include <array>
#include <cmath>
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

std::optional<std::vector<double>> ReadImageDecodeArray(const PdfDocument& doc, const PdfDict& dict,
                                                        std::size_t components, bool* validOut) {
  *validOut = true;
  const PdfValue* val = dict.find("Decode");
  if (val == nullptr) {
    return std::nullopt;
  }
  auto resolved = doc.resolve(*val);
  if (!resolved || resolved->asArray() == nullptr ||
      resolved->asArray()->items.size() != components * 2u) {
    *validOut = false;
    return std::nullopt;
  }
  std::vector<double> out;
  out.reserve(components * 2u);
  for (const PdfValue& item : resolved->asArray()->items) {
    auto r = doc.resolve(item);
    if (!r || !r->asDouble().has_value() || !std::isfinite(*r->asDouble())) {
      *validOut = false;
      return std::nullopt;
    }
    out.push_back(*r->asDouble());
  }
  return out;
}

bool IsDefaultDecodeArray(const std::vector<double>& decode, double defaultMax) {
  for (std::size_t i = 0u; i + 1u < decode.size(); i += 2u) {
    if (decode[i] != 0.0 || decode[i + 1u] != defaultMax) {
      return false;
    }
  }
  return true;
}

std::vector<uint8_t> ApplyDecodeToBytes(std::span<const uint8_t> raw, std::size_t pixels,
                                        std::size_t channels, const std::vector<double>& decode,
                                        bool clampUnitToByte) {
  std::vector<uint8_t> out(pixels * channels);
  for (std::size_t i = 0u; i < pixels; ++i) {
    for (std::size_t c = 0u; c < channels; ++c) {
      const double dMin = decode[c * 2u];
      const double dMax = decode[c * 2u + 1u];
      const double t = raw[i * channels + c] / 255.0;
      const double rawMapped = dMin * (1.0 - t) + dMax * t;
      const double mapped = std::isfinite(rawMapped) ? rawMapped : 0.0;
      const double scaled =
          clampUnitToByte ? std::clamp(mapped, 0.0, 1.0) * 255.0 : std::clamp(mapped, 0.0, 255.0);
      out[i * channels + c] = static_cast<uint8_t>(scaled + 0.5);
    }
  }
  return out;
}

bool HasDictMaskEntry(const PdfDocument& doc, const PdfDict& dict, std::string_view key,
                      bool allowNoneName) {
  const PdfValue* val = dict.find(key);
  if (val == nullptr) {
    return false;
  }
  auto resolved = doc.resolve(*val);
  if (!resolved) {
    return true;
  }
  if (resolved->isNull() && val->asRef() == nullptr) {
    return false;
  }
  return !(allowNoneName && resolved->asName() != nullptr && *resolved->asName() == "None");
}

bool HasUnsupportedJpegDecode(const PdfDocument& doc, const PdfDict& dict) {
  const PdfValue* val = dict.find("Decode");
  if (val == nullptr) {
    return false;
  }
  auto resolved = doc.resolve(*val);
  if (!resolved || resolved->asArray() == nullptr) {
    return true;
  }
  const std::size_t len = resolved->asArray()->items.size();
  if (len != 2u && len != 6u && len != 8u) {
    return true;
  }
  bool valid = false;
  auto decode = ReadImageDecodeArray(doc, dict, len / 2u, &valid);
  return !valid || !decode.has_value() || !IsDefaultDecodeArray(*decode, 1.0);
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
  const int maxIdx = std::clamp(cs.hival, 0, 255);
  std::array<std::array<uint8_t, 3>, 256> lut{};
  for (int idxVal = 0; idxVal <= maxIdx; ++idxVal) {
    const double idx = static_cast<double>(idxVal);
    const RgbColor c = EvaluateColor(cs, std::span<const double>(&idx, 1u), limits);
    lut[static_cast<std::size_t>(idxVal)] = {static_cast<uint8_t>(c.r * 255.0 + 0.5),
                                             static_cast<uint8_t>(c.g * 255.0 + 0.5),
                                             static_cast<uint8_t>(c.b * 255.0 + 0.5)};
  }
  for (int idxVal = maxIdx + 1; idxVal < 256; ++idxVal) {
    lut[static_cast<std::size_t>(idxVal)] = lut[static_cast<std::size_t>(maxIdx)];
  }
  std::vector<uint8_t> rgb;
  rgb.reserve(pixels * 3u);
  for (std::size_t i = 0u; i < pixels; ++i) {
    const auto& entry = lut[raw[i]];
    rgb.push_back(entry[0]);
    rgb.push_back(entry[1]);
    rgb.push_back(entry[2]);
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
    std::span<const uint8_t> raw, const std::optional<std::vector<double>>& decode,
    std::size_t maxBytes, std::vector<AiImportWarning>* warnings) {
  const std::size_t pixels = width * height;
  if (pixels > raw.size() / channels) {
    warnings->push_back(AiImportWarning{"Skipped truncated image XObject."});
    return std::optional<std::string>{std::nullopt};
  }
  const std::span<const uint8_t> used = raw.subspan(0u, pixels * channels);
  if (decode.has_value() && !IsDefaultDecodeArray(*decode, 1.0)) {
    const std::vector<uint8_t> mapped = ApplyDecodeToBytes(used, pixels, channels, *decode, true);
    return WrapPngDataUri(BuildMinimalPng(width, height, colorType, mapped, channels, maxBytes),
                          maxBytes);
  }
  return WrapPngDataUri(BuildMinimalPng(width, height, colorType, used, channels, maxBytes),
                        maxBytes);
}

std::size_t ImageChannelCount(AiColorSpaceKind kind) {
  if (kind == AiColorSpaceKind::DeviceGray || kind == AiColorSpaceKind::CalGray ||
      kind == AiColorSpaceKind::Indexed) {
    return 1u;
  }
  if (kind == AiColorSpaceKind::DeviceRGB || kind == AiColorSpaceKind::CalRGB) {
    return 3u;
  }
  return kind == AiColorSpaceKind::DeviceCMYK ? 4u : 0u;
}

std::optional<std::vector<uint8_t>> ConvertCalibratedToRgbPixels(const AiColorSpace& cs,
                                                                 std::span<const uint8_t> raw,
                                                                 std::size_t pixels,
                                                                 std::size_t channels,
                                                                 const AiImportLimits& limits) {
  if (pixels > raw.size() / channels || pixels > std::numeric_limits<std::size_t>::max() / 3u) {
    return std::nullopt;
  }
  std::vector<uint8_t> rgb;
  rgb.reserve(pixels * 3u);
  std::array<double, 3> comps{};
  for (std::size_t i = 0u; i < pixels; ++i) {
    const std::size_t o = i * channels;
    for (std::size_t c = 0u; c < channels; ++c) {
      comps[c] = raw[o + c] / 255.0;
    }
    const RgbColor color =
        EvaluateColor(cs, std::span<const double>(comps.data(), channels), limits);
    rgb.push_back(static_cast<uint8_t>(color.r * 255.0 + 0.5));
    rgb.push_back(static_cast<uint8_t>(color.g * 255.0 + 0.5));
    rgb.push_back(static_cast<uint8_t>(color.b * 255.0 + 0.5));
  }
  return rgb;
}

std::optional<std::vector<uint8_t>> ConvertRasterToRgbPixels(const AiColorSpace& cs,
                                                             std::span<const uint8_t> effective,
                                                             std::size_t pixels,
                                                             const AiImportLimits& limits) {
  if (cs.kind == AiColorSpaceKind::Indexed) {
    return ExpandIndexedPixels(cs, effective, pixels, limits);
  }
  if (cs.kind == AiColorSpaceKind::DeviceCMYK) {
    return ConvertCmykToRgbPixels(effective, pixels);
  }
  return ConvertCalibratedToRgbPixels(cs, effective, pixels, ImageChannelCount(cs.kind), limits);
}

Expected<std::optional<std::string>, AiImportError> EncodeConvertedRasterAsPng(
    std::size_t width, std::size_t height, const AiColorSpace& cs, std::size_t channels,
    std::span<const uint8_t> raw, const std::optional<std::vector<double>>& decode,
    const AiImportLimits& limits, std::vector<AiImportWarning>* warnings) {
  const std::size_t pixels = width * height;
  if (pixels > raw.size() / channels) {
    warnings->push_back(AiImportWarning{"Skipped truncated image XObject."});
    return std::optional<std::string>{std::nullopt};
  }
  const bool isIndexed = cs.kind == AiColorSpaceKind::Indexed;
  std::vector<uint8_t> mappedStorage;
  std::span<const uint8_t> effective = raw;
  if (decode.has_value() && !IsDefaultDecodeArray(*decode, isIndexed ? 255.0 : 1.0)) {
    mappedStorage = ApplyDecodeToBytes(raw, pixels, channels, *decode, !isIndexed);
    effective = mappedStorage;
  }
  std::optional<std::vector<uint8_t>> rgb = ConvertRasterToRgbPixels(cs, effective, pixels, limits);
  if (!rgb.has_value()) {
    warnings->push_back(AiImportWarning{"Skipped image XObject with unsupported color space."});
    return std::optional<std::string>{std::nullopt};
  }
  return WrapPngDataUri(BuildMinimalPng(width, height, 2u, *rgb, 3u, limits.maxImageBytes),
                        limits.maxImageBytes);
}

Expected<std::optional<std::string>, AiImportError> EncodeRawRasterAsPng(
    std::size_t width, std::size_t height, const AiColorSpace& cs, const PdfDocument& doc,
    const PdfDict& dict, std::span<const uint8_t> raw, const AiImportLimits& limits,
    std::vector<AiImportWarning>* warnings) {
  const std::size_t channels = ImageChannelCount(cs.kind);
  if (channels == 0u) {
    warnings->push_back(AiImportWarning{"Skipped image XObject with unsupported color space."});
    return std::optional<std::string>{std::nullopt};
  }
  bool decodeValid = false;
  auto decode = ReadImageDecodeArray(doc, dict, channels, &decodeValid);
  if (!decodeValid) {
    warnings->push_back(AiImportWarning{"Skipped image XObject with invalid /Decode array."});
    return std::optional<std::string>{std::nullopt};
  }
  if (cs.kind == AiColorSpaceKind::DeviceGray) {
    return EncodeDirectRasterAsPng(width, height, 0u, 1u, raw, decode, limits.maxImageBytes,
                                   warnings);
  }
  if (cs.kind == AiColorSpaceKind::DeviceRGB) {
    return EncodeDirectRasterAsPng(width, height, 2u, 3u, raw, decode, limits.maxImageBytes,
                                   warnings);
  }
  return EncodeConvertedRasterAsPng(width, height, cs, channels, raw, decode, limits, warnings);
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
    const AiImportLimits& limits, std::vector<AiImportWarning>* warnings,
    std::size_t* remainingFunctionValues) {
  auto dims = ReadImageDimensions(doc, stream.dict, limits);
  if (!dims) {
    return Unexpected(dims.error());
  }
  if (HasDictMaskEntry(doc, stream.dict, "SMask", true)) {
    warnings->push_back(AiImportWarning{"Skipped image XObject with unsupported /SMask."});
    return std::optional<std::string>{std::nullopt};
  }
  if (HasDictMaskEntry(doc, stream.dict, "Mask", false)) {
    warnings->push_back(AiImportWarning{"Skipped image XObject with unsupported /Mask."});
    return std::optional<std::string>{std::nullopt};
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
    if (HasUnsupportedJpegDecode(doc, stream.dict)) {
      warnings->push_back(AiImportWarning{"Skipped JPEG image XObject with unsupported /Decode."});
      return std::optional<std::string>{std::nullopt};
    }
    return WrapJpegDataUri(*bytes, limits.maxImageBytes, warnings);
  }
  const PdfValue* csVal = stream.dict.find("ColorSpace");
  if (csVal == nullptr) {
    warnings->push_back(AiImportWarning{"Skipped image XObject missing /ColorSpace."});
    return std::optional<std::string>{std::nullopt};
  }
  auto cs = ParseColorSpace(doc, *csVal, resources, 0u, remainingFunctionValues);
  if (!cs) {
    if (cs.error().code == AiImportErrorCode::LimitExceeded) {
      return Unexpected(cs.error());
    }
    warnings->push_back(AiImportWarning{"Skipped image XObject: " + cs.error().message});
    return std::optional<std::string>{std::nullopt};
  }
  return EncodeRawRasterAsPng(dims->first, dims->second, *cs, doc, stream.dict, *bytes, limits,
                              warnings);
}

}  // namespace donner::editor::ai_import
