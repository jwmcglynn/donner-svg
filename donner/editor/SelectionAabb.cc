#include "donner/editor/SelectionAabb.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <string_view>
#include <type_traits>
#include <variant>

#include "donner/base/Path.h"
#include "donner/base/Transform.h"
#include "donner/base/parser/NumberParser.h"
#include "donner/base/xml/XMLNode.h"
#include "donner/svg/DonnerController.h"
#include "donner/svg/ElementType.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGGeometryElement.h"
#include "donner/svg/SVGImageElement.h"
#include "donner/svg/SVGTextElement.h"
#include "donner/svg/SVGUseElement.h"
#include "donner/svg/core/NonScalingStroke.h"
#include "donner/svg/core/Stroke.h"
#include "donner/svg/core/VectorEffect.h"
#include "donner/svg/properties/PropertyRegistry.h"

namespace donner::editor {

namespace {

// INVARIANT: Definition subtrees are pruned so their uninstantiated contents get no chrome.
bool IsNonRenderedContainer(svg::ElementType type) {
  switch (type) {
    case svg::ElementType::Defs:
    case svg::ElementType::ClipPath:
    case svg::ElementType::Mask:
    case svg::ElementType::Filter:
    case svg::ElementType::Pattern:
    case svg::ElementType::LinearGradient:
    case svg::ElementType::RadialGradient:
    case svg::ElementType::Symbol:
    case svg::ElementType::Marker:
    case svg::ElementType::Style: return true;
    default: return false;
  }
}

// INVARIANT: Skip incomplete handles before reading tree links or type fields.
std::optional<svg::ElementType> TryLiveSvgType(const svg::SVGElement& element) {
  if (!xml::XMLNode::TryCast(element.entityHandle())) {
    return std::nullopt;
  }
  return element.tryType();
}

bool HasLiveSvgTreeComponents(const svg::SVGElement& element) {
  return TryLiveSvgType(element).has_value();
}

LineCap ToLineCap(svg::StrokeLinecap cap) {
  switch (cap) {
    case svg::StrokeLinecap::Butt: return LineCap::Butt;
    case svg::StrokeLinecap::Round: return LineCap::Round;
    case svg::StrokeLinecap::Square: return LineCap::Square;
  }
  return LineCap::Butt;
}

LineJoin ToLineJoin(svg::StrokeLinejoin join) {
  switch (join) {
    case svg::StrokeLinejoin::Miter: return LineJoin::Miter;
    case svg::StrokeLinejoin::Round: return LineJoin::Round;
    case svg::StrokeLinejoin::Bevel: return LineJoin::Bevel;
  }
  return LineJoin::Miter;
}

bool StrokeIsPatternPainted(const svg::PropertyRegistry& style, svg::SVGElement element) {
  const svg::PaintServer stroke = style.stroke.get().value();
  const auto* reference = std::get_if<svg::PaintServer::ElementReference>(&stroke.value);
  if (reference == nullptr) {
    return false;
  }

  const std::optional<svg::SVGElement> target =
      element.ownerDocument().resolveFragment(reference->reference.href);
  return target.has_value() && target->tryType() == svg::ElementType::Pattern;
}

bool HasNonScalingStroke(const svg::PropertyRegistry& style) {
  return style.vectorEffect.getOr(svg::VectorEffect::None) == svg::VectorEffect::NonScalingStroke;
}

svg::NonScalingStrokeMode ElementStrokeMode(const svg::PropertyRegistry& style,
                                            const svg::SVGElement& element,
                                            const Transform2d& hostFromElement,
                                            bool geometryMustStayLocal) {
  return svg::ResolveNonScalingStrokeMode(
      style.vectorEffect.getOr(svg::VectorEffect::None), hostFromElement,
      geometryMustStayLocal || StrokeIsPatternPainted(style, element));
}

/// Root viewBox and root transform of \p element's document, or identity when they cannot be mapped
/// back.
Transform2d CanvasFromDocument(svg::SVGElement element) {
  const Transform2d canvasFromDocument = element.ownerDocument().canvasFromDocumentTransform();
  return std::isnormal(canvasFromDocument.determinant()) ? canvasFromDocument : Transform2d();
}

/// Maps the space of `elementFromWorld()` to the host space, where a non-scaling stroke has its
/// authored width. The content of a resource element has its own space, not the canvas.
Transform2d HostFromDocument(const svg::SVGElement& element) {
  for (auto ancestor = element.parentElement(); ancestor.has_value();
       ancestor = ancestor->parentElement()) {
    const auto type = ancestor->tryType();
    if (type == svg::ElementType::Pattern || type == svg::ElementType::Mask ||
        type == svg::ElementType::ClipPath || type == svg::ElementType::Marker) {
      return Transform2d();
    }
  }
  return CanvasFromDocument(element);
}

/// Document-space bounds of the outline of \p centerlineLocal, or nullopt when nothing is stroked.
/// The width in \p style is the authored one.
std::optional<Box2d> StrokeBoundsInDocument(const Path& centerlineLocal, StrokeStyle style,
                                            svg::NonScalingStrokeMode mode,
                                            const Transform2d& documentFromGeometry,
                                            const Transform2d& hostFromDocument) {
  const Transform2d hostFromGeometry = documentFromGeometry * hostFromDocument;
  style.width = svg::EffectiveStrokeWidth(style.width, mode, hostFromGeometry);
  if (style.width <= 0.0) {
    return std::nullopt;
  }

  // INVARIANT: Expand host-space strokes after transforming the centerline to preserve width.
  const bool strokeInHostSpace = mode == svg::NonScalingStrokeMode::HostSpace;
  const Path source =
      strokeInHostSpace ? centerlineLocal.transformed(hostFromGeometry) : centerlineLocal;

  // INVARIANT: Use a fixed tolerance to keep document-space bounds independent of view zoom.
  const Path outline = source.strokeToFill(style, Path::kLocalFlattenTolerance);
  if (outline.empty()) {
    return std::nullopt;
  }
  return outline.transformedBounds(strokeInHostSpace ? hostFromDocument.inverse()
                                                     : documentFromGeometry);
}

std::optional<svg::SVGElement> SafeFirstChild(const svg::SVGElement& element) {
  if (!HasLiveSvgTreeComponents(element)) {
    return std::nullopt;
  }

  return element.firstChild();
}

std::optional<svg::SVGElement> SafeNextSibling(const svg::SVGElement& element) {
  if (!xml::XMLNode::TryCast(element.entityHandle()).has_value()) {
    return std::nullopt;
  }

  return element.nextSibling();
}

template <typename Element>
void CollectRenderableLeaves(const svg::SVGElement& root, std::vector<Element>& out,
                             bool allowSymbolRoot = false) {
  const auto type = TryLiveSvgType(root);
  if (!type ||
      (IsNonRenderedContainer(*type) && !(allowSymbolRoot && *type == svg::ElementType::Symbol))) {
    return;
  }

  if (root.isa<Element>()) {
    out.push_back(root.cast<Element>());
    return;
  }

  // INVARIANT: Preserve authored geometry below text and images. Text and image collectors stop
  // at all three leaf types so nested content does not get its own text or image frame.
  if constexpr (!std::is_same_v<Element, svg::SVGGeometryElement>) {
    if (svg::SVGGeometryElement::IsBaseOf(*type) || *type == svg::ElementType::Text ||
        *type == svg::ElementType::Image) {
      return;
    }
  }

  for (auto child = SafeFirstChild(root); child.has_value();) {
    svg::SVGElement current = *child;
    child = SafeNextSibling(current);
    // INVARIANT: Only a focus root can open a symbol. Nested definitions need their own use.
    CollectRenderableLeaves(current, out);
  }
}

std::optional<double> ParseNumericAttribute(const svg::SVGElement& element, std::string_view name) {
  const std::optional<RcString> value = element.getAttribute(name);
  if (!value.has_value()) {
    return std::nullopt;
  }
  const auto result = ::donner::parser::NumberParser::Parse(std::string_view(*value));
  if (result.hasError()) {
    return std::nullopt;
  }
  return result.result().number;
}

Box2d TextWorldAabbOfLocalRect(const svg::SVGTextElement& text, const Box2d& localRect) {
  const Transform2d documentFromText = text.elementFromWorld();
  const std::array<Vector2d, 4> corners = {
      localRect.topLeft, Vector2d(localRect.bottomRight.x, localRect.topLeft.y),
      localRect.bottomRight, Vector2d(localRect.topLeft.x, localRect.bottomRight.y)};
  Box2d worldRect = Box2d::CreateEmpty(documentFromText.transformPosition(corners[0]));
  for (std::size_t i = 1; i < corners.size(); ++i) {
    worldRect.addPoint(documentFromText.transformPosition(corners[i]));
  }
  return worldRect;
}

template <typename Visitor>
void VisitRenderableUsesImpl(const svg::SVGElement& node, Visitor&& visitor) {
  if (!HasLiveSvgTreeComponents(node) || IsNonRenderedContainer(node.type())) {
    return;
  }
  if (node.isa<svg::SVGUseElement>()) {
    visitor(node);
    return;
  }
  for (auto child = SafeFirstChild(node); child; child = SafeNextSibling(*child)) {
    VisitRenderableUsesImpl(*child, visitor);
  }
}

void MergeRenderableWorldBounds(const svg::SVGElement& root, BoundsCoverage coverage,
                                std::optional<Box2d>& merged) {
  const auto mergeBox = [&](const std::optional<Box2d>& box) {
    if (box) {
      merged = merged ? Box2d::Union(*merged, *box) : *box;
    }
  };
  for (const auto& geometry : CollectRenderableGeometry(root)) {
    mergeBox(GeometryWorldFrameBounds(geometry, coverage));
  }
  for (const auto& text : CollectRenderableTextRoots(root)) {
    mergeBox(TextWorldFrameBounds(text, coverage));
  }
  for (const auto& image : CollectRenderableImages(root)) {
    mergeBox(ImageWorldFrameBounds(image));
  }
  for (const Box2d& bounds : CollectRenderableUseBounds(root, coverage)) {
    mergeBox(bounds);
  }
}

std::optional<Box2d> UseWorldFrameBounds(const svg::SVGUseElement& use, BoundsCoverage coverage) {
  return coverage == BoundsCoverage::Paint ? use.worldBounds() : use.worldFillBounds();
}

bool AppendRenderableLeafBounds(const svg::SVGElement& element, bool collect,
                                BoundsCoverage coverage, std::vector<Box2d>& out) {
  std::optional<Box2d> bounds;
  if (element.isa<svg::SVGGeometryElement>()) {
    if (collect) {
      bounds = GeometryWorldFrameBounds(element.cast<svg::SVGGeometryElement>(), coverage);
    }
  } else if (element.isa<svg::SVGTextElement>()) {
    if (collect) {
      bounds = TextWorldFrameBounds(element.cast<svg::SVGTextElement>(), coverage);
    }
  } else if (element.isa<svg::SVGImageElement>()) {
    if (collect) {
      bounds = ImageWorldFrameBounds(element.cast<svg::SVGImageElement>());
    }
  } else if (const auto use = element.tryCast<svg::SVGUseElement>()) {
    if (collect) {
      bounds = UseWorldFrameBounds(*use, coverage);
    }
  } else {
    return false;
  }
  if (bounds.has_value()) {
    out.push_back(*bounds);
  }
  return true;
}

void CollectStationaryBounds(const svg::SVGElement& node, std::span<const svg::SVGElement> moving,
                             std::vector<Box2d>& out) {
  if (!HasLiveSvgTreeComponents(node) || IsNonRenderedContainer(node.type()) ||
      std::ranges::find(moving, node) != moving.end()) {
    return;
  }
  if (AppendRenderableLeafBounds(node, /*collect=*/true, BoundsCoverage::Shape, out)) {
    return;
  }
  for (auto child = SafeFirstChild(node); child; child = SafeNextSibling(*child)) {
    CollectStationaryBounds(*child, moving, out);
  }
}

void CollectStationaryElements(const svg::SVGElement& node, std::span<const svg::SVGElement> moving,
                               std::vector<svg::SVGElement>& out) {
  if (!HasLiveSvgTreeComponents(node) || IsNonRenderedContainer(node.type()) ||
      std::ranges::find(moving, node) != moving.end()) {
    return;
  }
  if (node.isa<svg::SVGGeometryElement>() || node.isa<svg::SVGTextElement>() ||
      node.isa<svg::SVGImageElement>() || node.isa<svg::SVGUseElement>()) {
    out.push_back(node);
    return;
  }
  for (auto child = SafeFirstChild(node); child; child = SafeNextSibling(*child)) {
    CollectStationaryElements(*child, moving, out);
  }
}

void CollectLaterRenderableBoundsImpl(const svg::SVGElement& root, const svg::SVGElement& selected,
                                      bool& afterSelected, std::vector<Box2d>& out) {
  if (!HasLiveSvgTreeComponents(root) || IsNonRenderedContainer(root.type())) {
    return;
  }
  if (root == selected) {
    afterSelected = true;
    return;
  }
  if (AppendRenderableLeafBounds(root, afterSelected, BoundsCoverage::Paint, out)) {
    return;
  }

  for (auto child = SafeFirstChild(root); child.has_value();) {
    svg::SVGElement current = *child;
    child = SafeNextSibling(current);
    CollectLaterRenderableBoundsImpl(current, selected, afterSelected, out);
  }
}

}  // namespace

std::vector<svg::SVGGeometryElement> CollectRenderableGeometry(const svg::SVGElement& root) {
  std::vector<svg::SVGGeometryElement> out;
  root.withReadAccess([&out, &root](svg::DocumentReadAccess&, EntityHandle) {
    CollectRenderableLeaves(root, out);
  });
  return out;
}

std::vector<svg::SVGTextElement> CollectRenderableTextRoots(const svg::SVGElement& root) {
  std::vector<svg::SVGTextElement> out;
  root.withReadAccess([&out, &root](svg::DocumentReadAccess&, EntityHandle) {
    CollectRenderableLeaves(root, out);
  });
  return out;
}

std::vector<svg::SVGImageElement> CollectRenderableImages(const svg::SVGElement& root) {
  std::vector<svg::SVGImageElement> out;
  root.withReadAccess([&out, &root](svg::DocumentReadAccess&, EntityHandle) {
    CollectRenderableLeaves(root, out);
  });
  return out;
}

std::vector<Box2d> CollectRenderableUseBounds(const svg::SVGElement& root,
                                              BoundsCoverage coverage) {
  std::vector<Box2d> out;
  root.withWriteAccess([&](svg::DocumentWriteAccess&, EntityHandle) {
    VisitRenderableUsesImpl(root, [&](const svg::SVGElement& element) {
      if (const auto bounds = UseWorldFrameBounds(element.cast<svg::SVGUseElement>(), coverage)) {
        out.push_back(*bounds);
      }
    });
  });
  return out;
}

std::optional<Box2d> ImageLocalFrameBounds(const svg::SVGImageElement& image) {
  const Transform2d worldFromImage = image.elementFromWorld();
  const double det = worldFromImage.determinant();
  if (!std::isfinite(det) || det == 0.0) {
    return std::nullopt;
  }
  return image.computedBounds();
}

std::optional<Box2d> ImageWorldFrameBounds(const svg::SVGImageElement& image) {
  return image.worldBounds();
}

std::optional<Box2d> GeometryWorldFrameBounds(const svg::SVGGeometryElement& geometry,
                                              BoundsCoverage coverage) {
  std::optional<Box2d> result = geometry.worldBounds();
  if (coverage == BoundsCoverage::Shape) {
    return result;
  }
  const svg::PropertyRegistry style = geometry.getComputedStyle();
  if (style.stroke.get().value().is<svg::PaintServer::None>()) {
    return result;
  }

  const std::optional<Path> spline = geometry.computedSpline();
  if (!spline.has_value() || spline->empty()) {
    return result;
  }

  const Transform2d documentFromGeometry = geometry.elementFromWorld();
  const Transform2d hostFromDocument =
      HasNonScalingStroke(style) ? HostFromDocument(geometry) : Transform2d();
  const svg::NonScalingStrokeMode strokeMode =
      ElementStrokeMode(style, geometry, documentFromGeometry * hostFromDocument,
                        /*geometryMustStayLocal=*/false);

  StrokeStyle strokeStyle;
  strokeStyle.width = geometry.computedStrokeWidth();
  strokeStyle.cap = ToLineCap(style.strokeLinecap.get().value());
  strokeStyle.join = ToLineJoin(style.strokeLinejoin.get().value());
  strokeStyle.miterLimit = style.strokeMiterlimit.get().value();

  const std::optional<Box2d> strokeBounds = StrokeBoundsInDocument(
      *spline, strokeStyle, strokeMode, documentFromGeometry, hostFromDocument);
  if (strokeBounds.has_value()) {
    result = result.has_value() ? Box2d::Union(*result, *strokeBounds) : *strokeBounds;
  }
  return result;
}

std::optional<Box2d> TextWorldInkBounds(const svg::SVGTextElement& text) {
  const Box2d inkLocal = text.inkBoundingBox();
  if (inkLocal.isEmpty()) {
    return std::nullopt;
  }

  return TextWorldAabbOfLocalRect(text, inkLocal);
}

std::optional<Box2d> AuthoredTextBoxLocal(const svg::SVGTextElement& text) {
  const std::optional<double> boxWidth = ParseNumericAttribute(text, "data-donner-text-box-width");
  const std::optional<double> boxHeight =
      ParseNumericAttribute(text, "data-donner-text-box-height");
  if (!boxWidth.has_value() || !boxHeight.has_value()) {
    return std::nullopt;
  }

  // INVARIANT: Preserve the baseline-relative fallback for old box text. An authored frame origin
  // lets a top-edge resize leave the baseline in place.
  const double fontSize = ParseNumericAttribute(text, "font-size").value_or(16.0);
  const Vector2d legacyTopLeft(ParseNumericAttribute(text, "x").value_or(0.0),
                               ParseNumericAttribute(text, "y").value_or(0.0) - fontSize);
  const Vector2d topLeft(
      ParseNumericAttribute(text, "data-donner-text-box-x").value_or(legacyTopLeft.x),
      ParseNumericAttribute(text, "data-donner-text-box-y").value_or(legacyTopLeft.y));
  return Box2d(topLeft, topLeft + Vector2d(*boxWidth, *boxHeight));
}

std::optional<Box2d> TextOccurrenceFrameLocal(
    const svg::SVGTextElement& text,
    const svg::DonnerController::TextOccurrenceGeometry& occurrence,
    const Transform2d& documentFromText, BoundsCoverage coverage) {
  std::optional<Box2d> frame = AuthoredTextBoxLocal(text);
  if (!frame && !occurrence.frame.isEmpty()) {
    frame = occurrence.frame;
  }
  if (!frame) {
    return std::nullopt;
  }
  if (coverage == BoundsCoverage::Shape || !occurrence.strokePainted ||
      occurrence.inkBounds.isEmpty()) {
    return frame;
  }
  // INVARIANT: The use places the occurrence, so its host is the canvas wherever the source is.
  const Transform2d hostFromText = documentFromText * CanvasFromDocument(text);
  const svg::NonScalingStrokeMode mode = svg::ResolveNonScalingStrokeMode(
      occurrence.vectorEffect, hostFromText, /*geometryMustStayLocal=*/true);
  const double width = svg::EffectiveStrokeWidth(occurrence.strokeWidth, mode, hostFromText);
  const double padding = svg::StrokeCullHalfExtent(
      width, occurrence.strokeLinecap, occurrence.strokeLinejoin, occurrence.strokeMiterlimit);
  if (width > 0.0 && std::isfinite(padding)) {
    frame->addBox(occurrence.inkBounds.inflatedBy(padding));
  }
  return frame;
}

namespace {

std::optional<Box2d> TextFrameLocal(const svg::SVGTextElement& text) {
  if (const std::optional<Box2d> authored = AuthoredTextBoxLocal(text)) {
    return authored;
  }
  const Box2d objectLocal = text.objectBoundingBox();
  return objectLocal.isEmpty() ? std::nullopt : std::make_optional(objectLocal);
}

}  // namespace

std::optional<Box2d> TextWorldFrameBounds(const svg::SVGTextElement& text,
                                          BoundsCoverage coverage) {
  std::optional<Box2d> frameLocal = TextFrameLocal(text);
  if (!frameLocal.has_value()) {
    return std::nullopt;
  }
  if (coverage == BoundsCoverage::Shape) {
    return TextWorldAabbOfLocalRect(text, *frameLocal);
  }

  const svg::PropertyRegistry style = text.getComputedStyle();
  if (!style.stroke.get().value().is<svg::PaintServer::None>()) {
    // INVARIANT: Expand in glyph space to match the rendered text outline.
    const Transform2d hostFromText = HasNonScalingStroke(style)
                                         ? text.elementFromWorld() * HostFromDocument(text)
                                         : text.elementFromWorld();
    const double strokeWidth = svg::EffectiveStrokeWidth(
        text.computedStrokeWidth(),
        ElementStrokeMode(style, text, hostFromText, /*geometryMustStayLocal=*/true), hostFromText);
    if (strokeWidth > 0.0) {
      const Box2d inkLocal = text.inkBoundingBox();
      if (!inkLocal.isEmpty()) {
        const double padding = svg::StrokeCullHalfExtent(
            strokeWidth, style.strokeLinecap.get().value(), style.strokeLinejoin.get().value(),
            style.strokeMiterlimit.get().value());
        if (std::isfinite(padding)) {
          frameLocal->addBox(inkLocal.inflatedBy(padding));
        }
      }
    }
  }

  return TextWorldAabbOfLocalRect(text, *frameLocal);
}

std::vector<Box2d> SnapshotSelectionWorldBounds(std::span<const svg::SVGElement> selection,
                                                BoundsCoverage coverage) {
  std::vector<Box2d> bounds;
  bounds.reserve(selection.size());
  for (const auto& element : selection) {
    std::optional<Box2d> merged;
    element.withWriteAccess([&](svg::DocumentWriteAccess&, EntityHandle) {
      MergeRenderableWorldBounds(element, coverage, merged);
    });
    if (merged.has_value()) {
      bounds.push_back(*merged);
    }
  }

  return bounds;
}

namespace {

/// Bounds of one leaf without its stroke after @p documentFromSourceDocument.
std::optional<Box2d> TransformedShapeBounds(const svg::SVGGeometryElement& geometry,
                                            const Transform2d& documentFromSourceDocument) {
  const std::optional<Path> spline = geometry.computedSpline();
  if (!geometry.worldBounds().has_value() || !spline.has_value() || spline->empty()) {
    return std::nullopt;
  }
  return spline->transformedBounds(geometry.elementFromWorld() * documentFromSourceDocument);
}

std::optional<Box2d> TransformedShapeBounds(const svg::SVGTextElement& text,
                                            const Transform2d& documentFromSourceDocument) {
  const std::optional<Box2d> frameLocal = TextFrameLocal(text);
  if (!frameLocal.has_value()) {
    return std::nullopt;
  }
  return (text.elementFromWorld() * documentFromSourceDocument).transformBox(*frameLocal);
}

std::optional<Box2d> TransformedShapeBounds(const svg::SVGImageElement& image,
                                            const Transform2d& documentFromSourceDocument) {
  if (!ImageWorldFrameBounds(image).has_value()) {
    return std::nullopt;
  }
  const std::optional<Box2d> frameLocal = ImageLocalFrameBounds(image);
  if (!frameLocal.has_value()) {
    return std::nullopt;
  }
  return (image.elementFromWorld() * documentFromSourceDocument).transformBox(*frameLocal);
}

void MergeBounds(const std::optional<Box2d>& bounds, std::optional<Box2d>& merged) {
  if (bounds.has_value()) {
    merged = merged.has_value() ? Box2d::Union(*merged, *bounds) : *bounds;
  }
}

/// Bounds of one instantiated geometry. \p use places it on the canvas.
Box2d OccurrenceLeafBounds(const svg::SVGGeometryElement& geometry,
                           const svg::SVGGraphicsElement& use,
                           const svg::DonnerController::OccurrenceGeometry& occurrence,
                           BoundsCoverage coverage) {
  Box2d bounds = occurrence.pathLocal.transformedBounds(occurrence.worldFromGeometry);
  const svg::DonnerController::OccurrenceComputedStyle& style = occurrence.style;
  if (coverage == BoundsCoverage::Shape || !style.strokePainted) {
    return bounds;
  }
  const Transform2d hostFromDocument = style.vectorEffect == svg::VectorEffect::NonScalingStroke
                                           ? HostFromDocument(use)
                                           : Transform2d();
  const svg::NonScalingStrokeMode mode = svg::ResolveNonScalingStrokeMode(
      style.vectorEffect, occurrence.worldFromGeometry * hostFromDocument,
      /*geometryMustStayLocal=*/StrokeIsPatternPainted(geometry.getComputedStyle(), geometry));
  StrokeStyle strokeStyle;
  strokeStyle.width = style.strokeWidth;
  strokeStyle.cap = ToLineCap(style.strokeLinecap);
  strokeStyle.join = ToLineJoin(style.strokeLinejoin);
  strokeStyle.miterLimit = style.strokeMiterlimit;
  if (const std::optional<Box2d> strokeBounds =
          StrokeBoundsInDocument(occurrence.pathLocal, strokeStyle, mode,
                                 occurrence.worldFromGeometry, hostFromDocument)) {
    bounds.addBox(*strokeBounds);
  }
  return bounds;
}

std::optional<Box2d> OccurrenceGeometryBounds(svg::DonnerController& controller,
                                              const svg::SVGGraphicsElement& use,
                                              const svg::SVGElement& selected,
                                              BoundsCoverage coverage) {
  std::vector<svg::SVGGeometryElement> geometries;
  CollectRenderableLeaves(selected, geometries, /*allowSymbolRoot=*/true);
  std::vector<svg::SVGElement> elements(geometries.begin(), geometries.end());
  const auto occurrenceGeometries = controller.occurrenceGeometries(use, elements);
  std::optional<Box2d> merged;
  for (std::size_t i = 0; i < geometries.size(); ++i) {
    for (const auto& occurrence : occurrenceGeometries[i]) {
      MergeBounds(OccurrenceLeafBounds(geometries[i], use, occurrence, coverage), merged);
    }
  }
  return merged;
}

}  // namespace

std::vector<Box2d> SnapshotSelectionWorldBoundsTransformed(
    std::span<const svg::SVGElement> selection, const Transform2d& documentFromSourceDocument) {
  std::vector<Box2d> result;
  result.reserve(selection.size());
  for (const svg::SVGElement& element : selection) {
    std::optional<Box2d> merged;
    element.withWriteAccess([&](svg::DocumentWriteAccess&, EntityHandle) {
      for (const auto& geometry : CollectRenderableGeometry(element)) {
        MergeBounds(TransformedShapeBounds(geometry, documentFromSourceDocument), merged);
      }
      for (const auto& text : CollectRenderableTextRoots(element)) {
        MergeBounds(TransformedShapeBounds(text, documentFromSourceDocument), merged);
      }
      for (const auto& image : CollectRenderableImages(element)) {
        MergeBounds(TransformedShapeBounds(image, documentFromSourceDocument), merged);
      }
      for (const Box2d& bounds : CollectRenderableUseBounds(element)) {
        MergeBounds(documentFromSourceDocument.transformBox(bounds), merged);
      }
    });
    if (merged.has_value()) {
      result.push_back(*merged);
    }
  }
  return result;
}

std::vector<Box2d> SnapshotSelectionWorldBoundsForUse(std::span<const svg::SVGElement> selection,
                                                      svg::SVGGraphicsElement use,
                                                      const Transform2d& documentFromSourceDocument,
                                                      BoundsCoverage coverage) {
  svg::DonnerController controller(use.ownerDocument());
  std::vector<Box2d> result;
  result.reserve(selection.size());
  for (const svg::SVGElement& selected : selection) {
    std::optional<Box2d> merged;
    MergeBounds(OccurrenceGeometryBounds(controller, use, selected, coverage), merged);
    std::vector<svg::SVGTextElement> textRoots;
    CollectRenderableLeaves(selected, textRoots, /*allowSymbolRoot=*/true);
    for (const svg::SVGTextElement& text : textRoots) {
      if (const auto occurrence = controller.textOccurrenceGeometry(use, text); occurrence) {
        const Transform2d documentFromText = text.elementFromWorld() * documentFromSourceDocument;
        if (const auto frame =
                TextOccurrenceFrameLocal(text, *occurrence, documentFromText, coverage)) {
          MergeBounds(documentFromText.transformBox(*frame), merged);
        }
      }
    }
    std::vector<svg::SVGImageElement> images;
    CollectRenderableLeaves(selected, images, /*allowSymbolRoot=*/true);
    for (const svg::SVGImageElement& image : images) {
      MergeBounds(TransformedShapeBounds(image, documentFromSourceDocument), merged);
    }
    std::vector<svg::SVGElement> nestedUses;
    selected.withReadAccess([&](svg::DocumentReadAccess&, EntityHandle) {
      VisitRenderableUsesImpl(
          selected, [&](const svg::SVGElement& element) { nestedUses.push_back(element); });
    });
    for (const auto& bounds : controller.occurrenceWorldBounds(
             use, nestedUses, /*includeStroke=*/coverage == BoundsCoverage::Paint)) {
      MergeBounds(bounds, merged);
    }
    if (merged) {
      result.push_back(*merged);
    }
  }
  return result;
}

Path SnapshotXrayOutlineForOccurrence(svg::SVGGraphicsElement use, const svg::SVGElement& selected,
                                      const Transform2d& documentFromSourceDocument) {
  svg::DonnerController controller(use.ownerDocument());
  const std::span<const svg::SVGElement> selection(&selected, 1);
  const auto occurrences = controller.occurrenceGeometries(use, selection);
  PathBuilder outline;
  if (!occurrences.front().empty()) {
    for (const auto& rendered : occurrences.front()) {
      outline.addPath(rendered.pathLocal.transformed(rendered.worldFromGeometry));
    }
  } else {
    for (const auto& box :
         SnapshotSelectionWorldBoundsForUse(selection, use, documentFromSourceDocument)) {
      outline.addRect(box);
    }
  }
  return outline.build();
}

Path SnapshotXrayOutlineForUse(svg::SVGUseElement use) {
  if (const auto reference = use.instanceReference()) {
    return SnapshotXrayOutlineForOccurrence(use.cast<svg::SVGGraphicsElement>(), reference->source,
                                            reference->instanceFromSource);
  }
  return {};
}

std::vector<Box2d> SnapshotSelectionOccludingWorldBounds(
    std::span<const svg::SVGElement> selection) {
  if (selection.size() != 1u) {
    return {};
  }

  svg::SVGElement selected = selection.front();
  return selected.withWriteAccess(
      [&selected](svg::DocumentWriteAccess&, EntityHandle) -> std::vector<Box2d> {
        if (!HasLiveSvgTreeComponents(selected)) {
          return {};
        }

        const svg::SVGElement root = selected.ownerDocument().svgElement();
        std::vector<Box2d> laterBounds;
        bool afterSelected = false;
        CollectLaterRenderableBoundsImpl(root, selected, afterSelected, laterBounds);
        return laterBounds;
      });
}

std::optional<Box2d> SnapshotStationaryScopeBounds(const svg::SVGElement& scope,
                                                   std::span<const svg::SVGElement> moving) {
  std::vector<Box2d> bounds;
  scope.withWriteAccess([&](svg::DocumentWriteAccess&, EntityHandle) {
    CollectStationaryBounds(scope, moving, bounds);
  });
  if (bounds.empty()) {
    return std::nullopt;
  }
  Box2d combined = bounds.front();
  for (const auto& box : std::span(bounds).subspan(1)) {
    combined.addBox(box);
  }
  return combined;
}

std::vector<std::optional<Box2d>> SnapshotStationaryScopeBoundsForUse(
    const svg::SVGElement& scope, std::span<const svg::SVGElement> moving,
    const svg::SVGGraphicsElement& use) {
  std::vector<svg::SVGElement> elements;
  scope.withReadAccess([&](svg::DocumentReadAccess&, EntityHandle) {
    CollectStationaryElements(scope, moving, elements);
  });
  svg::SVGElement scopeHandle = scope;
  return svg::DonnerController(scopeHandle.ownerDocument())
      .sharedOccurrenceWorldBounds(use, elements, /*includeStroke=*/false);
}

void PromoteSelectionBoundsIfReady(SelectionBoundsCache& cache, std::uint64_t displayedDocVersion) {
  if (cache.pendingVersion != displayedDocVersion) {
    return;
  }

  cache.displayedBoundsDoc = cache.pendingBoundsDoc;
  cache.displayedPaintBoundsDoc = cache.pendingPaintBoundsDoc;
  cache.displayedOccludingBoundsDoc = cache.pendingOccludingBoundsDoc;
  cache.pendingBoundsDoc.clear();
  cache.pendingPaintBoundsDoc.clear();
  cache.pendingOccludingBoundsDoc.clear();
  cache.pendingVersion = 0;
}

void RefreshSelectionBoundsCache(SelectionBoundsCache& cache,
                                 std::span<const svg::SVGElement> selection,
                                 std::uint64_t currentDocVersion,
                                 std::uint64_t displayedDocVersion) {
  cache.lastSelection.assign(selection.begin(), selection.end());
  cache.lastRefreshVersion = currentDocVersion;
  cache.pendingBoundsDoc = SnapshotSelectionWorldBounds(selection, BoundsCoverage::Shape);
  cache.pendingPaintBoundsDoc = SnapshotSelectionWorldBounds(selection, BoundsCoverage::Paint);
  cache.pendingOccludingBoundsDoc = SnapshotSelectionOccludingWorldBounds(selection);
  cache.pendingVersion = currentDocVersion;

  if (selection.empty()) {
    cache.displayedBoundsDoc.clear();
    cache.displayedPaintBoundsDoc.clear();
    cache.displayedOccludingBoundsDoc.clear();
  }

  PromoteSelectionBoundsIfReady(cache, displayedDocVersion);
}

}  // namespace donner::editor
