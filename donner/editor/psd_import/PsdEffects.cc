#include "donner/editor/psd_import/PsdEffects.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <string_view>
#include <utility>

#include "donner/base/FormatNumber.h"
#include "donner/base/encoding/Base64.h"
#include "donner/editor/psd_import/PsdCompression.h"
#include "donner/editor/psd_import/PsdParser.h"

namespace donner::editor::psd_import {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr uint32_t kGradientOverlaySize = 64;
constexpr double kMaxEffectDistancePx = 30000.0;
constexpr double kMaxEffectBlurPx = 250.0;
// INVARIANT: Match donner::svg::components::kMaximumFilterGraphNodes so emitted filters render.
constexpr size_t kMaxSupportedFilterGraphNodes = 32;

struct EffectRect {
  double x = 0.0;
  double y = 0.0;
  double width = 0.0;
  double height = 0.0;
};

double ClampFinite(double value, double minVal, double maxVal, double fallback) {
  return std::isfinite(value) ? std::clamp(value, minVal, maxVal) : fallback;
}

size_t EstimateDropOrGlowPrimitives(const PsdLayerEffect& fx) {
  const bool isDrop = (fx.kind == PsdEffectKind::DropShadow);
  const double spreadRadius = fx.blurSize * (fx.spreadOrChoke / 100.0) * 0.5;
  const double sigma = std::max(0.0, fx.blurSize * 0.5);
  const bool hasOffset = isDrop && fx.distance > 1e-4;
  return 2 + (hasOffset ? 1 : 0) + (spreadRadius > 1e-3 ? 1 : 0) + (sigma > 1e-3 ? 1 : 0);
}

size_t EstimateInnerPrimitives(const PsdLayerEffect& fx, double fillOpacity = 1.0) {
  const bool isShadow = (fx.kind == PsdEffectKind::InnerShadow);
  const bool inverted = isShadow || !fx.innerGlowFromCenter;
  const double chokeRadius = inverted ? fx.blurSize * (fx.spreadOrChoke / 100.0) * 0.5 : 0.0;
  const double sigma = std::max(0.0, fx.blurSize * 0.5);
  const bool hasOffset = isShadow && fx.distance > 1e-4;
  const size_t blendAtopExtra = (fillOpacity >= 0.9999 && fx.blendMode != "norm") ? 1 : 0;
  return 4 + blendAtopExtra + (inverted ? 2 : 0) + (hasOffset ? 1 : 0) +
         (chokeRadius > 1e-3 ? 1 : 0) + (sigma > 1e-3 ? 1 : 0);
}

size_t EstimateStrokePrimitives(const PsdLayerEffect& fx) {
  if (fx.strokeStyle == PsdEffectStrokeStyle::Outside) {
    return 4;
  }
  return fx.strokeStyle == PsdEffectStrokeStyle::Centered ? 6 : 5;
}

size_t WorstCaseEffectPrimitives(const PsdLayerEffect& fx) {
  switch (fx.kind) {
    case PsdEffectKind::DropShadow:
    case PsdEffectKind::OuterGlow: return EstimateDropOrGlowPrimitives(fx);
    case PsdEffectKind::Stroke: return EstimateStrokePrimitives(fx);
    case PsdEffectKind::InnerShadow:
    case PsdEffectKind::InnerGlow: return EstimateInnerPrimitives(fx);
    case PsdEffectKind::ColorOverlay:
    case PsdEffectKind::GradientOverlay: return 4;
  }
  return 0;
}

bool GradientHasTransparency(const PsdGradient& grad) {
  return std::any_of(grad.stops.begin(), grad.stops.end(),
                     [](const PsdGradientStop& stop) { return stop.color.a < 255; });
}

std::string FormatNum(double value) {
  if (!std::isfinite(value) || std::abs(value) < 1e-6) {
    return "0";
  }
  const double rounded = (std::abs(value) < 1e12) ? std::round(value * 10000.0) / 10000.0 : value;
  return detail::FormatNumberForSVG(rounded);
}

std::string FormatHex(PsdRgba8 color) {
  static constexpr char kHex[] = "0123456789abcdef";
  std::string out(7, '#');
  out[1] = kHex[(color.r >> 4) & 0x0FU];
  out[2] = kHex[color.r & 0x0FU];
  out[3] = kHex[(color.g >> 4) & 0x0FU];
  out[4] = kHex[color.g & 0x0FU];
  out[5] = kHex[(color.b >> 4) & 0x0FU];
  out[6] = kHex[color.b & 0x0FU];
  return out;
}

FourCC MapDescriptorBlendMode(std::string_view valueId) {
  static constexpr std::array<std::pair<std::string_view, FourCC>, 17> kMap = {{
      {"Nrml", FourCC::FromLiteral("norm")},
      {"Mltp", FourCC::FromLiteral("mul ")},
      {"Scrn", FourCC::FromLiteral("scrn")},
      {"Ovrl", FourCC::FromLiteral("over")},
      {"Drkn", FourCC::FromLiteral("dark")},
      {"Lghn", FourCC::FromLiteral("lite")},
      {"ClrD", FourCC::FromLiteral("div ")},
      {"CBrn", FourCC::FromLiteral("idiv")},
      {"HrdL", FourCC::FromLiteral("hLit")},
      {"SftL", FourCC::FromLiteral("sLit")},
      {"Dfrn", FourCC::FromLiteral("diff")},
      {"Xclu", FourCC::FromLiteral("smud")},
      {"H   ", FourCC::FromLiteral("hue ")},
      {"Strt", FourCC::FromLiteral("sat ")},
      {"Clr ", FourCC::FromLiteral("colr")},
      {"Lmns", FourCC::FromLiteral("lum ")},
      {"Dslv", FourCC::FromLiteral("diss")},
  }};
  for (const auto& [descId, fourCc] : kMap) {
    if (valueId == descId) {
      return fourCc;
    }
  }
  return FourCC::FromLiteral("unkn");
}

std::string_view BlendModeToFilterKeyword(FourCC mode, bool* supported) {
  static constexpr std::array<std::pair<std::string_view, std::string_view>, 16> kMap = {{
      {"norm", "normal"},
      {"mul ", "multiply"},
      {"scrn", "screen"},
      {"over", "overlay"},
      {"dark", "darken"},
      {"lite", "lighten"},
      {"div ", "color-dodge"},
      {"idiv", "color-burn"},
      {"hLit", "hard-light"},
      {"sLit", "soft-light"},
      {"diff", "difference"},
      {"smud", "exclusion"},
      {"hue ", "hue"},
      {"sat ", "saturation"},
      {"colr", "color"},
      {"lum ", "luminosity"},
  }};
  *supported = true;
  for (const auto& [fourCc, keyword] : kMap) {
    if (mode == fourCc) {
      return keyword;
    }
  }
  *supported = false;
  return "normal";
}

bool IsEffectEnabled(const PsdDescriptor& desc) {
  if (!desc.findBool("enab").value_or(false)) {
    return false;
  }
  return desc.findBool("present").value_or(true);
}

void ParseCommonEffectFields(const PsdDescriptor& desc, PsdLayerEffect* effect) {
  if (const auto* md = desc.findEnum("Md  ")) {
    effect->blendMode = MapDescriptorBlendMode(md->valueId);
  } else if (const auto* mdLower = desc.findEnum("md  ")) {
    effect->blendMode = MapDescriptorBlendMode(mdLower->valueId);
  }
  if (const auto* clr = desc.findDescriptor("Clr ")) {
    if (const auto parsed = ParseColorDescriptor(*clr)) {
      effect->color = *parsed;
    }
  }
  effect->opacity = ClampFinite(desc.findNumber("Opct").value_or(100.0) / 100.0, 0.0, 1.0, 1.0);
  const double rawAngle = desc.findNumber("lagl").value_or(120.0);
  effect->angleDegrees = std::isfinite(rawAngle) ? rawAngle : 120.0;
  effect->distance =
      ClampFinite(desc.findNumber("Dstn").value_or(0.0), 0.0, kMaxEffectDistancePx, 0.0);
  effect->blurSize = ClampFinite(desc.findNumber("blur").value_or(0.0), 0.0, kMaxEffectBlurPx, 0.0);
  effect->spreadOrChoke = ClampFinite(desc.findNumber("Ckmt").value_or(0.0), 0.0, 100.0, 0.0);
}

void ApplyGlowFields(const PsdDescriptor& desc, const PsdImportLimits& limits,
                     std::vector<PsdImportWarning>* warnings, std::string_view layerName,
                     PsdLayerEffect* effect) {
  if (effect->kind == PsdEffectKind::InnerGlow) {
    if (const auto* src = desc.findEnum("glwS")) {
      effect->innerGlowFromCenter = (src->valueId == "SrcC");
    }
  }
  if (desc.findDescriptor("Grad") == nullptr) {
    return;
  }
  auto grad = ParseGradientDescriptor(desc, limits.maxGradientStops);
  if (grad && !grad->isNoise && !grad->stops.empty()) {
    effect->color = grad->stops.front().color;
    AddWarning(warnings, limits, "approximated_effect_gradient",
               "Glow gradient approximated with its leading stop color on \"" +
                   std::string(layerName) + "\"");
  }
}

PsdEffectStrokeStyle ParseStrokeStyleEnum(std::string_view valueId) {
  if (valueId == "InsF") {
    return PsdEffectStrokeStyle::Inside;
  }
  if (valueId == "CtrF") {
    return PsdEffectStrokeStyle::Centered;
  }
  return PsdEffectStrokeStyle::Outside;
}

void WarnUnsupportedEffectGradientType(const PsdGradient& grad, const PsdImportLimits& limits,
                                       std::vector<PsdImportWarning>* warnings,
                                       std::string_view context, std::string_view layerName) {
  if (grad.type == PsdGradient::Type::Unsupported) {
    AddWarning(warnings, limits, "approximated_gradient_type",
               "Approximated unsupported " + std::string(context) + " gradient type \"" +
                   grad.rawType + "\" as linear on \"" + std::string(layerName) + "\"");
  }
}

bool ApplyStrokeFields(const PsdDescriptor& desc, const PsdImportLimits& limits,
                       PsdLayerEffects* out, std::vector<PsdImportWarning>* warnings,
                       std::string_view layerName, PsdLayerEffect* effect) {
  effect->blurSize = ClampFinite(desc.findNumber("Sz  ").value_or(1.0), 0.0, kMaxEffectBlurPx, 1.0);
  if (const auto* styl = desc.findEnum("Styl")) {
    effect->strokeStyle = ParseStrokeStyleEnum(styl->valueId);
  }
  const auto* pnt = desc.findEnum("PntT");
  if (pnt == nullptr) {
    return true;
  }
  if (pnt->valueId == "Ptrn") {
    out->unsupportedKeys.push_back("FrFX(pattern)");
    return false;
  }
  if (pnt->valueId == "GrFl") {
    auto grad = ParseGradientDescriptor(desc, limits.maxGradientStops);
    if (!grad || grad->isNoise || grad->stops.empty()) {
      out->unsupportedKeys.push_back("FrFX(gradient)");
      return false;
    }
    WarnUnsupportedEffectGradientType(*grad, limits, warnings, "stroke effect", layerName);
    effect->gradient = std::move(*grad);
  }
  return true;
}

bool ApplyEffectSpecificFields(const PsdDescriptor& desc, const PsdImportLimits& limits,
                               PsdLayerEffects* out, std::vector<PsdImportWarning>* warnings,
                               std::string_view layerName, PsdLayerEffect* effect) {
  if (effect->kind == PsdEffectKind::OuterGlow || effect->kind == PsdEffectKind::InnerGlow) {
    ApplyGlowFields(desc, limits, warnings, layerName, effect);
    return true;
  }
  if (effect->kind == PsdEffectKind::GradientOverlay) {
    auto grad = ParseGradientDescriptor(desc, limits.maxGradientStops);
    if (!grad || grad->isNoise || grad->stops.empty()) {
      out->unsupportedKeys.push_back("GrFl(noise/empty)");
      return false;
    }
    WarnUnsupportedEffectGradientType(*grad, limits, warnings, "gradient overlay", layerName);
    effect->gradient = std::move(*grad);
    return true;
  }
  if (effect->kind == PsdEffectKind::Stroke) {
    return ApplyStrokeFields(desc, limits, out, warnings, layerName, effect);
  }
  return true;
}

void AppendParsedEffectEntry(const PsdDescriptor& desc, PsdEffectKind kind,
                             const PsdImportLimits& limits, PsdLayerEffects* out,
                             std::vector<PsdImportWarning>* warnings, std::string_view layerName) {
  if (!IsEffectEnabled(desc)) {
    return;
  }
  if (out->effects.size() >= limits.maxEffectsPerLayer) {
    AddWarning(
        warnings, limits, "effect_limit_reached",
        "Omitted extra layer effects beyond per-layer cap on \"" + std::string(layerName) + "\"");
    return;
  }

  PsdLayerEffect effect;
  effect.kind = kind;
  ParseCommonEffectFields(desc, &effect);
  if (ApplyEffectSpecificFields(desc, limits, out, warnings, layerName, &effect)) {
    out->effects.push_back(std::move(effect));
  }
}

PsdRgba8 SampleGradientColor(const PsdGradient& grad, double t) {
  if (grad.stops.empty()) {
    return PsdRgba8{0, 0, 0, 255};
  }
  const double u = std::clamp(t, 0.0, 1.0);
  if (u <= grad.stops.front().offset) {
    return grad.stops.front().color;
  }
  for (size_t i = 1; i < grad.stops.size(); ++i) {
    if (u <= grad.stops[i].offset) {
      const double span = grad.stops[i].offset - grad.stops[i - 1].offset;
      if (span <= 0.0) {
        return grad.stops[i].color;
      }
      const double f = (u - grad.stops[i - 1].offset) / span;
      auto lerp = [f](uint8_t a, uint8_t b) -> uint8_t {
        return static_cast<uint8_t>(std::lround(a + f * (static_cast<double>(b) - a)));
      };
      const PsdRgba8& c0 = grad.stops[i - 1].color;
      const PsdRgba8& c1 = grad.stops[i].color;
      return PsdRgba8{lerp(c0.r, c1.r), lerp(c0.g, c1.g), lerp(c0.b, c1.b), lerp(c0.a, c1.a)};
    }
  }
  return grad.stops.back().color;
}

std::optional<std::string> RasterizeGradientPngUri(
    const PsdGradient& grad, double effectOpacity, const EffectRect& alignRect,
    const EffectRect& paintRect, const PsdImportLimits& limits, size_t* totalRasterBytes,
    bool* rasterBudgetExhausted, std::vector<PsdImportWarning>* warnings) {
  if (*rasterBudgetExhausted || *totalRasterBytes >= limits.maxTotalRasterEmbedBytes) {
    if (!*rasterBudgetExhausted) {
      AddWarning(warnings, limits, "raster_budget_exceeded",
                 "Skipped gradient overlay effect because embedded raster budget was reached");
      *rasterBudgetExhausted = true;
    }
    return std::nullopt;
  }

  std::vector<uint8_t> rgba(kGradientOverlaySize * kGradientOverlaySize * 4);
  const double scale = std::max(0.01, grad.scalePercent / 100.0);
  const double ox = grad.offsetXPercent / 100.0;
  const double oy = grad.offsetYPercent / 100.0;
  const double rad = grad.angleDegrees * kPi / 180.0;
  // SPEC: Photoshop gradient 0 deg points right and +90 deg points up (negate sin for Y-down).
  const double ux = std::cos(rad);
  const double uy = -std::sin(rad);
  const double alignW = std::max(1e-3, alignRect.width);
  const double alignH = std::max(1e-3, alignRect.height);
  const double cx = alignRect.x + (0.5 + ox) * alignW;
  const double cy = alignRect.y + (0.5 + oy) * alignH;
  const double radialRadius = std::max(1e-3, 0.5 * std::max(alignW, alignH) * scale);
  const double halfSpan =
      std::max(1e-3, 0.5 * scale * (alignW * std::abs(ux) + alignH * std::abs(uy)));

  for (uint32_t y = 0; y < kGradientOverlaySize; ++y) {
    const double py =
        paintRect.y + (static_cast<double>(y) + 0.5) * paintRect.height / kGradientOverlaySize;
    const double dy = py - cy;
    for (uint32_t x = 0; x < kGradientOverlaySize; ++x) {
      const double px =
          paintRect.x + (static_cast<double>(x) + 0.5) * paintRect.width / kGradientOverlaySize;
      const double dx = px - cx;
      const double t = (grad.type == PsdGradient::Type::Radial)
                           ? (std::hypot(dx, dy) / radialRadius)
                           : (0.5 + (dx * ux + dy * uy) / (2.0 * halfSpan));
      const PsdRgba8 c = SampleGradientColor(grad, t);
      const uint8_t a = static_cast<uint8_t>(std::lround(static_cast<double>(c.a) * effectOpacity));
      const size_t idx = (static_cast<size_t>(y) * kGradientOverlaySize + x) * 4;
      rgba[idx + 0] = c.r;
      rgba[idx + 1] = c.g;
      rgba[idx + 2] = c.b;
      rgba[idx + 3] = a;
    }
  }

  const size_t remaining = limits.maxTotalRasterEmbedBytes - *totalRasterBytes;
  auto png = EncodeRgba8Png(kGradientOverlaySize, kGradientOverlaySize, rgba, remaining);
  if (!png) {
    if (png.error().code == PsdImportErrorCode::LimitExceeded) {
      *rasterBudgetExhausted = true;
    }
    AddWarning(warnings, limits, "effect_gradient_encode_skipped", png.error().message);
    return std::nullopt;
  }
  *totalRasterBytes += png->size();
  return "data:image/png;base64," + EncodeBase64Data(*png);
}

void EmitEffectEntries(const PsdDescriptor& root, std::string_view key, PsdEffectKind kind,
                       const PsdImportLimits& limits, PsdLayerEffects* out,
                       std::vector<PsdImportWarning>* warnings, std::string_view layerName) {
  if (const auto* single = root.findDescriptor(key)) {
    AppendParsedEffectEntry(*single, kind, limits, out, warnings, layerName);
  } else if (const auto* list = root.findList(key)) {
    for (const auto& item : list->items) {
      if (const auto* ptr = std::get_if<std::unique_ptr<PsdDescriptor>>(&item);
          ptr != nullptr && *ptr != nullptr) {
        AppendParsedEffectEntry(**ptr, kind, limits, out, warnings, layerName);
      }
    }
  }
}

void CheckUnsupportedKey(const PsdDescriptor& root, std::string_view key, std::string_view multiKey,
                         std::string_view displayName, PsdLayerEffects* out) {
  if (const auto* desc = root.findDescriptor(key)) {
    if (IsEffectEnabled(*desc)) {
      out->unsupportedKeys.emplace_back(displayName);
    }
  }
  if (!multiKey.empty()) {
    if (const auto* list = root.findList(multiKey)) {
      for (const auto& item : list->items) {
        if (const auto* ptr = std::get_if<std::unique_ptr<PsdDescriptor>>(&item);
            ptr != nullptr && *ptr != nullptr && IsEffectEnabled(**ptr)) {
          out->unsupportedKeys.emplace_back(displayName);
          break;
        }
      }
    }
  }
}

std::string CompositeOverOrBlend(std::string_view baseInput, std::string_view topInput,
                                 FourCC blendMode, std::string_view resultName,
                                 std::vector<PsdImportWarning>* warnings,
                                 const PsdImportLimits& limits) {
  bool supported = true;
  const std::string_view cssMode = BlendModeToFilterKeyword(blendMode, &supported);
  if (!supported) {
    AddWarning(warnings, limits, "unsupported_effect_blend_mode",
               "Unsupported effect blend mode \"" + blendMode.str() + "\" rendered as normal");
  }
  if (cssMode == "normal") {
    return "      <feComposite in=\"" + std::string(topInput) + "\" in2=\"" +
           std::string(baseInput) + "\" operator=\"over\" result=\"" + std::string(resultName) +
           "\"/>\n";
  }
  return "      <feBlend in=\"" + std::string(topInput) + "\" in2=\"" + std::string(baseInput) +
         "\" mode=\"" + std::string(cssMode) + "\" result=\"" + std::string(resultName) + "\"/>\n";
}

}  // namespace

Expected<PsdLayerEffects, PsdImportError> ParseLayerEffectsBlock(
    std::span<const uint8_t> blockBytes, const PsdImportLimits& limits, PsdDescriptorBudget* budget,
    std::vector<PsdImportWarning>* warnings, std::string_view layerName, size_t offset) {
  ByteReader reader(blockBytes, offset);
  const auto firstWord = reader.readU32BE();
  if (!firstWord) {
    return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection, offset,
                                     "Truncated layer effects block version"});
  }
  // SPEC: lfx2 starts with uint32(0) then descriptor version 16; some writers start at 16.
  if (*firstWord != 0 && *firstWord != 16) {
    return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection, offset,
                                     "Unsupported layer effects block version"});
  }
  auto desc = (*firstWord == 16) ? ParseActionDescriptor(&reader, limits, budget)
                                 : ParseVersionedDescriptor(&reader, limits, budget);
  if (!desc) {
    return Unexpected(std::move(desc).error());
  }

  PsdLayerEffects out;
  out.masterEnabled = desc->findBool("masterFXSwitch").value_or(true);
  if (!out.masterEnabled) {
    return out;
  }

  EmitEffectEntries(*desc, "DrSh", PsdEffectKind::DropShadow, limits, &out, warnings, layerName);
  EmitEffectEntries(*desc, "dropShadowMulti", PsdEffectKind::DropShadow, limits, &out, warnings,
                    layerName);
  EmitEffectEntries(*desc, "OrGl", PsdEffectKind::OuterGlow, limits, &out, warnings, layerName);
  EmitEffectEntries(*desc, "IrSh", PsdEffectKind::InnerShadow, limits, &out, warnings, layerName);
  EmitEffectEntries(*desc, "innerShadowMulti", PsdEffectKind::InnerShadow, limits, &out, warnings,
                    layerName);
  EmitEffectEntries(*desc, "IrGl", PsdEffectKind::InnerGlow, limits, &out, warnings, layerName);
  EmitEffectEntries(*desc, "SoFi", PsdEffectKind::ColorOverlay, limits, &out, warnings, layerName);
  EmitEffectEntries(*desc, "solidFillMulti", PsdEffectKind::ColorOverlay, limits, &out, warnings,
                    layerName);
  EmitEffectEntries(*desc, "GrFl", PsdEffectKind::GradientOverlay, limits, &out, warnings,
                    layerName);
  EmitEffectEntries(*desc, "gradientFillMulti", PsdEffectKind::GradientOverlay, limits, &out,
                    warnings, layerName);
  EmitEffectEntries(*desc, "FrFX", PsdEffectKind::Stroke, limits, &out, warnings, layerName);
  EmitEffectEntries(*desc, "frameFXMulti", PsdEffectKind::Stroke, limits, &out, warnings,
                    layerName);

  CheckUnsupportedKey(*desc, "ebbl", {}, "Bevel and Emboss (ebbl)", &out);
  CheckUnsupportedKey(*desc, "ChFX", {}, "Satin (ChFX)", &out);
  CheckUnsupportedKey(*desc, "patternFill", {}, "Pattern Overlay (patternFill)", &out);

  for (const std::string& key : out.unsupportedKeys) {
    AddWarning(warnings, limits, "unsupported_layer_effect_type",
               "Unsupported Photoshop layer effect " + key + " on layer \"" +
                   std::string(layerName) + "\" was omitted");
  }
  return out;
}

struct BehindEffect {
  std::string result;
  FourCC blendMode = FourCC::FromLiteral("norm");
};

struct FilterEmitState {
  PsdEffectBounds layerBounds;
  uint32_t docWidth = 0;
  uint32_t docHeight = 0;
  double nativeStrokePad = 0.0;
  double fillOpacity = 1.0;
  size_t maxFilterPrimitives = kMaxSupportedFilterGraphNodes;
  const PsdImportLimits& limits;
  size_t* totalRasterBytes = nullptr;
  bool* rasterBudgetExhausted = nullptr;
  std::vector<PsdImportWarning>* warnings = nullptr;
  std::string body;
  std::vector<BehindEffect> behindLayers;
  std::string currentTop = "SourceGraphic";
  std::string baseStack = "SourceGraphic";
  size_t primCounter = 0;
  bool hasNonNormalBehind = false;
  bool hasOverlayContent = false;
  bool warnedPrimCap = false;

  std::string nextId(std::string_view stem) {
    return std::string(stem) + "_" + std::to_string(++primCounter);
  }

  bool checkBudget(const PsdLayerEffect& fx, size_t reserveMerge, size_t costOverride = 0) {
    const size_t cost = costOverride > 0 ? costOverride : WorstCaseEffectPrimitives(fx);
    if (primCounter <= maxFilterPrimitives &&
        cost + reserveMerge <= maxFilterPrimitives - primCounter) {
      return true;
    }
    if (!warnedPrimCap) {
      AddWarning(warnings, limits, "filter_primitive_limit_reached",
                 "Stopped lowering additional layer effects at primitive cap");
      warnedPrimCap = true;
    }
    return false;
  }
};

bool IsPaddedEffect(PsdEffectKind kind) {
  return kind != PsdEffectKind::ColorOverlay && kind != PsdEffectKind::GradientOverlay;
}

EffectRect ComputeFilterRegion(const PsdLayerEffects& effects, const PsdEffectBounds& bounds,
                               double nativeStrokePad, uint32_t docWidth, uint32_t docHeight) {
  const double basePad = std::max(0.0, nativeStrokePad);
  double maxPad = basePad;
  for (const PsdLayerEffect& fx : effects.effects) {
    if (IsPaddedEffect(fx.kind)) {
      maxPad = std::max(maxPad, basePad + fx.distance + fx.blurSize * 2.0 + 4.0);
    }
  }
  const double docW = static_cast<double>(docWidth);
  const double docH = static_cast<double>(docHeight);
  const bool validBounds = bounds.right > bounds.left && bounds.bottom > bounds.top;
  const double left = validBounds ? bounds.left : 0.0;
  const double top = validBounds ? bounds.top : 0.0;
  const double right = validBounds ? bounds.right : docW;
  const double bottom = validBounds ? bounds.bottom : docH;
  // INVARIANT: Use userSpaceOnUse clamped to [-doc, 2*doc] so small layers do not clip pixel
  // effects.
  const double x0 = std::max(-docW, std::floor(left - maxPad));
  const double y0 = std::max(-docH, std::floor(top - maxPad));
  const double x1 = std::min(docW * 2.0, std::ceil(right + maxPad));
  const double y1 = std::min(docH * 2.0, std::ceil(bottom + maxPad));
  return EffectRect{x0, y0, std::max(1.0, x1 - x0), std::max(1.0, y1 - y0)};
}

EffectRect GradientEffectRect(const PsdGradient& grad, const FilterEmitState& state) {
  if (grad.alignWithLayer && state.layerBounds.right > state.layerBounds.left &&
      state.layerBounds.bottom > state.layerBounds.top) {
    return EffectRect{state.layerBounds.left, state.layerBounds.top,
                      state.layerBounds.right - state.layerBounds.left,
                      state.layerBounds.bottom - state.layerBounds.top};
  }
  return EffectRect{0.0, 0.0, static_cast<double>(state.docWidth),
                    static_cast<double>(state.docHeight)};
}

std::string AppendOffsetAndBlur(std::string_view initialSrc, double dx, double dy,
                                double spreadRadius, double sigma, FilterEmitState* state) {
  std::string src(initialSrc);
  if (std::abs(dx) > 1e-4 || std::abs(dy) > 1e-4) {
    const std::string off = state->nextId("fx_off");
    state->body.append("      <feOffset in=\"" + src + "\" dx=\"" + FormatNum(dx) + "\" dy=\"" +
                       FormatNum(dy) + "\" result=\"" + off + "\"/>\n");
    src = off;
  }
  if (spreadRadius > 1e-3) {
    const std::string morph = state->nextId("fx_dil");
    state->body.append("      <feMorphology in=\"" + src + "\" operator=\"dilate\" radius=\"" +
                       FormatNum(spreadRadius) + "\" result=\"" + morph + "\"/>\n");
    src = morph;
  }
  if (sigma > 1e-3) {
    const std::string blur = state->nextId("fx_blur");
    state->body.append("      <feGaussianBlur in=\"" + src + "\" stdDeviation=\"" +
                       FormatNum(sigma) + "\" result=\"" + blur + "\"/>\n");
    src = blur;
  }
  return src;
}

void EmitDropOrGlowEffect(const PsdLayerEffect& fx, FilterEmitState* state) {
  const bool isDrop = (fx.kind == PsdEffectKind::DropShadow);
  const double rad = fx.angleDegrees * kPi / 180.0;
  // SPEC: Photoshop light angle points toward the light; the shadow shifts opposite it.
  const double dx = isDrop ? -fx.distance * std::cos(rad) : 0.0;
  const double dy = isDrop ? fx.distance * std::sin(rad) : 0.0;
  const double spreadRadius = fx.blurSize * (fx.spreadOrChoke / 100.0) * 0.5;
  const double sigma = std::max(0.0, fx.blurSize * 0.5);
  const std::string alphaSrc =
      AppendOffsetAndBlur("SourceAlpha", dx, dy, spreadRadius, sigma, state);
  const std::string flood = state->nextId("fx_col");
  const std::string out = state->nextId(isDrop ? "fx_drsh" : "fx_orgl");
  state->body.append("      <feFlood flood-color=\"" + FormatHex(fx.color) + "\" flood-opacity=\"" +
                     FormatNum(fx.opacity) + "\" result=\"" + flood + "\"/>\n");
  state->body.append("      <feComposite in=\"" + flood + "\" in2=\"" + alphaSrc +
                     "\" operator=\"in\" result=\"" + out + "\"/>\n");
  state->behindLayers.push_back(BehindEffect{out, fx.blendMode});
  state->hasNonNormalBehind |= (fx.blendMode != "norm");
}

std::string EmitStrokeRing(const PsdLayerEffect& fx, FilterEmitState* state) {
  const double width = std::max(0.5, fx.blurSize);
  const std::string ring = state->nextId("fx_ring");
  if (fx.strokeStyle == PsdEffectStrokeStyle::Outside) {
    const std::string dil = state->nextId("fx_dil");
    state->body.append("      <feMorphology in=\"SourceAlpha\" operator=\"dilate\" radius=\"" +
                       FormatNum(width) + "\" result=\"" + dil + "\"/>\n");
    state->body.append("      <feComposite in=\"" + dil +
                       "\" in2=\"SourceAlpha\" operator=\"out\" result=\"" + ring + "\"/>\n");
    return ring;
  }
  if (fx.strokeStyle == PsdEffectStrokeStyle::Inside) {
    const std::string ero = state->nextId("fx_ero");
    state->body.append("      <feMorphology in=\"SourceAlpha\" operator=\"erode\" radius=\"" +
                       FormatNum(width) + "\" result=\"" + ero + "\"/>\n");
    state->body.append("      <feComposite in=\"SourceAlpha\" in2=\"" + ero +
                       "\" operator=\"out\" result=\"" + ring + "\"/>\n");
    return ring;
  }
  const std::string dil = state->nextId("fx_dil");
  const std::string ero = state->nextId("fx_ero");
  state->body.append("      <feMorphology in=\"SourceAlpha\" operator=\"dilate\" radius=\"" +
                     FormatNum(width * 0.5) + "\" result=\"" + dil + "\"/>\n");
  state->body.append("      <feMorphology in=\"SourceAlpha\" operator=\"erode\" radius=\"" +
                     FormatNum(width * 0.5) + "\" result=\"" + ero + "\"/>\n");
  state->body.append("      <feComposite in=\"" + dil + "\" in2=\"" + ero +
                     "\" operator=\"out\" result=\"" + ring + "\"/>\n");
  return ring;
}

EffectRect ExpandEffectRect(const EffectRect& rect, double pad) {
  const double clampedPad = std::max(0.0, pad);
  return EffectRect{rect.x - clampedPad, rect.y - clampedPad, rect.width + clampedPad * 2.0,
                    rect.height + clampedPad * 2.0};
}

EffectRect StrokeGradientPaintRect(const PsdLayerEffect& fx, const EffectRect& alignRect) {
  const double width = std::max(0.5, fx.blurSize);
  double pad = 0.0;
  if (fx.strokeStyle == PsdEffectStrokeStyle::Outside) {
    pad = width;
  } else if (fx.strokeStyle == PsdEffectStrokeStyle::Centered) {
    pad = width * 0.5;
  }
  return ExpandEffectRect(alignRect, pad);
}

std::string EmitStrokePaint(const PsdLayerEffect& fx, const std::optional<std::string>& gradientUri,
                            const EffectRect& paintRect, FilterEmitState* state) {
  if (gradientUri && fx.gradient) {
    const std::string node = state->nextId("fx_sgrad");
    state->body.append("      <feImage href=\"" + *gradientUri + "\" x=\"" +
                       FormatNum(paintRect.x) + "\" y=\"" + FormatNum(paintRect.y) + "\" width=\"" +
                       FormatNum(paintRect.width) + "\" height=\"" + FormatNum(paintRect.height) +
                       "\" preserveAspectRatio=\"none\" result=\"" + node + "\"/>\n");
    return node;
  }
  const std::string node = state->nextId("fx_scol");
  state->body.append("      <feFlood flood-color=\"" + FormatHex(fx.color) + "\" flood-opacity=\"" +
                     FormatNum(fx.opacity) + "\" result=\"" + node + "\"/>\n");
  return node;
}

void EmitStrokeEffect(const PsdLayerEffect& fx, FilterEmitState* state) {
  std::optional<std::string> gradientUri;
  EffectRect paintRect;
  if (fx.gradient) {
    const EffectRect alignRect = GradientEffectRect(*fx.gradient, *state);
    paintRect = StrokeGradientPaintRect(fx, alignRect);
    gradientUri = RasterizeGradientPngUri(*fx.gradient, fx.opacity, alignRect, paintRect,
                                          state->limits, state->totalRasterBytes,
                                          state->rasterBudgetExhausted, state->warnings);
    if (!gradientUri) {
      return;
    }
  }
  const std::string ring = EmitStrokeRing(fx, state);
  const std::string paintNode = EmitStrokePaint(fx, gradientUri, paintRect, state);
  const std::string stroked = state->nextId("fx_frfx");
  state->body.append("      <feComposite in=\"" + paintNode + "\" in2=\"" + ring +
                     "\" operator=\"in\" result=\"" + stroked + "\"/>\n");
  if (fx.strokeStyle == PsdEffectStrokeStyle::Outside) {
    state->behindLayers.push_back(BehindEffect{stroked, fx.blendMode});
    state->hasNonNormalBehind |= (fx.blendMode != "norm");
    return;
  }
  const std::string merged = state->nextId("fx_comp");
  state->body.append(CompositeOverOrBlend(state->baseStack, stroked, fx.blendMode, merged,
                                          state->warnings, state->limits));
  state->baseStack = merged;
}

size_t ComputeBehindMergeReserve(const PsdLayerEffect& fx, const FilterEmitState& state) {
  if (state.hasNonNormalBehind || fx.blendMode != "norm") {
    return state.behindLayers.size() + 1;
  }
  return 1;
}

bool EmitBehindEffectsPass(const PsdLayerEffects& effects, FilterEmitState* state) {
  for (const PsdLayerEffect& fx : effects.effects) {
    if (fx.kind != PsdEffectKind::DropShadow && fx.kind != PsdEffectKind::OuterGlow) {
      continue;
    }
    if (!state->checkBudget(fx, ComputeBehindMergeReserve(fx, *state))) {
      return false;
    }
    EmitDropOrGlowEffect(fx, state);
  }
  for (const PsdLayerEffect& fx : effects.effects) {
    if (fx.kind != PsdEffectKind::Stroke || fx.strokeStyle != PsdEffectStrokeStyle::Outside) {
      continue;
    }
    if (!state->checkBudget(fx, ComputeBehindMergeReserve(fx, *state))) {
      return false;
    }
    EmitStrokeEffect(fx, state);
  }
  return true;
}

void EmitBehindMerge(FilterEmitState* state) {
  state->baseStack = state->currentTop;
  if (state->behindLayers.empty()) {
    return;
  }
  if (!state->hasNonNormalBehind) {
    const std::string mergedBehind = state->nextId("fx_base");
    state->body.append("      <feMerge result=\"" + mergedBehind + "\">\n");
    for (const BehindEffect& node : state->behindLayers) {
      state->body.append("        <feMergeNode in=\"" + node.result + "\"/>\n");
    }
    state->body.append("        <feMergeNode in=\"" + state->currentTop + "\"/>\n");
    state->body.append("      </feMerge>\n");
    state->baseStack = mergedBehind;
    return;
  }
  bool firstSupported = true;
  (void)BlendModeToFilterKeyword(state->behindLayers.front().blendMode, &firstSupported);
  if (!firstSupported) {
    AddWarning(state->warnings, state->limits, "unsupported_effect_blend_mode",
               "Unsupported effect blend mode \"" + state->behindLayers.front().blendMode.str() +
                   "\" rendered as normal");
  }
  std::string accum = state->behindLayers.front().result;
  for (size_t i = 1; i < state->behindLayers.size(); ++i) {
    const std::string next = state->nextId("fx_bcomp");
    state->body.append(CompositeOverOrBlend(accum, state->behindLayers[i].result,
                                            state->behindLayers[i].blendMode, next, state->warnings,
                                            state->limits));
    accum = next;
  }
  const std::string topMerged = state->nextId("fx_base");
  state->body.append(CompositeOverOrBlend(accum, state->currentTop, FourCC::FromLiteral("norm"),
                                          topMerged, state->warnings, state->limits));
  state->baseStack = topMerged;
}

size_t CurrentBehindMergeReserve(const FilterEmitState& state) {
  if (state.behindLayers.empty()) {
    return 0;
  }
  return state.hasNonNormalBehind ? state.behindLayers.size() : 1;
}

void CompositeInnerEffect(const PsdLayerEffect& fx, std::string_view clipped,
                          FilterEmitState* state) {
  const std::string next = state->nextId("fx_comp");
  if (state->fillOpacity < 0.9999) {
    state->body.append(CompositeOverOrBlend(state->currentTop, clipped, fx.blendMode, next,
                                            state->warnings, state->limits));
    state->currentTop = next;
    return;
  }
  bool supported = true;
  const std::string_view cssMode = BlendModeToFilterKeyword(fx.blendMode, &supported);
  if (!supported) {
    AddWarning(state->warnings, state->limits, "unsupported_effect_blend_mode",
               "Unsupported effect blend mode \"" + fx.blendMode.str() + "\" rendered as normal");
  }
  // INVARIANT: Compose inner shading atop currentTop before behind-merge to preserve intrinsic
  // alpha.
  if (cssMode == "normal") {
    state->body.append("      <feComposite in=\"" + std::string(clipped) + "\" in2=\"" +
                       state->currentTop + "\" operator=\"atop\" result=\"" + next + "\"/>\n");
  } else {
    const std::string blended = state->nextId("fx_inbld");
    state->body.append("      <feBlend in=\"" + std::string(clipped) + "\" in2=\"" +
                       state->currentTop + "\" mode=\"" + std::string(cssMode) + "\" result=\"" +
                       blended + "\"/>\n");
    state->body.append("      <feComposite in=\"" + blended + "\" in2=\"" + state->currentTop +
                       "\" operator=\"atop\" result=\"" + next + "\"/>\n");
  }
  state->currentTop = next;
}

void EmitInnerShadowOrGlow(const PsdLayerEffect& fx, FilterEmitState* state) {
  const bool isShadow = (fx.kind == PsdEffectKind::InnerShadow);
  const double rad = fx.angleDegrees * kPi / 180.0;
  const double dx = isShadow ? -fx.distance * std::cos(rad) : 0.0;
  const double dy = isShadow ? fx.distance * std::sin(rad) : 0.0;
  const double sigma = std::max(0.0, fx.blurSize * 0.5);
  const std::string flood = state->nextId("fx_col");
  state->body.append("      <feFlood flood-color=\"" + FormatHex(fx.color) + "\" flood-opacity=\"" +
                     FormatNum(fx.opacity) + "\" result=\"" + flood + "\"/>\n");
  const bool inverted = isShadow || !fx.innerGlowFromCenter;
  const double chokeRadius = inverted ? fx.blurSize * (fx.spreadOrChoke / 100.0) * 0.5 : 0.0;
  std::string maskSrc = "SourceAlpha";
  if (inverted) {
    // INVARIANT: Invert SourceAlpha with opaque flood so effect opacity is not squared.
    const std::string opaqueFlood = state->nextId("fx_maskfill");
    maskSrc = state->nextId("fx_inv");
    state->body.append("      <feFlood flood-color=\"#000000\" flood-opacity=\"1\" result=\"" +
                       opaqueFlood + "\"/>\n");
    state->body.append("      <feComposite in=\"" + opaqueFlood +
                       "\" in2=\"SourceAlpha\" operator=\"out\" result=\"" + maskSrc + "\"/>\n");
  }
  maskSrc = AppendOffsetAndBlur(maskSrc, dx, dy, chokeRadius, sigma, state);
  const std::string colored = state->nextId("fx_incol");
  const std::string clipped = state->nextId(isShadow ? "fx_irsh" : "fx_irgl");
  state->body.append("      <feComposite in=\"" + flood + "\" in2=\"" + maskSrc +
                     "\" operator=\"in\" result=\"" + colored + "\"/>\n");
  state->body.append("      <feComposite in=\"" + colored +
                     "\" in2=\"SourceAlpha\" operator=\"in\" result=\"" + clipped + "\"/>\n");
  CompositeInnerEffect(fx, clipped, state);
}

std::optional<std::string> EmitOverlayPaintNode(const PsdLayerEffect& fx, double paintOpacity,
                                                FilterEmitState* state) {
  if (fx.kind == PsdEffectKind::ColorOverlay) {
    const std::string flood = state->nextId("fx_col");
    state->body.append("      <feFlood flood-color=\"" + FormatHex(fx.color) +
                       "\" flood-opacity=\"" + FormatNum(paintOpacity) + "\" result=\"" + flood +
                       "\"/>\n");
    return flood;
  }
  if (!fx.gradient) {
    return std::nullopt;
  }
  const EffectRect alignRect = GradientEffectRect(*fx.gradient, *state);
  const EffectRect paintRect = ExpandEffectRect(alignRect, state->nativeStrokePad);
  const auto uri = RasterizeGradientPngUri(*fx.gradient, paintOpacity, alignRect, paintRect,
                                           state->limits, state->totalRasterBytes,
                                           state->rasterBudgetExhausted, state->warnings);
  if (!uri) {
    return std::nullopt;
  }
  const std::string img = state->nextId("fx_gimg");
  state->body.append("      <feImage href=\"" + *uri + "\" x=\"" + FormatNum(paintRect.x) +
                     "\" y=\"" + FormatNum(paintRect.y) + "\" width=\"" +
                     FormatNum(paintRect.width) + "\" height=\"" + FormatNum(paintRect.height) +
                     "\" preserveAspectRatio=\"none\" result=\"" + img + "\"/>\n");
  return img;
}

std::string EmitClippedToSourceAlpha(std::string_view src, std::string_view stem,
                                     FilterEmitState* state) {
  const std::string clipped = state->nextId(stem);
  state->body.append("      <feComposite in=\"" + std::string(src) +
                     "\" in2=\"SourceAlpha\" operator=\"in\" result=\"" + clipped + "\"/>\n");
  return clipped;
}

std::string_view OverlayClipStem(const PsdLayerEffect& fx) {
  return fx.kind == PsdEffectKind::ColorOverlay ? "fx_sofi" : "fx_grfl";
}

bool IsOpaqueOverlayPaint(const PsdLayerEffect& fx) {
  return fx.kind == PsdEffectKind::ColorOverlay ||
         (fx.gradient && !GradientHasTransparency(*fx.gradient));
}

void EmitNormalOverlay(const PsdLayerEffect& fx, std::string_view paintNode, bool isOpaquePaint,
                       FilterEmitState* state) {
  const std::string next = state->nextId("fx_ovcomp");
  if (state->fillOpacity >= 0.9999) {
    // INVARIANT: Unclipped atop preserves partial intrinsic alpha exactly for all opacities.
    state->body.append("      <feComposite in=\"" + std::string(paintNode) + "\" in2=\"" +
                       state->currentTop + "\" operator=\"atop\" result=\"" + next + "\"/>\n");
  } else if (isOpaquePaint) {
    const std::string clipped = EmitClippedToSourceAlpha(paintNode, OverlayClipStem(fx), state);
    state->body.append("      <feComposite in=\"" + clipped + "\" in2=\"" + state->currentTop +
                       "\" operator=\"arithmetic\" k1=\"0\" k2=\"1\" k3=\"" +
                       FormatNum(1.0 - fx.opacity) + "\" k4=\"0\" result=\"" + next + "\"/>\n");
  } else {
    const std::string clipped = EmitClippedToSourceAlpha(paintNode, "fx_grfl", state);
    state->body.append("      <feComposite in=\"" + clipped + "\" in2=\"" + state->currentTop +
                       "\" operator=\"over\" result=\"" + next + "\"/>\n");
  }
  state->currentTop = next;
  state->hasOverlayContent = true;
}

void EmitBlendedOverlay(const PsdLayerEffect& fx, std::string_view cssMode,
                        std::string_view paintNode, bool useMultiplyArith, FilterEmitState* state) {
  const std::string next = state->nextId("fx_ovcomp");
  if (useMultiplyArith) {
    state->body.append("      <feComposite in=\"" + std::string(paintNode) + "\" in2=\"" +
                       state->currentTop + "\" operator=\"arithmetic\" k1=\"" +
                       FormatNum(fx.opacity) + "\" k2=\"0\" k3=\"" + FormatNum(1.0 - fx.opacity) +
                       "\" k4=\"0\" result=\"" + next + "\"/>\n");
  } else if (state->fillOpacity <= 0.0001 && !state->hasOverlayContent) {
    const std::string clipped = EmitClippedToSourceAlpha(paintNode, OverlayClipStem(fx), state);
    state->body.append("      <feComposite in=\"" + clipped + "\" in2=\"" + state->currentTop +
                       "\" operator=\"over\" result=\"" + next + "\"/>\n");
  } else {
    const std::string clipped = EmitClippedToSourceAlpha(paintNode, OverlayClipStem(fx), state);
    const std::string blended = state->nextId("fx_ovbld");
    state->body.append("      <feBlend in=\"" + clipped + "\" in2=\"" + state->currentTop +
                       "\" mode=\"" + std::string(cssMode) + "\" result=\"" + blended + "\"/>\n");
    state->body.append("      <feComposite in=\"" + blended + "\" in2=\"" + state->currentTop +
                       "\" operator=\"atop\" result=\"" + next + "\"/>\n");
  }
  state->currentTop = next;
  state->hasOverlayContent = true;
}

void EmitOverlayEffect(const PsdLayerEffect& fx, FilterEmitState* state) {
  bool supported = true;
  const std::string_view cssMode = BlendModeToFilterKeyword(fx.blendMode, &supported);
  const bool isOpaquePaint = IsOpaqueOverlayPaint(fx);
  const bool hasBackdrop = state->fillOpacity > 0.0001 || state->hasOverlayContent;
  const bool useMultiplyArith = cssMode == "multiply" && isOpaquePaint && hasBackdrop;
  const auto paintNode = EmitOverlayPaintNode(fx, useMultiplyArith ? 1.0 : fx.opacity, state);
  if (!paintNode) {
    return;
  }
  if (!supported) {
    AddWarning(state->warnings, state->limits, "unsupported_effect_blend_mode",
               "Unsupported effect blend mode \"" + fx.blendMode.str() + "\" rendered as normal");
  }
  if (cssMode == "normal") {
    EmitNormalOverlay(fx, *paintNode, isOpaquePaint, state);
    return;
  }
  EmitBlendedOverlay(fx, cssMode, *paintNode, useMultiplyArith, state);
}

size_t EstimateOverlayPrimitives(const PsdLayerEffect& fx, const FilterEmitState& state) {
  bool supported = true;
  const std::string_view cssMode = BlendModeToFilterKeyword(fx.blendMode, &supported);
  if (cssMode == "normal") {
    return state.fillOpacity >= 0.9999 ? 2 : 3;
  }
  const bool hasBackdrop = state.fillOpacity > 0.0001 || state.hasOverlayContent;
  if (cssMode == "multiply" && IsOpaqueOverlayPaint(fx) && hasBackdrop) {
    return 2;
  }
  return !hasBackdrop ? 3 : 4;
}

bool EmitOverlayEffectsPass(const PsdLayerEffects& effects, FilterEmitState* state) {
  static constexpr std::array<PsdEffectKind, 2> kOrder = {PsdEffectKind::GradientOverlay,
                                                          PsdEffectKind::ColorOverlay};
  for (const PsdEffectKind kind : kOrder) {
    for (const PsdLayerEffect& fx : effects.effects) {
      if (fx.kind != kind) {
        continue;
      }
      if (!state->checkBudget(fx, 0, EstimateOverlayPrimitives(fx, *state))) {
        return false;
      }
      EmitOverlayEffect(fx, state);
    }
  }
  return true;
}

bool EmitInnerEffectsPass(const PsdLayerEffects& effects, FilterEmitState* state) {
  static constexpr std::array<PsdEffectKind, 2> kOrder = {PsdEffectKind::InnerGlow,
                                                          PsdEffectKind::InnerShadow};
  for (const PsdEffectKind kind : kOrder) {
    for (const PsdLayerEffect& fx : effects.effects) {
      if (fx.kind != kind) {
        continue;
      }
      if (!state->checkBudget(fx, CurrentBehindMergeReserve(*state),
                              EstimateInnerPrimitives(fx, state->fillOpacity))) {
        return false;
      }
      EmitInnerShadowOrGlow(fx, state);
    }
  }
  return true;
}

bool EmitFrontStrokesPass(const PsdLayerEffects& effects, FilterEmitState* state) {
  for (const PsdLayerEffect& fx : effects.effects) {
    if (fx.kind != PsdEffectKind::Stroke || fx.strokeStyle == PsdEffectStrokeStyle::Outside) {
      continue;
    }
    if (!state->checkBudget(fx, 0)) {
      return false;
    }
    EmitStrokeEffect(fx, state);
  }
  return true;
}

std::string EmitLayerEffectsFilterDef(std::string_view filterId, const PsdLayerEffects& effects,
                                      const PsdEffectBounds& layerBounds, double nativeStrokePad,
                                      uint32_t docWidth, uint32_t docHeight, double fillOpacity,
                                      const PsdImportLimits& limits, size_t* totalRasterBytes,
                                      bool* rasterBudgetExhausted,
                                      std::vector<PsdImportWarning>* warnings) {
  const size_t maxPrimitives = std::min(limits.maxFilterPrimitives, kMaxSupportedFilterGraphNodes);
  if (!effects.masterEnabled || effects.effects.empty() || maxPrimitives == 0) {
    return "";
  }
  const double clampedFill = ClampFinite(fillOpacity, 0.0, 1.0, 1.0);
  const EffectRect region =
      ComputeFilterRegion(effects, layerBounds, nativeStrokePad, docWidth, docHeight);
  FilterEmitState state{.layerBounds = layerBounds,
                        .docWidth = docWidth,
                        .docHeight = docHeight,
                        .nativeStrokePad = std::max(0.0, nativeStrokePad),
                        .fillOpacity = clampedFill,
                        .maxFilterPrimitives = maxPrimitives,
                        .limits = limits,
                        .totalRasterBytes = totalRasterBytes,
                        .rasterBudgetExhausted = rasterBudgetExhausted,
                        .warnings = warnings};
  if (clampedFill < 0.9999) {
    // INVARIANT: Scale SourceGraphic alpha only so SourceAlpha keeps full opacity for effects.
    const std::string fillNode = state.nextId("fx_fill");
    state.body.append(
        "      <feColorMatrix in=\"SourceGraphic\" type=\"matrix\" "
        "values=\"1 0 0 0 0 0 1 0 0 0 0 0 1 0 0 0 0 0 " +
        FormatNum(clampedFill) + " 0\" result=\"" + fillNode + "\"/>\n");
    state.currentTop = fillNode;
    state.baseStack = fillNode;
  }
  bool withinBudget = EmitOverlayEffectsPass(effects, &state);
  if (withinBudget) {
    withinBudget = EmitBehindEffectsPass(effects, &state);
  }
  if (withinBudget) {
    withinBudget = EmitInnerEffectsPass(effects, &state);
  }
  EmitBehindMerge(&state);
  if (withinBudget) {
    (void)EmitFrontStrokesPass(effects, &state);
  }
  if (state.body.empty()) {
    return "";
  }
  return "    <filter id=\"" + std::string(filterId) + "\" filterUnits=\"userSpaceOnUse\" x=\"" +
         FormatNum(region.x) + "\" y=\"" + FormatNum(region.y) + "\" width=\"" +
         FormatNum(region.width) + "\" height=\"" + FormatNum(region.height) +
         "\" color-interpolation-filters=\"sRGB\">\n" + state.body + "    </filter>\n";
}

}  // namespace donner::editor::psd_import
