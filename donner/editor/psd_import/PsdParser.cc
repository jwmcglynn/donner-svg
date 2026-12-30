#include "donner/editor/psd_import/PsdParser.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include "donner/editor/psd_import/PsdReader.h"

namespace donner::editor::psd_import {

namespace {

constexpr uint32_t kMaxSpecPsdDimension = 30000;
constexpr uint16_t kMinSpecChannels = 1;
constexpr uint16_t kMaxSpecChannels = 56;
constexpr uint16_t kResourceResolutionInfo = 1005;
constexpr uint16_t kResourceIccProfile = 1039;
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

bool IsAdjustmentKey(FourCC key) {
  static constexpr FourCC kKeys[] = {
      FourCC::FromLiteral("levl"), FourCC::FromLiteral("curv"), FourCC::FromLiteral("expA"),
      FourCC::FromLiteral("vibA"), FourCC::FromLiteral("hue "), FourCC::FromLiteral("hue2"),
      FourCC::FromLiteral("blnc"), FourCC::FromLiteral("blwh"), FourCC::FromLiteral("phfl"),
      FourCC::FromLiteral("mixr"), FourCC::FromLiteral("clrL"), FourCC::FromLiteral("nvrt"),
      FourCC::FromLiteral("post"), FourCC::FromLiteral("thrs"), FourCC::FromLiteral("grdm"),
      FourCC::FromLiteral("selc"), FourCC::FromLiteral("brit"),
  };
  for (FourCC candidate : kKeys) {
    if (key == candidate) {
      return true;
    }
  }
  return false;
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
  if (w64 <= 0 || h64 <= 0 || w64 > limits.maxWidth || h64 > limits.maxHeight) {
    return false;
  }
  uint64_t pixels = 0;
  if (!CheckedMultiply(static_cast<uint64_t>(w64), static_cast<uint64_t>(h64), &pixels) ||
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

Expected<void, PsdImportError> ParseImageResources(ByteReader* reader,
                                                   const PsdImportLimits& limits,
                                                   PsdDocument* doc) {
  size_t resourceCount = 0;
  while (!reader->eof()) {
    if (resourceCount >= limits.maxImageResources) {
      return Unexpected(PsdImportError{PsdImportErrorCode::LimitExceeded, reader->absoluteOffset(),
                                       "Image resource count exceeds limit"});
    }
    ++resourceCount;

    const auto sig = reader->readFourCC();
    if (!sig || *sig != "8BIM") {
      return Unexpected(PsdImportError{PsdImportErrorCode::MalformedImageResources,
                                       reader->absoluteOffset(),
                                       "Expected 8BIM image resource signature"});
    }
    const auto id = reader->readU16BE();
    const auto name = reader->readPascalString(2);
    const auto dataLen = reader->readU32BE();
    if (!id || !name || !dataLen) {
      return Unexpected(PsdImportError{PsdImportErrorCode::MalformedImageResources,
                                       reader->absoluteOffset(),
                                       "Truncated image resource block header"});
    }
    auto dataReaderOpt = reader->readSlice(*dataLen);
    if (!dataReaderOpt) {
      return Unexpected(PsdImportError{PsdImportErrorCode::MalformedImageResources,
                                       reader->absoluteOffset(),
                                       "Image resource block extends beyond section"});
    }
    // SPEC: Adobe PSD image resource blocks are padded to an even byte boundary.
    if ((*dataLen & 1U) != 0 && !reader->skip(1)) {
      return Unexpected(PsdImportError{PsdImportErrorCode::MalformedImageResources,
                                       reader->absoluteOffset(),
                                       "Truncated image resource padding byte"});
    }

    ByteReader& res = *dataReaderOpt;
    if (*id == kResourceResolutionInfo && res.size() >= 8) {
      const auto hResFixed = res.readU32BE();
      const auto hResUnit = res.readU16BE();
      if (hResFixed && hResUnit && *hResFixed > 0) {
        double dpi = static_cast<double>(*hResFixed) / 65536.0;
        // SPEC: ResolutionInfo hResUnit 1 = pixels/inch, 2 = pixels/cm.
        if (*hResUnit == 2) {
          dpi *= 2.54;
        }
        if (dpi >= 1.0 && dpi <= 4800.0) {
          doc->resolutionDpiX = dpi;
        }
      }
    } else if (*id == kResourceIccProfile) {
      doc->hasIccProfile = true;
    } else if (*id >= kResourcePathFirst && *id <= kResourcePathLast) {
      const auto pathBytes = res.readBytes(res.remaining());
      if (!pathBytes) {
        continue;
      }
      auto parsedPath = ParsePsdPathRecords(*pathBytes, limits, res.absoluteOffset());
      if (!parsedPath) {
        return Unexpected(std::move(parsedPath).error());
      }
      if (!parsedPath->subpaths.empty()) {
        doc->pathResources.push_back(
            PsdPathResource{*id, SanitizeForXml(*name), std::move(*parsedPath)});
      }
    }
  }

  if (doc->hasIccProfile) {
    AddWarning(&doc->warnings, limits, "icc_profile_ignored",
               "Embedded ICC profile ignored; colors converted using device-to-sRGB math");
  }
  return {};
}

Expected<void, PsdImportError> ParseAdditionalLayerInfo(ByteReader* reader,
                                                        const PsdImportLimits& limits,
                                                        size_t maxBlocks, double dpiX,
                                                        PsdDescriptorBudget* descriptorBudget,
                                                        PsdLayer* layer,
                                                        std::vector<PsdImportWarning>* warnings) {
  size_t blockCount = 0;
  while (reader->remaining() >= 12) {
    if (blockCount >= maxBlocks) {
      return Unexpected(PsdImportError{PsdImportErrorCode::LimitExceeded, reader->absoluteOffset(),
                                       "Additional layer info block count exceeds limit"});
    }
    ++blockCount;

    const auto sig = reader->readFourCC();
    const auto key = reader->readFourCC();
    if (!sig || !key || *sig != "8BIM") {
      return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection,
                                       reader->absoluteOffset(),
                                       "Invalid additional layer info signature"});
    }

    const auto lengthOpt = reader->readU32BE();
    if (!lengthOpt) {
      return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection,
                                       reader->absoluteOffset(),
                                       "Truncated additional layer info length"});
    }
    const uint64_t dataLen64 = *lengthOpt;
    const uint64_t paddedLen64 = dataLen64 + (dataLen64 & 1U);
    if (paddedLen64 > reader->remaining()) {
      return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection,
                                       reader->absoluteOffset(),
                                       "Additional layer info block extends past layer bounds"});
    }
    const size_t dataLen = static_cast<size_t>(dataLen64);
    const size_t blockOffset = reader->absoluteOffset();
    const auto payloadOpt = reader->readBytes(dataLen);
    if (!payloadOpt) {
      return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection, blockOffset,
                                       "Truncated additional layer info payload"});
    }
    if ((dataLen & 1U) != 0 && !reader->skip(1)) {
      return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection, blockOffset,
                                       "Truncated additional layer info padding"});
    }
    const std::span<const uint8_t> payload = *payloadOpt;

    if (*key == "luni") {
      ByteReader luniReader(payload, blockOffset);
      const auto codeUnits = luniReader.readU32BE();
      if (!codeUnits) {
        AddWarning(warnings, limits, "malformed_luni",
                   "Skipped truncated Unicode layer name block");
      } else {
        uint64_t byteCount = 0;
        if (!CheckedMultiply(*codeUnits, 2, &byteCount)) {
          return Unexpected(PsdImportError{PsdImportErrorCode::LimitExceeded, blockOffset,
                                           "Unicode layer name length overflow"});
        }
        if (byteCount > luniReader.remaining()) {
          AddWarning(warnings, limits, "malformed_luni",
                     "Skipped truncated Unicode layer name block");
        } else if (*codeUnits > limits.maxStringBytes) {
          return Unexpected(PsdImportError{PsdImportErrorCode::LimitExceeded, blockOffset,
                                           "Unicode layer name exceeds string limit"});
        } else {
          const auto strBytes = luniReader.readBytes(static_cast<size_t>(byteCount));
          bool replaced = false;
          auto unicodeName = strBytes
                                 ? DecodeUtf16BeToUtf8(*strBytes, limits.maxStringBytes, &replaced)
                                 : std::nullopt;
          if (!unicodeName) {
            return Unexpected(PsdImportError{PsdImportErrorCode::LimitExceeded, blockOffset,
                                             "Decoded Unicode layer name exceeds string limit"});
          }
          layer->name = std::move(*unicodeName);
          if (replaced) {
            AddWarning(warnings, limits, "invalid_layer_name_char",
                       "Replaced invalid Unicode characters in layer name");
          }
        }
      }
    } else if (*key == "lsct" || *key == "lsdk") {
      ByteReader divReader(payload, blockOffset);
      if (const auto divType = divReader.readU32BE()) {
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
    } else if (*key == "iOpa" && !payload.empty()) {
      layer->fillOpacity = payload[0];
    } else if (*key == "vmsk" || *key == "vsms") {
      auto parsed = ParseVectorMaskBlock(payload, limits, blockOffset);
      if (!parsed) {
        return Unexpected(std::move(parsed).error());
      }
      layer->vectorMask = std::move(*parsed);
    } else if (*key == "SoCo") {
      ByteReader descReader(payload, blockOffset);
      auto desc = ParseVersionedDescriptor(&descReader, limits, descriptorBudget);
      if (!desc) {
        if (desc.error().code == PsdImportErrorCode::LimitExceeded) {
          return Unexpected(std::move(desc).error());
        }
        AddWarning(warnings, limits, "malformed_soco",
                   "Skipped malformed solid color fill descriptor");
      } else if (const auto* clr = desc->findDescriptor("Clr ")) {
        layer->solidColorFill = ParseColorDescriptor(*clr);
      }
    } else if (*key == "GdFl") {
      ByteReader descReader(payload, blockOffset);
      auto desc = ParseVersionedDescriptor(&descReader, limits, descriptorBudget);
      if (!desc) {
        if (desc.error().code == PsdImportErrorCode::LimitExceeded) {
          return Unexpected(std::move(desc).error());
        }
        AddWarning(warnings, limits, "malformed_gdfl",
                   "Skipped malformed gradient fill descriptor");
      } else if (auto grad = ParseGradientDescriptor(*desc, limits.maxGradientStops)) {
        if (grad->isNoise) {
          AddWarning(warnings, limits, "unsupported_noise_gradient",
                     "Noise gradient fill is not supported and was omitted");
        } else {
          if (grad->type == PsdGradient::Type::Unsupported) {
            AddWarning(warnings, limits, "approximated_gradient_type",
                       "Unsupported gradient style approximated as linear gradient");
          }
          layer->gradientFill = std::move(*grad);
        }
      }
    } else if (*key == "vstk") {
      ByteReader descReader(payload, blockOffset);
      auto desc = ParseVersionedDescriptor(&descReader, limits, descriptorBudget);
      if (!desc) {
        if (desc.error().code == PsdImportErrorCode::LimitExceeded) {
          return Unexpected(std::move(desc).error());
        }
        AddWarning(warnings, limits, "malformed_vstk",
                   "Skipped malformed vector stroke descriptor");
      } else {
        auto stroke = ParseVectorStrokeDescriptor(*desc, limits.maxGradientStops, dpiX);
        if (stroke.gradient) {
          if (stroke.gradient->isNoise) {
            AddWarning(warnings, limits, "unsupported_noise_gradient",
                       "Noise gradient stroke is not supported and was omitted");
            stroke.gradient.reset();
          } else if (stroke.gradient->type == PsdGradient::Type::Unsupported) {
            AddWarning(warnings, limits, "approximated_gradient_type",
                       "Unsupported stroke gradient style approximated as linear gradient");
          }
        }
        layer->vectorStroke = std::move(stroke);
      }
    } else if (*key == "vogk") {
      ByteReader vogkReader(payload, blockOffset);
      const auto vogkVersion = vogkReader.readU32BE();
      if (vogkVersion && *vogkVersion == 1) {
        auto desc = ParseVersionedDescriptor(&vogkReader, limits, descriptorBudget);
        if (!desc) {
          if (desc.error().code == PsdImportErrorCode::LimitExceeded) {
            return Unexpected(std::move(desc).error());
          }
        } else {
          layer->originShape = ParseOriginShapeDescriptor(*desc);
        }
      }
    } else if (*key == "TySh") {
      auto text = ParseTypeToolBlock(payload, limits, descriptorBudget);
      if (text) {
        layer->textData = std::move(*text);
      } else {
        if (text.error().code == PsdImportErrorCode::LimitExceeded) {
          return Unexpected(std::move(text).error());
        }
        AddWarning(warnings, limits, "malformed_text_layer",
                   "Skipped unreadable type layer descriptor");
      }
    } else if (*key == "lfx2" || *key == "lmfx") {
      layer->hasLayerEffects = true;
      AddWarning(warnings, limits, "unsupported_layer_effect",
                 "Layer effects descriptor detected on layer \"" + layer->name +
                     "\" and not lowered to SVG filters");
    } else if (*key == "Lr16" || *key == "Lr32") {
      AddWarning(warnings, limits, "unsupported_lr16_block",
                 "16/32-bit layer container block skipped");
    } else if (*key == "PtFl") {
      layer->hasPatternFill = true;
      AddWarning(warnings, limits, "unsupported_pattern_fill",
                 "Pattern fill layer \"" + layer->name + "\" is not supported");
    } else if (IsAdjustmentKey(*key)) {
      layer->hasAdjustmentLayer = true;
      AddWarning(warnings, limits, "unsupported_adjustment_layer",
                 "Adjustment layer \"" + layer->name + "\" is not supported");
    }
  }
  return {};
}

Expected<RawLayerRecord, PsdImportError> ParseLayerRecord(ByteReader* reader,
                                                          const PsdImportLimits& limits,
                                                          double dpiX,
                                                          PsdDescriptorBudget* descriptorBudget,
                                                          std::vector<PsdImportWarning>* warnings) {
  RawLayerRecord record;
  const auto top = reader->readI32BE();
  const auto left = reader->readI32BE();
  const auto bottom = reader->readI32BE();
  const auto right = reader->readI32BE();
  const auto channelCount = reader->readU16BE();
  if (!top || !left || !bottom || !right || !channelCount) {
    return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection,
                                     reader->absoluteOffset(), "Truncated layer record header"});
  }
  if (*channelCount > limits.maxChannelsPerLayer) {
    return Unexpected(PsdImportError{PsdImportErrorCode::LimitExceeded, reader->absoluteOffset(),
                                     "Layer channel count exceeds limit"});
  }
  uint32_t layerW = 0;
  uint32_t layerH = 0;
  if (!ValidateRectDimensions(*top, *left, *bottom, *right, limits, &layerW, &layerH)) {
    return Unexpected(PsdImportError{PsdImportErrorCode::LimitExceeded, reader->absoluteOffset(),
                                     "Layer dimensions exceed configured limits"});
  }

  record.layer.top = *top;
  record.layer.left = *left;
  record.layer.bottom = *bottom;
  record.layer.right = *right;
  record.channels.reserve(*channelCount);
  for (uint16_t ch = 0; ch < *channelCount; ++ch) {
    const auto id = reader->readI16BE();
    const auto len = reader->readU32BE();
    if (!id || !len) {
      return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection,
                                       reader->absoluteOffset(),
                                       "Truncated layer channel descriptor"});
    }
    record.channels.push_back(RawChannelRef{*id, *len});
  }

  const auto blendSig = reader->readFourCC();
  const auto blendMode = reader->readFourCC();
  const auto opacity = reader->readU8();
  const auto clipping = reader->readU8();
  const auto flags = reader->readU8();
  const auto filler = reader->readU8();
  const auto extraLen = reader->readU32BE();
  if (!blendSig || !blendMode || !opacity || !clipping || !flags || !filler || !extraLen ||
      *blendSig != "8BIM") {
    return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection,
                                     reader->absoluteOffset(),
                                     "Malformed layer blend mode or flags"});
  }

  record.layer.blendMode = *blendMode;
  record.layer.opacity = *opacity;
  record.layer.clipping = (*clipping != 0);
  record.layer.hidden = ((*flags & 0x02U) != 0);

  auto extraReaderOpt = reader->readSlice(*extraLen);
  if (!extraReaderOpt) {
    return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection,
                                     reader->absoluteOffset(),
                                     "Layer extra data extends beyond layer section"});
  }
  ByteReader& extra = *extraReaderOpt;

  const auto maskDataLen = extra.readU32BE();
  if (!maskDataLen) {
    return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection,
                                     extra.absoluteOffset(), "Truncated layer mask length"});
  }
  auto maskReaderOpt = extra.readSlice(*maskDataLen);
  if (!maskReaderOpt) {
    return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection,
                                     extra.absoluteOffset(),
                                     "Layer mask data extends beyond layer bounds"});
  }
  if (*maskDataLen >= 20) {
    ByteReader& mr = *maskReaderOpt;
    const auto mTop = mr.readI32BE();
    const auto mLeft = mr.readI32BE();
    const auto mBottom = mr.readI32BE();
    const auto mRight = mr.readI32BE();
    const auto mDefault = mr.readU8();
    const auto mFlags = mr.readU8();
    if (mTop && mLeft && mBottom && mRight && mDefault && mFlags) {
      record.maskMeta.present = true;
      record.maskMeta.top = *mTop;
      record.maskMeta.left = *mLeft;
      record.maskMeta.bottom = *mBottom;
      record.maskMeta.right = *mRight;
      record.maskMeta.defaultColor = *mDefault;
      record.maskMeta.flags = *mFlags;
    }
  }

  const auto blendingRangesLen = extra.readU32BE();
  if (!blendingRangesLen || !extra.skip(*blendingRangesLen)) {
    return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection,
                                     extra.absoluteOffset(),
                                     "Malformed layer blending ranges block"});
  }

  const auto pascalName = extra.readPascalString(4);
  if (!pascalName) {
    return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection,
                                     extra.absoluteOffset(), "Truncated layer Pascal name"});
  }
  record.layer.name = SanitizeForXml(*pascalName);

  auto infoRes = ParseAdditionalLayerInfo(&extra, limits, limits.maxAdditionalLayerInfoBlocks, dpiX,
                                          descriptorBudget, &record.layer, warnings);
  if (!infoRes) {
    return Unexpected(std::move(infoRes).error());
  }
  return record;
}

bool ShouldDecodeLayerRaster(const PsdLayer& layer) {
  if (layer.hasSectionDivider && layer.sectionDivider != PsdSectionDivider::Other) {
    return false;
  }
  if (layer.hasAdjustmentLayer || layer.hasPatternFill || layer.textData.has_value()) {
    return false;
  }
  const bool hasEnabledVector = (layer.vectorMask.has_value() && !layer.vectorMask->disabled) ||
                                (layer.originShape.has_value() && !layer.originShape->invalidated);
  if (hasEnabledVector && (layer.solidColorFill.has_value() || layer.gradientFill.has_value() ||
                           layer.vectorStroke.has_value())) {
    return false;
  }
  return true;
}

Expected<void, PsdImportError> DecodeLayerChannels(ByteReader* reader, const PsdDocument& doc,
                                                   const PsdImportOptions& options,
                                                   size_t* totalDecompressedBytes,
                                                   RawLayerRecord* raw,
                                                   std::vector<PsdImportWarning>* warnings) {
  const size_t requiredColor = RequiredColorChannels(doc.colorMode);
  const bool wantRaster = options.embedRasterLayers && ShouldDecodeLayerRaster(raw->layer);

  uint32_t layerW = 0;
  uint32_t layerH = 0;
  if (!ValidateRectDimensions(raw->layer.top, raw->layer.left, raw->layer.bottom, raw->layer.right,
                              options.limits, &layerW, &layerH)) {
    return Unexpected(PsdImportError{PsdImportErrorCode::LimitExceeded, reader->absoluteOffset(),
                                     "Layer dimensions exceed configured limits"});
  }
  const uint64_t layerPixels = static_cast<uint64_t>(layerW) * static_cast<uint64_t>(layerH);
  const bool canEmbed =
      wantRaster && layerW > 0 && layerH > 0 && layerPixels <= options.limits.maxRasterEmbedPixels;
  if (wantRaster && layerPixels > options.limits.maxRasterEmbedPixels) {
    AddWarning(warnings, options.limits, "raster_layer_too_large",
               "Omitted raster layer \"" + raw->layer.name + "\" exceeding pixel budget");
  }

  std::vector<std::vector<uint8_t>> colorPlanes(requiredColor);
  std::vector<uint8_t> alphaPlane;
  std::vector<uint8_t> maskPlane;
  uint32_t maskW = 0;
  uint32_t maskH = 0;
  if (raw->maskMeta.present) {
    if (!ValidateRectDimensions(raw->maskMeta.top, raw->maskMeta.left, raw->maskMeta.bottom,
                                raw->maskMeta.right, options.limits, &maskW, &maskH)) {
      return Unexpected(PsdImportError{PsdImportErrorCode::LimitExceeded, reader->absoluteOffset(),
                                       "Layer mask dimensions exceed configured limits"});
    }
  }

  for (const RawChannelRef& chRef : raw->channels) {
    const size_t chOffset = reader->absoluteOffset();
    auto chReaderOpt = reader->readSlice(chRef.dataLength);
    if (!chReaderOpt) {
      return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection, chOffset,
                                       "Layer channel data extends beyond layer section"});
    }
    if (!canEmbed) {
      continue;
    }
    ByteReader& chReader = *chReaderOpt;
    const auto compression = chReader.readU16BE();
    if (!compression) {
      return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection, chOffset,
                                       "Truncated layer channel compression header"});
    }
    const auto encoded = chReader.readBytes(chReader.remaining());
    if (!encoded) {
      continue;
    }

    const bool isColor = chRef.id >= 0 && static_cast<size_t>(chRef.id) < requiredColor;
    const bool isAlpha = (chRef.id == -1);
    const bool isUserMask = (chRef.id == -2) && raw->maskMeta.present && maskW > 0 && maskH > 0;
    if (!isColor && !isAlpha && !isUserMask) {
      continue;
    }

    const uint32_t targetW = isUserMask ? maskW : layerW;
    const uint32_t targetH = isUserMask ? maskH : layerH;
    auto decoded = DecodePsdChannel(*compression, *encoded, targetW, targetH, doc.bitDepth,
                                    options.limits, totalDecompressedBytes, chOffset + 2);
    if (!decoded) {
      return Unexpected(std::move(decoded).error());
    }
    std::vector<uint8_t> normalized = NormalizeChannelTo8Bit(*decoded, doc.bitDepth);
    if (isColor) {
      colorPlanes[static_cast<size_t>(chRef.id)] = std::move(normalized);
    } else if (isAlpha) {
      alphaPlane = std::move(normalized);
    } else if (isUserMask) {
      maskPlane = std::move(normalized);
    }
  }

  if (canEmbed) {
    std::vector<std::span<const uint8_t>> planeSpans;
    bool allColorPresent = true;
    for (const auto& plane : colorPlanes) {
      if (plane.size() != layerPixels) {
        allColorPresent = false;
        break;
      }
      planeSpans.push_back(plane);
    }
    if (allColorPresent) {
      std::vector<uint8_t> rgba = ConvertPlanesToRgba8(doc.colorMode, planeSpans, alphaPlane,
                                                       static_cast<size_t>(layerPixels));
      if (raw->maskMeta.present && (raw->maskMeta.flags & 0x02U) == 0) {
        const bool inverted = (raw->maskMeta.flags & 0x04U) != 0;
        const bool relative = (raw->maskMeta.flags & 0x01U) != 0;
        // INVARIANT: Compute mask origin in 64-bit so extreme int32 layer offsets cannot overflow.
        const int64_t baseX = relative ? static_cast<int64_t>(raw->layer.left) +
                                             static_cast<int64_t>(raw->maskMeta.left)
                                       : static_cast<int64_t>(raw->maskMeta.left);
        const int64_t baseY = relative ? static_cast<int64_t>(raw->layer.top) +
                                             static_cast<int64_t>(raw->maskMeta.top)
                                       : static_cast<int64_t>(raw->maskMeta.top);
        for (uint32_t y = 0; y < layerH; ++y) {
          const int64_t docY = static_cast<int64_t>(raw->layer.top) + y;
          const int64_t my = docY - baseY;
          for (uint32_t x = 0; x < layerW; ++x) {
            const int64_t docX = static_cast<int64_t>(raw->layer.left) + x;
            const int64_t mx = docX - baseX;
            uint8_t m = raw->maskMeta.defaultColor;
            if (!maskPlane.empty() && mx >= 0 && mx < static_cast<int64_t>(maskW) && my >= 0 &&
                my < static_cast<int64_t>(maskH)) {
              m = maskPlane[static_cast<size_t>(my) * maskW + static_cast<size_t>(mx)];
            }
            if (inverted) {
              m = static_cast<uint8_t>(255 - m);
            }
            const size_t alphaIdx = (static_cast<size_t>(y) * layerW + x) * 4 + 3;
            rgba[alphaIdx] =
                static_cast<uint8_t>((static_cast<uint32_t>(rgba[alphaIdx]) * m + 127U) / 255U);
          }
        }
      }
      raw->layer.rasterImage =
          PsdRasterImage{raw->layer.left, raw->layer.top, layerW, layerH, std::move(rgba)};
    }
  }
  return {};
}

Expected<void, PsdImportError> ParseMergedImageData(ByteReader* reader,
                                                    const PsdImportOptions& options,
                                                    size_t* totalDecompressedBytes,
                                                    PsdDocument* doc) {
  if (!options.embedRasterLayers || reader->remaining() < 2) {
    return {};
  }
  const uint64_t pixelCount =
      static_cast<uint64_t>(doc->width) * static_cast<uint64_t>(doc->height);
  if (pixelCount > options.limits.maxRasterEmbedPixels) {
    AddWarning(&doc->warnings, options.limits, "merged_image_too_large",
               "Omitted flattened composite image exceeding pixel budget");
    return {};
  }

  const size_t requiredColor = RequiredColorChannels(doc->colorMode);
  const auto compression = reader->readU16BE();
  if (!compression) {
    return {};
  }
  const size_t dataOffset = reader->absoluteOffset();
  const size_t bytesPerSample = doc->bitDepth / 8;
  uint64_t planeBytes64 = 0;
  uint64_t totalBytes64 = 0;
  if (!CheckedMultiply(pixelCount, bytesPerSample, &planeBytes64) ||
      !CheckedMultiply(planeBytes64, doc->channels, &totalBytes64)) {
    return Unexpected(PsdImportError{PsdImportErrorCode::LimitExceeded, dataOffset,
                                     "Merged image byte count overflow"});
  }
  if (planeBytes64 > options.limits.maxDecompressedChannelBytes) {
    return Unexpected(PsdImportError{PsdImportErrorCode::LimitExceeded, dataOffset,
                                     "Merged image channel exceeds per-channel limit"});
  }
  uint64_t nextTotal = 0;
  if (!CheckedAdd(*totalDecompressedBytes, totalBytes64, &nextTotal) ||
      nextTotal > options.limits.maxTotalDecompressedBytes) {
    return Unexpected(PsdImportError{PsdImportErrorCode::LimitExceeded, dataOffset,
                                     "Merged image exceeds total decompression budget"});
  }
  const size_t planeBytes = static_cast<size_t>(planeBytes64);
  const size_t totalBytes = static_cast<size_t>(totalBytes64);

  std::vector<uint8_t> allPlanes;
  if (*compression == static_cast<uint16_t>(PsdCompression::Raw)) {
    const auto rawOpt = reader->readBytes(reader->remaining());
    if (!rawOpt || rawOpt->size() < totalBytes) {
      return Unexpected(PsdImportError{PsdImportErrorCode::DecompressionFailed, dataOffset,
                                       "Truncated merged raw image data"});
    }
    *totalDecompressedBytes = static_cast<size_t>(nextTotal);
    allPlanes.assign(rawOpt->begin(), rawOpt->begin() + static_cast<ptrdiff_t>(totalBytes));
  } else if (*compression == static_cast<uint16_t>(PsdCompression::PackBitsRle)) {
    uint64_t totalRows = 0;
    uint64_t tableBytes = 0;
    if (!CheckedMultiply(doc->height, doc->channels, &totalRows) ||
        !CheckedMultiply(totalRows, 2, &tableBytes) || tableBytes > reader->remaining()) {
      return Unexpected(PsdImportError{PsdImportErrorCode::DecompressionFailed, dataOffset,
                                       "Truncated merged PackBits row byte-count table"});
    }
    std::vector<uint16_t> rowCounts;
    rowCounts.reserve(static_cast<size_t>(totalRows));
    for (uint64_t i = 0; i < totalRows; ++i) {
      const auto count = reader->readU16BE();
      if (!count) {
        return Unexpected(PsdImportError{PsdImportErrorCode::DecompressionFailed, dataOffset,
                                         "Truncated merged PackBits row byte count"});
      }
      rowCounts.push_back(*count);
    }
    const auto encoded = reader->readBytes(reader->remaining());
    if (!encoded) {
      return {};
    }
    uint64_t maxFromRatio = 0;
    if (!CheckedMultiply(encoded->size(), options.limits.maxExpansionRatio, &maxFromRatio) ||
        !CheckedAdd(maxFromRatio, 1024, &maxFromRatio)) {
      maxFromRatio = std::numeric_limits<uint64_t>::max();
    }
    if (totalBytes > maxFromRatio) {
      return Unexpected(PsdImportError{PsdImportErrorCode::LimitExceeded, dataOffset,
                                       "Merged PackBits expansion ratio exceeds limit"});
    }
    *totalDecompressedBytes = static_cast<size_t>(nextTotal);
    const size_t rowWidthBytes = static_cast<size_t>(doc->width) * bytesPerSample;
    auto decoded = DecodePackBitsScanlines(*encoded, rowCounts, rowWidthBytes, dataOffset);
    if (!decoded) {
      return Unexpected(std::move(decoded).error());
    }
    allPlanes = std::move(*decoded);
  } else {
    return Unexpected(PsdImportError{PsdImportErrorCode::UnsupportedCompression, dataOffset,
                                     "Unsupported merged image compression"});
  }

  std::vector<std::vector<uint8_t>> normalizedColor(requiredColor);
  std::vector<std::span<const uint8_t>> spans;
  for (size_t ch = 0; ch < requiredColor; ++ch) {
    const std::span<const uint8_t> plane(allPlanes.data() + ch * planeBytes, planeBytes);
    normalizedColor[ch] = NormalizeChannelTo8Bit(plane, doc->bitDepth);
    spans.push_back(normalizedColor[ch]);
  }
  std::vector<uint8_t> alpha;
  if (doc->channels > requiredColor) {
    const std::span<const uint8_t> alphaRaw(allPlanes.data() + requiredColor * planeBytes,
                                            planeBytes);
    alpha = NormalizeChannelTo8Bit(alphaRaw, doc->bitDepth);
  }
  doc->mergedImage = PsdRasterImage{
      0, 0, doc->width, doc->height,
      ConvertPlanesToRgba8(doc->colorMode, spans, alpha, static_cast<size_t>(pixelCount))};
  return {};
}

}  // namespace

void AddWarning(std::vector<PsdImportWarning>* warnings, const PsdImportLimits& limits,
                std::string code, std::string message) {
  if (warnings->size() < limits.maxWarnings) {
    warnings->push_back(PsdImportWarning{std::move(code), std::move(message)});
  }
}

Expected<PsdDocument, PsdImportError> ParsePsdDocument(std::span<const uint8_t> bytes,
                                                       const PsdImportOptions& options) {
  const PsdImportLimits& limits = options.limits;
  if (bytes.empty()) {
    return Unexpected(PsdImportError{PsdImportErrorCode::EmptyInput, 0, "Input is empty"});
  }
  if (bytes.size() > limits.maxInputBytes) {
    return Unexpected(PsdImportError{PsdImportErrorCode::InputTooLarge, 0,
                                     "Input exceeds maximum configured size"});
  }
  if (bytes.size() < 26) {
    return Unexpected(PsdImportError{PsdImportErrorCode::MalformedHeader, 0,
                                     "Input shorter than 26-byte PSD header"});
  }

  ByteReader reader(bytes);
  const auto sig = reader.readFourCC();
  if (!sig || *sig != "8BPS") {
    return Unexpected(PsdImportError{PsdImportErrorCode::InvalidSignature, 0,
                                     "Missing 8BPS Photoshop file signature"});
  }
  const auto version = reader.readU16BE();
  if (!version || *version != 1) {
    const std::string msg = (version && *version == 2)
                                ? "PSB (version 2) large document format is not supported"
                                : "Unsupported PSD version";
    return Unexpected(PsdImportError{PsdImportErrorCode::UnsupportedVersion, 4, msg});
  }
  if (!reader.skip(6)) {
    return Unexpected(
        PsdImportError{PsdImportErrorCode::MalformedHeader, 6, "Truncated reserved header bytes"});
  }

  const auto channels = reader.readU16BE();
  const auto height = reader.readU32BE();
  const auto width = reader.readU32BE();
  const auto depth = reader.readU16BE();
  const auto colorModeRaw = reader.readU16BE();
  if (!channels || !height || !width || !depth || !colorModeRaw) {
    return Unexpected(PsdImportError{PsdImportErrorCode::MalformedHeader, reader.absoluteOffset(),
                                     "Truncated PSD header fields"});
  }
  if (*channels < kMinSpecChannels || *channels > kMaxSpecChannels) {
    return Unexpected(PsdImportError{PsdImportErrorCode::MalformedHeader, 12,
                                     "Channel count out of PSD specification range"});
  }
  if (*width == 0 || *height == 0 || *width > kMaxSpecPsdDimension ||
      *height > kMaxSpecPsdDimension) {
    return Unexpected(PsdImportError{PsdImportErrorCode::MalformedHeader, 14,
                                     "Canvas dimensions out of PSD specification range"});
  }
  uint64_t canvasPixels = 0;
  if (*width > limits.maxWidth || *height > limits.maxHeight ||
      !CheckedMultiply(*width, *height, &canvasPixels) || canvasPixels > limits.maxPixels) {
    return Unexpected(PsdImportError{PsdImportErrorCode::LimitExceeded, 14,
                                     "Canvas dimensions exceed configured resource limits"});
  }
  if (*depth != 8 && *depth != 16) {
    return Unexpected(PsdImportError{PsdImportErrorCode::UnsupportedBitDepth, 22,
                                     "Only 8-bit and 16-bit PSD channels are supported"});
  }
  const auto colorMode = static_cast<PsdColorMode>(*colorModeRaw);
  const size_t requiredColor = RequiredColorChannels(colorMode);
  if (requiredColor == 0) {
    return Unexpected(PsdImportError{PsdImportErrorCode::UnsupportedColorMode, 24,
                                     "Only Grayscale, RGB, and CMYK color modes are supported"});
  }
  if (*channels < requiredColor) {
    return Unexpected(PsdImportError{PsdImportErrorCode::MalformedHeader, 12,
                                     "Header channel count smaller than required for color mode"});
  }

  PsdDocument doc;
  doc.width = *width;
  doc.height = *height;
  doc.channels = *channels;
  doc.bitDepth = *depth;
  doc.colorMode = colorMode;

  const auto colorModeLen = reader.readU32BE();
  if (!colorModeLen) {
    return Unexpected(PsdImportError{PsdImportErrorCode::MalformedColorModeData,
                                     reader.absoluteOffset(), "Truncated color mode data length"});
  }
  if (*colorModeLen > limits.maxColorModeDataBytes) {
    return Unexpected(PsdImportError{PsdImportErrorCode::LimitExceeded, reader.absoluteOffset(),
                                     "Color mode data exceeds configured limit"});
  }
  if (!reader.skip(*colorModeLen)) {
    return Unexpected(PsdImportError{PsdImportErrorCode::MalformedColorModeData,
                                     reader.absoluteOffset(),
                                     "Color mode data extends past end of file"});
  }

  const auto resourcesLen = reader.readU32BE();
  if (!resourcesLen) {
    return Unexpected(PsdImportError{PsdImportErrorCode::MalformedImageResources,
                                     reader.absoluteOffset(), "Truncated image resources length"});
  }
  if (*resourcesLen > limits.maxImageResourcesBytes) {
    return Unexpected(PsdImportError{PsdImportErrorCode::LimitExceeded, reader.absoluteOffset(),
                                     "Image resources section exceeds configured limit"});
  }
  auto resourcesReaderOpt = reader.readSlice(*resourcesLen);
  if (!resourcesReaderOpt) {
    return Unexpected(PsdImportError{PsdImportErrorCode::MalformedImageResources,
                                     reader.absoluteOffset(),
                                     "Image resources extend past end of file"});
  }
  auto resStatus = ParseImageResources(&*resourcesReaderOpt, limits, &doc);
  if (!resStatus) {
    return Unexpected(std::move(resStatus).error());
  }

  const auto layerMaskLen = reader.readU32BE();
  if (!layerMaskLen) {
    return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection,
                                     reader.absoluteOffset(),
                                     "Truncated layer and mask section length"});
  }
  if (*layerMaskLen > limits.maxLayerAndMaskBytes) {
    return Unexpected(PsdImportError{PsdImportErrorCode::LimitExceeded, reader.absoluteOffset(),
                                     "Layer and mask section exceeds configured limit"});
  }

  PsdDescriptorBudget descriptorBudget;
  size_t totalDecompressedBytes = 0;
  if (*layerMaskLen > 0) {
    auto lmiReaderOpt = reader.readSlice(*layerMaskLen);
    if (!lmiReaderOpt) {
      return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection,
                                       reader.absoluteOffset(),
                                       "Layer and mask section extends past end of file"});
    }
    ByteReader& lmi = *lmiReaderOpt;
    const auto layerInfoLen = lmi.readU32BE();
    if (!layerInfoLen) {
      return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection,
                                       lmi.absoluteOffset(), "Truncated layer info length"});
    }
    if (*layerInfoLen > 0) {
      auto liReaderOpt = lmi.readSlice(*layerInfoLen);
      if (!liReaderOpt) {
        return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection,
                                         lmi.absoluteOffset(),
                                         "Layer info extends past layer and mask section"});
      }
      if ((*layerInfoLen & 1U) != 0 && lmi.remaining() > 0) {
        (void)lmi.skip(1);
      }
      ByteReader& li = *liReaderOpt;
      const auto signedLayerCount = li.readI16BE();
      if (!signedLayerCount) {
        return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection,
                                         li.absoluteOffset(), "Truncated layer count"});
      }
      const size_t layerCount =
          static_cast<size_t>(*signedLayerCount < 0 ? -static_cast<int32_t>(*signedLayerCount)
                                                    : static_cast<int32_t>(*signedLayerCount));
      if (layerCount > limits.maxLayers) {
        return Unexpected(PsdImportError{PsdImportErrorCode::LimitExceeded, li.absoluteOffset(),
                                         "Layer count exceeds configured limit"});
      }

      std::vector<RawLayerRecord> rawLayers;
      rawLayers.reserve(layerCount);
      for (size_t i = 0; i < layerCount; ++i) {
        auto rec =
            ParseLayerRecord(&li, limits, doc.resolutionDpiX, &descriptorBudget, &doc.warnings);
        if (!rec) {
          return Unexpected(std::move(rec).error());
        }
        rawLayers.push_back(std::move(*rec));
      }
      for (auto& raw : rawLayers) {
        auto dec =
            DecodeLayerChannels(&li, doc, options, &totalDecompressedBytes, &raw, &doc.warnings);
        if (!dec) {
          return Unexpected(std::move(dec).error());
        }
        doc.layers.push_back(std::move(raw.layer));
      }
    }

    if (lmi.remaining() >= 4) {
      const auto globalMaskLen = lmi.readU32BE();
      if (globalMaskLen && *globalMaskLen > 0) {
        if (!lmi.skip(*globalMaskLen)) {
          return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection,
                                           lmi.absoluteOffset(),
                                           "Global layer mask extends past section bounds"});
        }
      }
    }
    if (lmi.remaining() >= 12) {
      PsdLayer globalSink;
      auto globalRes = ParseAdditionalLayerInfo(&lmi, limits, limits.maxGlobalAdditionalInfoBlocks,
                                                doc.resolutionDpiX, &descriptorBudget, &globalSink,
                                                &doc.warnings);
      if (!globalRes) {
        return Unexpected(std::move(globalRes).error());
      }
    }
  }

  if (doc.layers.empty() && !reader.eof()) {
    auto mergedRes = ParseMergedImageData(&reader, options, &totalDecompressedBytes, &doc);
    if (!mergedRes) {
      return Unexpected(std::move(mergedRes).error());
    }
  }

  return doc;
}

}  // namespace donner::editor::psd_import
