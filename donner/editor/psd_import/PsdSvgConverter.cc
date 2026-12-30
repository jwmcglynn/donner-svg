#include "donner/editor/psd_import/PsdSvgConverter.h"

#include <algorithm>
#include <cmath>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

#include "donner/base/FormatNumber.h"
#include "donner/base/encoding/Base64.h"
#include "donner/base/xml/XMLEscape.h"
#include "donner/editor/psd_import/PsdReader.h"

namespace donner::editor::psd_import {

namespace {

constexpr double kPi = 3.14159265358979323846;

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
  if (mode == "mul ") {
    return "multiply";
  }
  if (mode == "scrn") {
    return "screen";
  }
  if (mode == "over") {
    return "overlay";
  }
  if (mode == "dark") {
    return "darken";
  }
  if (mode == "lite") {
    return "lighten";
  }
  if (mode == "div ") {
    return "color-dodge";
  }
  if (mode == "idiv") {
    return "color-burn";
  }
  if (mode == "hLit") {
    return "hard-light";
  }
  if (mode == "sLit") {
    return "soft-light";
  }
  if (mode == "diff") {
    return "difference";
  }
  if (mode == "smud") {
    return "exclusion";
  }
  if (mode == "hue ") {
    return "hue";
  }
  if (mode == "sat ") {
    return "saturation";
  }
  if (mode == "colr") {
    return "color";
  }
  if (mode == "lum ") {
    return "luminosity";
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

    if (doc_.layers.empty() && doc_.mergedImage.has_value()) {
      const auto dataUri = getOrEncodePngDataUri(&*doc_.mergedImage);
      if (dataUri) {
        const PsdRasterImage& merged = *doc_.mergedImage;
        if (!append("  <image id=\"background\" x=\"0\" y=\"0\" width=\"" +
                    std::to_string(merged.width) + "\" height=\"" + std::to_string(merged.height) +
                    "\" href=\"" + *dataUri + "\"/>\n")) {
          return Unexpected(outputTooLargeError());
        }
      }
    } else if (!emitChildrenWithClipping(*rootChildren, 1)) {
      return Unexpected(outputTooLargeError());
    }

    if (outputExceeded_) {
      return Unexpected(outputTooLargeError());
    }

    if (options_.importGlobalPathsAsHidden && !doc_.pathResources.empty()) {
      if (!append("  <g id=\"psd-paths\" display=\"none\">\n")) {
        return Unexpected(outputTooLargeError());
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
          return Unexpected(outputTooLargeError());
        }
      }
      if (!append("  </g>\n")) {
        return Unexpected(outputTooLargeError());
      }
    }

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

private:
  struct LayerNode {
    const PsdLayer* layer = nullptr;
    std::vector<LayerNode> children;
    bool isGroup = false;
  };

  PsdImportError outputTooLargeError() const {
    return PsdImportError{PsdImportErrorCode::OutputTooLarge, 0,
                          "Generated SVG exceeds maximum output size"};
  }

  bool append(std::string_view chunk) {
    if (chunk.size() > options_.limits.maxOutputSvgBytes ||
        body_.size() + defs_.size() > options_.limits.maxOutputSvgBytes - chunk.size()) {
      outputExceeded_ = true;
      return false;
    }
    body_.append(chunk);
    return true;
  }

  bool appendDef(std::string_view chunk) {
    if (chunk.size() > options_.limits.maxOutputSvgBytes ||
        body_.size() + defs_.size() > options_.limits.maxOutputSvgBytes - chunk.size()) {
      outputExceeded_ = true;
      return false;
    }
    defs_.append(chunk);
    return true;
  }

  std::string makeUniqueId(std::string_view rawName) {
    std::string base;
    base.reserve(std::min<size_t>(rawName.size(), 48));
    for (char ch : rawName) {
      if (IsAsciiAlnum(ch) || ch == '-' || ch == '_') {
        base.push_back(ch);
      } else if (ch == ' ' || ch == '.') {
        if (!base.empty() && base.back() != '-') {
          base.push_back('-');
        }
      }
      if (base.size() >= 48) {
        break;
      }
    }
    if (base.empty() || (!IsAsciiAlpha(base.front()) && base.front() != '_')) {
      base = "layer-" + base;
    }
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

  Expected<std::vector<LayerNode>, PsdImportError> BuildLayerTree() {
    std::vector<std::vector<LayerNode>> stack;
    stack.emplace_back();

    for (const PsdLayer& layer : doc_.layers) {
      if (layer.hasSectionDivider && layer.sectionDivider == PsdSectionDivider::BoundingDivider) {
        if (stack.size() - 1 >= options_.limits.maxGroupDepth) {
          return Unexpected(PsdImportError{PsdImportErrorCode::LimitExceeded, 0,
                                           "Layer group nesting depth exceeds limit"});
        }
        stack.emplace_back();
        continue;
      }

      if (layer.hasSectionDivider && (layer.sectionDivider == PsdSectionDivider::OpenFolder ||
                                      layer.sectionDivider == PsdSectionDivider::ClosedFolder)) {
        if (stack.size() <= 1) {
          AddWarning(&warnings_, options_.limits, "unmatched_group_divider",
                     "Ignored unmatched group header divider \"" + layer.name + "\"");
          continue;
        }
        LayerNode group;
        group.layer = &layer;
        group.children = std::move(stack.back());
        group.isGroup = true;
        stack.pop_back();
        stack.back().push_back(std::move(group));
        continue;
      }

      LayerNode leaf;
      leaf.layer = &layer;
      stack.back().push_back(std::move(leaf));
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

    if (doc_.layers.empty() && doc_.mergedImage.has_value()) {
      return std::vector<LayerNode>{};
    }
    return std::move(stack.back());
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

  void appendCommonAttrs(const PsdLayer& layer, bool includeFillOpacity, std::string* attrs) {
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
    if (layer.opacity < 255) {
      attrs->append(" opacity=\"");
      attrs->append(FormatDouble(static_cast<double>(layer.opacity) / 255.0));
      attrs->push_back('"');
    }
    if (includeFillOpacity && layer.fillOpacity < 255) {
      attrs->append(" fill-opacity=\"");
      attrs->append(FormatDouble(static_cast<double>(layer.fillOpacity) / 255.0));
      attrs->push_back('"');
    }
    bool blendSupported = true;
    const auto cssBlend = MapBlendModeToCss(layer.blendMode, &blendSupported);
    if (cssBlend) {
      attrs->append(" style=\"mix-blend-mode: ");
      attrs->append(*cssBlend);
      attrs->push_back('"');
    } else if (!blendSupported) {
      AddWarning(&warnings_, options_.limits, "unsupported_blend_mode",
                 "Unsupported blend mode \"" + layer.blendMode.str() + "\" on layer \"" +
                     layer.name + "\" rendered as normal");
    }
  }

  std::optional<std::string> emitGradientDef(const PsdGradient& grad) {
    if (grad.stops.empty()) {
      return std::nullopt;
    }
    const std::string id = nextDefId("grad");
    const double scale = grad.scalePercent / 100.0;
    const double ox = grad.offsetXPercent / 100.0;
    const double oy = grad.offsetYPercent / 100.0;

    std::string def;
    if (grad.type == PsdGradient::Type::Radial) {
      const double cx = 0.5 + ox;
      const double cy = 0.5 + oy;
      const double r = std::max(0.001, 0.5 * scale);
      def.append("    <radialGradient id=\"" + id + "\" cx=\"" + FormatDouble(cx) + "\" cy=\"" +
                 FormatDouble(cy) + "\" r=\"" + FormatDouble(r) + "\">\n");
    } else {
      // SPEC: Photoshop gradient 0 deg points right and +90 deg points up (invert sin for SVG
      // Y-down).
      const double rad = grad.angleDegrees * kPi / 180.0;
      const double dx = 0.5 * scale * std::cos(rad);
      const double dy = -0.5 * scale * std::sin(rad);
      const double cx = 0.5 + ox;
      const double cy = 0.5 + oy;
      def.append("    <linearGradient id=\"" + id + "\" x1=\"" + FormatDouble(cx - dx) +
                 "\" y1=\"" + FormatDouble(cy - dy) + "\" x2=\"" + FormatDouble(cx + dx) +
                 "\" y2=\"" + FormatDouble(cy + dy) + "\">\n");
    }

    for (const PsdGradientStop& stop : grad.stops) {
      def.append("      <stop offset=\"" + FormatDouble(stop.offset) + "\" stop-color=\"" +
                 FormatHexColor(stop.color) + "\"");
      if (stop.color.a < 255) {
        def.append(" stop-opacity=\"" + FormatDouble(static_cast<double>(stop.color.a) / 255.0) +
                   "\"");
      }
      def.append("/>\n");
    }
    def.append(grad.type == PsdGradient::Type::Radial ? "    </radialGradient>\n"
                                                      : "    </linearGradient>\n");
    if (!appendDef(def)) {
      return std::nullopt;
    }
    return id;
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
      return std::nullopt;
    }
    const size_t remainingBudget = options_.limits.maxTotalRasterEmbedBytes - totalRasterBytes_;
    auto png = EncodeRgba8Png(image->width, image->height, image->rgba, remainingBudget);
    if (!png) {
      if (png.error().code == PsdImportErrorCode::LimitExceeded) {
        rasterBudgetExhausted_ = true;
      }
      AddWarning(&warnings_, options_.limits, "raster_encode_skipped", png.error().message);
      return std::nullopt;
    }
    totalRasterBytes_ += png->size();
    std::string uri = "data:image/png;base64," + EncodeBase64Data(*png);
    const auto [inserted, ok] = pngUriCache_.emplace(image, std::move(uri));
    (void)ok;
    return inserted->second;
  }

  std::string buildGeometryElement(const PsdLayer& layer, std::string_view attrs,
                                   bool forClipPath) {
    const bool maskInverted =
        layer.vectorMask && !layer.vectorMask->disabled && layer.vectorMask->invert;
    if (!maskInverted && layer.originShape && !layer.originShape->invalidated) {
      const PsdOriginShape& shape = *layer.originShape;
      const double w = shape.right - shape.left;
      const double h = shape.bottom - shape.top;
      if (w > 0.0 && h > 0.0) {
        if (shape.kind == PsdOriginShape::Kind::Rectangle) {
          return "<rect" + std::string(attrs) + " x=\"" + FormatDouble(shape.left) + "\" y=\"" +
                 FormatDouble(shape.top) + "\" width=\"" + FormatDouble(w) + "\" height=\"" +
                 FormatDouble(h) + "\"/>";
        }
        if (shape.kind == PsdOriginShape::Kind::RoundedRectangle && HasEqualCornerRadii(shape)) {
          std::string el = "<rect" + std::string(attrs) + " x=\"" + FormatDouble(shape.left) +
                           "\" y=\"" + FormatDouble(shape.top) + "\" width=\"" + FormatDouble(w) +
                           "\" height=\"" + FormatDouble(h) + "\"";
          if (shape.radiusTopLeft > 0.0) {
            el += " rx=\"" + FormatDouble(shape.radiusTopLeft) + "\" ry=\"" +
                  FormatDouble(shape.radiusTopLeft) + "\"";
          }
          el += "/>";
          return el;
        }
        if (shape.kind == PsdOriginShape::Kind::Ellipse) {
          return "<ellipse" + std::string(attrs) + " cx=\"" + FormatDouble(shape.left + w * 0.5) +
                 "\" cy=\"" + FormatDouble(shape.top + h * 0.5) + "\" rx=\"" +
                 FormatDouble(w * 0.5) + "\" ry=\"" + FormatDouble(h * 0.5) + "\"/>";
        }
      }
    }
    if (layer.vectorMask && !layer.vectorMask->disabled) {
      const std::string d = PsdPathToSvgD(*layer.vectorMask, doc_.width, doc_.height);
      if (!d.empty()) {
        std::string fullD = d;
        std::string extraRule;
        if (layer.vectorMask->invert) {
          if (!forClipPath) {
            AddWarning(&warnings_, options_.limits, "inverted_vector_mask",
                       "Inverted vector mask on layer \"" + layer.name + "\" emitted with evenodd");
          }
          fullD = "M0 0 H" + std::to_string(doc_.width) + " V" + std::to_string(doc_.height) +
                  " H0 Z " + d;
          extraRule = forClipPath ? " clip-rule=\"evenodd\"" : " fill-rule=\"evenodd\"";
        }
        return "<path" + std::string(attrs) + " d=\"" + fullD + "\"" + extraRule + "/>";
      }
    }
    return "";
  }

  std::optional<std::string> emitClipOrMaskForBase(const PsdLayer& baseLayer,
                                                   bool* outIsAlphaMask) {
    *outIsAlphaMask = false;
    const bool isShapeBase = (baseLayer.vectorMask && !baseLayer.vectorMask->disabled) ||
                             (baseLayer.originShape && !baseLayer.originShape->invalidated);
    if (isShapeBase) {
      const std::string geom = buildGeometryElement(baseLayer, "", /*forClipPath=*/true);
      if (!geom.empty()) {
        const std::string clipId = nextDefId("clip");
        if (!appendDef("    <clipPath id=\"" + clipId + "\">\n      " + geom +
                       "\n    </clipPath>\n")) {
          return std::nullopt;
        }
        return clipId;
      }
    }
    if (baseLayer.rasterImage) {
      if (const auto dataUri = getOrEncodePngDataUri(&*baseLayer.rasterImage)) {
        const std::string maskId = nextDefId("mask");
        *outIsAlphaMask = true;
        const PsdRasterImage& img = *baseLayer.rasterImage;
        if (!appendDef(
                "    <mask id=\"" + maskId +
                "\" mask-type=\"alpha\" maskUnits=\"userSpaceOnUse\" x=\"0\" y=\"0\" width=\"" +
                std::to_string(doc_.width) + "\" height=\"" + std::to_string(doc_.height) +
                "\">\n      <image x=\"" + std::to_string(img.left) + "\" y=\"" +
                std::to_string(img.top) + "\" width=\"" + std::to_string(img.width) +
                "\" height=\"" + std::to_string(img.height) + "\" href=\"" + *dataUri +
                "\"/>\n    </mask>\n")) {
          return std::nullopt;
        }
        return maskId;
      }
    }
    return std::nullopt;
  }

  std::optional<std::string> emitVectorMaskClip(const PsdLayer& layer) {
    if (!layer.vectorMask || layer.vectorMask->disabled) {
      return std::nullopt;
    }
    const std::string d = PsdPathToSvgD(*layer.vectorMask, doc_.width, doc_.height);
    if (d.empty()) {
      return std::nullopt;
    }
    const std::string clipId = nextDefId("vmask");
    std::string fullD = d;
    std::string rule;
    if (layer.vectorMask->invert) {
      fullD =
          "M0 0 H" + std::to_string(doc_.width) + " V" + std::to_string(doc_.height) + " H0 Z " + d;
      rule = " clip-rule=\"evenodd\"";
    }
    if (!appendDef("    <clipPath id=\"" + clipId + "\">\n      <path d=\"" + fullD + "\"" + rule +
                   "/>\n    </clipPath>\n")) {
      return std::nullopt;
    }
    return clipId;
  }

  bool emitPaintAttributes(const PsdLayer& layer, std::string* attrs) {
    const bool strokeDisablesFill = layer.vectorStroke && !layer.vectorStroke->fillEnabled;
    if (strokeDisablesFill) {
      attrs->append(" fill=\"none\"");
    } else if (layer.gradientFill) {
      const auto gradId = emitGradientDef(*layer.gradientFill);
      if (outputExceeded_) {
        return false;
      }
      if (gradId) {
        attrs->append(" fill=\"url(#" + *gradId + ")\"");
      } else {
        attrs->append(" fill=\"none\"");
      }
    } else if (layer.solidColorFill) {
      attrs->append(" fill=\"" + FormatHexColor(*layer.solidColorFill) + "\"");
    } else {
      attrs->append(" fill=\"none\"");
    }

    if (layer.vectorStroke && layer.vectorStroke->strokeEnabled) {
      const PsdVectorStroke& stroke = *layer.vectorStroke;
      if (stroke.gradient) {
        const auto gradId = emitGradientDef(*stroke.gradient);
        if (outputExceeded_) {
          return false;
        }
        if (gradId) {
          attrs->append(" stroke=\"url(#" + *gradId + ")\"");
        }
      } else if (stroke.solidColor) {
        attrs->append(" stroke=\"" + FormatHexColor(*stroke.solidColor) + "\"");
      } else {
        attrs->append(" stroke=\"#000000\"");
      }
      attrs->append(" stroke-width=\"" + FormatDouble(stroke.lineWidth) + "\"");
      if (stroke.opacity < 1.0) {
        attrs->append(" stroke-opacity=\"" + FormatDouble(stroke.opacity) + "\"");
      }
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
      if (!stroke.dashArray.empty()) {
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
    }
    return true;
  }

  bool emitChildrenWithClipping(const std::vector<LayerNode>& children, size_t indent) {
    size_t i = 0;
    while (i < children.size()) {
      const LayerNode& base = children[i];
      size_t clipEnd = i + 1;
      while (clipEnd < children.size() && children[clipEnd].layer != nullptr &&
             children[clipEnd].layer->clipping) {
        ++clipEnd;
      }
      if (!emitNode(base, indent)) {
        return false;
      }
      if (clipEnd > i + 1) {
        bool isAlphaMask = false;
        const auto maskOrClipId =
            base.layer != nullptr ? emitClipOrMaskForBase(*base.layer, &isAlphaMask) : std::nullopt;
        if (outputExceeded_) {
          return false;
        }
        const std::string pad(indent * 2, ' ');
        const std::string hiddenAttr =
            (base.layer != nullptr && base.layer->hidden) ? " display=\"none\"" : "";
        if (maskOrClipId) {
          if (!append(pad + (isAlphaMask ? "<g mask=\"url(#" : "<g clip-path=\"url(#") +
                      *maskOrClipId + ")\"" + hiddenAttr + ">\n")) {
            return false;
          }
          for (size_t j = i + 1; j < clipEnd; ++j) {
            if (!emitNode(children[j], indent + 1)) {
              return false;
            }
          }
          if (!append(pad + "</g>\n")) {
            return false;
          }
        } else {
          AddWarning(&warnings_, options_.limits, "clipping_base_unavailable",
                     "Could not build clipping geometry for layer group");
          for (size_t j = i + 1; j < clipEnd; ++j) {
            if (!emitNode(children[j], indent)) {
              return false;
            }
          }
        }
      }
      i = clipEnd;
    }
    return true;
  }

  bool emitTextLayer(const PsdLayer& layer, size_t indent) {
    if (!options_.importTextLayers || !layer.textData) {
      return true;
    }
    const PsdTextData& text = *layer.textData;
    std::string attrs;
    appendCommonAttrs(layer, /*includeFillOpacity=*/false, &attrs);
    const std::string pad(indent * 2, ' ');

    if (std::abs(text.xx - 1.0) > 1e-4 || std::abs(text.xy) > 1e-4 || std::abs(text.yx) > 1e-4 ||
        std::abs(text.yy - 1.0) > 1e-4 || std::abs(text.tx) > 1e-4 || std::abs(text.ty) > 1e-4) {
      attrs.append(" transform=\"matrix(" + FormatDouble(text.xx) + " " + FormatDouble(text.xy) +
                   " " + FormatDouble(text.yx) + " " + FormatDouble(text.yy) + " " +
                   FormatDouble(text.tx) + " " + FormatDouble(text.ty) + ")\"");
    }
    double fontSizePx = text.fontSizePoints.value_or(16.0) * (doc_.resolutionDpiX / 72.0);
    if (!std::isfinite(fontSizePx) || fontSizePx <= 0.0) {
      fontSizePx = 16.0;
    }
    attrs.append(" font-size=\"" + FormatDouble(fontSizePx) + "\"");
    if (text.fillColor) {
      attrs.append(" fill=\"" + FormatHexColor(*text.fillColor) + "\"");
    }
    const double combinedFillOpacity =
        (static_cast<double>(layer.fillOpacity) / 255.0) *
        (text.fillColor ? static_cast<double>(text.fillColor->a) / 255.0 : 1.0);
    if (combinedFillOpacity < 0.9999) {
      attrs.append(" fill-opacity=\"" + FormatDouble(combinedFillOpacity) + "\"");
    }
    if (text.fontName && !text.fontName->empty()) {
      attrs.append(" font-family=\"" + EscapeAttr(*text.fontName, &warnings_, options_.limits) +
                   "\"");
    }

    AddWarning(&warnings_, options_.limits, "approximate_text_layout",
               "Text layer \"" + layer.name + "\" imported with approximate font metrics");
    if (text.hadInvalidChars) {
      AddWarning(&warnings_, options_.limits, "xml_char_sanitized",
                 "Replaced invalid XML character in text content");
    }

    std::vector<std::string_view> lines;
    std::string_view remaining = text.text;
    while (!remaining.empty()) {
      const size_t cr = remaining.find('\r');
      const size_t lf = remaining.find('\n');
      const size_t br = std::min(cr, lf);
      if (br == std::string_view::npos) {
        lines.push_back(remaining);
        break;
      }
      lines.push_back(remaining.substr(0, br));
      if (br == cr && br + 1 < remaining.size() && remaining[br + 1] == '\n') {
        remaining.remove_prefix(br + 2);
      } else {
        remaining.remove_prefix(br + 1);
      }
    }
    if (lines.size() <= 1) {
      return append(pad + "<text" + attrs + ">" +
                    EscapeText(lines.empty() ? std::string_view{} : lines.front(),
                               text.hadInvalidChars, &warnings_, options_.limits) +
                    "</text>\n");
    }
    if (!append(pad + "<text" + attrs + ">\n")) {
      return false;
    }
    for (size_t i = 0; i < lines.size(); ++i) {
      const std::string tspan =
          pad + "  <tspan x=\"0\" dy=\"" +
          (i == 0 ? std::string("0") : FormatDouble(fontSizePx * 1.2)) + "\">" +
          EscapeText(lines[i], text.hadInvalidChars, &warnings_, options_.limits) + "</tspan>\n";
      if (!append(tspan)) {
        return false;
      }
    }
    return append(pad + "</text>\n");
  }

  bool emitNode(const LayerNode& node, size_t indent) {
    if (node.layer == nullptr) {
      return true;
    }
    const PsdLayer& layer = *node.layer;
    const std::string pad(indent * 2, ' ');

    if (node.isGroup) {
      std::string attrs;
      appendCommonAttrs(layer, /*includeFillOpacity=*/false, &attrs);
      const auto clipId = emitVectorMaskClip(layer);
      if (outputExceeded_) {
        return false;
      }
      if (clipId) {
        attrs.append(" clip-path=\"url(#" + *clipId + ")\"");
      }
      if (!append(pad + "<g" + attrs + ">\n")) {
        return false;
      }
      if (!emitChildrenWithClipping(node.children, indent + 1)) {
        return false;
      }
      return append(pad + "</g>\n");
    }

    if (layer.hasAdjustmentLayer || layer.hasPatternFill) {
      warnIfUnsupportedBlendMode(layer);
      return true;
    }

    if (layer.textData) {
      return emitTextLayer(layer, indent);
    }

    const bool hasShapeStyle = layer.solidColorFill.has_value() || layer.gradientFill.has_value() ||
                               layer.vectorStroke.has_value();
    const bool hasVector = (layer.vectorMask && !layer.vectorMask->disabled) ||
                           (layer.originShape && !layer.originShape->invalidated);
    if (hasVector && hasShapeStyle) {
      std::string attrs;
      appendCommonAttrs(layer, /*includeFillOpacity=*/true, &attrs);
      if (!emitPaintAttributes(layer, &attrs)) {
        return false;
      }
      const std::string geom = buildGeometryElement(layer, attrs, /*forClipPath=*/false);
      if (!geom.empty()) {
        return append(pad + geom + "\n");
      }
    }

    // SPEC: Solid/gradient fill layer without a vector mask fills the entire canvas.
    if (hasShapeStyle && !layer.rasterImage && !hasVector) {
      std::string attrs;
      appendCommonAttrs(layer, /*includeFillOpacity=*/true, &attrs);
      if (!emitPaintAttributes(layer, &attrs)) {
        return false;
      }
      return append(pad + "<rect" + attrs + " x=\"0\" y=\"0\" width=\"" +
                    std::to_string(doc_.width) + "\" height=\"" + std::to_string(doc_.height) +
                    "\"/>\n");
    }

    if (layer.rasterImage) {
      const auto dataUri = getOrEncodePngDataUri(&*layer.rasterImage);
      if (!dataUri) {
        return true;
      }
      std::string attrs;
      appendCommonAttrs(layer, /*includeFillOpacity=*/false, &attrs);
      const auto clipId = emitVectorMaskClip(layer);
      if (outputExceeded_) {
        return false;
      }
      if (clipId) {
        attrs.append(" clip-path=\"url(#" + *clipId + ")\"");
      }
      const PsdRasterImage& img = *layer.rasterImage;
      return append(pad + "<image" + attrs + " x=\"" + std::to_string(img.left) + "\" y=\"" +
                    std::to_string(img.top) + "\" width=\"" + std::to_string(img.width) +
                    "\" height=\"" + std::to_string(img.height) + "\" href=\"" + *dataUri +
                    "\"/>\n");
    }

    return true;
  }

  const PsdDocument& doc_;
  const PsdImportOptions& options_;
  std::vector<PsdImportWarning> warnings_;
  std::unordered_set<std::string> usedIds_;
  std::unordered_map<const PsdRasterImage*, std::string> pngUriCache_;
  std::string defs_;
  std::string body_;
  size_t defCounter_ = 0;
  size_t totalRasterBytes_ = 0;
  bool rasterBudgetExhausted_ = false;
  bool outputExceeded_ = false;
};

}  // namespace

bool IsPsdData(std::span<const uint8_t> bytes) {
  return bytes.size() >= 6 && bytes[0] == '8' && bytes[1] == 'B' && bytes[2] == 'P' &&
         bytes[3] == 'S' && bytes[4] == 0 && bytes[5] == 1;
}

Expected<PsdImportResult, PsdImportError> ConvertPsdDocumentToSvg(const PsdDocument& doc,
                                                                  const PsdImportOptions& options) {
  SvgBuilder builder(doc, options);
  return builder.build();
}

Expected<PsdImportResult, PsdImportError> ImportPsdToSvg(std::span<const uint8_t> bytes,
                                                         const PsdImportOptions& options) {
  auto doc = ParsePsdDocument(bytes, options);
  if (!doc) {
    return Unexpected(std::move(doc).error());
  }
  return ConvertPsdDocumentToSvg(*doc, options);
}

}  // namespace donner::editor::psd_import
