#include "donner/editor/psd_import/PsdParser.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <limits>
#include <optional>
#include <utility>

#include "donner/editor/psd_import/PsdEffects.h"
#include "donner/editor/psd_import/PsdReader.h"

namespace donner::editor::psd_import {

namespace {

constexpr uint32_t kMaxSpecPsdDimension = 30000;
constexpr uint16_t kMinSpecChannels = 1;
constexpr uint16_t kMaxSpecChannels = 56;
constexpr uint16_t kResourceResolutionInfo = 1005;
constexpr uint16_t kResourceIccProfile = 1039;
constexpr uint16_t kResourceVersionInfo = 1057;
constexpr uint16_t kResourcePathFirst = 2000;
constexpr uint16_t kResourcePathLast = 2997;

struct RawChannelRef {
  int16_t id = 0;
  uint32_t dataLength = 0;
};

struct RawLayerMaskMeta {
  bool present = false;
  int32_t top = 0;
  int32_t left = 0;
  int32_t bottom = 0;
  int32_t right = 0;
  uint8_t defaultColor = 255;
  uint8_t flags = 0;
};

struct RawLayerRecord {
  PsdLayer layer;
  std::vector<RawChannelRef> channels;
  RawLayerMaskMeta maskMeta;
};

PsdImportError LayerError(PsdImportErrorCode code, size_t offset, std::string message) {
  return PsdImportError{code, offset, std::move(message)};
}

bool IsAdjustmentKey(FourCC key) {
  static constexpr FourCC kKeys[] = {
      FourCC::FromLiteral("levl"), FourCC::FromLiteral("curv"), FourCC::FromLiteral("expA"),
      FourCC::FromLiteral("vibA"), FourCC::FromLiteral("hue "), FourCC::FromLiteral("hue2"),
      FourCC::FromLiteral("blnc"), FourCC::FromLiteral("blwh"), FourCC::FromLiteral("phfl"),
      FourCC::FromLiteral("mixr"), FourCC::FromLiteral("clrL"), FourCC::FromLiteral("nvrt"),
      FourCC::FromLiteral("post"), FourCC::FromLiteral("thrs"), FourCC::FromLiteral("grdm"),
      FourCC::FromLiteral("selc"), FourCC::FromLiteral("brit"),
  };
  return std::find(std::begin(kKeys), std::end(kKeys), key) != std::end(kKeys);
}

bool ValidateRectDimensions(int32_t top, int32_t left, int32_t bottom, int32_t right,
                            const PsdImportLimits& limits, uint32_t* outWidth,
                            uint32_t* outHeight) {
  if (bottom <= top || right <= left) {
    *outWidth = 0;
    *outHeight = 0;
    return true;
  }
  const int64_t w64 = static_cast<int64_t>(right) - static_cast<int64_t>(left);
  const int64_t h64 = static_cast<int64_t>(bottom) - static_cast<int64_t>(top);
  uint64_t pixels = 0;
  if (w64 <= 0 || h64 <= 0 || w64 > limits.maxWidth || h64 > limits.maxHeight ||
      !CheckedMultiply(static_cast<uint64_t>(w64), static_cast<uint64_t>(h64), &pixels) ||
      pixels > limits.maxPixels) {
    return false;
  }
  *outWidth = static_cast<uint32_t>(w64);
  *outHeight = static_cast<uint32_t>(h64);
  return true;
}

size_t RequiredColorChannels(PsdColorMode mode) {
  switch (mode) {
    case PsdColorMode::Grayscale: return 1;
    case PsdColorMode::Rgb: return 3;
    case PsdColorMode::Cmyk: return 4;
    default: return 0;
  }
}

void ParseResolutionResource(ByteReader* res, PsdDocument* doc) {
  if (res->size() < 8) {
    return;
  }
  const auto hResFixed = res->readU32BE();
  const auto hResUnit = res->readU16BE();
  if (!hResFixed || !hResUnit || *hResFixed == 0) {
    return;
  }
  const double dpi = static_cast<double>(*hResFixed) / 65536.0;
  // SPEC: ResolutionInfo stores hRes in pixels/inch; hResUnit is display-only metadata.
  if (dpi >= 1.0 && dpi <= 4800.0) {
    doc->resolutionDpiX = dpi;
  }
}

/// Reads whether the flat picture is real. Treats it as real if the resource is too short.
void ParseVersionInfoResource(ByteReader* res, PsdDocument* doc) {
  // SPEC: Adobe Photoshop File Format, "Image Resource IDs", 1057: a 4-byte version comes before
  // the 1-byte `hasRealMergedData`.
  const auto version = res->readU32BE();
  const auto hasRealMergedData = version ? res->readU8() : std::nullopt;
  doc->hasRealMergedData = hasRealMergedData.value_or(1) != 0;
}

Expected<void, PsdImportError> ParsePathResource(uint16_t id, std::string_view name,
                                                 ByteReader* res, const PsdImportLimits& limits,
                                                 PsdDocument* doc) {
  const auto pathBytes = res->readBytes(res->remaining());
  if (!pathBytes) {
    return {};
  }
  auto parsedPath = ParsePsdPathRecords(*pathBytes, limits, res->absoluteOffset());
  if (!parsedPath) {
    return Unexpected(std::move(parsedPath).error());
  }
  if (!parsedPath->subpaths.empty()) {
    doc->pathResources.push_back(PsdPathResource{id, SanitizeForXml(name), std::move(*parsedPath)});
  }
  return {};
}

Expected<void, PsdImportError> DispatchResourcePayload(uint16_t id, std::string_view name,
                                                       ByteReader* dataReader,
                                                       const PsdImportLimits& limits,
                                                       PsdDocument* doc) {
  if (id == kResourceResolutionInfo) {
    ParseResolutionResource(dataReader, doc);
    return {};
  }
  if (id == kResourceIccProfile) {
    doc->hasIccProfile = true;
    return {};
  }
  if (id == kResourceVersionInfo) {
    ParseVersionInfoResource(dataReader, doc);
    return {};
  }
  if (id >= kResourcePathFirst && id <= kResourcePathLast) {
    return ParsePathResource(id, name, dataReader, limits, doc);
  }
  return {};
}

Expected<void, PsdImportError> ParseOneImageResource(ByteReader* reader,
                                                     const PsdImportLimits& limits,
                                                     PsdDocument* doc) {
  const auto sig = reader->readFourCC();
  const auto id = sig ? reader->readU16BE() : std::nullopt;
  const auto name = id ? reader->readPascalString(2) : std::nullopt;
  const auto dataLen = name ? reader->readU32BE() : std::nullopt;
  if (!sig || *sig != "8BIM" || !dataLen) {
    return Unexpected(LayerError(PsdImportErrorCode::MalformedImageResources,
                                 reader->absoluteOffset(),
                                 "Invalid or truncated image resource block header"));
  }
  auto dataReaderOpt = reader->readSlice(*dataLen);
  // SPEC: Adobe PSD image resource blocks are padded to an even byte boundary.
  if (!dataReaderOpt || ((*dataLen & 1U) != 0 && !reader->skip(1))) {
    return Unexpected(LayerError(PsdImportErrorCode::MalformedImageResources,
                                 reader->absoluteOffset(),
                                 "Image resource block extends beyond section"));
  }
  return DispatchResourcePayload(*id, *name, &*dataReaderOpt, limits, doc);
}

Expected<void, PsdImportError> ParseImageResources(ByteReader* reader,
                                                   const PsdImportLimits& limits,
                                                   PsdDocument* doc) {
  size_t resourceCount = 0;
  while (!reader->eof()) {
    if (resourceCount >= limits.maxImageResources) {
      return Unexpected(LayerError(PsdImportErrorCode::LimitExceeded, reader->absoluteOffset(),
                                   "Image resource count exceeds limit"));
    }
    ++resourceCount;
    if (auto status = ParseOneImageResource(reader, limits, doc); !status) {
      return status;
    }
  }
  if (doc->hasIccProfile) {
    AddWarning(&doc->warnings, limits, "icc_profile_ignored",
               "Embedded ICC profile ignored; colors converted using device-to-sRGB math");
  }
  return {};
}

Expected<void, PsdImportError> ParseLuniBlock(std::span<const uint8_t> payload, size_t blockOffset,
                                              const PsdImportLimits& limits, PsdLayer* layer,
                                              std::vector<PsdImportWarning>* warnings) {
  ByteReader luniReader(payload, blockOffset);
  const auto codeUnits = luniReader.readU32BE();
  if (!codeUnits) {
    AddWarning(warnings, limits, "malformed_luni", "Skipped truncated Unicode layer name block");
    return {};
  }
  uint64_t byteCount = 0;
  if (!CheckedMultiply(*codeUnits, 2, &byteCount)) {
    return Unexpected(LayerError(PsdImportErrorCode::LimitExceeded, blockOffset,
                                 "Unicode layer name length overflow"));
  }
  if (byteCount > luniReader.remaining()) {
    AddWarning(warnings, limits, "malformed_luni", "Skipped truncated Unicode layer name block");
    return {};
  }
  if (*codeUnits > limits.maxStringBytes) {
    return Unexpected(LayerError(PsdImportErrorCode::LimitExceeded, blockOffset,
                                 "Unicode layer name exceeds string limit"));
  }
  const auto strBytes = luniReader.readBytes(static_cast<size_t>(byteCount));
  bool replaced = false;
  auto unicodeName =
      strBytes ? DecodeUtf16BeToUtf8(*strBytes, limits.maxStringBytes, &replaced) : std::nullopt;
  if (!unicodeName) {
    return Unexpected(LayerError(PsdImportErrorCode::LimitExceeded, blockOffset,
                                 "Decoded Unicode layer name exceeds string limit"));
  }
  layer->name = std::move(*unicodeName);
  if (replaced) {
    AddWarning(warnings, limits, "invalid_layer_name_char",
               "Replaced invalid Unicode characters in layer name");
  }
  return {};
}

void ParseSectionDividerBlock(std::span<const uint8_t> payload, size_t blockOffset,
                              PsdLayer* layer) {
  ByteReader divReader(payload, blockOffset);
  const auto divType = divReader.readU32BE();
  if (!divType) {
    return;
  }
  if (*divType <= 3) {
    layer->sectionDivider = static_cast<PsdSectionDivider>(*divType);
    layer->hasSectionDivider = true;
  }
  // SPEC: Adobe PSD lsct optionally carries signature + blend mode key after 4-byte type.
  if (divReader.remaining() >= 8) {
    const auto overrideSig = divReader.readFourCC();
    const auto overrideMode = divReader.readFourCC();
    if (overrideSig && overrideMode && *overrideSig == "8BIM") {
      layer->blendMode = *overrideMode;
    }
  }
}

Expected<std::optional<PsdDescriptor>, PsdImportError> ReadDescriptorBlock(
    std::span<const uint8_t> payload, size_t blockOffset, const PsdImportLimits& limits,
    PsdDescriptorBudget* budget, std::vector<PsdImportWarning>* warnings, std::string warningCode,
    std::string warningMsg) {
  ByteReader descReader(payload, blockOffset);
  auto desc = ParseVersionedDescriptor(&descReader, limits, budget);
  if (!desc) {
    if (desc.error().code == PsdImportErrorCode::LimitExceeded) {
      return Unexpected(std::move(desc).error());
    }
    if (!warningCode.empty()) {
      AddWarning(warnings, limits, std::move(warningCode), std::move(warningMsg));
    }
    return std::optional<PsdDescriptor>{};
  }
  return std::optional<PsdDescriptor>(std::move(*desc));
}

void WarnGradientStyle(const PsdGradient& grad, const PsdImportLimits& limits,
                       std::vector<PsdImportWarning>* warnings, std::string_view noiseMsg,
                       std::string_view approxMsg) {
  if (grad.isNoise) {
    AddWarning(warnings, limits, "unsupported_noise_gradient", std::string(noiseMsg));
  } else if (grad.type == PsdGradient::Type::Unsupported) {
    AddWarning(warnings, limits, "approximated_gradient_type", std::string(approxMsg));
  }
}

Expected<void, PsdImportError> ParseGradientFillBlock(std::span<const uint8_t> payload,
                                                      size_t blockOffset,
                                                      const PsdImportLimits& limits,
                                                      PsdDescriptorBudget* budget, PsdLayer* layer,
                                                      std::vector<PsdImportWarning>* warnings) {
  auto desc = ReadDescriptorBlock(payload, blockOffset, limits, budget, warnings, "malformed_gdfl",
                                  "Skipped malformed gradient fill descriptor");
  if (!desc.has_value()) {
    return Unexpected(std::move(desc).error());
  }
  if (!*desc) {
    return {};
  }
  if (auto grad = ParseGradientDescriptor(**desc, limits.maxGradientStops)) {
    WarnGradientStyle(*grad, limits, warnings,
                      "Noise gradient fill is not supported and was omitted",
                      "Unsupported gradient style approximated as linear gradient");
    if (!grad->isNoise) {
      layer->gradientFill = std::move(*grad);
    }
  }
  return {};
}

Expected<void, PsdImportError> ParseVectorStrokeBlock(std::span<const uint8_t> payload,
                                                      size_t blockOffset, double dpiX,
                                                      const PsdImportLimits& limits,
                                                      PsdDescriptorBudget* budget, PsdLayer* layer,
                                                      std::vector<PsdImportWarning>* warnings) {
  auto desc = ReadDescriptorBlock(payload, blockOffset, limits, budget, warnings, "malformed_vstk",
                                  "Skipped malformed vector stroke descriptor");
  if (!desc.has_value()) {
    return Unexpected(std::move(desc).error());
  }
  if (!*desc) {
    return {};
  }
  auto stroke = ParseVectorStrokeDescriptor(**desc, limits.maxGradientStops, dpiX);
  if (stroke.gradient) {
    WarnGradientStyle(*stroke.gradient, limits, warnings,
                      "Noise gradient stroke is not supported and was omitted",
                      "Unsupported stroke gradient style approximated as linear gradient");
    if (stroke.gradient->isNoise) {
      stroke.gradient.reset();
    }
  }
  layer->vectorStroke = std::move(stroke);
  return {};
}

Expected<void, PsdImportError> ParseSoCoBlock(std::span<const uint8_t> payload, size_t blockOffset,
                                              const PsdImportLimits& limits,
                                              PsdDescriptorBudget* budget, PsdLayer* layer,
                                              std::vector<PsdImportWarning>* warnings) {
  auto desc = ReadDescriptorBlock(payload, blockOffset, limits, budget, warnings, "malformed_soco",
                                  "Skipped malformed solid color fill descriptor");
  if (!desc.has_value()) {
    return Unexpected(std::move(desc).error());
  }
  if (*desc) {
    if (const auto* clr = (*desc)->findDescriptor("Clr ")) {
      layer->solidColorFill = ParseColorDescriptor(*clr);
    }
  }
  return {};
}

Expected<void, PsdImportError> ParseVogkBlock(std::span<const uint8_t> payload, size_t blockOffset,
                                              const PsdImportLimits& limits,
                                              PsdDescriptorBudget* budget, PsdLayer* layer,
                                              std::vector<PsdImportWarning>* warnings) {
  ByteReader vogkReader(payload, blockOffset);
  const auto vogkVersion = vogkReader.readU32BE();
  if (!vogkVersion || *vogkVersion != 1) {
    return {};
  }
  auto desc =
      ReadDescriptorBlock(payload.subspan(4), blockOffset + 4, limits, budget, warnings, "", "");
  if (!desc.has_value()) {
    return Unexpected(std::move(desc).error());
  }
  if (*desc) {
    layer->originShape = ParseOriginShapeDescriptor(**desc);
  }
  return {};
}

Expected<void, PsdImportError> ParseTyShBlock(std::span<const uint8_t> payload,
                                              const PsdImportLimits& limits,
                                              PsdDescriptorBudget* budget, PsdLayer* layer,
                                              std::vector<PsdImportWarning>* warnings) {
  auto text = ParseTypeToolBlock(payload, limits, budget);
  if (text) {
    layer->textData = std::move(*text);
    return {};
  }
  if (text.error().code == PsdImportErrorCode::LimitExceeded) {
    return Unexpected(std::move(text).error());
  }
  AddWarning(warnings, limits, "malformed_text_layer", "Skipped unreadable type layer descriptor");
  return {};
}

Expected<void, PsdImportError> ParseLayerEffectsInfoBlock(
    std::span<const uint8_t> payload, size_t blockOffset, const PsdImportLimits& limits,
    PsdDescriptorBudget* budget, PsdLayer* layer, std::vector<PsdImportWarning>* warnings) {
  auto parsedEffects =
      ParseLayerEffectsBlock(payload, limits, budget, warnings, layer->name, blockOffset);
  if (parsedEffects) {
    layer->layerEffects = std::move(*parsedEffects);
    return {};
  }
  if (parsedEffects.error().code == PsdImportErrorCode::LimitExceeded) {
    return Unexpected(std::move(parsedEffects).error());
  }
  AddWarning(warnings, limits, "malformed_layer_effects",
             "Skipped malformed layer effects descriptor on layer \"" + layer->name + "\"");
  return {};
}

void DispatchUnsupportedInfoBlock(FourCC key, const PsdImportLimits& limits, PsdLayer* layer,
                                  std::vector<PsdImportWarning>* warnings) {
  if (key == "Lr16" || key == "Lr32") {
    AddWarning(warnings, limits, "unsupported_lr16_block",
               "Skipped a 16/32-bit layer block that does not hold the layers of this file");
  } else if (key == "PtFl") {
    layer->hasPatternFill = true;
    AddWarning(warnings, limits, "unsupported_pattern_fill",
               "Pattern fill layer \"" + layer->name + "\" is not supported");
  } else if (IsAdjustmentKey(key)) {
    layer->hasAdjustmentLayer = true;
    AddWarning(warnings, limits, "unsupported_adjustment_layer",
               "Adjustment layer \"" + layer->name + "\" is not supported");
  }
}

Expected<void, PsdImportError> ParseVscgBlock(std::span<const uint8_t> payload, size_t blockOffset,
                                              const PsdImportLimits& limits,
                                              PsdDescriptorBudget* budget, PsdLayer* layer,
                                              std::vector<PsdImportWarning>* warnings) {
  if (payload.size() < 4) {
    AddWarning(warnings, limits, "malformed_vscg", "Skipped truncated vector shape content block");
    return {};
  }
  const FourCC contentKey{{static_cast<char>(payload[0]), static_cast<char>(payload[1]),
                           static_cast<char>(payload[2]), static_cast<char>(payload[3])}};
  const auto rest = payload.subspan(4);
  if (contentKey == "SoCo") {
    auto status = ParseSoCoBlock(rest, blockOffset + 4, limits, budget, layer, warnings);
    if (status && layer->solidColorFill) {
      layer->gradientFill.reset();
    }
    return status;
  }
  if (contentKey == "GdFl") {
    auto status = ParseGradientFillBlock(rest, blockOffset + 4, limits, budget, layer, warnings);
    if (status && layer->gradientFill) {
      layer->solidColorFill.reset();
    }
    return status;
  }
  if (contentKey == "PtFl") {
    layer->hasPatternFill = true;
    AddWarning(warnings, limits, "unsupported_pattern_fill",
               "Pattern fill layer \"" + layer->name + "\" is not supported");
  }
  return {};
}

Expected<void, PsdImportError> DispatchShapeInfoBlock(FourCC key, std::span<const uint8_t> payload,
                                                      size_t blockOffset,
                                                      const PsdImportLimits& limits, double dpiX,
                                                      PsdDescriptorBudget* budget, PsdLayer* layer,
                                                      std::vector<PsdImportWarning>* warnings) {
  if (key == "vmsk" || key == "vsms") {
    auto parsed = ParseVectorMaskBlock(payload, limits, blockOffset);
    if (!parsed) {
      return Unexpected(std::move(parsed).error());
    }
    layer->vectorMask = std::move(*parsed);
    return {};
  }
  if (key == "SoCo") {
    return ParseSoCoBlock(payload, blockOffset, limits, budget, layer, warnings);
  }
  if (key == "GdFl") {
    return ParseGradientFillBlock(payload, blockOffset, limits, budget, layer, warnings);
  }
  if (key == "vscg") {
    return ParseVscgBlock(payload, blockOffset, limits, budget, layer, warnings);
  }
  if (key == "vstk") {
    return ParseVectorStrokeBlock(payload, blockOffset, dpiX, limits, budget, layer, warnings);
  }
  if (key == "vogk") {
    return ParseVogkBlock(payload, blockOffset, limits, budget, layer, warnings);
  }
  DispatchUnsupportedInfoBlock(key, limits, layer, warnings);
  return {};
}

Expected<void, PsdImportError> DispatchAdditionalInfoBlock(
    FourCC key, std::span<const uint8_t> payload, size_t blockOffset, const PsdImportLimits& limits,
    double dpiX, PsdDescriptorBudget* budget, PsdLayer* layer,
    std::vector<PsdImportWarning>* warnings) {
  if (key == "luni") {
    return ParseLuniBlock(payload, blockOffset, limits, layer, warnings);
  }
  if (key == "lsct" || key == "lsdk") {
    ParseSectionDividerBlock(payload, blockOffset, layer);
    return {};
  }
  if (key == "iOpa" && !payload.empty()) {
    layer->fillOpacity = payload[0];
    return {};
  }
  if (key == "TySh") {
    return ParseTyShBlock(payload, limits, budget, layer, warnings);
  }
  if (key == "lfx2" || key == "lmfx") {
    return ParseLayerEffectsInfoBlock(payload, blockOffset, limits, budget, layer, warnings);
  }
  return DispatchShapeInfoBlock(key, payload, blockOffset, limits, dpiX, budget, layer, warnings);
}

/// One `8BIM` tagged block of the layer and mask section.
struct TaggedBlock {
  FourCC key;                        ///< Block type.
  size_t offset = 0;                 ///< Absolute offset of \ref payload.
  std::span<const uint8_t> payload;  ///< Contents without padding.
};

Expected<TaggedBlock, PsdImportError> ReadTaggedBlock(ByteReader* reader, size_t alignment) {
  const auto sig = reader->readFourCC();
  const auto key = reader->readFourCC();
  const auto lengthOpt = reader->readU32BE();
  if (!sig || !key || *sig != "8BIM" || !lengthOpt) {
    return Unexpected(LayerError(PsdImportErrorCode::MalformedLayerSection,
                                 reader->absoluteOffset(), "Invalid additional layer info header"));
  }
  const uint64_t dataLen64 = *lengthOpt;
  // SPEC: Per-layer tagged blocks are 2-byte aligned; global layer-and-mask blocks are 4-byte
  // aligned.
  const uint64_t padding = (alignment - (dataLen64 % alignment)) % alignment;
  if (dataLen64 + padding > reader->remaining()) {
    return Unexpected(LayerError(PsdImportErrorCode::MalformedLayerSection,
                                 reader->absoluteOffset(),
                                 "Additional layer info block extends past layer bounds"));
  }
  const size_t blockOffset = reader->absoluteOffset();
  const auto payloadOpt = reader->readBytes(static_cast<size_t>(dataLen64));
  if (!payloadOpt || (padding > 0 && !reader->skip(static_cast<size_t>(padding)))) {
    return Unexpected(LayerError(PsdImportErrorCode::MalformedLayerSection, blockOffset,
                                 "Truncated additional layer info payload"));
  }
  return TaggedBlock{*key, blockOffset, *payloadOpt};
}

/// Reads every tagged block left in \p reader and passes it to \p handler.
template <typename Handler>
Expected<void, PsdImportError> ForEachTaggedBlock(ByteReader* reader, size_t maxBlocks,
                                                  size_t alignment, const Handler& handler) {
  size_t blockCount = 0;
  while (reader->remaining() >= 12) {
    if (blockCount >= maxBlocks) {
      return Unexpected(LayerError(PsdImportErrorCode::LimitExceeded, reader->absoluteOffset(),
                                   "Additional layer info block count exceeds limit"));
    }
    ++blockCount;
    const auto block = ReadTaggedBlock(reader, alignment);
    if (!block) {
      return Unexpected(block.error());
    }
    if (auto status = handler(*block); !status) {
      return status;
    }
  }
  return {};
}

Expected<void, PsdImportError> ReadLayerChannelRefs(ByteReader* reader, uint16_t channelCount,
                                                    std::vector<RawChannelRef>* outChannels) {
  outChannels->reserve(channelCount);
  for (uint16_t ch = 0; ch < channelCount; ++ch) {
    const auto id = reader->readI16BE();
    const auto len = reader->readU32BE();
    if (!id || !len) {
      return Unexpected(LayerError(PsdImportErrorCode::MalformedLayerSection,
                                   reader->absoluteOffset(), "Truncated layer channel descriptor"));
    }
    outChannels->push_back(RawChannelRef{*id, *len});
  }
  return {};
}

void ParseLayerMaskMeta(ByteReader* extra, uint32_t maskDataLen, RawLayerMaskMeta* maskMeta) {
  auto maskReaderOpt = extra->readSlice(maskDataLen);
  if (!maskReaderOpt || maskDataLen < 20) {
    return;
  }
  ByteReader& mr = *maskReaderOpt;
  const auto mTop = mr.readI32BE();
  const auto mLeft = mr.readI32BE();
  const auto mBottom = mr.readI32BE();
  const auto mRight = mr.readI32BE();
  const auto mDefault = mr.readU8();
  const auto mFlags = mr.readU8();
  const bool complete = mTop && mLeft && mBottom && mRight && mDefault && mFlags;
  if (!complete) {
    return;
  }
  *maskMeta = RawLayerMaskMeta{true, *mTop, *mLeft, *mBottom, *mRight, *mDefault, *mFlags};
}

Expected<void, PsdImportError> ParseLayerExtraData(ByteReader* extra, const PsdImportLimits& limits,
                                                   double dpiX, PsdDescriptorBudget* budget,
                                                   RawLayerRecord* record,
                                                   std::vector<PsdImportWarning>* warnings) {
  const auto maskDataLen = extra->readU32BE();
  if (!maskDataLen || *maskDataLen > extra->remaining()) {
    return Unexpected(LayerError(PsdImportErrorCode::MalformedLayerSection, extra->absoluteOffset(),
                                 "Invalid layer mask data length"));
  }
  ParseLayerMaskMeta(extra, *maskDataLen, &record->maskMeta);
  const auto blendingRangesLen = extra->readU32BE();
  if (!blendingRangesLen || !extra->skip(*blendingRangesLen)) {
    return Unexpected(LayerError(PsdImportErrorCode::MalformedLayerSection, extra->absoluteOffset(),
                                 "Malformed layer blending ranges block"));
  }
  const auto pascalName = extra->readPascalString(4);
  if (!pascalName) {
    return Unexpected(LayerError(PsdImportErrorCode::MalformedLayerSection, extra->absoluteOffset(),
                                 "Truncated layer Pascal name"));
  }
  record->layer.name = SanitizeForXml(*pascalName);
  return ForEachTaggedBlock(
      extra, limits.maxAdditionalLayerInfoBlocks, /*alignment=*/2, [&](const TaggedBlock& block) {
        return DispatchAdditionalInfoBlock(block.key, block.payload, block.offset, limits, dpiX,
                                           budget, &record->layer, warnings);
      });
}

Expected<void, PsdImportError> ReadLayerBoundsAndChannels(ByteReader* reader,
                                                          const PsdImportLimits& limits,
                                                          RawLayerRecord* record) {
  const auto top = reader->readI32BE();
  const auto left = reader->readI32BE();
  const auto bottom = reader->readI32BE();
  const auto right = reader->readI32BE();
  const auto channelCount = reader->readU16BE();
  if (!top || !left || !bottom || !right || !channelCount) {
    return Unexpected(LayerError(PsdImportErrorCode::MalformedLayerSection,
                                 reader->absoluteOffset(), "Truncated layer record header"));
  }
  uint32_t layerW = 0;
  uint32_t layerH = 0;
  if (*channelCount > limits.maxChannelsPerLayer ||
      !ValidateRectDimensions(*top, *left, *bottom, *right, limits, &layerW, &layerH)) {
    return Unexpected(LayerError(PsdImportErrorCode::LimitExceeded, reader->absoluteOffset(),
                                 "Layer channel count or dimensions exceed limits"));
  }
  record->layer.top = *top;
  record->layer.left = *left;
  record->layer.bottom = *bottom;
  record->layer.right = *right;
  return ReadLayerChannelRefs(reader, *channelCount, &record->channels);
}

Expected<uint32_t, PsdImportError> ReadLayerBlendHeader(ByteReader* reader, PsdLayer* layer) {
  const auto blendSig = reader->readFourCC();
  const auto blendMode = reader->readFourCC();
  const auto opacity = reader->readU8();
  const auto clipping = reader->readU8();
  const auto flags = reader->readU8();
  const auto filler = reader->readU8();
  const auto extraLen = reader->readU32BE();
  if (!blendSig || !blendMode || !opacity || !clipping || !flags || !filler || !extraLen ||
      *blendSig != "8BIM") {
    return Unexpected(LayerError(PsdImportErrorCode::MalformedLayerSection,
                                 reader->absoluteOffset(), "Malformed layer blend mode or flags"));
  }
  layer->blendMode = *blendMode;
  layer->opacity = *opacity;
  layer->clipping = (*clipping != 0);
  layer->hidden = ((*flags & 0x02U) != 0);
  return *extraLen;
}

Expected<RawLayerRecord, PsdImportError> ParseLayerRecord(ByteReader* reader,
                                                          const PsdImportLimits& limits,
                                                          double dpiX,
                                                          PsdDescriptorBudget* descriptorBudget,
                                                          std::vector<PsdImportWarning>* warnings) {
  RawLayerRecord record;
  if (auto bounds = ReadLayerBoundsAndChannels(reader, limits, &record); !bounds) {
    return Unexpected(std::move(bounds).error());
  }
  const auto extraLen = ReadLayerBlendHeader(reader, &record.layer);
  if (!extraLen) {
    return Unexpected(std::move(extraLen).error());
  }
  auto extraReaderOpt = reader->readSlice(*extraLen);
  if (!extraReaderOpt) {
    return Unexpected(LayerError(PsdImportErrorCode::MalformedLayerSection,
                                 reader->absoluteOffset(),
                                 "Layer extra data extends beyond layer section"));
  }
  if (auto status =
          ParseLayerExtraData(&*extraReaderOpt, limits, dpiX, descriptorBudget, &record, warnings);
      !status) {
    return Unexpected(std::move(status).error());
  }
  return record;
}

bool HasEnabledVectorAndStyle(const PsdLayer& layer) {
  const bool maskDisabled = layer.vectorMask.has_value() && layer.vectorMask->disabled;
  const bool hasEnabledVector =
      (layer.vectorMask.has_value() && !layer.vectorMask->disabled) ||
      (!maskDisabled && layer.originShape.has_value() && !layer.originShape->invalidated);
  const bool hasStyle = layer.solidColorFill.has_value() || layer.gradientFill.has_value() ||
                        layer.vectorStroke.has_value();
  return hasEnabledVector && hasStyle;
}

bool ShouldDecodeLayerRaster(const PsdLayer& layer) {
  const bool isDivider =
      layer.hasSectionDivider && layer.sectionDivider != PsdSectionDivider::Other;
  if (isDivider || layer.hasAdjustmentLayer || layer.hasPatternFill || layer.textData.has_value()) {
    return false;
  }
  return !HasEnabledVectorAndStyle(layer);
}

uint8_t SampleUserMaskPixel(const RawLayerRecord& raw, std::span<const uint8_t> maskPlane,
                            uint32_t maskW, uint32_t maskH, int64_t mx, int64_t my) {
  const bool inBounds = !maskPlane.empty() && mx >= 0 && mx < maskW && my >= 0 && my < maskH;
  const uint8_t m = inBounds ? maskPlane[static_cast<size_t>(my) * maskW + static_cast<size_t>(mx)]
                             : raw.maskMeta.defaultColor;
  return (raw.maskMeta.flags & 0x04U) != 0 ? static_cast<uint8_t>(255 - m) : m;
}

void ApplyUserMaskToRgba(const RawLayerRecord& raw, uint32_t layerW, uint32_t layerH,
                         std::span<const uint8_t> maskPlane, uint32_t maskW, uint32_t maskH,
                         std::vector<uint8_t>* rgba) {
  if (!raw.maskMeta.present || (raw.maskMeta.flags & 0x02U) != 0) {
    return;
  }
  const bool relative = (raw.maskMeta.flags & 0x01U) != 0;
  // INVARIANT: Compute mask origin in 64-bit so extreme int32 layer offsets cannot overflow.
  const int64_t baseX = relative ? static_cast<int64_t>(raw.layer.left) + raw.maskMeta.left
                                 : static_cast<int64_t>(raw.maskMeta.left);
  const int64_t baseY = relative ? static_cast<int64_t>(raw.layer.top) + raw.maskMeta.top
                                 : static_cast<int64_t>(raw.maskMeta.top);
  for (uint32_t y = 0; y < layerH; ++y) {
    const int64_t my = static_cast<int64_t>(raw.layer.top) + y - baseY;
    for (uint32_t x = 0; x < layerW; ++x) {
      const int64_t mx = static_cast<int64_t>(raw.layer.left) + x - baseX;
      const uint8_t m = SampleUserMaskPixel(raw, maskPlane, maskW, maskH, mx, my);
      const size_t alphaIdx = (static_cast<size_t>(y) * layerW + x) * 4 + 3;
      (*rgba)[alphaIdx] =
          static_cast<uint8_t>((static_cast<uint32_t>((*rgba)[alphaIdx]) * m + 127U) / 255U);
    }
  }
}

struct DecodedLayerPlanes {
  std::vector<std::vector<uint8_t>> color;
  std::vector<uint8_t> alpha;
  std::vector<uint8_t> mask;
};

struct LayerChannelTarget {
  bool isColor = false;
  bool isAlpha = false;
  bool isUserMask = false;
  uint32_t width = 0;
  uint32_t height = 0;
};

std::optional<LayerChannelTarget> ResolveChannelTarget(int16_t channelId, size_t colorCount,
                                                       uint32_t layerW, uint32_t layerH,
                                                       uint32_t maskW, uint32_t maskH,
                                                       bool hasMask) {
  if (channelId >= 0 && static_cast<size_t>(channelId) < colorCount) {
    return LayerChannelTarget{.isColor = true, .width = layerW, .height = layerH};
  }
  if (channelId == -1) {
    return LayerChannelTarget{.isAlpha = true, .width = layerW, .height = layerH};
  }
  if (channelId == -2 && hasMask && maskW > 0 && maskH > 0) {
    return LayerChannelTarget{.isUserMask = true, .width = maskW, .height = maskH};
  }
  return std::nullopt;
}

bool ShouldDecodeChannel(int16_t channelId, bool canEmbed, bool canEmbedMask) {
  return (channelId == -2) ? canEmbedMask : canEmbed;
}

Expected<void, PsdImportError> DecodeSingleLayerChannel(
    ByteReader* reader, const RawChannelRef& chRef, const PsdDocument& doc,
    const PsdImportOptions& options, bool canEmbed, bool canEmbedMask, uint32_t layerW,
    uint32_t layerH, uint32_t maskW, uint32_t maskH, bool hasMask, size_t* totalDecompressedBytes,
    DecodedLayerPlanes* planes) {
  const size_t chOffset = reader->absoluteOffset();
  auto chReaderOpt = reader->readSlice(chRef.dataLength);
  if (!chReaderOpt) {
    return Unexpected(LayerError(PsdImportErrorCode::MalformedLayerSection, chOffset,
                                 "Layer channel data extends beyond layer section"));
  }
  if (!ShouldDecodeChannel(chRef.id, canEmbed, canEmbedMask)) {
    return {};
  }
  const auto compression = chReaderOpt->readU16BE();
  if (!compression) {
    return Unexpected(LayerError(PsdImportErrorCode::MalformedLayerSection, chOffset,
                                 "Truncated layer channel compression header"));
  }
  const auto encoded = chReaderOpt->readBytes(chReaderOpt->remaining());
  const auto target =
      ResolveChannelTarget(chRef.id, planes->color.size(), layerW, layerH, maskW, maskH, hasMask);
  if (!encoded || !target) {
    return {};
  }
  auto decoded =
      DecodePsdChannel(*compression, *encoded, target->width, target->height, doc.bitDepth,
                       options.limits, totalDecompressedBytes, chOffset + 2);
  if (!decoded) {
    return Unexpected(std::move(decoded).error());
  }
  std::vector<uint8_t> normalized = NormalizeChannelTo8Bit(*decoded, doc.bitDepth);
  if (target->isColor) {
    planes->color[static_cast<size_t>(chRef.id)] = std::move(normalized);
  } else if (target->isAlpha) {
    planes->alpha = std::move(normalized);
  } else {
    planes->mask = std::move(normalized);
  }
  return {};
}

bool ValidateLayerAndMaskRects(const RawLayerRecord& raw, const PsdImportLimits& limits,
                               uint32_t* layerW, uint32_t* layerH, uint32_t* maskW,
                               uint32_t* maskH) {
  if (!ValidateRectDimensions(raw.layer.top, raw.layer.left, raw.layer.bottom, raw.layer.right,
                              limits, layerW, layerH)) {
    return false;
  }
  if (raw.maskMeta.present &&
      !ValidateRectDimensions(raw.maskMeta.top, raw.maskMeta.left, raw.maskMeta.bottom,
                              raw.maskMeta.right, limits, maskW, maskH)) {
    return false;
  }
  return true;
}

void FinalizeLayerRaster(const PsdDocument& doc, uint32_t layerW, uint32_t layerH, uint32_t maskW,
                         uint32_t maskH, const DecodedLayerPlanes& planes, RawLayerRecord* raw) {
  const uint64_t layerPixels = static_cast<uint64_t>(layerW) * layerH;
  std::vector<std::span<const uint8_t>> planeSpans;
  for (const auto& plane : planes.color) {
    if (plane.size() != layerPixels) {
      return;
    }
    planeSpans.push_back(plane);
  }
  std::vector<uint8_t> rgba = ConvertPlanesToRgba8(doc.colorMode, planeSpans, planes.alpha,
                                                   static_cast<size_t>(layerPixels));
  ApplyUserMaskToRgba(*raw, layerW, layerH, planes.mask, maskW, maskH, &rgba);
  raw->layer.rasterImage =
      PsdRasterImage{raw->layer.left, raw->layer.top, layerW, layerH, std::move(rgba)};
}

bool FitsInInt32(int64_t x, int64_t y) {
  return x >= std::numeric_limits<int32_t>::min() && x <= std::numeric_limits<int32_t>::max() &&
         y >= std::numeric_limits<int32_t>::min() && y <= std::numeric_limits<int32_t>::max();
}

std::optional<PsdRasterImage> BuildUserMaskImage(const RawLayerRecord& raw, uint32_t maskW,
                                                 uint32_t maskH, std::span<const uint8_t> maskPlane,
                                                 bool inverted) {
  if (maskPlane.size() != static_cast<size_t>(maskW) * maskH || maskW == 0 || maskH == 0) {
    return std::nullopt;
  }
  const bool relative = (raw.maskMeta.flags & 0x01U) != 0;
  const int64_t baseX = relative ? static_cast<int64_t>(raw.layer.left) + raw.maskMeta.left
                                 : static_cast<int64_t>(raw.maskMeta.left);
  const int64_t baseY = relative ? static_cast<int64_t>(raw.layer.top) + raw.maskMeta.top
                                 : static_cast<int64_t>(raw.maskMeta.top);
  if (!FitsInInt32(baseX, baseY)) {
    return std::nullopt;
  }
  std::vector<uint8_t> rgba(maskPlane.size() * 4);
  for (size_t i = 0; i < maskPlane.size(); ++i) {
    const uint8_t lum = inverted ? static_cast<uint8_t>(255 - maskPlane[i]) : maskPlane[i];
    rgba[i * 4 + 0] = lum;
    rgba[i * 4 + 1] = lum;
    rgba[i * 4 + 2] = lum;
    rgba[i * 4 + 3] = 255;
  }
  return PsdRasterImage{static_cast<int32_t>(baseX), static_cast<int32_t>(baseY), maskW, maskH,
                        std::move(rgba)};
}

void FinalizeStandaloneUserMask(const RawLayerRecord& raw, uint32_t maskW, uint32_t maskH,
                                std::span<const uint8_t> maskPlane, PsdLayer* layer) {
  const bool inverted = (raw.maskMeta.flags & 0x04U) != 0;
  const uint8_t defaultColor =
      inverted ? static_cast<uint8_t>(255 - raw.maskMeta.defaultColor) : raw.maskMeta.defaultColor;
  PsdUserMask userMask{.defaultColor = defaultColor};
  if (auto img = BuildUserMaskImage(raw, maskW, maskH, maskPlane, inverted)) {
    userMask.image = std::move(*img);
  }
  layer->userMask = std::move(userMask);
}

struct LayerEmbedPlan {
  bool canEmbedRaster = false;
  bool canEmbedMask = false;
  bool isTooLarge = false;  ///< Whether the pixels or the mask exceed the pixel budget.
};

bool CheckEmbedBudget(bool wanted, uint64_t pixels, const RawLayerRecord& raw,
                      const PsdImportOptions& options, const char* warningCode,
                      const char* messagePrefix, std::vector<PsdImportWarning>* warnings) {
  if (!wanted) {
    return false;
  }
  if (pixels <= options.limits.maxRasterEmbedPixels) {
    return true;
  }
  AddWarning(warnings, options.limits, warningCode,
             std::string(messagePrefix) + raw.layer.name + "\" exceeding pixel budget");
  return false;
}

LayerEmbedPlan ComputeLayerEmbedPlan(const RawLayerRecord& raw, const PsdImportOptions& options,
                                     uint32_t layerW, uint32_t layerH, uint32_t maskW,
                                     uint32_t maskH, std::vector<PsdImportWarning>* warnings) {
  const uint64_t layerPixels = static_cast<uint64_t>(layerW) * static_cast<uint64_t>(layerH);
  const bool wantRaster = options.embedRasterLayers && ShouldDecodeLayerRaster(raw.layer);
  const bool wantMask =
      options.embedRasterLayers && raw.maskMeta.present && (raw.maskMeta.flags & 0x02U) == 0;
  const uint64_t maskPixels = static_cast<uint64_t>(maskW) * static_cast<uint64_t>(maskH);
  const bool rasterFits =
      CheckEmbedBudget(wantRaster, layerPixels, raw, options, "raster_layer_too_large",
                       "Omitted raster layer \"", warnings);
  const bool maskFits = CheckEmbedBudget(wantMask, maskPixels, raw, options, "user_mask_too_large",
                                         "Omitted user mask on layer \"", warnings);
  return LayerEmbedPlan{.canEmbedRaster = rasterFits && layerW > 0 && layerH > 0,
                        .canEmbedMask = maskFits,
                        .isTooLarge = wantRaster != rasterFits || wantMask != maskFits};
}

Expected<void, PsdImportError> DecodeLayerChannels(ByteReader* reader, const PsdDocument& doc,
                                                   const PsdImportOptions& options,
                                                   size_t* totalDecompressedBytes,
                                                   RawLayerRecord* raw,
                                                   std::vector<PsdImportWarning>* warnings) {
  uint32_t layerW = 0;
  uint32_t layerH = 0;
  uint32_t maskW = 0;
  uint32_t maskH = 0;
  if (!ValidateLayerAndMaskRects(*raw, options.limits, &layerW, &layerH, &maskW, &maskH)) {
    return Unexpected(LayerError(PsdImportErrorCode::LimitExceeded, reader->absoluteOffset(),
                                 "Layer or mask dimensions exceed configured limits"));
  }
  const LayerEmbedPlan plan =
      ComputeLayerEmbedPlan(*raw, options, layerW, layerH, maskW, maskH, warnings);
  raw->layer.isMissingPixels = plan.isTooLarge;
  DecodedLayerPlanes planes;
  planes.color.resize(RequiredColorChannels(doc.colorMode));
  for (const RawChannelRef& chRef : raw->channels) {
    if (auto status = DecodeSingleLayerChannel(
            reader, chRef, doc, options, plan.canEmbedRaster, plan.canEmbedMask, layerW, layerH,
            maskW, maskH, raw->maskMeta.present, totalDecompressedBytes, &planes);
        !status) {
      return status;
    }
  }
  if (plan.canEmbedRaster) {
    FinalizeLayerRaster(doc, layerW, layerH, maskW, maskH, planes, raw);
  }
  if (!raw->layer.rasterImage && plan.canEmbedMask) {
    FinalizeStandaloneUserMask(*raw, maskW, maskH, planes.mask, &raw->layer);
  }
  return {};
}

/// Returns whether the flat picture of \p doc has a plane after its colors.
bool HasExtraMergedPlane(const PsdDocument& doc) {
  return doc.channels > RequiredColorChannels(doc.colorMode);
}

/// Returns whether the flat picture of \p doc has a plane for its transparency.
bool HasMergedAlphaPlane(const PsdDocument& doc) {
  // SPEC: Only a negative layer count marks the extra merged channel as composite transparency.
  return doc.hasMergedAlpha.value_or(false) && HasExtraMergedPlane(doc);
}

/// Returns how many planes of the flat picture the import uses: color, then transparency. The other
/// channels of the file come after them.
uint16_t MergedPlaneCount(const PsdDocument& doc) {
  return static_cast<uint16_t>(RequiredColorChannels(doc.colorMode) +
                               (HasMergedAlphaPlane(doc) ? 1 : 0));
}

Expected<std::vector<uint8_t>, PsdImportError> DecodeMergedPackBits(
    ByteReader* reader, const PsdDocument& doc, const PsdImportLimits& limits,
    size_t bytesPerSample, size_t totalBytes, size_t dataOffset, uint64_t nextTotal,
    size_t* totalDecompressedBytes) {
  uint64_t totalRows = 0;
  uint64_t tableBytes = 0;
  std::optional<ByteReader> table;
  if (CheckedMultiply(doc.height, doc.channels, &totalRows) &&
      CheckedMultiply(totalRows, 2, &tableBytes)) {
    table = reader->readSlice(static_cast<size_t>(tableBytes));
  }
  if (!table) {
    return Unexpected(LayerError(PsdImportErrorCode::DecompressionFailed, dataOffset,
                                 "Truncated merged PackBits row byte-count table"));
  }
  const size_t usedRows = static_cast<size_t>(doc.height) * MergedPlaneCount(doc);
  std::vector<uint16_t> rowCounts;
  rowCounts.reserve(usedRows);
  for (size_t i = 0; i < usedRows; ++i) {
    const auto count = table->readU16BE();
    if (!count) {
      return Unexpected(LayerError(PsdImportErrorCode::DecompressionFailed, dataOffset,
                                   "Truncated merged PackBits row byte count"));
    }
    rowCounts.push_back(*count);
  }
  const auto encoded = reader->readBytes(reader->remaining());
  if (!encoded) {
    return std::vector<uint8_t>{};
  }
  uint64_t maxFromRatio = 0;
  if (!CheckedMultiply(encoded->size(), limits.maxExpansionRatio, &maxFromRatio) ||
      !CheckedAdd(maxFromRatio, 1024, &maxFromRatio)) {
    maxFromRatio = std::numeric_limits<uint64_t>::max();
  }
  if (totalBytes > maxFromRatio) {
    return Unexpected(LayerError(PsdImportErrorCode::LimitExceeded, dataOffset,
                                 "Merged PackBits expansion ratio exceeds limit"));
  }
  *totalDecompressedBytes = static_cast<size_t>(nextTotal);
  return DecodePackBitsScanlines(*encoded, rowCounts,
                                 static_cast<size_t>(doc.width) * bytesPerSample, dataOffset);
}

Expected<std::vector<uint8_t>, PsdImportError> DecodeMergedZip(
    ByteReader* reader, PsdCompression compression, const PsdDocument& doc,
    const PsdImportLimits& limits, size_t dataOffset, size_t* totalDecompressedBytes) {
  uint64_t combinedHeight = 0;
  if (!CheckedMultiply(doc.height, MergedPlaneCount(doc), &combinedHeight) ||
      combinedHeight > std::numeric_limits<uint32_t>::max()) {
    return Unexpected(LayerError(PsdImportErrorCode::LimitExceeded, dataOffset,
                                 "Merged ZIP image dimensions overflow"));
  }
  const auto encoded = reader->readBytes(reader->remaining());
  if (!encoded) {
    return std::vector<uint8_t>{};
  }
  PsdImportLimits mergedLimits = limits;
  mergedLimits.maxDecompressedChannelBytes = limits.maxTotalDecompressedBytes;
  return DecodeLeadingZipRows(compression, *encoded, doc.width,
                              static_cast<uint32_t>(combinedHeight), doc.bitDepth, mergedLimits,
                              totalDecompressedBytes, dataOffset);
}

Expected<std::vector<uint8_t>, PsdImportError> DecodeMergedPlanes(
    ByteReader* reader, uint16_t compression, const PsdDocument& doc, const PsdImportLimits& limits,
    size_t bytesPerSample, size_t totalBytes, size_t dataOffset, uint64_t nextTotal,
    size_t* totalDecompressedBytes) {
  if (compression == static_cast<uint16_t>(PsdCompression::Raw)) {
    const auto rawOpt = reader->readBytes(reader->remaining());
    if (!rawOpt || rawOpt->size() < totalBytes) {
      return Unexpected(LayerError(PsdImportErrorCode::DecompressionFailed, dataOffset,
                                   "Truncated merged raw image data"));
    }
    *totalDecompressedBytes = static_cast<size_t>(nextTotal);
    return std::vector<uint8_t>(rawOpt->begin(),
                                rawOpt->begin() + static_cast<ptrdiff_t>(totalBytes));
  }
  if (compression == static_cast<uint16_t>(PsdCompression::PackBitsRle)) {
    return DecodeMergedPackBits(reader, doc, limits, bytesPerSample, totalBytes, dataOffset,
                                nextTotal, totalDecompressedBytes);
  }
  if (compression == static_cast<uint16_t>(PsdCompression::Zip) ||
      compression == static_cast<uint16_t>(PsdCompression::ZipWithPrediction)) {
    return DecodeMergedZip(reader, static_cast<PsdCompression>(compression), doc, limits,
                           dataOffset, totalDecompressedBytes);
  }
  return Unexpected(LayerError(PsdImportErrorCode::UnsupportedCompression, dataOffset,
                               "Unsupported merged image compression"));
}

void StoreMergedImage(std::span<const uint8_t> allPlanes, size_t planeBytes, uint64_t pixelCount,
                      PsdDocument* doc) {
  const size_t requiredColor = RequiredColorChannels(doc->colorMode);
  std::vector<std::vector<uint8_t>> normalizedColor(requiredColor);
  std::vector<std::span<const uint8_t>> spans;
  for (size_t ch = 0; ch < requiredColor; ++ch) {
    normalizedColor[ch] = NormalizeChannelTo8Bit(
        std::span<const uint8_t>(allPlanes.data() + ch * planeBytes, planeBytes), doc->bitDepth);
    spans.push_back(normalizedColor[ch]);
  }
  std::vector<uint8_t> alpha;
  if (HasMergedAlphaPlane(*doc)) {
    alpha = NormalizeChannelTo8Bit(
        std::span<const uint8_t>(allPlanes.data() + requiredColor * planeBytes, planeBytes),
        doc->bitDepth);
  }
  doc->mergedImage = PsdRasterImage{
      0, 0, doc->width, doc->height,
      ConvertPlanesToRgba8(doc->colorMode, spans, alpha, static_cast<size_t>(pixelCount))};
}

bool ComputeMergedDecompressionBudget(uint64_t pixelCount, size_t bytesPerSample, uint16_t planes,
                                      const PsdImportLimits& limits, size_t totalDecompressedBytes,
                                      uint64_t* planeBytes64, uint64_t* totalBytes64,
                                      uint64_t* nextTotal) {
  return CheckedMultiply(pixelCount, bytesPerSample, planeBytes64) &&
         CheckedMultiply(*planeBytes64, planes, totalBytes64) &&
         *planeBytes64 <= limits.maxDecompressedChannelBytes &&
         CheckedAdd(totalDecompressedBytes, *totalBytes64, nextTotal) &&
         *nextTotal <= limits.maxTotalDecompressedBytes;
}

Expected<void, PsdImportError> ParseMergedImageData(ByteReader* reader,
                                                    const PsdImportOptions& options,
                                                    size_t* totalDecompressedBytes,
                                                    PsdDocument* doc) {
  if (reader->remaining() < 2) {
    return Unexpected(LayerError(PsdImportErrorCode::MalformedHeader, reader->absoluteOffset(),
                                 "Truncated or missing image data in flattened PSD"));
  }
  if (!options.embedRasterLayers) {
    return {};
  }
  const uint64_t pixelCount = static_cast<uint64_t>(doc->width) * doc->height;
  if (pixelCount > options.limits.maxRasterEmbedPixels) {
    AddWarning(&doc->warnings, options.limits, "merged_image_too_large",
               "Omitted flattened composite image exceeding pixel budget");
    return {};
  }
  const auto compression = reader->readU16BE();
  if (!compression) {
    return {};
  }
  const size_t dataOffset = reader->absoluteOffset();
  const size_t bytesPerSample = doc->bitDepth / 8;
  uint64_t planeBytes64 = 0;
  uint64_t totalBytes64 = 0;
  uint64_t nextTotal = 0;
  if (!ComputeMergedDecompressionBudget(pixelCount, bytesPerSample, MergedPlaneCount(*doc),
                                        options.limits, *totalDecompressedBytes, &planeBytes64,
                                        &totalBytes64, &nextTotal)) {
    return Unexpected(LayerError(PsdImportErrorCode::LimitExceeded, dataOffset,
                                 "Merged image exceeds configured decompression limits"));
  }
  auto allPlanes = DecodeMergedPlanes(reader, *compression, *doc, options.limits, bytesPerSample,
                                      static_cast<size_t>(totalBytes64), dataOffset, nextTotal,
                                      totalDecompressedBytes);
  if (!allPlanes) {
    return Unexpected(std::move(allPlanes).error());
  }
  if (allPlanes->size() >= totalBytes64) {
    StoreMergedImage(*allPlanes, static_cast<size_t>(planeBytes64), pixelCount, doc);
  }
  return {};
}

Expected<void, PsdImportError> ValidateHeaderDimensions(uint16_t channels, uint32_t width,
                                                        uint32_t height,
                                                        const PsdImportLimits& limits) {
  if (channels < kMinSpecChannels || channels > kMaxSpecChannels) {
    return Unexpected(LayerError(PsdImportErrorCode::MalformedHeader, 12,
                                 "Channel count out of PSD specification range"));
  }
  if (width == 0 || height == 0 || width > kMaxSpecPsdDimension || height > kMaxSpecPsdDimension) {
    return Unexpected(LayerError(PsdImportErrorCode::MalformedHeader, 14,
                                 "Canvas dimensions out of PSD specification range"));
  }
  uint64_t canvasPixels = 0;
  if (width > limits.maxWidth || height > limits.maxHeight ||
      !CheckedMultiply(width, height, &canvasPixels) || canvasPixels > limits.maxPixels) {
    return Unexpected(LayerError(PsdImportErrorCode::LimitExceeded, 14,
                                 "Canvas dimensions exceed configured resource limits"));
  }
  return {};
}

Expected<void, PsdImportError> ValidateHeaderFields(uint16_t channels, uint32_t width,
                                                    uint32_t height, uint16_t depth,
                                                    uint16_t colorModeRaw,
                                                    const PsdImportLimits& limits) {
  if (auto dimStatus = ValidateHeaderDimensions(channels, width, height, limits); !dimStatus) {
    return dimStatus;
  }
  if (depth != 8 && depth != 16) {
    return Unexpected(LayerError(PsdImportErrorCode::UnsupportedBitDepth, 22,
                                 "Only 8-bit and 16-bit PSD channels are supported"));
  }
  const size_t requiredColor = RequiredColorChannels(static_cast<PsdColorMode>(colorModeRaw));
  if (requiredColor == 0) {
    return Unexpected(LayerError(PsdImportErrorCode::UnsupportedColorMode, 24,
                                 "Only Grayscale, RGB, and CMYK color modes are supported"));
  }
  if (channels < requiredColor) {
    return Unexpected(LayerError(PsdImportErrorCode::MalformedHeader, 12,
                                 "Header channel count smaller than required for color mode"));
  }
  return {};
}

Expected<void, PsdImportError> ValidateHeaderSignatureAndVersion(ByteReader* reader) {
  const auto sig = reader->readFourCC();
  if (!sig || *sig != "8BPS") {
    return Unexpected(LayerError(PsdImportErrorCode::InvalidSignature, 0,
                                 "Missing 8BPS Photoshop file signature"));
  }
  const auto version = reader->readU16BE();
  if (!version || *version != 1) {
    const std::string msg = (version && *version == 2)
                                ? "PSB (version 2) large document format is not supported"
                                : "Unsupported PSD version";
    return Unexpected(LayerError(PsdImportErrorCode::UnsupportedVersion, 4, msg));
  }
  if (!reader->skip(6)) {
    return Unexpected(
        LayerError(PsdImportErrorCode::MalformedHeader, 6, "Truncated reserved header bytes"));
  }
  return {};
}

Expected<PsdDocument, PsdImportError> ParsePsdHeader(ByteReader* reader,
                                                     const PsdImportLimits& limits) {
  if (auto sigStatus = ValidateHeaderSignatureAndVersion(reader); !sigStatus) {
    return Unexpected(std::move(sigStatus).error());
  }
  const auto channels = reader->readU16BE();
  const auto height = reader->readU32BE();
  const auto width = reader->readU32BE();
  const auto depth = reader->readU16BE();
  const auto colorModeRaw = reader->readU16BE();
  if (!channels || !height || !width || !depth || !colorModeRaw) {
    return Unexpected(LayerError(PsdImportErrorCode::MalformedHeader, reader->absoluteOffset(),
                                 "Truncated PSD header fields"));
  }
  if (auto fields = ValidateHeaderFields(*channels, *width, *height, *depth, *colorModeRaw, limits);
      !fields) {
    return Unexpected(std::move(fields).error());
  }
  PsdDocument doc;
  doc.width = *width;
  doc.height = *height;
  doc.channels = *channels;
  doc.bitDepth = *depth;
  doc.colorMode = static_cast<PsdColorMode>(*colorModeRaw);
  return doc;
}

Expected<void, PsdImportError> SkipBoundedSection(ByteReader* reader, size_t maxBytes,
                                                  PsdImportErrorCode malformedCode,
                                                  const char* label) {
  const auto len = reader->readU32BE();
  if (!len) {
    return Unexpected(LayerError(malformedCode, reader->absoluteOffset(),
                                 std::string("Truncated ") + label + " length"));
  }
  if (*len > maxBytes) {
    return Unexpected(LayerError(PsdImportErrorCode::LimitExceeded, reader->absoluteOffset(),
                                 std::string(label) + " exceeds configured limit"));
  }
  if (!reader->skip(*len)) {
    return Unexpected(LayerError(malformedCode, reader->absoluteOffset(),
                                 std::string(label) + " extends past end of file"));
  }
  return {};
}

/// Returns the RGBA bytes that \p layer keeps in memory.
size_t LayerPixelBytes(const PsdLayer& layer) {
  size_t bytes = layer.rasterImage ? layer.rasterImage->rgba.size() : 0;
  if (layer.userMask) {
    bytes += layer.userMask->image.rgba.size();
  }
  return bytes;
}

Expected<void, PsdImportError> ReadLayerRecordsAndChannels(ByteReader* li, size_t layerCount,
                                                           const PsdImportOptions& options,
                                                           PsdDescriptorBudget* descriptorBudget,
                                                           size_t* totalDecompressedBytes,
                                                           PsdDocument* doc) {
  std::vector<RawLayerRecord> rawLayers;
  rawLayers.reserve(layerCount);
  for (size_t i = 0; i < layerCount; ++i) {
    auto rec =
        ParseLayerRecord(li, options.limits, doc->resolutionDpiX, descriptorBudget, &doc->warnings);
    if (!rec) {
      return Unexpected(std::move(rec).error());
    }
    rawLayers.push_back(std::move(*rec));
  }
  size_t layerPixelBytes = 0;
  for (auto& raw : rawLayers) {
    if (auto dec =
            DecodeLayerChannels(li, *doc, options, totalDecompressedBytes, &raw, &doc->warnings);
        !dec) {
      return dec;
    }
    layerPixelBytes += LayerPixelBytes(raw.layer);
    if (layerPixelBytes > options.limits.maxTotalLayerPixelBytes) {
      return Unexpected(LayerError(PsdImportErrorCode::LimitExceeded, li->absoluteOffset(),
                                   "Layer pixels need more memory than the import may use"));
    }
    doc->layers.push_back(std::move(raw.layer));
  }
  return {};
}

/// Takes the length-prefixed layer info section from \p lmi. The result is empty without layers.
Expected<ByteReader, PsdImportError> ReadLayerInfoSection(ByteReader* lmi) {
  const auto layerInfoLen = lmi->readU32BE();
  if (!layerInfoLen) {
    return Unexpected(LayerError(PsdImportErrorCode::MalformedLayerSection, lmi->absoluteOffset(),
                                 "Truncated layer info length"));
  }
  auto section = lmi->readSlice(*layerInfoLen);
  if (!section) {
    return Unexpected(LayerError(PsdImportErrorCode::MalformedLayerSection, lmi->absoluteOffset(),
                                 "Layer info extends past layer and mask section"));
  }
  if ((*layerInfoLen & 1U) != 0 && lmi->remaining() > 0) {
    (void)lmi->skip(1);
  }
  return *section;
}

/// Parses the layer count, records and channel data. Does nothing if \p layerInfo is empty.
Expected<void, PsdImportError> ParseLayerInfo(ByteReader* layerInfo,
                                              const PsdImportOptions& options,
                                              PsdDescriptorBudget* descriptorBudget,
                                              size_t* totalDecompressedBytes, PsdDocument* doc) {
  if (layerInfo->remaining() == 0) {
    return {};
  }
  const auto signedLayerCount = layerInfo->readI16BE();
  if (!signedLayerCount) {
    return Unexpected(LayerError(PsdImportErrorCode::MalformedLayerSection,
                                 layerInfo->absoluteOffset(), "Truncated layer count"));
  }
  const auto layerCount = static_cast<size_t>(std::abs(static_cast<int32_t>(*signedLayerCount)));
  if (layerCount > options.limits.maxLayers) {
    return Unexpected(LayerError(PsdImportErrorCode::LimitExceeded, layerInfo->absoluteOffset(),
                                 "Layer count exceeds configured limit"));
  }
  return ReadLayerRecordsAndChannels(layerInfo, layerCount, options, descriptorBudget,
                                     totalDecompressedBytes, doc);
}

/// Returns whether \p layerInfo starts with a layer count other than zero.
bool HasLayerCount(std::span<const uint8_t> layerInfo) {
  return layerInfo.size() >= 2 && (layerInfo[0] != 0 || layerInfo[1] != 0);
}

/// Reads the blocks after the global mask. Returns the one that holds the layers of a 16-bit file.
Expected<std::optional<ByteReader>, PsdImportError> ReadGlobalBlocks(
    ByteReader* lmi, const PsdImportOptions& options, PsdDescriptorBudget* descriptorBudget,
    PsdDocument* doc) {
  std::optional<ByteReader> deepLayers;
  PsdLayer globalSink;
  auto status =
      ForEachTaggedBlock(lmi, options.limits.maxGlobalAdditionalInfoBlocks, /*alignment=*/4,
                         [&](const TaggedBlock& block) -> Expected<void, PsdImportError> {
                           // SPEC: Adobe Photoshop File Format, "Layer and mask information
                           // section": the contents of `Lr16` start at the "Layer info" structure,
                           // after its length field.
                           if (block.key == "Lr16" && doc->bitDepth == 16) {
                             if (!deepLayers && HasLayerCount(block.payload)) {
                               deepLayers = ByteReader(block.payload, block.offset);
                             }
                             return {};
                           }
                           return DispatchAdditionalInfoBlock(
                               block.key, block.payload, block.offset, options.limits,
                               doc->resolutionDpiX, descriptorBudget, &globalSink, &doc->warnings);
                         });
  if (!status) {
    return Unexpected(std::move(status).error());
  }
  return deepLayers;
}

/// Skips the global layer mask, if \p lmi still holds one.
Expected<void, PsdImportError> SkipGlobalMask(ByteReader* lmi) {
  if (lmi->remaining() < 4) {
    return {};
  }
  const auto length = lmi->readU32BE();
  if (length && *length > 0 && !lmi->skip(*length)) {
    return Unexpected(LayerError(PsdImportErrorCode::MalformedLayerSection, lmi->absoluteOffset(),
                                 "Global layer mask extends past section bounds"));
  }
  return {};
}

/// Returns the layer count at the start of \p layerInfo, or zero if there is none. It is negative
/// if the flat picture has transparency.
int16_t ReadLayerCount(ByteReader layerInfo) {
  return layerInfo.readI16BE().value_or(0);
}

/// Returns whether the flat picture has transparency, or nothing if damage before the layer count
/// hides it. Reads only lengths, keys and the count, so that it also works for layers that are too
/// large to read.
std::optional<bool> ReadMergedAlpha(ByteReader section, const PsdImportLimits& limits,
                                    uint16_t bitDepth) {
  const auto layerInfo = ReadLayerInfoSection(&section);
  if (!layerInfo) {
    return std::nullopt;
  }
  int16_t layerCount = ReadLayerCount(*layerInfo);
  if (bitDepth != 16) {
    return layerCount < 0;
  }
  if (!SkipGlobalMask(&section)) {
    return layerCount != 0 ? std::optional(layerCount < 0) : std::nullopt;
  }
  bool foundDeepLayers = false;
  const auto status = ForEachTaggedBlock(
      &section, limits.maxGlobalAdditionalInfoBlocks, /*alignment=*/4,
      [&](const TaggedBlock& block) -> Expected<void, PsdImportError> {
        if (block.key == "Lr16" && !foundDeepLayers && HasLayerCount(block.payload)) {
          foundDeepLayers = true;
          layerCount = ReadLayerCount(ByteReader(block.payload, block.offset));
        }
        return {};
      });
  return status || layerCount != 0 ? std::optional(layerCount < 0) : std::nullopt;
}

/// Parses the content of the layer and mask section. In \ref LayerMode::Skip, checks only the
/// blocks around the layers.
Expected<void, PsdImportError> ParseLayersAndGlobalBlocks(ByteReader* section,
                                                          const PsdImportOptions& options,
                                                          PsdDescriptorBudget* descriptorBudget,
                                                          size_t* totalDecompressedBytes,
                                                          LayerMode layerMode, PsdDocument* doc) {
  if (section->remaining() > options.limits.maxLayerAndMaskBytes) {
    return Unexpected(LayerError(PsdImportErrorCode::LimitExceeded, section->absoluteOffset(),
                                 "Layer and mask section exceeds configured limit"));
  }
  const auto layerInfo = ReadLayerInfoSection(section);
  if (!layerInfo) {
    return Unexpected(layerInfo.error());
  }
  if (auto status = SkipGlobalMask(section); !status) {
    return status;
  }
  const auto deepLayers = ReadGlobalBlocks(section, options, descriptorBudget, doc);
  if (!deepLayers.has_value()) {
    return Unexpected(deepLayers.error());
  }
  if (layerMode == LayerMode::Skip) {
    return {};
  }
  ByteReader layers = deepLayers->value_or(*layerInfo);
  return ParseLayerInfo(&layers, options, descriptorBudget, totalDecompressedBytes, doc);
}

/// Parses the layer and mask section. If its content is damaged, leaves \p doc without layers, so
/// that the import uses the flat picture, which starts after the section. Fails if the length of
/// the section is damaged, because the start of the flat picture is unknown then.
Expected<void, PsdImportError> ParseLayerAndMaskSection(ByteReader* reader,
                                                        const PsdImportOptions& options,
                                                        PsdDescriptorBudget* descriptorBudget,
                                                        size_t* totalDecompressedBytes,
                                                        LayerMode layerMode, PsdDocument* doc) {
  const auto length = reader->readU32BE();
  auto section = length ? reader->readSlice(*length) : std::nullopt;
  if (!section) {
    return Unexpected(LayerError(PsdImportErrorCode::MalformedLayerSection,
                                 reader->absoluteOffset(),
                                 "Layer and mask section extends past end of file, so the start of "
                                 "the flat picture is unknown"));
  }
  if (*length == 0) {
    return {};
  }
  doc->hasMergedAlpha = ReadMergedAlpha(*section, options.limits, doc->bitDepth);
  const auto warningCount = static_cast<std::ptrdiff_t>(doc->warnings.size());
  const auto status = ParseLayersAndGlobalBlocks(&*section, options, descriptorBudget,
                                                 totalDecompressedBytes, layerMode, doc);
  if (!status) {
    doc->layers.clear();
    doc->warnings.erase(doc->warnings.begin() + warningCount, doc->warnings.end());
    *totalDecompressedBytes = 0;
    AddWarning(&doc->warnings, options.limits, "unreadable_layers",
               "Imported one flat picture, because the layers could not be read: " +
                   status.error().message);
    doc->layerError = status.error();
  }
  return {};
}

Expected<void, PsdImportError> ValidateTopLevelInput(std::span<const uint8_t> bytes,
                                                     const PsdImportLimits& limits) {
  if (bytes.empty()) {
    return Unexpected(LayerError(PsdImportErrorCode::EmptyInput, 0, "Input is empty"));
  }
  if (bytes.size() > limits.maxInputBytes) {
    return Unexpected(
        LayerError(PsdImportErrorCode::InputTooLarge, 0, "Input exceeds maximum configured size"));
  }
  if (bytes.size() < 26) {
    return Unexpected(LayerError(PsdImportErrorCode::MalformedHeader, 0,
                                 "Input shorter than 26-byte PSD header"));
  }
  return {};
}

Expected<void, PsdImportError> ParseImageResourcesSection(ByteReader* reader,
                                                          const PsdImportLimits& limits,
                                                          PsdDocument* doc) {
  const auto resourcesLen = reader->readU32BE();
  if (!resourcesLen || *resourcesLen > limits.maxImageResourcesBytes) {
    return Unexpected(LayerError(!resourcesLen ? PsdImportErrorCode::MalformedImageResources
                                               : PsdImportErrorCode::LimitExceeded,
                                 reader->absoluteOffset(),
                                 "Invalid or oversized image resources length"));
  }
  auto resourcesReaderOpt = reader->readSlice(*resourcesLen);
  if (!resourcesReaderOpt) {
    return Unexpected(LayerError(PsdImportErrorCode::MalformedImageResources,
                                 reader->absoluteOffset(),
                                 "Image resources extend past end of file"));
  }
  return ParseImageResources(&*resourcesReaderOpt, limits, doc);
}

/// Reads the flat picture of a file without usable layers. Returns the error of the layers, if they
/// have one and the file has no usable flat picture.
Expected<void, PsdImportError> ParseFlatPicture(ByteReader* reader, const PsdImportOptions& options,
                                                size_t* totalDecompressedBytes, PsdDocument* doc) {
  const bool isTransparencyUnknown = !doc->hasMergedAlpha && HasExtraMergedPlane(*doc);
  if (doc->layerError && (!doc->hasRealMergedData || isTransparencyUnknown)) {
    return Unexpected(*doc->layerError);
  }
  auto status = ParseMergedImageData(reader, options, totalDecompressedBytes, doc);
  if (doc->layerError && !doc->mergedImage) {
    return Unexpected(*doc->layerError);
  }
  return status;
}

}  // namespace

PsdImportLimits BrowserPsdImportLimits() {
  PsdImportLimits limits;
  limits.maxOutputSvgBytes = 8ULL * 1024 * 1024;
  limits.maxTotalLayerPixelBytes = 64ULL * 1024 * 1024;
  return limits;
}

void AddWarning(std::vector<PsdImportWarning>* warnings, const PsdImportLimits& limits,
                std::string code, std::string message) {
  if (warnings->size() < limits.maxWarnings) {
    warnings->push_back(PsdImportWarning{std::move(code), std::move(message)});
  }
}

Expected<PsdDocument, PsdImportError> ParsePsdDocument(std::span<const uint8_t> bytes,
                                                       const PsdImportOptions& options,
                                                       LayerMode layerMode) {
  if (auto valid = ValidateTopLevelInput(bytes, options.limits); !valid) {
    return Unexpected(std::move(valid).error());
  }
  ByteReader reader(bytes);
  auto doc = ParsePsdHeader(&reader, options.limits);
  if (!doc) {
    return Unexpected(std::move(doc).error());
  }
  if (auto colorSkip =
          SkipBoundedSection(&reader, options.limits.maxColorModeDataBytes,
                             PsdImportErrorCode::MalformedColorModeData, "Color mode data");
      !colorSkip) {
    return Unexpected(std::move(colorSkip).error());
  }
  if (auto resStatus = ParseImageResourcesSection(&reader, options.limits, &*doc); !resStatus) {
    return Unexpected(std::move(resStatus).error());
  }
  PsdDescriptorBudget descriptorBudget;
  size_t totalDecompressedBytes = 0;
  if (auto lmiStatus = ParseLayerAndMaskSection(&reader, options, &descriptorBudget,
                                                &totalDecompressedBytes, layerMode, &*doc);
      !lmiStatus) {
    return Unexpected(std::move(lmiStatus).error());
  }
  if (doc->layers.empty()) {
    if (auto status = ParseFlatPicture(&reader, options, &totalDecompressedBytes, &*doc); !status) {
      return Unexpected(std::move(status).error());
    }
  }
  return doc;
}

}  // namespace donner::editor::psd_import
