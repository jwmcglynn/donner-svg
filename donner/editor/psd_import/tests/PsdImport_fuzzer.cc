#include <cstddef>
#include <cstdint>
#include <span>

#include "donner/base/Utils.h"
#include "donner/editor/psd_import/PsdImporter.h"

namespace donner::editor::psd_import {

namespace {

PsdImportOptions FuzzOptions() {
  PsdImportOptions options;
  options.limits.maxInputBytes = 128 * 1024;
  options.limits.maxWidth = 128;
  options.limits.maxHeight = 128;
  options.limits.maxPixels = 16'384;
  options.limits.maxLayers = 32;
  options.limits.maxChannelsPerLayer = 8;
  options.limits.maxGroupDepth = 8;
  options.limits.maxColorModeDataBytes = 8 * 1024;
  options.limits.maxImageResourcesBytes = 32 * 1024;
  options.limits.maxImageResources = 32;
  options.limits.maxLayerAndMaskBytes = 64 * 1024;
  options.limits.maxAdditionalLayerInfoBlocks = 24;
  options.limits.maxGlobalAdditionalInfoBlocks = 16;
  options.limits.maxDescriptorDepth = 10;
  options.limits.maxDescriptorItems = 64;
  options.limits.maxTotalDescriptorItems = 256;
  options.limits.maxRawDescriptorBytes = 16 * 1024;
  options.limits.maxTotalRawDescriptorBytes = 64 * 1024;
  options.limits.maxStringBytes = 1024;
  options.limits.maxPathRecords = 256;
  options.limits.maxPathSubpaths = 32;
  options.limits.maxPathKnots = 256;
  options.limits.maxGradientStops = 16;
  options.limits.maxEffectsPerLayer = 8;
  options.limits.maxFilterPrimitives = 48;
  options.limits.maxDecompressedChannelBytes = 64 * 1024;
  options.limits.maxTotalDecompressedBytes = 128 * 1024;
  options.limits.maxTotalLayerPixelBytes = 64 * 1024;
  options.limits.maxExpansionRatio = 32;
  options.limits.maxRasterEmbedPixels = 4096;
  options.limits.maxTotalRasterEmbedBytes = 64 * 1024;
  options.limits.maxOutputSvgBytes = 256 * 1024;
  options.limits.maxWarnings = 32;
  options.importGlobalPathsAsHidden = true;
  return options;
}

}  // namespace

/// Fuzzer entry point exercising the full PSD binary parser and SVG emitter.
extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  const std::span<const uint8_t> bytes(data, size);
  (void)IsPsdData(bytes);

  const PsdImportOptions options = FuzzOptions();
  auto result = ImportPsdToSvg(bytes, options);
  if (result.has_value()) {
    UTILS_RELEASE_ASSERT(result->svg.size() <= options.limits.maxOutputSvgBytes);
    UTILS_RELEASE_ASSERT(result->warnings.size() <= options.limits.maxWarnings);
    UTILS_RELEASE_ASSERT(result->width > 0 && result->width <= options.limits.maxWidth);
    UTILS_RELEASE_ASSERT(result->height > 0 && result->height <= options.limits.maxHeight);
  }
  return 0;
}

}  // namespace donner::editor::psd_import
