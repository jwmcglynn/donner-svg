#pragma once
/// @file
///
/// Bounded binary parser for Adobe Photoshop (`.psd` version 1) documents.

#include <cstdint>
#include <optional>
#include <ostream>
#include <span>
#include <string>
#include <vector>

#include "donner/base/Expected.h"
#include "donner/editor/psd_import/PsdCompression.h"
#include "donner/editor/psd_import/PsdDescriptor.h"
#include "donner/editor/psd_import/PsdEffects.h"
#include "donner/editor/psd_import/PsdImporter.h"
#include "donner/editor/psd_import/PsdPath.h"

namespace donner::editor::psd_import {

/// PSD layer section divider classifications (`lsct` / `lsdk`).
enum class PsdSectionDivider : uint8_t {
  Other = 0,
  OpenFolder = 1,
  ClosedFolder = 2,
  BoundingDivider = 3,
};

/// Writes a human-readable name for \p divider.
inline std::ostream& operator<<(std::ostream& os, PsdSectionDivider divider) {
  switch (divider) {
    case PsdSectionDivider::Other: return os << "Other";
    case PsdSectionDivider::OpenFolder: return os << "OpenFolder";
    case PsdSectionDivider::ClosedFolder: return os << "ClosedFolder";
    case PsdSectionDivider::BoundingDivider: return os << "BoundingDivider";
  }
  return os << "Unknown";
}

/// Decoded RGBA8 bitmap attached to a raster or flattened layer.
struct PsdRasterImage {
  int32_t left = 0;
  int32_t top = 0;
  uint32_t width = 0;
  uint32_t height = 0;
  std::vector<uint8_t> rgba;
};

/// Decoded raster user mask (channel `-2`) stored as opaque luminance RGBA8 pixels.
struct PsdUserMask {
  PsdRasterImage image;
  uint8_t defaultColor = 255;  //!< Effective value outside \ref image bounds (after inversion).
};

/// Metadata and decoded payload for one layer record in a `.psd` file.
struct PsdLayer {
  std::string name;
  int32_t top = 0;
  int32_t left = 0;
  int32_t bottom = 0;
  int32_t right = 0;
  FourCC blendMode = FourCC::FromLiteral("norm");
  uint8_t opacity = 255;
  uint8_t fillOpacity = 255;
  bool clipping = false;
  bool hidden = false;
  PsdSectionDivider sectionDivider = PsdSectionDivider::Other;
  bool hasSectionDivider = false;

  std::optional<PsdPath> vectorMask;
  std::optional<PsdRgba8> solidColorFill;
  std::optional<PsdGradient> gradientFill;
  std::optional<PsdVectorStroke> vectorStroke;
  std::optional<PsdOriginShape> originShape;
  std::optional<PsdTextData> textData;
  std::optional<PsdRasterImage> rasterImage;
  std::optional<PsdUserMask> userMask;
  std::optional<PsdLayerEffects> layerEffects;
  bool hasAdjustmentLayer = false;
  bool hasPatternFill = false;
  /// Whether the pixels or the user mask of the layer were left out because they are too large.
  bool isMissingPixels = false;
};

/// Named vector path from 8BIM Image Resources (`2000-2997`).
struct PsdPathResource {
  uint16_t id = 0;
  std::string name;
  PsdPath path;
};

/// Complete parsed representation of a `.psd` version 1 file.
struct PsdDocument {
  uint32_t width = 0;
  uint32_t height = 0;
  uint16_t channels = 0;
  uint16_t bitDepth = 8;
  PsdColorMode colorMode = PsdColorMode::Rgb;
  double resolutionDpiX = 72.0;
  bool hasIccProfile = false;
  /// Whether the flat picture has transparency. Empty if damage hides it.
  std::optional<bool> hasMergedAlpha = false;
  /// Whether the flat picture shows the document. Photoshop can save a placeholder instead.
  bool hasRealMergedData = true;
  std::vector<PsdPathResource> pathResources;
  std::vector<PsdLayer> layers;
  /// Why the layers could not be read.
  std::optional<PsdImportError> layerError;
  std::optional<PsdRasterImage> mergedImage;
  std::vector<PsdImportWarning> warnings;
};

/**
 * Append a warning to \p warnings if the configured cap has not been reached.
 *
 * @param warnings Warning vector to append to.
 * @param limits Import limits supplying `maxWarnings`.
 * @param code Short machine-readable warning identifier.
 * @param message Human-readable diagnostic text.
 */
void AddWarning(std::vector<PsdImportWarning>* warnings, const PsdImportLimits& limits,
                std::string code, std::string message);

/// Whether to read the layers or the flat picture of a file that has both.
enum class LayerMode : uint8_t {
  /// Read the layers. If that fails, read the flat picture and add a warning. If that fails too,
  /// return the error of the layers.
  Read,
  Skip,  ///< Read only the flat picture.
};

/**
 * Parse an untrusted `.psd` byte buffer into a \ref PsdDocument.
 *
 * @param bytes Complete `.psd` file bytes.
 * @param options Parsing options and resource limits.
 * @param layerMode Whether to read the layers or the flat picture.
 * @return Parsed document on success, or a structured error on failure.
 */
[[nodiscard]] Expected<PsdDocument, PsdImportError> ParsePsdDocument(
    std::span<const uint8_t> bytes, const PsdImportOptions& options,
    LayerMode layerMode = LayerMode::Read);

}  // namespace donner::editor::psd_import
