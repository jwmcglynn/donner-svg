#pragma once
/// @file
///
/// Parser for Adobe Photoshop layer-effect descriptors (`lfx2` / `lmfx`) and lowering to SVG
/// `<filter>` primitives.

#include <cstdint>
#include <optional>
#include <ostream>
#include <span>
#include <string>
#include <vector>

#include "donner/base/Expected.h"
#include "donner/editor/psd_import/PsdDescriptor.h"
#include "donner/editor/psd_import/PsdImporter.h"
#include "donner/editor/psd_import/PsdReader.h"

namespace donner::editor::psd_import {

/// Supported Photoshop layer effect kinds that lower to SVG `<filter>` primitives.
enum class PsdEffectKind : uint8_t {
  DropShadow,
  OuterGlow,
  InnerShadow,
  InnerGlow,
  ColorOverlay,
  GradientOverlay,
  Stroke,
};

/// Writes a human-readable name for \p kind.
inline std::ostream& operator<<(std::ostream& os, PsdEffectKind kind) {
  switch (kind) {
    case PsdEffectKind::DropShadow: return os << "DropShadow";
    case PsdEffectKind::OuterGlow: return os << "OuterGlow";
    case PsdEffectKind::InnerShadow: return os << "InnerShadow";
    case PsdEffectKind::InnerGlow: return os << "InnerGlow";
    case PsdEffectKind::ColorOverlay: return os << "ColorOverlay";
    case PsdEffectKind::GradientOverlay: return os << "GradientOverlay";
    case PsdEffectKind::Stroke: return os << "Stroke";
  }
  return os << "Unknown";
}

/// Stroke placement for `FrFX` layer effects.
enum class PsdEffectStrokeStyle : uint8_t {
  Outside,
  Inside,
  Centered,
};

/// Writes a human-readable name for \p style.
inline std::ostream& operator<<(std::ostream& os, PsdEffectStrokeStyle style) {
  switch (style) {
    case PsdEffectStrokeStyle::Outside: return os << "Outside";
    case PsdEffectStrokeStyle::Inside: return os << "Inside";
    case PsdEffectStrokeStyle::Centered: return os << "Centered";
  }
  return os << "Unknown";
}

/// Parsed parameters for one compatible Photoshop layer effect.
struct PsdLayerEffect {
  PsdEffectKind kind = PsdEffectKind::DropShadow;
  FourCC blendMode = FourCC::FromLiteral("norm");
  PsdRgba8 color{0, 0, 0, 255};
  double opacity = 1.0;
  double angleDegrees = 120.0;
  double distance = 0.0;
  double blurSize = 0.0;
  double spreadOrChoke = 0.0;
  bool innerGlowFromCenter = false;
  PsdEffectStrokeStyle strokeStyle = PsdEffectStrokeStyle::Outside;
  std::optional<PsdGradient> gradient;
};

/// Parsed `lfx2` / `lmfx` layer effects collection.
struct PsdLayerEffects {
  bool masterEnabled = true;
  std::vector<PsdLayerEffect> effects;
  std::vector<std::string> unsupportedKeys;
};

/**
 * Parse an `lfx2` or `lmfx` additional-layer-info block into structured layer effects.
 *
 * @param blockBytes Raw block payload (leading 4-byte version + descriptor version 16 + Lefx).
 * @param limits Import limits enforcing descriptor depth, item, and effect caps.
 * @param budget Shared running descriptor budget across the document.
 * @param warnings Non-fatal warning sink for malformed/skipped sub-effects.
 * @param layerName Layer display name for warning context.
 * @param offset File byte offset for error diagnostics.
 * @return Parsed layer effects, or LimitExceeded / MalformedLayerSection on structural failure.
 */
[[nodiscard]] Expected<PsdLayerEffects, PsdImportError> ParseLayerEffectsBlock(
    std::span<const uint8_t> blockBytes, const PsdImportLimits& limits, PsdDescriptorBudget* budget,
    std::vector<PsdImportWarning>* warnings, std::string_view layerName, size_t offset);

/// Document-space bounding box of a styled layer for user-space filter and gradient placement.
struct PsdEffectBounds {
  double left = 0.0;
  double top = 0.0;
  double right = 0.0;
  double bottom = 0.0;
};

/**
 * Emit an SVG `<filter>` definition string for \p effects and record any non-fatal warnings.
 *
 * @param filterId Unique XML ID for the emitted `<filter>`.
 * @param effects Parsed compatible layer effects.
 * @param layerBounds Layer bounds in document pixels (for filter padding and aligned gradients).
 * @param nativeStrokePad Extra padding in pixels for native vector strokes outside \p layerBounds.
 * @param docWidth Canvas width in pixels.
 * @param docHeight Canvas height in pixels.
 * @param fillOpacity Layer fill opacity `[0, 1]` applied to `SourceGraphic` without attenuating
 *   `SourceAlpha` used by effects.
 * @param limits Resource limits covering warnings, raster bytes, and filter primitive counts.
 * @param totalRasterBytes Running encoded PNG byte counter shared with raster layers.
 * @param rasterBudgetExhausted Set to true once embedded raster budget is exhausted.
 * @param warnings Warning sink for unsupported blend modes or approximated effect inputs.
 * @return Emitted `<filter>...</filter>` XML fragment, or empty string if no compatible effect
 *   is active.
 */
[[nodiscard]] std::string EmitLayerEffectsFilterDef(
    std::string_view filterId, const PsdLayerEffects& effects, const PsdEffectBounds& layerBounds,
    double nativeStrokePad, uint32_t docWidth, uint32_t docHeight, double fillOpacity,
    const PsdImportLimits& limits, size_t* totalRasterBytes, bool* rasterBudgetExhausted,
    std::vector<PsdImportWarning>* warnings);

}  // namespace donner::editor::psd_import
