#include "donner/editor/psd_import/PsdSvgConverter.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <optional>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "donner/base/FormatNumber.h"
#include "donner/base/encoding/Base64.h"
#include "donner/base/xml/XMLEscape.h"
#include "donner/editor/psd_import/PsdEffects.h"
#include "donner/editor/psd_import/PsdReader.h"

namespace donner::editor::psd_import {

namespace {

constexpr double kPi = 3.14159265358979323846;

/// Returns whether \p layer is the folder entry of a group, which follows the layers of the group.
bool IsFolderDivider(const PsdLayer& layer) {
  return layer.hasSectionDivider && (layer.sectionDivider == PsdSectionDivider::OpenFolder ||
                                     layer.sectionDivider == PsdSectionDivider::ClosedFolder);
}

/// Returns whether \p layer marks the start of a group.
bool IsBoundingDivider(const PsdLayer& layer) {
  return layer.hasSectionDivider && layer.sectionDivider == PsdSectionDivider::BoundingDivider;
}

/// Returns whether \p layer of \p doc calls for the flat picture, because the SVG lacks it or a
/// part of it. An 8-bit file keeps its other layers when it has an adjustment layer or a pattern
/// fill.
bool IsMissing(const PsdDocument& doc, const PsdLayer& layer) {
  return layer.isMissingPixels ||
         (doc.bitDepth == 16 && (layer.hasAdjustmentLayer || layer.hasPatternFill));
}

bool IsAsciiAlpha(char ch) {
  return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z');
}

bool IsAsciiAlnum(char ch) {
  return IsAsciiAlpha(ch) || (ch >= '0' && ch <= '9');
}

std::string FormatDouble(double value) {
  if (!std::isfinite(value) || std::abs(value) < 1e-6) {
    return "0";
  }
  const double formatted = (std::abs(value) < 1e12) ? std::round(value * 10000.0) / 10000.0 : value;
  return detail::FormatNumberForSVG(formatted);
}

std::string FormatHexColor(PsdRgba8 color) {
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

std::string EscapeAttr(std::string_view raw, std::vector<PsdImportWarning>* warnings,
                       const PsdImportLimits& limits) {
  bool replaced = false;
  const std::string sanitized = SanitizeForXml(raw, &replaced);
  if (replaced) {
    AddWarning(warnings, limits, "xml_char_sanitized",
               "Replaced invalid XML character in attribute value");
  }
  if (auto escaped = xml::EscapeAttributeValue(sanitized, '"')) {
    return std::string(escaped->str());
  }
  return "";
}

std::string EscapeText(std::string_view raw, bool alreadyWarnedInvalid,
                       std::vector<PsdImportWarning>* warnings, const PsdImportLimits& limits) {
  bool replaced = false;
  const std::string sanitized = SanitizeForXml(raw, &replaced);
  if (replaced && !alreadyWarnedInvalid) {
    AddWarning(warnings, limits, "xml_char_sanitized",
               "Replaced invalid XML character in text content");
  }
  if (auto escaped = xml::EscapeTextContent(sanitized)) {
    return std::string(escaped->str());
  }
  return "";
}

std::optional<std::string_view> MapBlendModeToCss(FourCC mode, bool* outSupported) {
  *outSupported = true;
  if (mode == "norm" || mode == "pass") {
    return std::nullopt;
  }
  static constexpr std::array<std::pair<std::string_view, std::string_view>, 15> kModes = {{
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
  for (const auto& [psdCode, cssName] : kModes) {
    if (mode == psdCode) {
      return cssName;
    }
  }
  *outSupported = false;
  return std::nullopt;
}

bool HasEqualCornerRadii(const PsdOriginShape& shape) {
  const double r0 = shape.radiusTopLeft;
  return std::abs(shape.radiusTopRight - r0) < 1e-3 &&
         std::abs(shape.radiusBottomRight - r0) < 1e-3 &&
         std::abs(shape.radiusBottomLeft - r0) < 1e-3;
}

bool IsIdBodyChar(char ch) {
  return IsAsciiAlnum(ch) || ch == '-' || ch == '_';
}

bool NeedsIdPrefix(std::string_view base) {
  return base.empty() || (!IsAsciiAlpha(base.front()) && base.front() != '_');
}

std::string SanitizeIdStem(std::string_view rawName) {
  std::string base;
  base.reserve(std::min<size_t>(rawName.size(), 48));
  for (char ch : rawName) {
    if (IsIdBodyChar(ch)) {
      base.push_back(ch);
    } else if ((ch == ' ' || ch == '.') && !base.empty() && base.back() != '-') {
      base.push_back('-');
    }
    if (base.size() >= 48) {
      break;
    }
  }
  return NeedsIdPrefix(base) ? "layer-" + base : base;
}

std::string FormatOriginShapeElement(const PsdOriginShape& shape, std::string_view attrs) {
  const double w = shape.right - shape.left;
  const double h = shape.bottom - shape.top;
  if (w <= 0.0 || h <= 0.0) {
    return "";
  }
  if (shape.kind == PsdOriginShape::Kind::Rectangle) {
    return "<rect" + std::string(attrs) + " x=\"" + FormatDouble(shape.left) + "\" y=\"" +
           FormatDouble(shape.top) + "\" width=\"" + FormatDouble(w) + "\" height=\"" +
           FormatDouble(h) + "\"/>";
  }
  if (shape.kind == PsdOriginShape::Kind::RoundedRectangle && HasEqualCornerRadii(shape)) {
    const std::string radii = shape.radiusTopLeft > 0.0
                                  ? " rx=\"" + FormatDouble(shape.radiusTopLeft) + "\" ry=\"" +
                                        FormatDouble(shape.radiusTopLeft) + "\""
                                  : "";
    return "<rect" + std::string(attrs) + " x=\"" + FormatDouble(shape.left) + "\" y=\"" +
           FormatDouble(shape.top) + "\" width=\"" + FormatDouble(w) + "\" height=\"" +
           FormatDouble(h) + "\"" + radii + "/>";
  }
  if (shape.kind == PsdOriginShape::Kind::Ellipse) {
    return "<ellipse" + std::string(attrs) + " cx=\"" + FormatDouble(shape.left + w * 0.5) +
           "\" cy=\"" + FormatDouble(shape.top + h * 0.5) + "\" rx=\"" + FormatDouble(w * 0.5) +
           "\" ry=\"" + FormatDouble(h * 0.5) + "\"/>";
  }
  return "";
}

bool HasNonIdentityTextTransform(const PsdTextData& text) {
  return std::abs(text.xx - 1.0) > 1e-4 || std::abs(text.xy) > 1e-4 || std::abs(text.yx) > 1e-4 ||
         std::abs(text.yy - 1.0) > 1e-4 || std::abs(text.tx) > 1e-4 || std::abs(text.ty) > 1e-4;
}

std::vector<std::string_view> SplitTextLines(std::string_view remaining) {
  std::vector<std::string_view> lines;
  while (!remaining.empty()) {
    const size_t cr = remaining.find('\r');
    const size_t lf = remaining.find('\n');
    const size_t br = std::min(cr, lf);
    if (br == std::string_view::npos) {
      lines.push_back(remaining);
      break;
    }
    lines.push_back(remaining.substr(0, br));
    const bool isCrLf = br == cr && br + 1 < remaining.size() && remaining[br + 1] == '\n';
    remaining.remove_prefix(br + (isCrLf ? 2 : 1));
  }
  return lines;
}

void AppendStrokeCapAndJoin(const PsdVectorStroke& stroke, std::string* attrs) {
  if (stroke.lineCap == PsdVectorStroke::LineCap::Round) {
    attrs->append(" stroke-linecap=\"round\"");
  } else if (stroke.lineCap == PsdVectorStroke::LineCap::Square) {
    attrs->append(" stroke-linecap=\"square\"");
  }
  if (stroke.lineJoin == PsdVectorStroke::LineJoin::Round) {
    attrs->append(" stroke-linejoin=\"round\"");
  } else if (stroke.lineJoin == PsdVectorStroke::LineJoin::Bevel) {
    attrs->append(" stroke-linejoin=\"bevel\"");
  } else if (stroke.miterLimit != 4.0) {
    attrs->append(" stroke-miterlimit=\"" + FormatDouble(stroke.miterLimit) + "\"");
  }
}

void AppendStrokeDash(const PsdVectorStroke& stroke, std::string* attrs) {
  if (stroke.dashArray.empty()) {
    return;
  }
  attrs->append(" stroke-dasharray=\"");
  for (size_t i = 0; i < stroke.dashArray.size(); ++i) {
    if (i > 0) {
      attrs->push_back(' ');
    }
    attrs->append(FormatDouble(stroke.dashArray[i]));
  }
  attrs->push_back('"');
  if (std::abs(stroke.dashOffset) > 1e-6) {
    attrs->append(" stroke-dashoffset=\"" + FormatDouble(stroke.dashOffset) + "\"");
  }
}

struct LayerBounds {
  double left = 0.0;
  double top = 0.0;
  double right = 0.0;
  double bottom = 0.0;
};

LayerBounds ComputePathBounds(const PsdPath& path, uint32_t docWidth, uint32_t docHeight) {
  double minX = std::numeric_limits<double>::infinity();
  double minY = std::numeric_limits<double>::infinity();
  double maxX = -std::numeric_limits<double>::infinity();
  double maxY = -std::numeric_limits<double>::infinity();
  for (const PsdSubpath& sp : path.subpaths) {
    for (const PsdPathKnot& knot : sp.knots) {
      minX = std::min({minX, knot.anchorX, knot.precedingX, knot.leavingX});
      minY = std::min({minY, knot.anchorY, knot.precedingY, knot.leavingY});
      maxX = std::max({maxX, knot.anchorX, knot.precedingX, knot.leavingX});
      maxY = std::max({maxY, knot.anchorY, knot.precedingY, knot.leavingY});
    }
  }
  if (!std::isfinite(minX) || !std::isfinite(minY) || maxX <= minX || maxY <= minY) {
    return LayerBounds{0.0, 0.0, static_cast<double>(docWidth), static_cast<double>(docHeight)};
  }
  return LayerBounds{minX * docWidth, minY * docHeight, maxX * docWidth, maxY * docHeight};
}

bool CanUseOriginShape(const PsdLayer& layer) {
  const bool maskDisabled = layer.vectorMask && layer.vectorMask->disabled;
  const bool maskInverted = layer.vectorMask && !maskDisabled && layer.vectorMask->invert;
  return !maskDisabled && !maskInverted && layer.originShape && !layer.originShape->invalidated;
}

LayerBounds ComputeLayerBounds(const PsdLayer& layer, uint32_t docWidth, uint32_t docHeight) {
  if (CanUseOriginShape(layer) && layer.originShape->right > layer.originShape->left &&
      layer.originShape->bottom > layer.originShape->top) {
    return LayerBounds{layer.originShape->left, layer.originShape->top, layer.originShape->right,
                       layer.originShape->bottom};
  }
  if (layer.vectorMask && !layer.vectorMask->disabled) {
    return ComputePathBounds(*layer.vectorMask, docWidth, docHeight);
  }
  return LayerBounds{0.0, 0.0, static_cast<double>(docWidth), static_cast<double>(docHeight)};
}

bool HasBooleanSubpathOps(const PsdPath& path) {
  if (path.subpaths.empty()) {
    return false;
  }
  if (path.subpaths[0].operation == PsdPathOperation::Subtract) {
    return true;
  }
  for (size_t i = 1; i < path.subpaths.size(); ++i) {
    const PsdPathOperation op = path.subpaths[i].operation;
    if (op != PsdPathOperation::Exclude && op != PsdPathOperation::Merge) {
      return true;
    }
  }
  return false;
}

std::string FormatGradientHeader(std::string_view id, const PsdGradient& grad,
                                 const LayerBounds& bounds, uint32_t docWidth, uint32_t docHeight) {
  const double scale = grad.scalePercent / 100.0;
  const double ox = grad.offsetXPercent / 100.0;
  const double oy = grad.offsetYPercent / 100.0;
  const bool useLayer =
      grad.alignWithLayer && bounds.right > bounds.left && bounds.bottom > bounds.top;
  const double originX = useLayer ? bounds.left : 0.0;
  const double originY = useLayer ? bounds.top : 0.0;
  const double unitW = useLayer ? (bounds.right - bounds.left) : static_cast<double>(docWidth);
  const double unitH = useLayer ? (bounds.bottom - bounds.top) : static_cast<double>(docHeight);
  const double cx = originX + (0.5 + ox) * unitW;
  const double cy = originY + (0.5 + oy) * unitH;

  if (grad.type == PsdGradient::Type::Radial) {
    const double r = std::max(0.001, 0.5 * std::max(unitW, unitH) * scale);
    return "    <radialGradient id=\"" + std::string(id) +
           "\" gradientUnits=\"userSpaceOnUse\" cx=\"" + FormatDouble(cx) + "\" cy=\"" +
           FormatDouble(cy) + "\" r=\"" + FormatDouble(r) + "\">\n";
  }
  // SPEC: Photoshop gradient 0 deg points right and +90 deg points up (invert sin for SVG Y-down).
  const double rad = grad.angleDegrees * kPi / 180.0;
  const double cosA = std::cos(rad);
  const double sinA = std::sin(rad);
  const double halfSpan = 0.5 * scale * (unitW * std::abs(cosA) + unitH * std::abs(sinA));
  const double dx = halfSpan * cosA;
  const double dy = -halfSpan * sinA;
  return "    <linearGradient id=\"" + std::string(id) +
         "\" gradientUnits=\"userSpaceOnUse\" x1=\"" + FormatDouble(cx - dx) + "\" y1=\"" +
         FormatDouble(cy - dy) + "\" x2=\"" + FormatDouble(cx + dx) + "\" y2=\"" +
         FormatDouble(cy + dy) + "\">\n";
}

struct CommonAttrsOptions {
  bool includeFillOpacity = false;
  bool isGroup = false;
  bool omitOpacity = false;
  bool omitBlend = false;
  double opacityScale = 1.0;
};

class SvgBuilder {
public:
  SvgBuilder(const PsdDocument& doc, const PsdImportOptions& options)
      : doc_(doc), options_(options), warnings_(doc.warnings) {
    // INVARIANT: Reserve fixed document IDs so user layers cannot create duplicate XML IDs.
    usedIds_.insert("background");
    usedIds_.insert("psd-paths");
  }

  Expected<PsdImportResult, PsdImportError> build() {
    auto rootChildren = BuildLayerTree();
    if (!rootChildren) {
      return Unexpected(std::move(rootChildren).error());
    }
    if (!emitRootContent(*rootChildren) || outputExceeded_) {
      return Unexpected(outputTooLargeError());
    }
    if (!emitGlobalPaths()) {
      return Unexpected(outputTooLargeError());
    }
    return assembleSvg();
  }

  /// Returns whether the SVG lacks a visible layer, or a part of one, that calls for the flat
  /// picture.
  [[nodiscard]] bool isMissingVisibleLayer() const { return isMissingVisibleLayer_; }

private:
  struct LayerNode {
    const PsdLayer* layer = nullptr;
    std::vector<LayerNode> children;
    bool isGroup = false;
  };

  bool emitRootContent(const std::vector<LayerNode>& rootChildren) {
    if (doc_.layers.empty() && doc_.mergedImage.has_value()) {
      const auto dataUri = getOrEncodePngDataUri(&*doc_.mergedImage);
      if (!dataUri) {
        return true;
      }
      const PsdRasterImage& merged = *doc_.mergedImage;
      return append("  <image id=\"background\" x=\"0\" y=\"0\" width=\"" +
                    std::to_string(merged.width) + "\" height=\"" + std::to_string(merged.height) +
                    "\" href=\"" + *dataUri + "\"/>\n");
    }
    return emitChildrenWithClipping(rootChildren, 1);
  }

  bool emitGlobalPaths() {
    if (!options_.importGlobalPathsAsHidden || doc_.pathResources.empty()) {
      return true;
    }
    if (!append("  <g id=\"psd-paths\" display=\"none\">\n")) {
      return false;
    }
    for (const PsdPathResource& res : doc_.pathResources) {
      const std::string d = PsdPathToSvgD(res.path, doc_.width, doc_.height);
      if (d.empty()) {
        continue;
      }
      const std::string id = makeUniqueId(res.name.empty() ? "path" : res.name);
      if (!append("    <path id=\"" + id + "\" data-name=\"" +
                  EscapeAttr(res.name, &warnings_, options_.limits) + "\" d=\"" + d +
                  "\" fill=\"none\" stroke=\"none\"/>\n")) {
        return false;
      }
    }
    return append("  </g>\n");
  }

  Expected<PsdImportResult, PsdImportError> assembleSvg() {
    uint64_t estimated = 0;
    if (!CheckedAdd(defs_.size(), body_.size(), &estimated) ||
        !CheckedAdd(estimated, 256, &estimated) || estimated > options_.limits.maxOutputSvgBytes) {
      return Unexpected(outputTooLargeError());
    }
    std::string svg;
    svg.reserve(static_cast<size_t>(estimated));
    svg.append("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"");
    svg.append(std::to_string(doc_.width));
    svg.append("\" height=\"");
    svg.append(std::to_string(doc_.height));
    svg.append("\" viewBox=\"0 0 ");
    svg.append(std::to_string(doc_.width));
    svg.push_back(' ');
    svg.append(std::to_string(doc_.height));
    svg.append("\">\n");
    if (!defs_.empty()) {
      svg.append("  <defs>\n");
      svg.append(defs_);
      svg.append("  </defs>\n");
    }
    svg.append(body_);
    svg.append("</svg>\n");
    if (svg.size() > options_.limits.maxOutputSvgBytes) {
      return Unexpected(outputTooLargeError());
    }
    return PsdImportResult{std::move(svg), doc_.width, doc_.height, std::move(warnings_)};
  }

  PsdImportError outputTooLargeError() const {
    return PsdImportError{PsdImportErrorCode::OutputTooLarge, 0,
                          "The SVG of this file would be larger than the limit of " +
                              std::to_string(options_.limits.maxOutputSvgBytes / 1024) +
                              " KiB. Make the picture smaller"};
  }

  bool appendTo(std::string* target, std::string_view chunk) {
    if (chunk.size() > options_.limits.maxOutputSvgBytes ||
        body_.size() + defs_.size() > options_.limits.maxOutputSvgBytes - chunk.size()) {
      outputExceeded_ = true;
      return false;
    }
    target->append(chunk);
    return true;
  }

  bool append(std::string_view chunk) { return appendTo(&body_, chunk); }
  bool appendDef(std::string_view chunk) { return appendTo(&defs_, chunk); }

  std::string makeUniqueId(std::string_view rawName) {
    const std::string base = SanitizeIdStem(rawName);
    if (usedIds_.insert(base).second) {
      return base;
    }
    for (size_t suffix = 2;; ++suffix) {
      std::string candidate = base + "-" + std::to_string(suffix);
      if (usedIds_.insert(candidate).second) {
        return candidate;
      }
    }
  }

  std::string nextDefId(std::string_view prefix) {
    return makeUniqueId(std::string(prefix) + "-" + std::to_string(++defCounter_));
  }

  bool closeDividerOnStack(const PsdLayer& layer, std::vector<std::vector<LayerNode>>* stack) {
    if (stack->size() <= 1) {
      AddWarning(&warnings_, options_.limits, "unmatched_group_divider",
                 "Ignored unmatched group header divider \"" + layer.name + "\"");
      return true;
    }
    LayerNode group;
    group.layer = &layer;
    group.children = std::move(stack->back());
    group.isGroup = true;
    stack->pop_back();
    stack->back().push_back(std::move(group));
    return true;
  }

  Expected<void, PsdImportError> pushLayerOnStack(const PsdLayer& layer,
                                                  std::vector<std::vector<LayerNode>>* stack) {
    if (IsBoundingDivider(layer)) {
      if (stack->size() - 1 >= options_.limits.maxGroupDepth) {
        return Unexpected(PsdImportError{PsdImportErrorCode::LimitExceeded, 0,
                                         "Layer group nesting depth exceeds limit"});
      }
      stack->emplace_back();
      return {};
    }
    if (IsFolderDivider(layer)) {
      closeDividerOnStack(layer, stack);
      return {};
    }
    stack->back().push_back(LayerNode{.layer = &layer});
    return {};
  }

  Expected<std::vector<LayerNode>, PsdImportError> BuildLayerTree() {
    std::vector<std::vector<LayerNode>> stack;
    stack.emplace_back();
    for (const PsdLayer& layer : doc_.layers) {
      if (auto status = pushLayerOnStack(layer, &stack); !status) {
        return Unexpected(std::move(status).error());
      }
    }
    while (stack.size() > 1) {
      AddWarning(&warnings_, options_.limits, "unclosed_group_divider",
                 "Closed unmatched group bounding divider at end of layer list");
      auto children = std::move(stack.back());
      stack.pop_back();
      for (auto& child : children) {
        stack.back().push_back(std::move(child));
      }
    }
    return (doc_.layers.empty() && doc_.mergedImage.has_value()) ? std::vector<LayerNode>{}
                                                                 : std::move(stack.back());
  }

  void warnIfUnsupportedBlendMode(const PsdLayer& layer) {
    bool blendSupported = true;
    (void)MapBlendModeToCss(layer.blendMode, &blendSupported);
    if (!blendSupported) {
      AddWarning(&warnings_, options_.limits, "unsupported_blend_mode",
                 "Unsupported blend mode \"" + layer.blendMode.str() + "\" on layer \"" +
                     layer.name + "\" rendered as normal");
    }
  }

  void appendBlendAndIsolationStyle(const PsdLayer& layer, bool isGroup, bool omitBlend,
                                    std::string* attrs) {
    if (!omitBlend) {
      bool blendSupported = true;
      const auto cssBlend = MapBlendModeToCss(layer.blendMode, &blendSupported);
      if (cssBlend) {
        attrs->append(" style=\"mix-blend-mode: ");
        attrs->append(*cssBlend);
        attrs->push_back('"');
        return;
      }
      if (!blendSupported) {
        AddWarning(&warnings_, options_.limits, "unsupported_blend_mode",
                   "Unsupported blend mode \"" + layer.blendMode.str() + "\" on layer \"" +
                       layer.name + "\" rendered as normal");
        return;
      }
    }
    if (isGroup && layer.blendMode == "norm") {
      // SPEC: Normal Photoshop groups isolate child blend modes; pass-through groups do not.
      attrs->append(" style=\"isolation: isolate\"");
    }
  }

  void appendCommonAttrs(const PsdLayer& layer, const CommonAttrsOptions& opts,
                         std::string* attrs) {
    attrs->append(" id=\"");
    attrs->append(makeUniqueId(layer.name));
    attrs->push_back('"');
    if (!layer.name.empty()) {
      attrs->append(" data-name=\"");
      attrs->append(EscapeAttr(layer.name, &warnings_, options_.limits));
      attrs->push_back('"');
    }
    if (layer.hidden) {
      attrs->append(" display=\"none\"");
    }
    const double effOpacity =
        opts.omitOpacity ? opts.opacityScale
                         : (static_cast<double>(layer.opacity) / 255.0) * opts.opacityScale;
    if (effOpacity < 0.9999) {
      attrs->append(" opacity=\"" + FormatDouble(effOpacity) + "\"");
    }
    if (opts.includeFillOpacity && layer.fillOpacity < 255) {
      attrs->append(" fill-opacity=\"" +
                    FormatDouble(static_cast<double>(layer.fillOpacity) / 255.0) + "\"");
    }
    appendBlendAndIsolationStyle(layer, opts.isGroup, opts.omitBlend, attrs);
  }

  bool hasActiveLayerEffects(const PsdLayer& layer) const {
    return options_.limits.maxFilterPrimitives > 0 && layer.layerEffects &&
           layer.layerEffects->masterEnabled && !layer.layerEffects->effects.empty();
  }

  static bool UsesFullCanvasVectorCoverage(const PsdLayer& layer) {
    if (!layer.vectorMask || layer.vectorMask->disabled) {
      return false;
    }
    return layer.vectorMask->invert ||
           (!layer.vectorMask->subpaths.empty() &&
            layer.vectorMask->subpaths[0].operation == PsdPathOperation::Subtract);
  }

  PsdEffectBounds computeEffectBounds(const PsdLayer& layer) const {
    if (HasEnabledVector(layer)) {
      if (UsesFullCanvasVectorCoverage(layer)) {
        return PsdEffectBounds{0.0, 0.0, static_cast<double>(doc_.width),
                               static_cast<double>(doc_.height)};
      }
      const LayerBounds b = ComputeLayerBounds(layer, doc_.width, doc_.height);
      return PsdEffectBounds{b.left, b.top, b.right, b.bottom};
    }
    if (layer.rasterImage) {
      const PsdRasterImage& img = *layer.rasterImage;
      return PsdEffectBounds{static_cast<double>(img.left), static_cast<double>(img.top),
                             static_cast<double>(img.left) + img.width,
                             static_cast<double>(img.top) + img.height};
    }
    return PsdEffectBounds{0.0, 0.0, static_cast<double>(doc_.width),
                           static_cast<double>(doc_.height)};
  }

  double computeNativeStrokePad(const PsdLayer& layer) const {
    if (!HasEnabledVector(layer) || !layer.vectorStroke || !layer.vectorStroke->strokeEnabled) {
      return 0.0;
    }
    if (layer.vectorMask && !layer.vectorMask->disabled &&
        HasBooleanSubpathOps(*layer.vectorMask)) {
      return 0.0;
    }
    const PsdVectorStroke& stroke = *layer.vectorStroke;
    if (stroke.lineAlignment == PsdVectorStroke::LineAlignment::Inside) {
      return 0.0;
    }
    const double alignFactor =
        stroke.lineAlignment == PsdVectorStroke::LineAlignment::Outside ? 1.0 : 0.5;
    return std::max(0.0, stroke.lineWidth) * alignFactor;
  }

  std::optional<std::string> emitLayerEffectsDef(const PsdLayer& layer) {
    if (opaqueClipBase_ || !hasActiveLayerEffects(layer)) {
      return std::nullopt;
    }
    const std::string filterId = nextDefId("filter");
    const double fillOpacity = static_cast<double>(layer.fillOpacity) / 255.0;
    const std::string def = EmitLayerEffectsFilterDef(
        filterId, *layer.layerEffects, computeEffectBounds(layer), computeNativeStrokePad(layer),
        doc_.width, doc_.height, fillOpacity, options_.limits, &totalRasterBytes_,
        &rasterBudgetExhausted_, &warnings_);
    if (def.empty()) {
      return std::nullopt;
    }
    if (!appendDef(def)) {
      return std::nullopt;
    }
    return filterId;
  }

  std::optional<std::string> emitGradientDef(const PsdGradient& grad, const LayerBounds& bounds) {
    if (grad.stops.empty()) {
      return std::nullopt;
    }
    const std::string id = nextDefId("grad");
    std::string def = FormatGradientHeader(id, grad, bounds, doc_.width, doc_.height);
    for (const PsdGradientStop& stop : grad.stops) {
      def.append("      <stop offset=\"" + FormatDouble(stop.offset) + "\" stop-color=\"" +
                 FormatHexColor(stop.color) + "\"");
      if ((!opaqueClipBase_ || preserveBasePaintAlpha_) && stop.color.a < 255) {
        def.append(" stop-opacity=\"" + FormatDouble(static_cast<double>(stop.color.a) / 255.0) +
                   "\"");
      }
      def.append("/>\n");
    }
    def.append(grad.type == PsdGradient::Type::Radial ? "    </radialGradient>\n"
                                                      : "    </linearGradient>\n");
    return appendDef(def) ? std::make_optional(id) : std::nullopt;
  }

  static bool HasPartialAlpha(std::span<const uint8_t> rgba) {
    for (size_t i = 3; i < rgba.size(); i += 4) {
      if (rgba[i] > 0 && rgba[i] < 255) {
        return true;
      }
    }
    return false;
  }

  static std::vector<uint8_t> MakeOpaqueRgbCopy(const std::vector<uint8_t>& rgba) {
    std::vector<uint8_t> out = rgba;
    for (size_t i = 3; i < out.size(); i += 4) {
      if (out[i] > 0) {
        out[i] = 255;
      }
    }
    return out;
  }

  std::optional<std::string> getOrEncodeOpaquePngDataUri(const PsdRasterImage* image) {
    if (image == nullptr || image->width == 0 || image->height == 0 ||
        !HasPartialAlpha(image->rgba)) {
      return getOrEncodePngDataUri(image);
    }
    if (const auto it = opaquePngUriCache_.find(image); it != opaquePngUriCache_.end()) {
      return it->second;
    }
    if (rasterBudgetExhausted_ || totalRasterBytes_ >= options_.limits.maxTotalRasterEmbedBytes) {
      return getOrEncodePngDataUri(image);
    }
    const size_t remainingBudget = options_.limits.maxTotalRasterEmbedBytes - totalRasterBytes_;
    auto png = EncodeRgba8Png(image->width, image->height, MakeOpaqueRgbCopy(image->rgba),
                              remainingBudget);
    if (!png) {
      if (png.error().code == PsdImportErrorCode::LimitExceeded) {
        rasterBudgetExhausted_ = true;
      }
      AddWarning(&warnings_, options_.limits, "raster_encode_skipped", png.error().message);
      return getOrEncodePngDataUri(image);
    }
    totalRasterBytes_ += png->size();
    std::string uri = "data:image/png;base64," + EncodeBase64Data(*png);
    return opaquePngUriCache_.emplace(image, std::move(uri)).first->second;
  }

  std::optional<std::string> getOrEncodePngDataUri(const PsdRasterImage* image) {
    if (image == nullptr || image->width == 0 || image->height == 0) {
      return std::nullopt;
    }
    if (const auto it = pngUriCache_.find(image); it != pngUriCache_.end()) {
      return it->second;
    }
    if (rasterBudgetExhausted_ || totalRasterBytes_ >= options_.limits.maxTotalRasterEmbedBytes) {
      if (!rasterBudgetExhausted_) {
        AddWarning(&warnings_, options_.limits, "raster_budget_exceeded",
                   "Skipped raster image because total embedded raster budget was reached");
        rasterBudgetExhausted_ = true;
      }
      noteMissingLayer();
      return std::nullopt;
    }
    const size_t remainingBudget = options_.limits.maxTotalRasterEmbedBytes - totalRasterBytes_;
    auto png = EncodeRgba8Png(image->width, image->height, image->rgba, remainingBudget);
    if (!png) {
      if (png.error().code == PsdImportErrorCode::LimitExceeded) {
        rasterBudgetExhausted_ = true;
      }
      AddWarning(&warnings_, options_.limits, "raster_encode_skipped", png.error().message);
      noteMissingLayer();
      return std::nullopt;
    }
    totalRasterBytes_ += png->size();
    std::string uri = "data:image/png;base64," + EncodeBase64Data(*png);
    return pngUriCache_.emplace(image, std::move(uri)).first->second;
  }

  std::string buildVectorPathElement(const PsdLayer& layer, std::string_view attrs,
                                     bool forClipPath) {
    if (!layer.vectorMask || layer.vectorMask->disabled) {
      return "";
    }
    const std::string d = PsdPathToSvgD(*layer.vectorMask, doc_.width, doc_.height);
    if (d.empty()) {
      if (layer.vectorMask->initialFillAll != layer.vectorMask->invert) {
        return "<rect" + std::string(attrs) + " x=\"0\" y=\"0\" width=\"" +
               std::to_string(doc_.width) + "\" height=\"" + std::to_string(doc_.height) + "\"/>";
      }
      return "";
    }
    std::string fullD = d;
    if (layer.vectorMask->invert) {
      if (!forClipPath) {
        AddWarning(&warnings_, options_.limits, "inverted_vector_mask",
                   "Inverted vector mask on layer \"" + layer.name + "\" emitted with evenodd");
      }
      fullD =
          "M0 0 H" + std::to_string(doc_.width) + " V" + std::to_string(doc_.height) + " H0 Z " + d;
    }
    // SPEC: Photoshop paths always use even-odd fill semantics for nested subpaths.
    const std::string_view ruleAttr =
        forClipPath ? " clip-rule=\"evenodd\"" : " fill-rule=\"evenodd\"";
    return "<path" + std::string(attrs) + " d=\"" + fullD + "\"" + std::string(ruleAttr) + "/>";
  }

  std::string buildGeometryElement(const PsdLayer& layer, std::string_view attrs,
                                   bool forClipPath) {
    if (CanUseOriginShape(layer)) {
      std::string prim = FormatOriginShapeElement(*layer.originShape, attrs);
      if (!prim.empty()) {
        return prim;
      }
    }
    return buildVectorPathElement(layer, attrs, forClipPath);
  }

  std::optional<std::string> emitUserMaskDef(const PsdLayer& layer) {
    if (!layer.userMask) {
      return std::nullopt;
    }
    const PsdUserMask& mask = *layer.userMask;
    const std::string bgHex =
        FormatHexColor(PsdRgba8{mask.defaultColor, mask.defaultColor, mask.defaultColor, 255});
    std::string inner = "      <rect x=\"0\" y=\"0\" width=\"" + std::to_string(doc_.width) +
                        "\" height=\"" + std::to_string(doc_.height) + "\" fill=\"" + bgHex +
                        "\"/>\n";
    if (mask.image.width > 0 && mask.image.height > 0) {
      const auto dataUri = getOrEncodePngDataUri(&mask.image);
      if (outputExceeded_) {
        return std::nullopt;
      }
      if (dataUri) {
        inner.append("      <image x=\"" + std::to_string(mask.image.left) + "\" y=\"" +
                     std::to_string(mask.image.top) + "\" width=\"" +
                     std::to_string(mask.image.width) + "\" height=\"" +
                     std::to_string(mask.image.height) + "\" href=\"" + *dataUri + "\"/>\n");
      }
    }
    const std::string maskId = nextDefId("umask");
    return appendDef("    <mask id=\"" + maskId +
                     "\" maskUnits=\"userSpaceOnUse\" x=\"0\" y=\"0\" width=\"" +
                     std::to_string(doc_.width) + "\" height=\"" + std::to_string(doc_.height) +
                     "\">\n" + inner + "    </mask>\n")
               ? std::make_optional(maskId)
               : std::nullopt;
  }

  bool appendUserMaskAttr(const PsdLayer& layer, std::string* attrs) {
    const auto maskId = emitUserMaskDef(layer);
    if (outputExceeded_) {
      return false;
    }
    if (maskId) {
      attrs->append(" mask=\"url(#" + *maskId + ")\"");
    }
    return true;
  }

  bool appendMaskAndFilterAttrs(const PsdLayer& layer, std::string* attrs) {
    return appendUserMaskAttr(layer, attrs) && appendOptionalFilterAttr(layer, attrs);
  }

  std::string wrapFullMask(std::string_view maskId, std::string_view inner) const {
    return "    <mask id=\"" + std::string(maskId) +
           "\" maskUnits=\"userSpaceOnUse\" x=\"0\" y=\"0\" width=\"" + std::to_string(doc_.width) +
           "\" height=\"" + std::to_string(doc_.height) + "\">\n" + std::string(inner) +
           "    </mask>\n";
  }

  std::string fullCanvasRect(std::string_view fillHex, std::string_view maskId = {}) const {
    const std::string maskAttr =
        maskId.empty() ? "" : " mask=\"url(#" + std::string(maskId) + ")\"";
    return "      <rect x=\"0\" y=\"0\" width=\"" + std::to_string(doc_.width) + "\" height=\"" +
           std::to_string(doc_.height) + "\" fill=\"" + std::string(fillHex) + "\"" + maskAttr +
           "/>\n";
  }

  bool applyBooleanIntersect(std::string_view d, std::string* content) {
    const std::string clipId = nextDefId("isect");
    if (!appendDef("    <clipPath id=\"" + clipId + "\">\n      <path d=\"" + std::string(d) +
                   "\" clip-rule=\"evenodd\"/>\n    </clipPath>\n")) {
      return false;
    }
    *content = fullCanvasRect("#000000") + "      <g clip-path=\"url(#" + clipId + ")\">\n" +
               *content + "      </g>\n";
    return true;
  }

  bool applyBooleanExclude(std::string_view d, std::string* content) {
    const std::string prevId = nextDefId("xprev");
    const std::string notBId = nextDefId("xnotb");
    const std::string notPId = nextDefId("xnotp");
    const std::string pathBlack =
        "      <path d=\"" + std::string(d) + "\" fill=\"#000000\" fill-rule=\"evenodd\"/>\n";
    if (!appendDef(wrapFullMask(prevId, *content)) ||
        !appendDef(wrapFullMask(notBId, fullCanvasRect("#ffffff") + pathBlack)) ||
        !appendDef(
            wrapFullMask(notPId, fullCanvasRect("#ffffff") + fullCanvasRect("#000000", prevId)))) {
      return false;
    }
    *content = fullCanvasRect("#000000") + "      <g mask=\"url(#" + notBId + ")\">\n" +
               fullCanvasRect("#ffffff", prevId) + "      </g>\n      <path d=\"" + std::string(d) +
               "\" fill=\"#ffffff\" fill-rule=\"evenodd\" mask=\"url(#" + notPId + ")\"/>\n";
    return true;
  }

  bool applyBooleanComponent(const std::string& d, PsdPathOperation op, bool isFirst,
                             std::string* content) {
    if (d.empty()) {
      return true;
    }
    if (isFirst || op == PsdPathOperation::Combine) {
      content->append("      <path d=\"" + d + "\" fill=\"#ffffff\" fill-rule=\"evenodd\"/>\n");
      return true;
    }
    if (op == PsdPathOperation::Subtract) {
      content->append("      <path d=\"" + d + "\" fill=\"#000000\" fill-rule=\"evenodd\"/>\n");
      return true;
    }
    if (op == PsdPathOperation::Intersect) {
      return applyBooleanIntersect(d, content);
    }
    return applyBooleanExclude(d, content);
  }

  std::string collectComponentPathD(const PsdPath& path, size_t start, size_t* outNext) const {
    std::string combined = PsdSubpathToSvgD(path.subpaths[start], doc_.width, doc_.height);
    size_t j = start + 1;
    while (j < path.subpaths.size() && path.subpaths[j].operation == PsdPathOperation::Merge) {
      const std::string cont = PsdSubpathToSvgD(path.subpaths[j], doc_.width, doc_.height);
      if (!cont.empty()) {
        if (!combined.empty()) {
          combined.push_back(' ');
        }
        combined.append(cont);
      }
      ++j;
    }
    *outNext = j;
    return combined;
  }

  std::optional<std::string> emitBooleanMaskDef(const PsdPath& path) {
    constexpr size_t kMaxBooleanOps = 32;
    const bool startsWithSubtract =
        !path.subpaths.empty() && path.subpaths[0].operation == PsdPathOperation::Subtract;
    std::string content = fullCanvasRect(startsWithSubtract ? "#ffffff" : "#000000");
    size_t opCount = 0;
    size_t i = 0;
    while (i < path.subpaths.size()) {
      if (opCount >= kMaxBooleanOps) {
        AddWarning(&warnings_, options_.limits, "boolean_mask_depth_limit",
                   "Truncated vector Boolean subpath composition at safety limit");
        break;
      }
      const PsdPathOperation op = path.subpaths[i].operation;
      const bool isFirst = (i == 0 && !startsWithSubtract);
      size_t next = i + 1;
      const std::string d = collectComponentPathD(path, i, &next);
      ++opCount;
      if (!applyBooleanComponent(d, op, isFirst, &content)) {
        return std::nullopt;
      }
      i = next;
    }
    if (path.invert) {
      const std::string rawId = nextDefId("boolraw");
      if (!appendDef(wrapFullMask(rawId, content))) {
        return std::nullopt;
      }
      content = fullCanvasRect("#ffffff") + fullCanvasRect("#000000", rawId);
    }
    const std::string maskId = nextDefId("bool");
    return appendDef(wrapFullMask(maskId, content)) ? std::make_optional(maskId) : std::nullopt;
  }

  std::optional<std::string> emitRasterBaseMask(const PsdLayer& baseLayer, bool hasVector,
                                                bool* outIsAlphaMask) {
    const auto dataUri = getOrEncodePngDataUri(&*baseLayer.rasterImage);
    if (!dataUri) {
      return std::nullopt;
    }
    std::string maskAttr;
    if (hasVector) {
      const auto vmask = emitVectorMaskRef(baseLayer);
      if (outputExceeded_) {
        return std::nullopt;
      }
      if (vmask) {
        maskAttr = vmask->isMask ? " mask=\"url(#" + vmask->id + ")\""
                                 : " clip-path=\"url(#" + vmask->id + ")\"";
      }
    }
    if (baseLayer.fillOpacity < 255 && !hasActiveLayerEffects(baseLayer)) {
      maskAttr.append(" opacity=\"" +
                      FormatDouble(static_cast<double>(baseLayer.fillOpacity) / 255.0) + "\"");
    }
    const std::string maskId = nextDefId("mask");
    *outIsAlphaMask = true;
    const PsdRasterImage& img = *baseLayer.rasterImage;
    return appendDef(
               "    <mask id=\"" + maskId +
               "\" mask-type=\"alpha\" maskUnits=\"userSpaceOnUse\" x=\"0\" y=\"0\" width=\"" +
               std::to_string(doc_.width) + "\" height=\"" + std::to_string(doc_.height) +
               "\">\n      <image" + maskAttr + " x=\"" + std::to_string(img.left) + "\" y=\"" +
               std::to_string(img.top) + "\" width=\"" + std::to_string(img.width) +
               "\" height=\"" + std::to_string(img.height) + "\" href=\"" + *dataUri +
               "\"/>\n    </mask>\n")
               ? std::make_optional(maskId)
               : std::nullopt;
  }

  static bool HasCustomClippingAlpha(const PsdLayer& layer) {
    const bool strokeOrNoFill = layer.vectorStroke && (layer.vectorStroke->strokeEnabled ||
                                                       !layer.vectorStroke->fillEnabled);
    return layer.userMask.has_value() || layer.fillOpacity < 255 ||
           layer.gradientFill.has_value() ||
           (layer.solidColorFill && layer.solidColorFill->a < 255) || strokeOrNoFill;
  }

  std::optional<std::string> buildAlignedShapeBaseMaskBody(const PsdLayer& baseLayer,
                                                           const LayerBounds& bounds,
                                                           const std::string& groupAttrs) {
    const bool inside =
        baseLayer.vectorStroke->lineAlignment == PsdVectorStroke::LineAlignment::Inside;
    const auto clipOrMaskId =
        inside ? emitInsideStrokeClip(baseLayer) : emitOutsideStrokeCutout(baseLayer);
    if (outputExceeded_ || !clipOrMaskId) {
      return std::nullopt;
    }
    std::string fillAttrs;
    if (!emitFillPaintAttribute(baseLayer, bounds, &fillAttrs)) {
      return std::nullopt;
    }
    std::string strokeAttrs = inside ? " fill=\"none\" clip-path=\"url(#" + *clipOrMaskId + ")\""
                                     : " fill=\"none\" mask=\"url(#" + *clipOrMaskId + ")\"";
    if (!emitStrokePaintAttributes(*baseLayer.vectorStroke, bounds, &strokeAttrs,
                                   /*widthScale=*/2.0)) {
      return std::nullopt;
    }
    const std::string fillEl = buildGeometryElement(baseLayer, fillAttrs, /*forClipPath=*/false);
    const std::string strokeEl =
        buildGeometryElement(baseLayer, strokeAttrs, /*forClipPath=*/false);
    const std::string first = inside ? fillEl : strokeEl;
    const std::string second = inside ? strokeEl : fillEl;
    return "<g" + groupAttrs + ">\n        " + first + "\n        " + second + "\n      </g>";
  }

  static bool GradientHasTranslucentStop(const std::optional<PsdGradient>& grad) {
    return grad && std::any_of(grad->stops.begin(), grad->stops.end(),
                               [](const PsdGradientStop& stop) { return stop.color.a < 255; });
  }

  bool isNonBooleanShapeWithStroke(const PsdLayer& layer) const {
    if (layer.rasterImage || (layer.textData && options_.importTextLayers)) {
      return false;
    }
    if (!HasEnabledVector(layer) && !HasShapeStyle(layer)) {
      return false;
    }
    if (layer.vectorMask && !layer.vectorMask->disabled &&
        HasBooleanSubpathOps(*layer.vectorMask)) {
      return false;
    }
    return layer.vectorStroke && layer.vectorStroke->strokeEnabled;
  }

  bool hasOverlappingTranslucentShapePaint(const PsdLayer& layer) const {
    if (!isNonBooleanShapeWithStroke(layer)) {
      return false;
    }
    const bool hasFill =
        layer.vectorStroke->fillEnabled && (layer.solidColorFill || layer.gradientFill);
    if (!hasFill) {
      return false;
    }
    return layer.vectorStroke->opacity < 1.0 ||
           GradientHasTranslucentStop(layer.vectorStroke->gradient) ||
           GradientHasTranslucentStop(layer.gradientFill);
  }

  std::optional<std::string> emitClipCoverageNormalizeFilterDef() {
    const std::string filterId = nextDefId("clipnorm");
    const std::string def = "    <filter id=\"" + filterId +
                            "\" filterUnits=\"userSpaceOnUse\" x=\"0\" y=\"0\" width=\"" +
                            std::to_string(doc_.width) + "\" height=\"" +
                            std::to_string(doc_.height) +
                            "\" color-interpolation-filters=\"sRGB\">\n"
                            "      <feComponentTransfer>\n"
                            "        <feFuncA type=\"linear\" slope=\"255\" intercept=\"0\"/>\n"
                            "      </feComponentTransfer>\n"
                            "    </filter>\n";
    return appendDef(def) ? std::make_optional(filterId) : std::nullopt;
  }

  std::optional<std::string> buildBooleanShapeBaseMaskBody(const PsdLayer& baseLayer,
                                                           const LayerBounds& bounds,
                                                           const std::string& groupAttrs) {
    const auto boolMaskId = emitBooleanMaskDef(*baseLayer.vectorMask);
    if (outputExceeded_ || !boolMaskId) {
      return std::nullopt;
    }
    std::string fillAttrs;
    if (!emitFillPaintAttribute(baseLayer, bounds, &fillAttrs)) {
      return std::nullopt;
    }
    return "<g" + groupAttrs + "><rect" + fillAttrs + " mask=\"url(#" + *boolMaskId +
           ")\" x=\"0\" y=\"0\" width=\"" + std::to_string(doc_.width) + "\" height=\"" +
           std::to_string(doc_.height) + "\"/></g>";
  }

  std::optional<std::string> buildPaintedShapeBaseMaskBody(const PsdLayer& baseLayer,
                                                           const LayerBounds& bounds,
                                                           std::string* attrs) {
    if (baseLayer.vectorMask && !baseLayer.vectorMask->disabled &&
        HasBooleanSubpathOps(*baseLayer.vectorMask)) {
      return buildBooleanShapeBaseMaskBody(baseLayer, bounds, *attrs);
    }
    if (UsesAlignedVectorStroke(baseLayer, HasEnabledVector(baseLayer))) {
      return buildAlignedShapeBaseMaskBody(baseLayer, bounds, *attrs);
    }
    if (!emitPaintAttributes(baseLayer, bounds, attrs)) {
      return std::nullopt;
    }
    return HasEnabledVector(baseLayer)
               ? buildGeometryElement(baseLayer, *attrs, /*forClipPath=*/false)
               : "<rect" + *attrs + " x=\"0\" y=\"0\" width=\"" + std::to_string(doc_.width) +
                     "\" height=\"" + std::to_string(doc_.height) + "\"/>";
  }

  std::optional<std::string> emitPaintedShapeBaseMask(const PsdLayer& baseLayer,
                                                      bool* outIsAlphaMask) {
    const LayerBounds bounds = ComputeLayerBounds(baseLayer, doc_.width, doc_.height);
    std::string attrs;
    if (baseLayer.fillOpacity < 255 && !hasActiveLayerEffects(baseLayer)) {
      attrs.append(" opacity=\"" +
                   FormatDouble(static_cast<double>(baseLayer.fillOpacity) / 255.0) + "\"");
    }
    if (!appendUserMaskAttr(baseLayer, &attrs)) {
      return std::nullopt;
    }
    const auto painted = buildPaintedShapeBaseMaskBody(baseLayer, bounds, &attrs);
    if (!painted || painted->empty()) {
      return std::nullopt;
    }
    const std::string maskId = nextDefId("mask");
    *outIsAlphaMask = true;
    return appendDef(
               "    <mask id=\"" + maskId +
               "\" mask-type=\"alpha\" maskUnits=\"userSpaceOnUse\" x=\"0\" y=\"0\" width=\"" +
               std::to_string(doc_.width) + "\" height=\"" + std::to_string(doc_.height) +
               "\">\n      " + *painted + "\n    </mask>\n")
               ? std::make_optional(maskId)
               : std::nullopt;
  }

  std::optional<std::string> emitShapeBaseClipOrMask(const PsdLayer& baseLayer,
                                                     bool* outIsAlphaMask) {
    if (HasCustomClippingAlpha(baseLayer)) {
      return emitPaintedShapeBaseMask(baseLayer, outIsAlphaMask);
    }
    if (baseLayer.vectorMask && !baseLayer.vectorMask->disabled &&
        HasBooleanSubpathOps(*baseLayer.vectorMask)) {
      *outIsAlphaMask = true;
      return emitBooleanMaskDef(*baseLayer.vectorMask);
    }
    std::string geom = HasEnabledVector(baseLayer)
                           ? buildGeometryElement(baseLayer, "", /*forClipPath=*/true)
                           : "<rect x=\"0\" y=\"0\" width=\"" + std::to_string(doc_.width) +
                                 "\" height=\"" + std::to_string(doc_.height) + "\"/>";
    if (geom.empty()) {
      if (baseLayer.vectorMask && !baseLayer.vectorMask->disabled) {
        geom = "<rect x=\"0\" y=\"0\" width=\"0\" height=\"0\"/>";
      } else {
        return std::nullopt;
      }
    }
    const std::string clipId = nextDefId("clip");
    return appendDef("    <clipPath id=\"" + clipId + "\">\n      " + geom + "\n    </clipPath>\n")
               ? std::make_optional(clipId)
               : std::nullopt;
  }

  std::string formatTextElement(const PsdTextData& text, double fontSizePx,
                                std::string_view attrs) {
    const std::vector<std::string_view> lines = SplitTextLines(text.text);
    if (lines.size() <= 1) {
      const std::string_view single = lines.empty() ? std::string_view{} : lines.front();
      return "<text" + std::string(attrs) + ">" +
             EscapeText(single, text.hadInvalidChars, &warnings_, options_.limits) + "</text>";
    }
    std::string out = "<text" + std::string(attrs) + ">";
    size_t pendingLines = 0;
    for (const std::string_view line : lines) {
      if (line.empty()) {
        ++pendingLines;
        continue;
      }
      const std::string dy = FormatDouble(static_cast<double>(pendingLines) * fontSizePx * 1.2);
      out.append("<tspan x=\"0\" dy=\"" + dy + "\">" +
                 EscapeText(line, text.hadInvalidChars, &warnings_, options_.limits) + "</tspan>");
      pendingLines = 1;
    }
    out.append("</text>");
    return out;
  }

  std::optional<std::string> emitTextBaseAlphaMask(const PsdLayer& baseLayer,
                                                   bool* outIsAlphaMask) {
    const PsdTextData& text = *baseLayer.textData;
    std::string attrs;
    double fontSizePx = 16.0;
    appendTextGeometryAttrs(baseLayer, text, /*forAlphaMask=*/true, &fontSizePx, &attrs);
    std::string inner = formatTextElement(text, fontSizePx, attrs);
    const bool useBool = baseLayer.vectorMask && !baseLayer.vectorMask->disabled &&
                         HasBooleanSubpathOps(*baseLayer.vectorMask);
    const auto vmaskId =
        useBool ? emitBooleanMaskDef(*baseLayer.vectorMask) : emitVectorMaskClip(baseLayer);
    if (outputExceeded_) {
      return std::nullopt;
    }
    if (vmaskId) {
      const std::string refAttr =
          useBool ? " mask=\"url(#" + *vmaskId + ")\"" : " clip-path=\"url(#" + *vmaskId + ")\"";
      inner = "<g" + refAttr + ">" + inner + "</g>";
    }
    const auto userMaskId = emitUserMaskDef(baseLayer);
    if (outputExceeded_) {
      return std::nullopt;
    }
    if (userMaskId) {
      inner = "<g mask=\"url(#" + *userMaskId + ")\">" + inner + "</g>";
    }
    const std::string maskId = nextDefId("mask");
    *outIsAlphaMask = true;
    return appendDef(
               "    <mask id=\"" + maskId +
               "\" mask-type=\"alpha\" maskUnits=\"userSpaceOnUse\" x=\"0\" y=\"0\" width=\"" +
               std::to_string(doc_.width) + "\" height=\"" + std::to_string(doc_.height) +
               "\">\n      " + inner + "\n    </mask>\n")
               ? std::make_optional(maskId)
               : std::nullopt;
  }

  std::optional<std::string> emitClipOrMaskForBase(const PsdLayer& baseLayer,
                                                   bool* outIsAlphaMask) {
    *outIsAlphaMask = false;
    const bool isShapeBase = HasEnabledVector(baseLayer);
    if (baseLayer.textData && options_.importTextLayers) {
      return emitTextBaseAlphaMask(baseLayer, outIsAlphaMask);
    }
    if (baseLayer.rasterImage) {
      return emitRasterBaseMask(baseLayer, isShapeBase, outIsAlphaMask);
    }
    if (isShapeBase || HasShapeStyle(baseLayer)) {
      return emitShapeBaseClipOrMask(baseLayer, outIsAlphaMask);
    }
    return std::nullopt;
  }

  struct VectorMaskRef {
    std::string id;
    bool isMask = false;
  };

  std::optional<std::string> emitVectorMaskClip(const PsdLayer& layer) {
    if (!layer.vectorMask || layer.vectorMask->disabled) {
      return std::nullopt;
    }
    std::string pathEl = buildVectorPathElement(layer, "", /*forClipPath=*/true);
    if (pathEl.empty()) {
      // INVARIANT: Enabled empty conceal-all mask must still clip rather than drop the mask.
      pathEl = "<rect x=\"0\" y=\"0\" width=\"0\" height=\"0\"/>";
    }
    const std::string clipId = nextDefId("vmask");
    return appendDef("    <clipPath id=\"" + clipId + "\">\n      " + pathEl +
                     "\n    </clipPath>\n")
               ? std::make_optional(clipId)
               : std::nullopt;
  }

  std::optional<VectorMaskRef> emitVectorMaskRef(const PsdLayer& layer) {
    if (!layer.vectorMask || layer.vectorMask->disabled) {
      return std::nullopt;
    }
    if (HasBooleanSubpathOps(*layer.vectorMask)) {
      const auto boolId = emitBooleanMaskDef(*layer.vectorMask);
      if (!boolId) {
        return std::nullopt;
      }
      return VectorMaskRef{*boolId, /*isMask=*/true};
    }
    const auto clipId = emitVectorMaskClip(layer);
    if (!clipId) {
      return std::nullopt;
    }
    return VectorMaskRef{*clipId, /*isMask=*/false};
  }

  bool emitFillPaintAttribute(const PsdLayer& layer, const LayerBounds& bounds,
                              std::string* attrs) {
    if (layer.vectorStroke && !layer.vectorStroke->fillEnabled) {
      attrs->append(" fill=\"none\"");
      return true;
    }
    if (layer.gradientFill) {
      const auto gradId = emitGradientDef(*layer.gradientFill, bounds);
      if (outputExceeded_) {
        return false;
      }
      attrs->append(gradId ? " fill=\"url(#" + *gradId + ")\"" : " fill=\"none\"");
      return true;
    }
    attrs->append(layer.solidColorFill ? " fill=\"" + FormatHexColor(*layer.solidColorFill) + "\""
                                       : " fill=\"none\"");
    return true;
  }

  bool emitStrokePaintAttributes(const PsdVectorStroke& stroke, const LayerBounds& bounds,
                                 std::string* attrs, double widthScale = 1.0) {
    if (stroke.gradient) {
      const auto gradId = emitGradientDef(*stroke.gradient, bounds);
      if (outputExceeded_) {
        return false;
      }
      if (gradId) {
        attrs->append(" stroke=\"url(#" + *gradId + ")\"");
      }
    } else {
      attrs->append(
          " stroke=\"" +
          (stroke.solidColor ? FormatHexColor(*stroke.solidColor) : std::string("#000000")) + "\"");
    }
    attrs->append(" stroke-width=\"" + FormatDouble(stroke.lineWidth * widthScale) + "\"");
    if ((!opaqueClipBase_ || preserveBasePaintAlpha_) && stroke.opacity < 1.0) {
      attrs->append(" stroke-opacity=\"" + FormatDouble(stroke.opacity) + "\"");
    }
    AppendStrokeCapAndJoin(stroke, attrs);
    AppendStrokeDash(stroke, attrs);
    return true;
  }

  bool emitPaintAttributes(const PsdLayer& layer, const LayerBounds& bounds, std::string* attrs) {
    if (!emitFillPaintAttribute(layer, bounds, attrs)) {
      return false;
    }
    if (layer.vectorStroke && layer.vectorStroke->strokeEnabled) {
      return emitStrokePaintAttributes(*layer.vectorStroke, bounds, attrs);
    }
    return true;
  }

  bool emitNodeRange(const std::vector<LayerNode>& children, size_t start, size_t end,
                     size_t indent) {
    for (size_t j = start; j < end; ++j) {
      if (!emitNode(children[j], indent, /*omitOpacity=*/false)) {
        return false;
      }
    }
    return true;
  }

  bool emitNormalizedClipBaseNode(const LayerNode& base, bool wrapBase, size_t indent) {
    const bool preservePaint =
        base.layer != nullptr && hasOverlappingTranslucentShapePaint(*base.layer);
    std::optional<std::string> normFilterId;
    if (preservePaint) {
      normFilterId = emitClipCoverageNormalizeFilterDef();
      if (outputExceeded_ || !normFilterId) {
        return !outputExceeded_;
      }
    }
    const std::string pad(indent * 2, ' ');
    if (normFilterId && !append(pad + "<g filter=\"url(#" + *normFilterId + ")\">\n")) {
      return false;
    }
    // INVARIANT: Emit base at opaque coverage inside the alpha mask so coverage applies once.
    opaqueClipBase_ = true;
    preserveBasePaintAlpha_ = preservePaint;
    const bool baseOk = emitNode(base, normFilterId ? indent + 1 : indent, wrapBase);
    preserveBasePaintAlpha_ = false;
    opaqueClipBase_ = false;
    return baseOk && (!normFilterId || append(pad + "</g>\n"));
  }

  bool emitOpaqueBaseAndClippedSiblings(const std::vector<LayerNode>& children, size_t start,
                                        size_t clipEnd, std::string_view maskId,
                                        const std::string& hiddenAttr, bool wrapBase,
                                        size_t maskIndent) {
    const std::string maskPad(maskIndent * 2, ' ');
    if (!append(maskPad + "<g mask=\"url(#" + std::string(maskId) + ")\"" + hiddenAttr + ">\n")) {
      return false;
    }
    return emitNormalizedClipBaseNode(children[start], wrapBase, maskIndent + 1) &&
           emitNodeRange(children, start + 1, clipEnd, maskIndent + 1) &&
           append(maskPad + "</g>\n");
  }

  static std::string HiddenClipAttr(const PsdLayer* layer, bool wrapBase) {
    return (!wrapBase && layer != nullptr && layer->hidden) ? " display=\"none\"" : "";
  }

  bool emitAlphaMaskedClipRun(const std::vector<LayerNode>& children, size_t start, size_t clipEnd,
                              std::string_view maskId, bool wrapBase, size_t innerIndent) {
    const PsdLayer* baseLayer = children[start].layer;
    const auto baseFilterId = baseLayer != nullptr ? emitLayerEffectsDef(*baseLayer) : std::nullopt;
    if (outputExceeded_) {
      return false;
    }
    const std::string outerPad(innerIndent * 2, ' ');
    const std::string hiddenAttr = HiddenClipAttr(baseLayer, wrapBase);
    // INVARIANT: Generate clipping-base effects outside the shared alpha mask so shadows/strokes
    // extend past the base silhouette while base coverage applies once inside.
    if (baseFilterId &&
        !append(outerPad + "<g filter=\"url(#" + *baseFilterId + ")\"" + hiddenAttr + ">\n")) {
      return false;
    }
    const size_t maskIndent = baseFilterId ? innerIndent + 1 : innerIndent;
    return emitOpaqueBaseAndClippedSiblings(children, start, clipEnd, maskId,
                                            baseFilterId ? "" : hiddenAttr, wrapBase, maskIndent) &&
           (!baseFilterId || append(outerPad + "</g>\n"));
  }

  bool emitOpenClippingWrap(const PsdLayer& baseLayer, const std::string& pad) {
    std::string wrapAttrs;
    if (baseLayer.opacity < 255) {
      wrapAttrs.append(" opacity=\"" +
                       FormatDouble(static_cast<double>(baseLayer.opacity) / 255.0) + "\"");
    }
    if (baseLayer.hidden) {
      wrapAttrs.append(" display=\"none\"");
    }
    appendBlendAndIsolationStyle(baseLayer, /*isGroup=*/false, /*omitBlend=*/false, &wrapAttrs);
    return append(pad + "<g" + wrapAttrs + ">\n");
  }

  bool emitClippingBody(const std::vector<LayerNode>& children, size_t start, size_t clipEnd,
                        const std::optional<std::string>& maskOrClipId, bool isAlphaMask,
                        bool wrapBase, size_t innerIndent) {
    const bool hasClipped = clipEnd > start + 1;
    if (hasClipped && maskOrClipId && isAlphaMask) {
      return emitAlphaMaskedClipRun(children, start, clipEnd, *maskOrClipId, wrapBase, innerIndent);
    }
    return emitNode(children[start], innerIndent, wrapBase) &&
           (!hasClipped || emitClippedStack(children, start + 1, clipEnd, children[start].layer,
                                            maskOrClipId, isAlphaMask, innerIndent));
  }

  size_t findClipRunEnd(const std::vector<LayerNode>& children, size_t start) const {
    size_t clipEnd = start + 1;
    while (clipEnd < children.size() && children[clipEnd].layer != nullptr &&
           children[clipEnd].layer->clipping) {
      ++clipEnd;
    }
    return clipEnd;
  }

  bool shouldWrapClippingBase(const PsdLayer* baseLayer, size_t start, size_t clipEnd) const {
    if (clipEnd <= start + 1 || baseLayer == nullptr) {
      return false;
    }
    const bool nonNormalBlend = baseLayer->blendMode != "norm" && baseLayer->blendMode != "pass";
    return baseLayer->opacity < 255 || nonNormalBlend;
  }

  bool emitClippingGroup(const std::vector<LayerNode>& children, size_t start, size_t clipEnd,
                         size_t indent) {
    const LayerNode& base = children[start];
    const bool wrapBase = shouldWrapClippingBase(base.layer, start, clipEnd);
    const std::string pad(indent * 2, ' ');
    bool isAlphaMask = false;
    std::optional<std::string> maskOrClipId;
    if (clipEnd > start + 1 && base.layer != nullptr) {
      maskOrClipId = emitClipOrMaskForBase(*base.layer, &isAlphaMask);
      if (outputExceeded_) {
        return false;
      }
    }
    if (wrapBase && !emitOpenClippingWrap(*base.layer, pad)) {
      return false;
    }
    const size_t innerIndent = wrapBase ? indent + 1 : indent;
    return emitClippingBody(children, start, clipEnd, maskOrClipId, isAlphaMask, wrapBase,
                            innerIndent) &&
           (!wrapBase || append(pad + "</g>\n"));
  }

  bool emitClippedStack(const std::vector<LayerNode>& children, size_t start, size_t end,
                        const PsdLayer* baseLayer, const std::optional<std::string>& maskOrClipId,
                        bool isAlphaMask, size_t indent) {
    std::string attrs;
    if (maskOrClipId) {
      attrs = (isAlphaMask ? " mask=\"url(#" : " clip-path=\"url(#") + *maskOrClipId + ")\"";
    } else {
      AddWarning(&warnings_, options_.limits, "clipping_base_unavailable",
                 "Could not build clipping geometry for layer group");
    }
    if (baseLayer != nullptr && baseLayer->hidden) {
      attrs += " display=\"none\"";
    }
    if (attrs.empty()) {
      return emitNodeRange(children, start, end, indent);
    }
    const std::string pad(indent * 2, ' ');
    return append(pad + "<g" + attrs + ">\n") && emitNodeRange(children, start, end, indent + 1) &&
           append(pad + "</g>\n");
  }

  bool emitChildrenWithClipping(const std::vector<LayerNode>& children, size_t indent) {
    size_t i = 0;
    while (i < children.size()) {
      const size_t clipEnd = findClipRunEnd(children, i);
      const size_t hidden = IsHidden(children[i]) ? 1 : 0;
      hiddenDepth_ += hidden;
      if (!emitClippingGroup(children, i, clipEnd, indent)) {
        return false;
      }
      hiddenDepth_ -= hidden;
      i = clipEnd;
    }
    return true;
  }

  bool appendOptionalFilterAttr(const PsdLayer& layer, std::string* attrs) {
    const auto filterId = emitLayerEffectsDef(layer);
    if (outputExceeded_) {
      return false;
    }
    if (filterId) {
      attrs->append(" filter=\"url(#" + *filterId + ")\"");
    }
    return true;
  }

  static double ComputeTextFillOpacity(const PsdLayer& layer, const PsdTextData& text,
                                       bool applyFillInFilter) {
    const double layerFillScale =
        applyFillInFilter ? 1.0 : static_cast<double>(layer.fillOpacity) / 255.0;
    return layerFillScale * (text.fillColor ? static_cast<double>(text.fillColor->a) / 255.0 : 1.0);
  }

  void appendTextGeometryAttrs(const PsdLayer& layer, const PsdTextData& text, bool forAlphaMask,
                               double* outFontSizePx, std::string* attrs) {
    if (HasNonIdentityTextTransform(text)) {
      attrs->append(" transform=\"matrix(" + FormatDouble(text.xx) + " " + FormatDouble(text.xy) +
                    " " + FormatDouble(text.yx) + " " + FormatDouble(text.yy) + " " +
                    FormatDouble(text.tx) + " " + FormatDouble(text.ty) + ")\"");
    }
    // SPEC: Photoshop EngineData /FontSize is already stored in pixels before the text transform.
    double fontSizePx = text.fontSizePoints.value_or(16.0);
    if (!std::isfinite(fontSizePx) || fontSizePx <= 0.0) {
      fontSizePx = 16.0;
    }
    *outFontSizePx = fontSizePx;
    attrs->append(" font-size=\"" + FormatDouble(fontSizePx) + "\"");
    if (forAlphaMask) {
      attrs->append(" fill=\"#ffffff\"");
    } else if (text.fillColor) {
      attrs->append(" fill=\"" + FormatHexColor(*text.fillColor) + "\"");
    }
    const double combinedFillOpacity =
        opaqueClipBase_
            ? 1.0
            : ComputeTextFillOpacity(layer, text, !forAlphaMask && hasActiveLayerEffects(layer));
    if (combinedFillOpacity < 0.9999) {
      attrs->append(" fill-opacity=\"" + FormatDouble(combinedFillOpacity) + "\"");
    }
    if (text.fontName && !text.fontName->empty()) {
      attrs->append(" font-family=\"" + EscapeAttr(*text.fontName, &warnings_, options_.limits) +
                    "\"");
    }
    // SPEC: Preserve authored consecutive and leading spaces under Donner's default normal mode.
    attrs->append(" xml:space=\"preserve\"");
  }

  void appendTextStyleAttrs(const PsdLayer& layer, const PsdTextData& text, bool omitCompositing,
                            double* outFontSizePx, std::string* attrs) {
    appendCommonAttrs(
        layer, CommonAttrsOptions{.omitOpacity = omitCompositing, .omitBlend = omitCompositing},
        attrs);
    appendTextGeometryAttrs(layer, text, /*forAlphaMask=*/false, outFontSizePx, attrs);
  }

  bool emitTextContent(const PsdTextData& text, double fontSizePx, std::string_view attrs,
                       size_t indent) {
    const std::string pad(indent * 2, ' ');
    return append(pad + formatTextElement(text, fontSizePx, attrs) + "\n");
  }

  std::string wrapTextWithFilter(const PsdLayer& layer, bool omitCompositing,
                                 const std::optional<std::string>& filterId, std::string inner) {
    if (!filterId) {
      return inner;
    }
    std::string fxAttrs;
    if (!omitCompositing) {
      if (layer.opacity < 255) {
        fxAttrs.append(" opacity=\"" + FormatDouble(static_cast<double>(layer.opacity) / 255.0) +
                       "\"");
      }
      appendBlendAndIsolationStyle(layer, /*isGroup=*/false, /*omitBlend=*/false, &fxAttrs);
    }
    return "<g" + fxAttrs + " filter=\"url(#" + *filterId + ")\">" + inner + "</g>";
  }

  bool wrapTextWithDocumentMasks(const PsdLayer& layer, const PsdTextData& text, double fontSizePx,
                                 std::string_view attrs, bool omitCompositing,
                                 const std::optional<std::string>& filterId, size_t indent) {
    std::string inner = formatTextElement(text, fontSizePx, attrs);
    const std::string pad(indent * 2, ' ');
    if (opaqueClipBase_) {
      return append(pad +
                    (filterId ? "<g filter=\"url(#" + *filterId + ")\">" + inner + "</g>" : inner) +
                    "\n");
    }
    const bool useBool =
        layer.vectorMask && !layer.vectorMask->disabled && HasBooleanSubpathOps(*layer.vectorMask);
    const auto vmaskId =
        useBool ? emitBooleanMaskDef(*layer.vectorMask) : emitVectorMaskClip(layer);
    const auto userMaskId = emitUserMaskDef(layer);
    if (outputExceeded_) {
      return false;
    }
    if (vmaskId) {
      const std::string refAttr =
          useBool ? " mask=\"url(#" + *vmaskId + ")\"" : " clip-path=\"url(#" + *vmaskId + ")\"";
      inner = "<g" + refAttr + ">" + inner + "</g>";
    }
    // INVARIANT: Attach document-space user masks outside transformed <text> so coordinates
    // align.
    if (userMaskId) {
      inner = "<g mask=\"url(#" + *userMaskId + ")\">" + inner + "</g>";
    }
    // INVARIANT: Apply document-space filters and layer compositing outside transformed <text> so
    // ascenders are not clipped and SourceAlpha stays unattenuated.
    return append(pad + wrapTextWithFilter(layer, omitCompositing, filterId, std::move(inner)) +
                  "\n");
  }

  bool emitTextLayer(const PsdLayer& layer, size_t indent, bool omitCompositing) {
    if (!options_.importTextLayers || !layer.textData) {
      return true;
    }
    const auto filterId = emitLayerEffectsDef(layer);
    if (outputExceeded_) {
      return false;
    }
    const bool deferCompositing = !omitCompositing && filterId.has_value();
    const PsdTextData& text = *layer.textData;
    std::string attrs;
    double fontSizePx = 16.0;
    appendTextStyleAttrs(layer, text, omitCompositing || deferCompositing, &fontSizePx, &attrs);
    AddWarning(&warnings_, options_.limits, "approximate_text_layout",
               "Text layer \"" + layer.name + "\" imported with approximate font metrics");
    if (text.hadInvalidChars) {
      AddWarning(&warnings_, options_.limits, "xml_char_sanitized",
                 "Replaced invalid XML character in text content");
    }
    return wrapTextWithDocumentMasks(layer, text, fontSizePx, attrs, omitCompositing, filterId,
                                     indent);
  }

  bool emitGroupBody(const std::string& attrs, const std::string& innerMask,
                     const std::vector<LayerNode>& children, size_t indent) {
    const std::string pad(indent * 2, ' ');
    if (!innerMask.empty()) {
      return append(pad + "<g" + attrs + ">\n" + pad + "  <g mask=\"url(#" + innerMask +
                    ")\">\n") &&
             emitChildrenWithClipping(children, indent + 2) &&
             append(pad + "  </g>\n" + pad + "</g>\n");
    }
    return append(pad + "<g" + attrs + ">\n") && emitChildrenWithClipping(children, indent + 1) &&
           append(pad + "</g>\n");
  }

  bool emitGroupWithMasks(std::string attrs, const std::optional<VectorMaskRef>& vmask,
                          const std::optional<std::string>& userMaskId,
                          const std::vector<LayerNode>& children, size_t indent) {
    std::string innerMask;
    if (vmask && vmask->isMask) {
      attrs.append(" mask=\"url(#" + vmask->id + ")\"");
      if (userMaskId) {
        innerMask = *userMaskId;
      }
      return emitGroupBody(attrs, innerMask, children, indent);
    }
    if (userMaskId) {
      attrs.append(" mask=\"url(#" + *userMaskId + ")\"");
    }
    if (vmask) {
      attrs.append(" clip-path=\"url(#" + vmask->id + ")\"");
    }
    return emitGroupBody(attrs, innerMask, children, indent);
  }

  bool emitGroupNode(const LayerNode& node, size_t indent, bool omitOpacity) {
    std::string attrs;
    appendCommonAttrs(
        *node.layer,
        CommonAttrsOptions{.isGroup = true, .omitOpacity = omitOpacity, .omitBlend = omitOpacity},
        &attrs);
    const auto filterId = emitLayerEffectsDef(*node.layer);
    const auto vmask = emitVectorMaskRef(*node.layer);
    const auto userMaskId = emitUserMaskDef(*node.layer);
    if (outputExceeded_) {
      return false;
    }
    if (filterId && (vmask || userMaskId)) {
      // INVARIANT: Filter outside the mask wrapper so SVG filters the masked group silhouette.
      const std::string pad(indent * 2, ' ');
      return append(pad + "<g" + attrs + " filter=\"url(#" + *filterId + ")\">\n") &&
             emitGroupWithMasks("", vmask, userMaskId, node.children, indent + 1) &&
             append(pad + "</g>\n");
    }
    if (filterId) {
      attrs.append(" filter=\"url(#" + *filterId + ")\"");
    }
    return emitGroupWithMasks(std::move(attrs), vmask, userMaskId, node.children, indent);
  }

  std::optional<std::string> emitInsideStrokeClip(const PsdLayer& layer) {
    const std::string geom = buildGeometryElement(layer, "", /*forClipPath=*/true);
    if (geom.empty()) {
      return std::nullopt;
    }
    const std::string id = nextDefId("sclip");
    return appendDef("    <clipPath id=\"" + id + "\">\n      " + geom + "\n    </clipPath>\n")
               ? std::make_optional(id)
               : std::nullopt;
  }

  std::optional<std::string> emitOutsideStrokeCutout(const PsdLayer& layer) {
    const std::string geom =
        buildGeometryElement(layer, " fill=\"#000000\"", /*forClipPath=*/false);
    if (geom.empty()) {
      return std::nullopt;
    }
    const std::string id = nextDefId("smask");
    return appendDef("    <mask id=\"" + id +
                     "\" maskUnits=\"userSpaceOnUse\" x=\"0\" y=\"0\" width=\"" +
                     std::to_string(doc_.width) + "\" height=\"" + std::to_string(doc_.height) +
                     "\">\n      <rect x=\"0\" y=\"0\" width=\"" + std::to_string(doc_.width) +
                     "\" height=\"" + std::to_string(doc_.height) +
                     "\" fill=\"#ffffff\"/>\n      " + geom + "\n    </mask>\n")
               ? std::make_optional(id)
               : std::nullopt;
  }

  std::optional<std::string> buildBooleanFillAttrs(const PsdLayer& layer,
                                                   const LayerBounds& bounds) {
    std::string fillAttrs;
    if (!emitFillPaintAttribute(layer, bounds, &fillAttrs)) {
      return std::nullopt;
    }
    if (!opaqueClipBase_ && layer.fillOpacity < 255 && !hasActiveLayerEffects(layer)) {
      fillAttrs.append(" fill-opacity=\"" +
                       FormatDouble(static_cast<double>(layer.fillOpacity) / 255.0) + "\"");
    }
    return fillAttrs;
  }

  bool emitBooleanShapeNode(const PsdLayer& layer, const LayerBounds& bounds, size_t indent,
                            bool omitOpacity) {
    const auto boolMaskId = emitBooleanMaskDef(*layer.vectorMask);
    if (outputExceeded_ || !boolMaskId) {
      return !outputExceeded_;
    }
    if (layer.vectorStroke && layer.vectorStroke->strokeEnabled) {
      AddWarning(&warnings_, options_.limits, "boolean_stroke_omitted",
                 "Stroke on Boolean-composed vector mask \"" + layer.name + "\" was omitted");
    }
    std::string groupAttrs;
    appendCommonAttrs(layer,
                      CommonAttrsOptions{.omitOpacity = omitOpacity, .omitBlend = omitOpacity},
                      &groupAttrs);
    const auto filterId = emitLayerEffectsDef(layer);
    const auto userMaskId = opaqueClipBase_ ? std::nullopt : emitUserMaskDef(layer);
    const auto fillAttrs = buildBooleanFillAttrs(layer, bounds);
    if (outputExceeded_ || !fillAttrs) {
      return false;
    }
    const std::string maskAttr = opaqueClipBase_ ? "" : " mask=\"url(#" + *boolMaskId + ")\"";
    const std::string innerRect = "<rect" + *fillAttrs + maskAttr + " x=\"0\" y=\"0\" width=\"" +
                                  std::to_string(doc_.width) + "\" height=\"" +
                                  std::to_string(doc_.height) + "\"/>";
    return emitMaskedFilteredGroup(groupAttrs, filterId, userMaskId, innerRect, indent);
  }

  bool emitMaskedFilteredGroup(std::string groupAttrs, const std::optional<std::string>& filterId,
                               const std::optional<std::string>& userMaskId,
                               const std::string& innerBody, size_t indent) {
    const std::string pad(indent * 2, ' ');
    if (filterId && userMaskId) {
      // INVARIANT: Filter outside user-mask wrapper so effects follow the masked silhouette.
      return append(pad + "<g" + groupAttrs + " filter=\"url(#" + *filterId + ")\">\n" + pad +
                    "  <g mask=\"url(#" + *userMaskId + ")\">\n" + pad + "    " + innerBody + "\n" +
                    pad + "  </g>\n" + pad + "</g>\n");
    }
    if (userMaskId) {
      groupAttrs.append(" mask=\"url(#" + *userMaskId + ")\"");
    }
    if (filterId) {
      groupAttrs.append(" filter=\"url(#" + *filterId + ")\"");
    }
    return append(pad + "<g" + groupAttrs + ">\n" + pad + "  " + innerBody + "\n" + pad + "</g>\n");
  }

  double effectiveFillOpacityScale(const PsdLayer& layer) const {
    return (opaqueClipBase_ || hasActiveLayerEffects(layer))
               ? 1.0
               : static_cast<double>(layer.fillOpacity) / 255.0;
  }

  bool emitAlignedShapeNode(const PsdLayer& layer, const LayerBounds& bounds, size_t indent,
                            bool omitOpacity) {
    const bool inside = layer.vectorStroke->lineAlignment == PsdVectorStroke::LineAlignment::Inside;
    const auto clipOrMaskId = inside ? emitInsideStrokeClip(layer) : emitOutsideStrokeCutout(layer);
    if (outputExceeded_ || !clipOrMaskId) {
      return !outputExceeded_;
    }
    std::string groupAttrs;
    appendCommonAttrs(layer,
                      CommonAttrsOptions{.omitOpacity = omitOpacity,
                                         .omitBlend = omitOpacity,
                                         .opacityScale = effectiveFillOpacityScale(layer)},
                      &groupAttrs);
    const auto filterId = emitLayerEffectsDef(layer);
    const auto userMaskId = opaqueClipBase_ ? std::nullopt : emitUserMaskDef(layer);
    if (outputExceeded_) {
      return false;
    }
    std::string fillAttrs;
    if (!emitFillPaintAttribute(layer, bounds, &fillAttrs)) {
      return false;
    }
    std::string strokeAttrs = inside ? " fill=\"none\" clip-path=\"url(#" + *clipOrMaskId + ")\""
                                     : " fill=\"none\" mask=\"url(#" + *clipOrMaskId + ")\"";
    if (!emitStrokePaintAttributes(*layer.vectorStroke, bounds, &strokeAttrs,
                                   /*widthScale=*/2.0)) {
      return false;
    }
    const std::string fillEl = buildGeometryElement(layer, fillAttrs, /*forClipPath=*/false);
    const std::string strokeEl = buildGeometryElement(layer, strokeAttrs, /*forClipPath=*/false);
    const std::string first = inside ? fillEl : strokeEl;
    const std::string second = inside ? strokeEl : fillEl;
    return emitMaskedFilteredGroup(groupAttrs, filterId, userMaskId, first + "\n" + second, indent);
  }

  static bool UsesAlignedVectorStroke(const PsdLayer& layer, bool hasVector) {
    return hasVector && layer.vectorStroke && layer.vectorStroke->strokeEnabled &&
           layer.vectorStroke->lineAlignment != PsdVectorStroke::LineAlignment::Center;
  }

  CommonAttrsOptions makeShapeCommonAttrs(const PsdLayer& layer, bool omitCompositing) const {
    const bool applyFillInFilter = opaqueClipBase_ || hasActiveLayerEffects(layer);
    const bool hasNativeStroke = layer.vectorStroke && layer.vectorStroke->strokeEnabled;
    const double shapeOpacityScale =
        (!applyFillInFilter && hasNativeStroke) ? effectiveFillOpacityScale(layer) : 1.0;
    return CommonAttrsOptions{.includeFillOpacity = !hasNativeStroke && !applyFillInFilter,
                              .omitOpacity = omitCompositing,
                              .omitBlend = omitCompositing,
                              .opacityScale = shapeOpacityScale};
  }

  std::string buildShapeElement(const PsdLayer& layer, bool hasVector, std::string_view attrs) {
    if (hasVector) {
      return buildGeometryElement(layer, attrs, /*forClipPath=*/false);
    }
    // SPEC: Solid/gradient fill layer without a vector mask fills the entire canvas.
    return "<rect" + std::string(attrs) + " x=\"0\" y=\"0\" width=\"" + std::to_string(doc_.width) +
           "\" height=\"" + std::to_string(doc_.height) + "\"/>";
  }

  bool emitShapeMarkup(const PsdLayer& layer, const LayerBounds& bounds, bool hasVector,
                       std::string attrs, const std::optional<std::string>& filterId,
                       const std::optional<std::string>& userMaskId, size_t indent) {
    const bool wrapMaskAndFilter = filterId.has_value() && userMaskId.has_value();
    std::string paintAttrs;
    if (!emitPaintAttributes(layer, bounds, wrapMaskAndFilter ? &paintAttrs : &attrs)) {
      return false;
    }
    const std::string pad(indent * 2, ' ');
    if (wrapMaskAndFilter) {
      const std::string geom =
          buildShapeElement(layer, hasVector, " mask=\"url(#" + *userMaskId + ")\"" + paintAttrs);
      return geom.empty() || append(pad + "<g" + attrs + " filter=\"url(#" + *filterId + ")\">\n" +
                                    pad + "  " + geom + "\n" + pad + "</g>\n");
    }
    if (userMaskId) {
      attrs.append(" mask=\"url(#" + *userMaskId + ")\"");
    }
    if (filterId) {
      attrs.append(" filter=\"url(#" + *filterId + ")\"");
    }
    const std::string geom = buildShapeElement(layer, hasVector, attrs);
    return geom.empty() || append(pad + geom + "\n");
  }

  bool emitShapeNode(const PsdLayer& layer, bool hasVector, size_t indent, bool omitOpacity) {
    const LayerBounds bounds = ComputeLayerBounds(layer, doc_.width, doc_.height);
    if (layer.vectorMask && !layer.vectorMask->disabled &&
        HasBooleanSubpathOps(*layer.vectorMask)) {
      return emitBooleanShapeNode(layer, bounds, indent, omitOpacity);
    }
    if (UsesAlignedVectorStroke(layer, hasVector)) {
      return emitAlignedShapeNode(layer, bounds, indent, omitOpacity);
    }
    std::string attrs;
    appendCommonAttrs(layer, makeShapeCommonAttrs(layer, omitOpacity), &attrs);
    const auto filterId = emitLayerEffectsDef(layer);
    const auto userMaskId = opaqueClipBase_ ? std::nullopt : emitUserMaskDef(layer);
    if (outputExceeded_) {
      return false;
    }
    return emitShapeMarkup(layer, bounds, hasVector, std::move(attrs), filterId, userMaskId,
                           indent);
  }

  bool emitRasterMarkup(const PsdRasterImage& img, std::string_view dataUri, std::string attrs,
                        const std::optional<std::string>& filterId,
                        const std::optional<VectorMaskRef>& vmask, size_t indent) {
    const std::string pad(indent * 2, ' ');
    const std::string imgTail =
        " x=\"" + std::to_string(img.left) + "\" y=\"" + std::to_string(img.top) + "\" width=\"" +
        std::to_string(img.width) + "\" height=\"" + std::to_string(img.height) + "\" href=\"" +
        std::string(dataUri) + "\"/>\n";
    if (filterId && vmask) {
      const std::string refAttr = vmask->isMask ? " mask=\"url(#" + vmask->id + ")\""
                                                : " clip-path=\"url(#" + vmask->id + ")\"";
      return append(pad + "<g" + attrs + " filter=\"url(#" + *filterId + ")\">\n" + pad +
                    "  <image" + refAttr + imgTail + pad + "</g>\n");
    }
    if (vmask && vmask->isMask) {
      return append(pad + "<g" + attrs + " mask=\"url(#" + vmask->id + ")\">\n" + pad + "  <image" +
                    imgTail + pad + "</g>\n");
    }
    if (vmask) {
      attrs.append(" clip-path=\"url(#" + vmask->id + ")\"");
    }
    if (filterId) {
      attrs.append(" filter=\"url(#" + *filterId + ")\"");
    }
    return append(pad + "<image" + attrs + imgTail);
  }

  bool emitRasterNode(const PsdLayer& layer, size_t indent, bool omitOpacity) {
    const auto dataUri = opaqueClipBase_ ? getOrEncodeOpaquePngDataUri(&*layer.rasterImage)
                                         : getOrEncodePngDataUri(&*layer.rasterImage);
    if (!dataUri) {
      return true;
    }
    std::string attrs;
    const double rasterOpacityScale =
        (opaqueClipBase_ || hasActiveLayerEffects(layer)) ? 1.0 : effectiveFillOpacityScale(layer);
    appendCommonAttrs(layer,
                      CommonAttrsOptions{.omitOpacity = omitOpacity,
                                         .omitBlend = omitOpacity,
                                         .opacityScale = rasterOpacityScale},
                      &attrs);
    const auto filterId = emitLayerEffectsDef(layer);
    if (outputExceeded_) {
      return false;
    }
    const auto vmask = opaqueClipBase_ ? std::nullopt : emitVectorMaskRef(layer);
    if (outputExceeded_) {
      return false;
    }
    return emitRasterMarkup(*layer.rasterImage, *dataUri, std::move(attrs), filterId, vmask,
                            indent);
  }

  static bool HasShapeStyle(const PsdLayer& layer) {
    return layer.solidColorFill.has_value() || layer.gradientFill.has_value() ||
           layer.vectorStroke.has_value();
  }

  static bool HasEnabledVector(const PsdLayer& layer) {
    const bool maskDisabled = layer.vectorMask && layer.vectorMask->disabled;
    return (layer.vectorMask && !layer.vectorMask->disabled) ||
           (!maskDisabled && layer.originShape && !layer.originShape->invalidated);
  }

  static bool IsHidden(const LayerNode& node) {
    return node.layer != nullptr && node.layer->hidden;
  }

  /// Records that the SVG lacks a layer or a part of it, unless that is hidden anyway.
  void noteMissingLayer() { isMissingVisibleLayer_ |= hiddenDepth_ == 0; }

  bool emitNode(const LayerNode& node, size_t indent, bool omitOpacity) {
    if (node.layer == nullptr) {
      return true;
    }
    const size_t hidden = IsHidden(node) ? 1 : 0;
    hiddenDepth_ += hidden;
    if (IsMissing(doc_, *node.layer)) {
      noteMissingLayer();
    }
    const bool emitted = emitNodeContent(node, indent, omitOpacity);
    hiddenDepth_ -= hidden;
    return emitted;
  }

  bool emitNodeContent(const LayerNode& node, size_t indent, bool omitOpacity) {
    const PsdLayer& layer = *node.layer;
    if (node.isGroup) {
      return emitGroupNode(node, indent, omitOpacity);
    }
    if (layer.hasAdjustmentLayer || layer.hasPatternFill) {
      warnIfUnsupportedBlendMode(layer);
      return true;
    }
    if (layer.textData) {
      return emitTextLayer(layer, indent, omitOpacity);
    }
    const bool hasVector = HasEnabledVector(layer);
    if (HasShapeStyle(layer) && (hasVector || !layer.rasterImage)) {
      return emitShapeNode(layer, hasVector, indent, omitOpacity);
    }
    return layer.rasterImage ? emitRasterNode(layer, indent, omitOpacity) : true;
  }

  const PsdDocument& doc_;
  const PsdImportOptions& options_;
  std::vector<PsdImportWarning> warnings_;
  std::unordered_set<std::string> usedIds_;
  std::unordered_map<const PsdRasterImage*, std::string> pngUriCache_;
  std::unordered_map<const PsdRasterImage*, std::string> opaquePngUriCache_;
  std::string defs_;
  std::string body_;
  size_t defCounter_ = 0;
  size_t totalRasterBytes_ = 0;
  bool rasterBudgetExhausted_ = false;
  bool opaqueClipBase_ = false;
  bool preserveBasePaintAlpha_ = false;
  bool outputExceeded_ = false;
  size_t hiddenDepth_ = 0;  ///< How many hidden layers and groups contain the current layer.
  bool isMissingVisibleLayer_ = false;
};

}  // namespace

bool IsPsdData(std::span<const uint8_t> bytes) {
  return bytes.size() >= 6 && bytes[0] == '8' && bytes[1] == 'B' && bytes[2] == 'P' &&
         bytes[3] == 'S' && bytes[4] == 0 && (bytes[5] == 1 || bytes[5] == 2);
}

Expected<PsdImportResult, PsdImportError> ConvertPsdDocumentToSvg(const PsdDocument& doc,
                                                                  const PsdImportOptions& options,
                                                                  bool* isMissingVisibleLayer) {
  SvgBuilder builder(doc, options);
  auto result = builder.build();
  if (isMissingVisibleLayer != nullptr) {
    *isMissingVisibleLayer = builder.isMissingVisibleLayer();
  }
  return result;
}

namespace {

/// Returns the warning for a file with layers that needs its flat picture, because \p result failed
/// or lacks a visible layer. Empty if the file does not need it.
std::optional<PsdImportWarning> FlatPictureWarning(
    const PsdDocument& doc, const Expected<PsdImportResult, PsdImportError>& result,
    bool isMissingVisibleLayer) {
  if (doc.layers.empty() || (result && !isMissingVisibleLayer)) {
    return std::nullopt;
  }
  if (result) {
    return PsdImportWarning{"omitted_layers",
                            "Imported one flat picture, because a layer is too large or of "
                            "a kind that the import does not support"};
  }
  if (result.error().code == PsdImportErrorCode::OutputTooLarge) {
    return PsdImportWarning{
        "oversized_layers",
        "Imported one flat picture, because the SVG of the layers would be too large"};
  }
  return PsdImportWarning{
      "unreadable_layers",
      "Imported one flat picture, because the layers could not be read: " + result.error().message};
}

/// Imports the flat picture of a file with layers and adds \p warning. Fails if the file has none,
/// or if it is too large to embed.
std::optional<PsdImportResult> ImportFlatPicture(std::span<const uint8_t> bytes,
                                                 const PsdImportOptions& options,
                                                 PsdImportWarning warning) {
  auto doc = ParsePsdDocument(bytes, options, LayerMode::Skip);
  if (!doc || !doc->mergedImage) {
    return std::nullopt;
  }
  AddWarning(&doc->warnings, options.limits, std::move(warning.code), std::move(warning.message));
  bool isMissing = false;
  auto result = ConvertPsdDocumentToSvg(*doc, options, &isMissing);
  return result && !isMissing ? std::optional(std::move(*result)) : std::nullopt;
}

}  // namespace

Expected<PsdImportResult, PsdImportError> ImportPsdToSvg(std::span<const uint8_t> bytes,
                                                         const PsdImportOptions& options) {
  auto doc = ParsePsdDocument(bytes, options);
  if (!doc) {
    return Unexpected(std::move(doc).error());
  }
  bool isMissingVisibleLayer = false;
  auto result = ConvertPsdDocumentToSvg(*doc, options, &isMissingVisibleLayer);
  // INVARIANT: The flat picture already takes the place of unreadable layers, so nothing else is
  // left to show.
  if (result && isMissingVisibleLayer && doc->layerError) {
    return Unexpected(*doc->layerError);
  }
  auto warning = FlatPictureWarning(*doc, result, isMissingVisibleLayer);
  if (!warning || !doc->hasRealMergedData) {
    return result;
  }
  *doc = PsdDocument{};
  if (auto flat = ImportFlatPicture(bytes, options, std::move(*warning))) {
    return std::move(*flat);
  }
  return result;
}

}  // namespace donner::editor::psd_import
