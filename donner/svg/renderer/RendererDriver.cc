#include "donner/svg/renderer/RendererDriver.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <functional>
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

#include "donner/base/Length.h"
#include "donner/base/MathUtils.h"
#include "donner/base/ParseDiagnostic.h"
#include "donner/base/ParseWarningSink.h"
#include "donner/base/Path.h"
#include "donner/base/RelativeLengthMetrics.h"
#include "donner/base/Utils.h"
#include "donner/base/xml/components/TreeComponent.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/components/AttachedIdLookup.h"
#include "donner/svg/components/ComputedClipPathsComponent.h"
#include "donner/svg/components/DirtyFlagsComponent.h"
#include "donner/svg/components/DocumentMedia.h"
#include "donner/svg/components/DocumentResourceFamilyBudget.h"
#include "donner/svg/components/ElementTypeComponent.h"
#include "donner/svg/components/FontPaintDependenciesComponent.h"
#include "donner/svg/components/FontResourceGraph.h"
#include "donner/svg/components/PathLengthComponent.h"
#include "donner/svg/components/PreserveAspectRatioComponent.h"
#include "donner/svg/components/RenderingBehaviorComponent.h"
#include "donner/svg/components/RenderingInstanceComponent.h"
#include "donner/svg/components/SVGDocumentContext.h"
#include "donner/svg/components/layout/LayoutSystem.h"
#include "donner/svg/components/layout/SizedElementComponent.h"
#include "donner/svg/components/layout/TransformComponent.h"
#include "donner/svg/components/layout/ViewBoxComponent.h"
#include "donner/svg/components/paint/GradientComponent.h"
#include "donner/svg/components/paint/MarkerComponent.h"
#include "donner/svg/components/paint/MaskComponent.h"
#include "donner/svg/components/paint/PatternComponent.h"
#include "donner/svg/components/resources/ImageComponent.h"
#include "donner/svg/components/resources/RenderTargetComponent.h"
#include "donner/svg/components/resources/ResourceManagerContext.h"
#include "donner/svg/components/shadow/ShadowBranch.h"
#include "donner/svg/components/shadow/ShadowEntityComponent.h"
#include "donner/svg/components/shadow/ShadowTreeComponent.h"
#include "donner/svg/components/shadow/ShadowTreeSystem.h"
#include "donner/svg/components/shape/ComputedPathComponent.h"
#include "donner/svg/components/shape/ShapeSystem.h"
#include "donner/svg/components/shape/StrokeGeometry.h"
#include "donner/svg/components/style/ComputedStyleComponent.h"
#include "donner/svg/components/style/ExternalUseStyleContext.h"
#include "donner/svg/components/style/StyleSystem.h"
#include "donner/svg/components/text/ComputedTextComponent.h"
#include "donner/svg/components/text/ComputedTextGeometryComponent.h"
#include "donner/svg/components/text/TextComponent.h"
#include "donner/svg/components/text/TextRootComponent.h"
#include "donner/svg/core/ImageRendering.h"
#include "donner/svg/core/NonScalingStroke.h"
#include "donner/svg/core/Overflow.h"
#include "donner/svg/graph/Reference.h"
#include "donner/svg/properties/PaintServer.h"
#include "donner/svg/renderer/ExternalUseStyleRetention.h"
#include "donner/svg/renderer/ImageSampling.h"
#include "donner/svg/renderer/PatternTile.h"
#ifdef DONNER_TEXT_ENABLED
#include "donner/svg/renderer/PlacedTextGeometry.h"
#include "donner/svg/text/OpenTypeSvgGlyph.h"
#endif
#include "donner/svg/renderer/RendererDriverInternal.h"
#include "donner/svg/renderer/RendererUtils.h"
#include "donner/svg/renderer/RenderingContext.h"
#include "donner/svg/renderer/SubDocumentWarnings.h"
#include "donner/svg/renderer/common/RenderingInstanceView.h"
#include "donner/svg/text/TextEngine.h"

namespace donner::svg {

using renderer_detail::CapturePaintFontDependencies;
using renderer_detail::CollectOffscreenFeImageShadowEntities;
using renderer_detail::CollectRenderingSlice;
using renderer_detail::ContentLastDrawOrder;
using renderer_detail::FilterImageContentRevision;
using renderer_detail::FilterImageOccurrenceViewport;
using renderer_detail::ForEachDrawnContent;
using renderer_detail::RenderingObjectBoundingBox;
using renderer_detail::ReportRenderWarning;
using renderer_detail::ResolvedCurrentColor;
using renderer_detail::RootBackgroundIsBelowFilter;
using renderer_detail::SubtreeLastDrawOrder;
using renderer_detail::VectorContains;
using renderer_detail::VectorEraseValue;
using renderer_detail::VectorInsertUnique;

struct RendererDriverTextFrameCache {
  struct Group {
    components::ComputedTextComponent text;
    std::shared_ptr<PreparedTextDraw> prepared;
    bool stylesResolved = false;
  };

  struct Root {
    std::unordered_map<Entity, Group> groups;
    Box2d elementBounds;
#ifdef DONNER_TEXT_ENABLED
    /// SVG glyph choices of the whole root, made in glyph order before any group draws.
    std::shared_ptr<OpenTypeSvgGlyphSelector> svgGlyphs;
#endif
    bool prepared = false;
  };

  using Roots = std::unordered_map<Entity, Root>;
  std::unordered_map<Registry*, Roots> roots;
  std::unordered_map<Registry*, std::unordered_map<Entity, std::optional<TextStyleContext>>>
      shadowStyles;
  /// \ref RendererDriver::hostFontOverlay per host registry and the digest of the overlay the
  /// host was itself lent (zero for none), for the current frame.
  std::map<std::pair<const Registry*, std::uint64_t>,
           std::shared_ptr<const FontManager::HostFontOverlay>>
      hostFonts;
  /// The number of each document whose text this driver drew, for \ref
  /// components::SpanPatternSlotId.
  std::unordered_map<const Registry*, std::uint32_t> spanPatternDocuments;

  /// Forget what the previous frame prepared and numbered.
  void clearFrame() {
    roots.clear();
    shadowStyles.clear();
    hostFonts.clear();
    spanPatternDocuments.clear();
  }

  /// The first span pattern slot of \p instance in \p registry's document. An instance that
  /// stages no span pattern gets zero without numbering its document.
  std::uint64_t spanPatternSlotBase(const Registry& registry,
                                    const components::RenderingInstanceComponent& instance) {
    if (instance.spanPatternPaints.empty()) {
      return 0;
    }
    const auto [found, inserted] = spanPatternDocuments.try_emplace(
        &registry, static_cast<std::uint32_t>(spanPatternDocuments.size()));
    return components::SpanPatternSlotId(found->second, instance.drawOrder, 0);
  }

  // A pattern or marker can revisit text in the same registry with a different paint context.
  // Keep its preparations separate without evicting the caller's text between effect runs.
  class ScopedRegistryOccurrence {
  public:
    ScopedRegistryOccurrence(RendererDriverTextFrameCache& cache, Registry& registry)
        : cache_(cache), registry_(&registry) {
      savedRoots_.swap(cache_.roots[registry_]);
    }

    ~ScopedRegistryOccurrence() { savedRoots_.swap(cache_.roots[registry_]); }

    ScopedRegistryOccurrence(const ScopedRegistryOccurrence&) = delete;
    ScopedRegistryOccurrence& operator=(const ScopedRegistryOccurrence&) = delete;

  private:
    RendererDriverTextFrameCache& cache_;
    Registry* registry_;
    Roots savedRoots_;
  };
};

namespace {

class ScopedTextPathMeasurementWorkEpoch {
public:
  explicit ScopedTextPathMeasurementWorkEpoch(Registry& registry) {
    auto& context = registry.ctx();
    if (!context.contains<components::DocumentResourceFamilyContext>()) {
      context.emplace<components::DocumentResourceFamilyContext>();
    }
    auto& familyContext = context.get<components::DocumentResourceFamilyContext>();
    if (!familyContext.budget) {
      familyContext.budget = std::make_shared<components::DocumentResourceFamilyBudget>();
    }
    family_ = familyContext.budget;
    family_->beginTextPathMeasurementWorkEpoch();
  }

  ~ScopedTextPathMeasurementWorkEpoch() { family_->endTextPathMeasurementWorkEpoch(); }

  ScopedTextPathMeasurementWorkEpoch(const ScopedTextPathMeasurementWorkEpoch&) = delete;
  ScopedTextPathMeasurementWorkEpoch& operator=(const ScopedTextPathMeasurementWorkEpoch&) = delete;

private:
  std::shared_ptr<components::DocumentResourceFamilyBudget> family_;
};

static_assert(components::kMaximumFontChildDocuments ==
              components::SubDocumentCache::Limits{}.maximumDocuments);

class ActiveFontSubDocument {
public:
  ActiveFontSubDocument(std::vector<const DocumentState*>& active, const DocumentState* document)
      : active_(active), document_(document) {}
  ~ActiveFontSubDocument() { VectorEraseValue(active_, document_); }
  ActiveFontSubDocument(const ActiveFontSubDocument&) = delete;
  ActiveFontSubDocument& operator=(const ActiveFontSubDocument&) = delete;

private:
  std::vector<const DocumentState*>& active_;
  const DocumentState* document_;
};

bool HasCompleteFragmentRange(const Registry& registry, Entity target,
                              const components::RenderingInstanceComponent& instance) {
  if (instance.subtreeLastEntity != entt::null) {
    return registry.valid(instance.subtreeLastEntity);
  }
  if (instance.subtreeInfo) {
    return instance.subtreeInfo->firstRenderedEntity == target &&
           registry.valid(instance.subtreeInfo->lastRenderedEntity);
  }
  // A text root draws its own complete span layout without traversing child instances.
  if (registry.all_of<components::ComputedTextComponent>(instance.dataEntity)) {
    return true;
  }
  const auto* tree = registry.try_get<donner::components::TreeComponent>(target);
  if (!tree) {
    return false;
  }
  for (Entity child = tree->firstChild(); child != entt::null;
       child = registry.get<donner::components::TreeComponent>(child).nextSibling()) {
    if (registry.all_of<components::ElementTypeComponent>(child)) {
      return false;
    }
  }
  return true;
}

bool SameChildFontEvidence(const components::ChildFontPaintDependencies& a,
                           const components::ChildFontPaintDependencies& b) {
  return a.fontDependencies == b.fontDependencies &&
         a.renderedFontDependencies == b.renderedFontDependencies &&
         a.needsRender == b.needsRender && a.renderedNeedsRender == b.renderedNeedsRender &&
         a.resourceLimit == b.resourceLimit && a.renderedResourceLimit == b.renderedResourceLimit;
}

/// Device-pixel threshold below which a draw call is skipped as "too small to
/// meaningfully influence the render". At 0.25 px per axis, the entire shape
/// fits inside a quarter of a pixel - even with rasterizer AA, fill contribution
/// rounds to < 1 subpixel. Strokes and markers are accounted for by inflating
/// the bounds before this check.
inline constexpr double kMinCullableExtentDevicePx = 0.25;

/// Slack margin (in device pixels) applied when intersecting the viewport for
/// culling. Keeps fractional-pixel strokes at the viewport edge safely on-screen
/// - we'd rather do a little extra work than cull content the user should see.
inline constexpr double kViewportCullSlackDevicePx = 1.0;

class ScopedFrameResourceScope {
public:
  explicit ScopedFrameResourceScope(RendererInterface& renderer) : renderer_(renderer) {
    renderer_.beginFrameResourceScope();
  }

  ~ScopedFrameResourceScope() { renderer_.endFrameResourceScope(); }

private:
  RendererInterface& renderer_;
};

// A mask can consume its shadow tree while the owning group's children remain pending.
bool HasPendingSubtree(const RenderingInstanceView& view, const Registry& registry,
                       const components::RenderingInstanceComponent& instance) {
  if (!instance.subtreeInfo || view.done()) {
    return false;
  }
  const auto& last = registry.get<components::RenderingInstanceComponent>(
      instance.subtreeInfo->lastRenderedEntity);
  return view.get().drawOrder <= last.drawOrder;
}

Vector2i CheckedRenderingSize(const RenderViewport& viewport) {
  constexpr double kMaximumDimension = static_cast<double>(std::numeric_limits<int>::max());
  if (!std::isfinite(viewport.size.x) || !std::isfinite(viewport.size.y) || viewport.size.x < 0.0 ||
      viewport.size.y < 0.0 || viewport.size.x > kMaximumDimension ||
      viewport.size.y > kMaximumDimension) {
    return Vector2i::Zero();
  }
  return Vector2i(static_cast<int>(viewport.size.x), static_cast<int>(viewport.size.y));
}

double ResolvedStrokeWidth(Registry& registry,
                           const components::RenderingInstanceComponent& instance,
                           const PropertyRegistry& properties);

/// Surface-space bounds of @p localBox grown by the furthest the stroke of @p style can reach from
/// the centerline, including the worst-case miter tip and square-cap corner, or the box itself
/// when the element's resolved stroke paints nothing. @p strokeWidth is the stroke width in user
/// units, resolved from its authored length as the draw resolves it (\ref ResolvedStrokeWidth):
/// the authored number alone would read `5em` as 5 and `0.5in` as 0.5.
///
/// The stroke inflate is applied in the space the stroke is actually expanded in: host space at
/// the authored width for a \ref NonScalingStrokeMode::HostSpace stroke, local space at the
/// CTM-adjusted width otherwise. Applying an area-average local inflate to a host-space stroke (or
/// the authored host inflate to a local one) under-counts along one axis of an anisotropic CTM and
/// wrongly culls a visible stroke. Returns `std::nullopt` when the reach is not finite, which
/// reads as "cannot bound" rather than substituting a bound that may under-count.
std::optional<Box2d> StrokedDeviceBox(Box2d localBox,
                                      const components::ComputedStyleComponent& style,
                                      const components::ResolvedPaintServer& resolvedStroke,
                                      double strokeWidth, NonScalingStrokeMode strokeMode,
                                      const Transform2d& worldFromEntity,
                                      const Transform2d& surfaceFromCanvas) {
  if (style.properties()) {
    const auto& props = *style.properties();
    if (components::HasPaint(resolvedStroke) && strokeWidth > 0.0) {
      const double inflate = StrokeCullHalfExtent(
          EffectiveStrokeWidth(strokeWidth, strokeMode, worldFromEntity),
          props.strokeLinecap.get().value(), props.strokeLinejoin.get().value(),
          props.strokeMiterlimit.get().value());
      if (!std::isfinite(inflate)) {
        return std::nullopt;
      }

      const Vector2d inflateVector(inflate, inflate);
      if (strokeMode == NonScalingStrokeMode::HostSpace) {
        const Box2d hostBox = worldFromEntity.transformBox(localBox);
        return surfaceFromCanvas.transformBox(
            Box2d(hostBox.topLeft - inflateVector, hostBox.bottomRight + inflateVector));
      }

      localBox = Box2d(localBox.topLeft - inflateVector, localBox.bottomRight + inflateVector);
    }
  }

  return (worldFromEntity * surfaceFromCanvas).transformBox(localBox);
}

/// Compute the draw call's device (surface) space AABB, inclusive of stroke reach (see
/// \ref StrokedDeviceBox), for the given entity, or `std::nullopt` if the entity has no drawable
/// content that this pass can cheaply bound (i.e., it's a group, or it's text/<image> whose bounds
/// live in a different component than `ComputedPathComponent`).
std::optional<Box2d> DeviceDrawableBoundsWithStroke(
    Registry& registry, const components::RenderingInstanceComponent& instance,
    const EntityHandle& dataHandle, const components::ComputedStyleComponent& style,
    NonScalingStrokeMode strokeMode, const Transform2d& worldFromEntity,
    const Transform2d& surfaceFromCanvas) {
  const auto* path = dataHandle.try_get<components::ComputedPathComponent>();
  if (!path) {
    // Text and <image> draws are not culled by this path: text measurement would require asking
    // the text engine, and `<image>` bounds live on `ComputedSizedElementComponent`. Both are far
    // rarer than paths in complex documents, where culling pays off.
    return std::nullopt;
  }

  const Box2d box = path->localBounds();
  if (box.isEmpty()) {
    return std::nullopt;
  }
  const double strokeWidth =
      style.properties() ? ResolvedStrokeWidth(registry, instance, *style.properties()) : 0.0;
  return StrokedDeviceBox(box, style, instance.resolvedStroke, strokeWidth, strokeMode,
                          worldFromEntity, surfaceFromCanvas);
}

#ifdef DONNER_TEXT_ENABLED
/// The text engine when it, rather than ShapeSystem, owns @p handle's object bounding box.
///
/// Not `TextComponent`: `<a>` carries one unconditionally so that it can act as a text content
/// element when nested in text, but outside text it is an ordinary group whose box comes from its
/// children's shapes. Asking the text engine for that element's box would trip its assertion that
/// a text root exists.
const TextEngine* ObjectBoxTextEngine(Registry& registry, EntityHandle handle) {
  const auto* textEngine = registry.ctx().find<TextEngine>();
  return textEngine && textEngine->textRootEntity(handle) != entt::null ? textEngine : nullptr;
}
#endif

/// Collect the geometry \ref RenderingObjectBoundingBox bounds into @p collector, placed in a
/// measurement space by @p spaceFromEntity. A text box is collected as a box; an empty text has no
/// box and collects nothing, as in-document bounds skip it.
void CollectRenderingObjectGeometry(Registry& registry, EntityHandle handle,
                                    const Transform2d& spaceFromEntity,
                                    const components::BoundsGeometryCollector& collector) {
#ifdef DONNER_TEXT_ENABLED
  if (const TextEngine* textEngine = ObjectBoxTextEngine(registry, handle)) {
    const Box2d box = textEngine->computedObjectBoundingBox(handle);
    if (!box.isEmpty()) {
      collector.pieces.push_back(
          components::BoundsGeometryPiece{.spaceFromPiece = spaceFromEntity, .geometry = box});
    }
    return;
  }
#else
  (void)registry;
#endif

  // Geometry that cannot be bounded contributes nothing, as its object bounding box would be empty.
  (void)components::ShapeSystem().collectShapeGeometry(handle, spaceFromEntity, collector);
}

/// Returns true if the transformed AABB should be skipped because it falls
/// outside the render target or because it's below the sub-pixel visible
/// threshold. Device-pixel coordinates assumed.
bool ShouldCullDeviceBox(const Box2d& deviceBox, const Box2d& renderingBounds) {
  const double minX = deviceBox.topLeft.x;
  const double minY = deviceBox.topLeft.y;
  const double maxX = deviceBox.bottomRight.x;
  const double maxY = deviceBox.bottomRight.y;

  // Viewport culling: entire box is beyond one of the four edges, with a
  // one-device-pixel slack to tolerate floating-point drift at the boundary.
  if (maxX < renderingBounds.topLeft.x - kViewportCullSlackDevicePx ||
      maxY < renderingBounds.topLeft.y - kViewportCullSlackDevicePx ||
      minX > renderingBounds.bottomRight.x + kViewportCullSlackDevicePx ||
      minY > renderingBounds.bottomRight.y + kViewportCullSlackDevicePx) {
    return true;
  }

  // Too-small culling: both axes below the quarter-pixel threshold. One-axis
  // line segments (extent == 0 along one axis) aren't culled here - strokes
  // of thin lines must still render.
  const double extentX = maxX - minX;
  const double extentY = maxY - minY;
  if (extentX < kMinCullableExtentDevicePx && extentY < kMinCullableExtentDevicePx) {
    return true;
  }

  return false;
}

}  // namespace

namespace {

components::ResolvedPaintServer resolvePaintServer(Registry& registry, const PaintServer& paint) {
  if (paint.is<PaintServer::Solid>()) {
    return paint.get<PaintServer::Solid>();
  }

  if (paint.is<PaintServer::ElementReference>()) {
    const auto& ref = paint.get<PaintServer::ElementReference>();
    // Only a gradient or pattern paints; a reference to any other element takes the fallback or
    // paints nothing, as for a shape.
    auto resolvedRef = ref.reference.resolve(registry);
    if (resolvedRef && resolvedRef->handle &&
        resolvedRef->handle.any_of<components::ComputedGradientComponent,
                                   components::ComputedPatternComponent>()) {
      return components::PaintResolvedReference{*resolvedRef, ref.fallback, std::nullopt};
    }

    if (ref.fallback) {
      return PaintServer::Solid(*ref.fallback);
    }
  }

  return PaintServer::None();
}

/// Keep inherited span URLs qualified to the scoped host and reject unsupported host patterns.
components::ResolvedPaintServer ResolveExternalSpanPaint(Registry& registry, bool stroke) {
  const auto resolved = components::StyleSystem::externalHostPaint(registry, stroke);
  if (const auto* reference = std::get_if<components::PaintResolvedReference>(&resolved);
      reference && reference->reference.handle.all_of<components::ComputedPatternComponent>()) {
    components::StyleSystem::rejectExternalHostResource(registry);
    if (reference->fallback) {
      return PaintServer::Solid(*reference->fallback);
    }
    return PaintServer::None();
  }
  return resolved;
}

/// Resolve decoration metrics only when the text engine is available for this draw.
std::optional<ResolvedTextFont> ResolveDecorationFont(Registry& registry, Entity source,
                                                      const Box2d& viewBox,
                                                      const FontMetrics& fontMetrics) {
  const auto* engine = registry.ctx().find<TextEngine>();
  return engine ? std::optional(
                      engine->resolveUsedFont(EntityHandle(registry, source), viewBox, fontMetrics))
                : std::nullopt;
}

/// How a span's ancestors, up to its text root, decide which instance paints it and how much
/// `opacity` that instance's isolated layer does not already apply.
struct SpanLayerOwnership {
  /// The \ref xml_tspan or \ref xml_textPath whose own rendering instance paints the span, or
  /// `entt::null` when the text root's own instance paints it.
  Entity effectOwner = entt::null;
  /// Product of the `opacity` of every text content element from the span's source entity up to,
  /// but excluding, the element named by \ref effectOwner, or the text root when it is null.
  double opacity = 1.0;
};

/**
 * @brief Walk from a span's source entity towards its text root, resolving which rendering
 * instance paints the span and the `opacity` product below that instance.
 *
 * A \ref xml_tspan or \ref xml_textPath carrying `clip-path`, `mask`, or `filter` renders through
 * its own instance, which is marked by \ref components::RenderingInstanceComponent::textSpanRoot.
 * That element's own `opacity` rides on the isolated layer the driver pushes for its instance,
 * exactly like a \ref xml_g, so the walk stops below it and leaves its `opacity` out of the
 * product. With no such ancestor-or-self the text root's own instance paints the span and owns its
 * `opacity` the same way.
 *
 * @param registry The registry to query.
 * @param textRootEntity Root text entity, where the walk stops.
 * @param spanSourceEntity The span's source entity.
 * @param spansHaveOwnEffectInstances Whether the copy being drawn has the per-span instances at
 *   all. A `<use>` shadow copy does not, so no layer applies a span-level `opacity` there and the
 *   product must run all the way to the text root.
 * @return The owning span entity and the opacity product below it.
 */
SpanLayerOwnership ResolveSpanLayerOwnership(Registry& registry, Entity textRootEntity,
                                             Entity spanSourceEntity,
                                             bool spansHaveOwnEffectInstances) {
  SpanLayerOwnership ownership;
  for (Entity current = spanSourceEntity;
       current != entt::null && current != textRootEntity &&
       !registry.all_of<components::TextRootComponent>(current);) {
    if (spansHaveOwnEffectInstances) {
      const auto* instance = registry.try_get<components::RenderingInstanceComponent>(current);
      if (instance != nullptr && instance->textSpanRoot == textRootEntity) {
        ownership.effectOwner = current;
        return ownership;
      }
    }

    if (const auto* style = registry.try_get<components::ComputedStyleComponent>(current);
        style != nullptr && style->properties()) {
      ownership.opacity *= style->properties()->opacity.get().value();
    }

    const auto* tree = registry.try_get<donner::components::TreeComponent>(current);
    current = tree != nullptr ? tree->parent() : entt::null;
  }

  return ownership;
}

/// Resolve an instance style entity to its authored text data.
/// @param registry Document storage. @param styleEntity Rendered instance entity.
Entity AuthoredTextEntity(Registry& registry, Entity styleEntity) {
  const auto* shadow = registry.try_get<components::ShadowEntityComponent>(styleEntity);
  return shadow ? shadow->lightEntity : styleEntity;
}

using components::StrokeLengthResolver;

/// The stroke width of the shape drawn for \p instance, in user units: its authored length
/// resolved as `toStrokeParams` resolves it, before any `non-scaling-stroke` adjustment. Font,
/// viewport and physical units all resolve; a plain user-unit or `px` width skips the viewport
/// lookup, which resolves it to the same number.
double ResolvedStrokeWidth(Registry& registry,
                           const components::RenderingInstanceComponent& instance,
                           const PropertyRegistry& properties) {
  return components::LayoutSystem::resolveStrokeWidth(instance.dataHandle(registry),
                                                      instance.styleHandle(registry),
                                                      properties.strokeWidth.get().value());
}

/// Builds the decoration that \p declaringProperties declare, painted with the style of
/// \p provider. Its stroke width resolves as the text root's does (\ref StrokeLengthResolver),
/// against the provider's own font size, then multiplied by \p strokeScale, the text's
/// `non-scaling-stroke` adjustment.
/// Origin of a span's local paint for matching against staged span pattern slots.
components::SpanPatternSource SpanPatternSourceForPaint(const PaintServer& paint) {
  if (paint.is<PaintServer::ContextFill>()) {
    return components::SpanPatternSource::ContextFill;
  }
  if (paint.is<PaintServer::ContextStroke>()) {
    return components::SpanPatternSource::ContextStroke;
  }
  return components::SpanPatternSource::OwnReference;
}

/// The span pattern slot of the pattern \p paint references among \p slots, if any.
std::optional<std::uint64_t> SpanPatternSlot(
    const std::unordered_map<std::uint64_t, std::uint64_t>& slots,
    const components::ResolvedPaintServer& paint, bool forStroke,
    components::SpanPatternSource source) {
  const auto* reference = std::get_if<components::PaintResolvedReference>(&paint);
  if (reference == nullptr) {
    return std::nullopt;
  }
  const auto found = slots.find(
      components::SpanPatternKey(reference->reference.handle.entity(), forStroke, source));
  return found != slots.end() ? std::optional(found->second) : std::nullopt;
}

/// Resolves the staged span pattern slot for one decoration origin paint, or nullopt when none
/// applies.
std::optional<std::uint64_t> ResolveDecorationPatternSlot(
    const std::unordered_map<std::uint64_t, std::uint64_t>& patternSlots,
    const components::ResolvedPaintServer& resolved, const PaintServer& localPaint,
    bool externalHost, bool forStroke) {
  if (externalHost || patternSlots.empty()) {
    return std::nullopt;
  }
  return SpanPatternSlot(patternSlots, resolved, forStroke, SpanPatternSourceForPaint(localPaint));
}

template <typename ResolvePaint>
std::optional<components::TextDecorationOrigin> BuildDecorationOrigin(
    Registry& registry, Entity provider, const PropertyRegistry& declaringProperties,
    const Box2d& viewBox, const FontMetrics& baseFm, double strokeScale,
    const std::unordered_map<std::uint64_t, std::uint64_t>& patternSlots,
    const ResolvePaint& resolveSpanPaint) {
  const auto* providerStyle = registry.try_get<components::ComputedStyleComponent>(provider);
  if (!providerStyle || !providerStyle->properties()) {
    return std::nullopt;
  }
  {
    const auto& props = *providerStyle->properties();
    const PaintServer fillPaint = props.fill.get().value();
    const PaintServer strokePaint = props.stroke.get().value();
    components::TextDecorationOrigin origin;
    origin.lines = declaringProperties.textDecoration.get().value();
    origin.fill = resolveSpanPaint(fillPaint, providerStyle->externalFill, false);
    origin.stroke = resolveSpanPaint(strokePaint, providerStyle->externalStroke, true);
    origin.fillOpacity = props.fillOpacity.get().value();
    origin.strokeOpacity = props.strokeOpacity.get().value();
    origin.strokeWidth = StrokeLengthResolver(EntityHandle(registry, provider), viewBox,
                                              strokeScale)(props.strokeWidth.get().value());
    origin.paintOrder = props.paintOrder.get().value();
    origin.style =
        declaringProperties.textDecorationStyle.get().value_or(TextDecorationStyle::Solid);
    // SVG 2 section 11.11 paints the decoration with the fill and stroke where it is declared; an
    // author-specified text-decoration-color (CSS Text Decoration 3) replaces that fill paint.
    // currentcolor resolves against the declaring element's color.
    if (const auto color = declaringProperties.textDecorationColor.get()) {
      const css::RGBA currentColor = declaringProperties.color.get()
                                         .value_or(css::Color(css::RGBA(0, 0, 0, 0xFF)))
                                         .resolve(css::RGBA(0, 0, 0, 0xFF), 1.0f);
      origin.fill = PaintServer::Solid(css::Color(color->resolve(currentColor, 1.0f)));
    }
    origin.fillPatternSlot = ResolveDecorationPatternSlot(
        patternSlots, origin.fill, fillPaint, providerStyle->externalFill, /*forStroke=*/false);
    origin.strokePatternSlot =
        ResolveDecorationPatternSlot(patternSlots, origin.stroke, strokePaint,
                                     providerStyle->externalStroke, /*forStroke=*/true);
    origin.font = ResolveDecorationFont(registry, provider, viewBox, baseFm);
    origin.thickness = declaringProperties.textDecorationThickness.get().value();
    if (origin.thickness.kind == TextDecorationThickness::Kind::Length) {
      const double usedSize =
          origin.font ? origin.font->usedSizePx : props.fontSize.get().value().value;
      FontMetrics decMetrics =
          components::LayoutSystem::resolveFontMetrics(registry, provider, viewBox);
      double value = 0.0;
      if (origin.thickness.value.hasMathExpr()) {
        const CssMathExprPtr bound = origin.thickness.value.mathExpr->bindDeclaringLengths(
            decMetrics.fontSize, decMetrics.rootFontSize, usedSize);
        value = bound->evaluate(viewBox, decMetrics, LengthExtent::Mixed);
      } else if (origin.thickness.value.unit == Lengthd::Unit::Percent) {
        value = origin.thickness.value.value * usedSize / 100.0;
      } else {
        value = origin.thickness.value.toPixels(viewBox, decMetrics);
      }
      origin.thickness.value = Lengthd(value, Lengthd::Unit::Px);
    }
    return origin;
  }
}

void RetainSpanDecorations(Registry& registry, components::ComputedTextComponent::TextSpan& span,
                           std::span<components::TextDecorationOrigin> origins, std::size_t count) {
  if (count != 0) {
    if (!registry.ctx().contains<components::DocumentResourceFamilyContext>()) {
      registry.ctx().emplace<components::DocumentResourceFamilyContext>();
    }
    auto& family = registry.ctx().get<components::DocumentResourceFamilyContext>();
    if (!family.budget) {
      family.budget = std::make_shared<components::DocumentResourceFamilyBudget>();
    }
    std::reverse(origins.begin(), origins.begin() + count);
    span.decorations =
        components::TextDecorationData::Create(family.budget, std::span(origins).first(count));
    if (span.decorations) {
      for (const auto& origin : span.decorations->origins()) {
        span.textDecoration |= origin.lines;
      }
    }
  }
}

Entity DecorationProvider(Registry& registry, Entity origin, Entity nearestText) {
  if (registry.all_of<components::TextComponent>(AuthoredTextEntity(registry, origin))) {
    return origin;
  }
  return nearestText == entt::null ? origin : nearestText;
}

template <typename ResolvePaint>
void ResolveSpanDecorations(Registry& registry, Entity styleEntity,
                            components::ComputedTextComponent::TextSpan& span, const Box2d& viewBox,
                            const FontMetrics& baseFm, double strokeScale,
                            const std::unordered_map<std::uint64_t, std::uint64_t>& patternSlots,
                            const ResolvePaint& resolveSpanPaint) {
  span.textDecoration = TextDecoration::None;
  span.decorations.reset();
  std::array<components::TextDecorationOrigin, components::TextDecorationData::kMaximumOrigins>
      origins;
  std::size_t count = 0;
  Entity nearestTextStyleEntity =
      registry.all_of<components::TextComponent>(AuthoredTextEntity(registry, styleEntity))
          ? styleEntity
          : entt::null;
  for (Entity walkEntity = styleEntity; walkEntity != entt::null;) {
    if (registry.all_of<components::TextComponent>(AuthoredTextEntity(registry, walkEntity))) {
      nearestTextStyleEntity = walkEntity;
    }
    const auto* walkStyle = registry.try_get<components::ComputedStyleComponent>(walkEntity);
    if (walkStyle && walkStyle->properties() &&
        walkStyle->properties()->textDecoration.get().value() != TextDecoration::None) {
      if (count == origins.size()) {
        return;
      }
      const Entity provider = DecorationProvider(registry, walkEntity, nearestTextStyleEntity);
      if (const auto origin =
              BuildDecorationOrigin(registry, provider, *walkStyle->properties(), viewBox, baseFm,
                                    strokeScale, patternSlots, resolveSpanPaint)) {
        origins[count++] = *origin;
      }
    }
    const auto* tree = registry.try_get<donner::components::TreeComponent>(walkEntity);
    walkEntity = tree ? tree->parent() : entt::null;
  }
  RetainSpanDecorations(registry, span, origins, count);
}

/// A text span's stroke width, dash lengths and dash offset in user units.
struct SpanStrokeLengths {
  double width = 0.0;                                    ///< `stroke-width`.
  std::shared_ptr<const std::vector<double>> dashArray;  ///< `stroke-dasharray`; null when solid.
  double dashOffset = 0.0;                               ///< `stroke-dashoffset`.
};

/// Resolves the stroke lengths of the spans styled by \p properties, as `toStrokeParams` resolves
/// the text root's (\ref StrokeLengthResolver), multiplied by \p strokeScale, the text's
/// `non-scaling-stroke` adjustment. The dash lengths are returned apart, for the caller to share.
std::pair<SpanStrokeLengths, std::vector<double>> ResolveSpanStrokeLengths(
    EntityHandle style, const PropertyRegistry& properties, const Box2d& viewBox,
    double strokeScale) {
  StrokeLengthResolver toPixels(style, viewBox, strokeScale);

  SpanStrokeLengths lengths;
  lengths.width = toPixels(properties.strokeWidth.get().value());
  lengths.dashOffset = toPixels(properties.strokeDashoffset.get().value());
  std::vector<double> dashes;
  if (const std::optional<StrokeDasharray> dashArray = properties.strokeDasharray.get()) {
    dashes.reserve(dashArray->size());
    for (const Lengthd& dashLength : *dashArray) {
      dashes.push_back(toPixels(dashLength));
    }
  }
  return {lengths, std::move(dashes)};
}

/**
 * The stroke lengths of the spans of one text element, resolved once per style entity, with each
 * distinct dash list kept once.
 *
 * Each text node becomes a span styled by its element, and every element inherits its parent's
 * `stroke-dasharray`, so a text with many child elements, empty ones included, has many spans
 * whose resolved dash lists are equal. Keeping one shared copy of each distinct list bounds the
 * dash lengths the spans retain by the lists the document declares, not by its span count.
 */
class SpanStrokeLengthCache {
public:
  explicit SpanStrokeLengthCache(Registry& registry) : registry_(registry) {}

  /// The stroke lengths of the spans styled by \p styleEntity, whose style is \p properties.
  const SpanStrokeLengths& lengthsFor(Entity styleEntity, const PropertyRegistry& properties,
                                      const Box2d& viewBox, double strokeScale) {
    auto [found, inserted] = byStyle_.try_emplace(styleEntity);
    if (inserted) {
      auto [lengths, dashes] = ResolveSpanStrokeLengths(EntityHandle(registry_, styleEntity),
                                                        properties, viewBox, strokeScale);
      lengths.dashArray = share(std::move(dashes));
      found->second = std::move(lengths);
    }
    return found->second;
  }

private:
  /// The kept copy of \p dashes, or null for a solid stroke.
  std::shared_ptr<const std::vector<double>> share(std::vector<double> dashes) {
    if (dashes.empty()) {
      return nullptr;
    }
    std::size_t hash = dashes.size();
    for (const double dash : dashes) {
      hash = hash * 31 + std::hash<double>()(dash);
    }
    auto [first, last] = distinctDashes_.equal_range(hash);
    for (; first != last; ++first) {
      if (*first->second == dashes) {
        return first->second;
      }
    }
    auto shared = std::make_shared<const std::vector<double>>(std::move(dashes));
    distinctDashes_.emplace(hash, shared);
    return shared;
  }

  Registry& registry_;
  std::unordered_map<Entity, SpanStrokeLengths> byStyle_;
  std::unordered_multimap<std::size_t, std::shared_ptr<const std::vector<double>>> distinctDashes_;
};

/// The viewport box that the spans of \p textRootHandle resolve their lengths against: the text
/// root's, or, for a `<use>` copy, that of the copy's root.
Box2d SpanStyleViewBox(Registry& registry, EntityHandle textRootHandle,
                       const TextStyleContext* styleContext) {
  if (!textRootHandle.registry()) {
    return Box2d();
  }
  return components::LayoutSystem().getViewBox(
      styleContext ? EntityHandle(registry, styleContext->rootEntity) : textRootHandle);
}

/// Sets \p span's stroke from \p properties, the style of \p styleEntity, with its stroke lengths
/// from \p strokeLengths.
void ResolveSpanStroke(const PropertyRegistry& properties, Entity styleEntity, const Box2d& viewBox,
                       double strokeScale, SpanStrokeLengthCache& strokeLengths,
                       components::ComputedTextComponent::TextSpan& span) {
  const SpanStrokeLengths& lengths =
      strokeLengths.lengthsFor(styleEntity, properties, viewBox, strokeScale);
  span.strokeWidth = lengths.width;
  span.strokeDashArray = lengths.dashArray;
  span.strokeDashOffset = lengths.dashOffset;
  span.strokeLinecap = properties.strokeLinecap.get().value();
  span.strokeLinejoin = properties.strokeLinejoin.get().value();
  span.strokeMiterLimit = properties.strokeMiterlimit.get().value();
}

/// The entity whose computed style a span with source \p sourceEntity takes, with that style: the
/// source itself, or the nearest ancestor with computed style so inherited paint and decoration
/// continue to work for nested tspans with no local ComputedStyleComponent. The style is null, or
/// has no properties, when no such ancestor exists.
std::pair<Entity, const components::ComputedStyleComponent*> SpanStyleSource(
    Registry& registry, const TextStyleContext* styleContext, Entity sourceEntity) {
  Entity styleEntity = styleContext ? styleContext->styleEntityFor(sourceEntity) : sourceEntity;
  const auto* style = registry.try_get<components::ComputedStyleComponent>(styleEntity);
  while ((!style || !style->properties()) &&
         registry.all_of<donner::components::TreeComponent>(styleEntity)) {
    const auto& tree = registry.get<donner::components::TreeComponent>(styleEntity);
    if (tree.parent() == entt::null) {
      break;
    }

    styleEntity = tree.parent();
    style = registry.try_get<components::ComputedStyleComponent>(styleEntity);
  }
  return {styleEntity, style};
}

/// Builds the lookup table mapping each staged span pattern's (pattern, source, kind) key to its
/// slot id, \p slotBase plus its index.
std::unordered_map<std::uint64_t, std::uint64_t> BuildSpanPatternSlots(
    std::span<const components::SpanPatternPaint> patterns, std::uint64_t slotBase) {
  std::unordered_map<std::uint64_t, std::uint64_t> slots;
  slots.reserve(patterns.size());
  for (std::size_t index = 0; index < patterns.size(); ++index) {
    slots.emplace(components::SpanPatternKey(patterns[index].reference.reference.handle.entity(),
                                             patterns[index].forStroke, patterns[index].source),
                  slotBase | static_cast<std::uint64_t>(index));
  }
  return slots;
}

/// Clears any previously assigned span pattern slots on \p span.
void ClearSpanPatternSlotPair(components::ComputedTextComponent::TextSpan& span) {
  span.fillPatternSlot.reset();
  span.strokePatternSlot.reset();
}

/// Points \p span's fill and stroke pattern slots at their staged entries in \p patternSlots.
void AssignSpanPatternSlotPair(
    components::ComputedTextComponent::TextSpan& span,
    const components::ComputedStyleComponent& style, const PaintServer& fillPaint,
    const PaintServer& strokePaint,
    const std::unordered_map<std::uint64_t, std::uint64_t>& patternSlots) {
  span.fillPatternSlot = !style.externalFill
                             ? SpanPatternSlot(patternSlots, span.resolvedFill, /*forStroke=*/false,
                                               SpanPatternSourceForPaint(fillPaint))
                             : std::nullopt;
  span.strokePatternSlot =
      !style.externalStroke ? SpanPatternSlot(patternSlots, span.resolvedStroke, /*forStroke=*/true,
                                              SpanPatternSourceForPaint(strokePaint))
                            : std::nullopt;
}

/// Resolves one span paint property against external-host and `context-fill` / `context-stroke`.
components::ResolvedPaintServer ResolveSpanPaintWithContext(
    Registry& registry, const PaintServer& paint, bool externalHost, bool stroke,
    const components::ResolvedPaintServer& contextFill,
    const components::ResolvedPaintServer& contextStroke) {
  if (externalHost) {
    return ResolveExternalSpanPaint(registry, stroke);
  }
  if (paint.is<PaintServer::ContextFill>()) {
    return contextFill;
  }
  if (paint.is<PaintServer::ContextStroke>()) {
    return contextStroke;
  }
  return resolvePaintServer(registry, paint);
}

/// Applies computed paint, stroke, and span pattern slots from \p style onto \p span.
template <typename ResolvePaintFn>
void ApplySpanComputedStyle(components::ComputedTextComponent::TextSpan& span, Entity styleEntity,
                            const components::ComputedStyleComponent* style, const Box2d& viewBox,
                            double strokeScale, SpanStrokeLengthCache& strokeLengths,
                            bool updatePatternSlots,
                            const std::unordered_map<std::uint64_t, std::uint64_t>& patternSlots,
                            const ResolvePaintFn& resolveSpanPaint) {
  if (style == nullptr || !style->properties()) {
    if (updatePatternSlots) {
      ClearSpanPatternSlotPair(span);
    }
    return;
  }
  const PaintServer fillPaint = style->properties()->fill.get().value();
  const PaintServer strokePaint = style->properties()->stroke.get().value();
  span.resolvedFill = resolveSpanPaint(fillPaint, style->externalFill, false);
  span.resolvedStroke = resolveSpanPaint(strokePaint, style->externalStroke, true);
  span.currentColor = ResolvedCurrentColor(*style->properties());
  span.hasComputedPaint = true;
  span.fillOpacity = style->properties()->fillOpacity.get().value();
  span.strokeOpacity = style->properties()->strokeOpacity.get().value();
  ResolveSpanStroke(*style->properties(), styleEntity, viewBox, strokeScale, strokeLengths, span);
  span.paintOrder = style->properties()->paintOrder.get().value();
  if (updatePatternSlots) {
    AssignSpanPatternSlotPair(span, *style, fillPaint, strokePaint, patternSlots);
  }
}

/// Resolves renderer-facing per-span style properties from each span's sourceEntity.
/// Layout-facing span state is delegated to TextEngine.
///
/// `contextFill` / `contextStroke` are the context element's paints for the text instance,
/// substituted when a span's fill or stroke computes to `context-fill` / `context-stroke` - the
/// render-tree instantiation resolved them (including any \ref components::PaintContextRemap) on
/// the instance, and spans share the text element's coordinate space.
///
/// `strokeScale` is the text's `non-scaling-stroke` adjustment (\ref TextStrokeLengthScale), which
/// each span's stroke width and dash lengths, and each decoration's stroke width, take as the text
/// root's stroke does.
///
/// `spansHaveOwnEffectInstances` says whether the copy being drawn has the per-span rendering
/// instances that carry span-level `clip-path` / `mask` / `filter`. When it does not, every span is
/// left for this draw to paint, without those effects.
/// An owner slice that already has layout and layer ownership may skip refreshing those fields.
///
/// `spanPatterns` are the span patterns the drawing instance stages from slot
/// `spanPatternSlotBase`: each span whose own fill or stroke references one of them (directly or
/// via `context-fill` / `context-stroke`) is pointed at its slot.
void resolvePerSpanStyles(Registry& registry, components::ComputedTextComponent& text,
                          EntityHandle textRootHandle,
                          const components::ResolvedPaintServer& contextFill,
                          const components::ResolvedPaintServer& contextStroke, double strokeScale,
                          bool spansHaveOwnEffectInstances, bool refreshLayoutAndOwnership,
                          std::span<const components::SpanPatternPaint> spanPatterns,
                          std::uint64_t spanPatternSlotBase,
                          const TextStyleContext* styleContext = nullptr) {
  if (refreshLayoutAndOwnership) {
    if (auto* textEngine = registry.ctx().find<TextEngine>()) {
      textEngine->resolvePerSpanLayoutStyles(textRootHandle, text, styleContext);
    }
  }

  const auto resolveSpanPaint = [&](const PaintServer& paint, bool externalHost,
                                    bool stroke) -> components::ResolvedPaintServer {
    return ResolveSpanPaintWithContext(registry, paint, externalHost, stroke, contextFill,
                                       contextStroke);
  };

  const Box2d viewBox = SpanStyleViewBox(registry, textRootHandle, styleContext);
  SpanStrokeLengthCache strokeLengths(registry);
  const bool updatePatternSlots = !spanPatterns.empty() || text.spanPatternSlotsAssigned;
  const std::unordered_map<std::uint64_t, std::uint64_t> patternSlots =
      spanPatterns.empty() ? std::unordered_map<std::uint64_t, std::uint64_t>{}
                           : BuildSpanPatternSlots(spanPatterns, spanPatternSlotBase);

  for (auto& span : text.spans) {
    if (span.sourceEntity == entt::null) {
      if (updatePatternSlots) {
        ClearSpanPatternSlotPair(span);
      }
      continue;
    }

    if (refreshLayoutAndOwnership) {
      const SpanLayerOwnership ownership = ResolveSpanLayerOwnership(
          registry, textRootHandle.entity(), span.sourceEntity, spansHaveOwnEffectInstances);
      span.effectOwner = ownership.effectOwner;
      span.opacity = ownership.opacity;
    }

    const FontMetrics baseFm = FontMetrics::DefaultsWithFontSize(12.0);
    const auto [styleEntity, style] = SpanStyleSource(registry, styleContext, span.sourceEntity);
    ApplySpanComputedStyle(span, styleEntity, style, viewBox, strokeScale, strokeLengths,
                           updatePatternSlots, patternSlots, resolveSpanPaint);
    ResolveSpanDecorations(registry, styleEntity, span, viewBox, baseFm, strokeScale, patternSlots,
                           resolveSpanPaint);
  }
  if (updatePatternSlots) {
    text.spanPatternSlotsAssigned = !spanPatterns.empty();
  }
}

/// The part of \p box inside \p bounds, with zero size when they do not meet.
Box2d ClampedIntersection(const Box2d& box, const Box2d& bounds) {
  const Vector2d topLeft(std::max(box.topLeft.x, bounds.topLeft.x),
                         std::max(box.topLeft.y, bounds.topLeft.y));
  return Box2d(topLeft,
               Vector2d(std::max(topLeft.x, std::min(box.bottomRight.x, bounds.bottomRight.x)),
                        std::max(topLeft.y, std::min(box.bottomRight.y, bounds.bottomRight.y))));
}

/// Furthest reach of the strokes of the text that \p instance draws and of its spans, in the units
/// of the text. A span can have a wider stroke than its text element, and a copy made by `<use>`
/// has its own styles.
double TextStrokeReach(Registry& registry, const components::RenderingInstanceComponent& instance,
                       NonScalingStrokeMode strokeMode) {
  double reach = 0.0;
  const EntityHandle text = instance.styleHandle(registry);
  donner::components::ForAllChildrenRecursive(text, [&](EntityHandle element) {
    const auto* style = element.try_get<components::ComputedStyleComponent>();
    if (style == nullptr || !style->properties()) {
      return;
    }
    const PropertyRegistry& properties = *style->properties();
    const double width = components::LayoutSystem::resolveStrokeWidth(
        text, element, properties.strokeWidth.get().value());
    reach = std::max(
        reach, StrokeCullHalfExtent(
                   EffectiveStrokeWidth(width, strokeMode, instance.worldFromEntityTransform),
                   properties.strokeLinecap.get().value(), properties.strokeLinejoin.get().value(),
                   properties.strokeMiterlimit.get().value()));
  });
  return reach;
}

/// Surface bounds of the fill and stroke of a shape or text, or nullopt when its stroke has no
/// finite reach. Markers are painted on their own and do not count.
std::optional<Box2d> FillAndStrokeBounds(Registry& registry,
                                         const components::RenderingInstanceComponent& instance,
                                         const components::ComputedStyleComponent& style,
                                         NonScalingStrokeMode strokeMode,
                                         const Transform2d& surfaceFromCanvas) {
  const EntityHandle styleHandle = instance.styleHandle(registry);
  if (const auto* path = components::ShapeSystem::geometryHandle(styleHandle)
                             .try_get<components::ComputedPathComponent>()) {
    const double strokeWidth =
        style.properties() ? ResolvedStrokeWidth(registry, instance, *style.properties()) : 0.0;
    return StrokedDeviceBox(path->localBounds(), style, instance.resolvedStroke, strokeWidth,
                            strokeMode, instance.worldFromEntityTransform, surfaceFromCanvas);
  }

  const Box2d box = RenderingObjectBoundingBox(registry, styleHandle).value_or(Box2d());
  // Glyphs can reach outside the object bounding box.
  const double reach =
      std::min(box.width(), box.height()) + TextStrokeReach(registry, instance, strokeMode);
  if (!std::isfinite(reach)) {
    return std::nullopt;
  }
  return (instance.worldFromEntityTransform * surfaceFromCanvas)
      .transformBox(box.inflatedBy(reach));
}

/// Raster limit for a pattern under a filter, whose reach the surface of \p surfaceSize pixels does
/// not bound.
int FilteredPatternRasterLimit(const Vector2d& surfaceSize) {
  constexpr double kMinimum = 64.0;
  return static_cast<int>(std::clamp(2.0 * std::max(surfaceSize.x, surfaceSize.y), kMinimum,
                                     static_cast<double>(kMaxPatternTileRasterDimension)));
}

/// Owned tile bounds and transforms for one pattern placement.
struct PatternPlacement {
  Box2d tileBounds;                           ///< Tile bounds at the pattern origin.
  Transform2d patternContentFromPatternTile;  ///< Transform used while painting the tile content.
  Transform2d targetFromPattern;              ///< Placement of the tile in the consuming entity.
};

/// Transform used while painting the content of a pattern whose tile is \p tileBounds.
Transform2d PatternContentFromPatternTile(const components::ComputedPatternComponent& pattern,
                                          const Box2d& tileBounds, const Box2d& pathBounds) {
  if (pattern.viewBox) {
    return pattern.preserveAspectRatio.elementContentFromViewBoxTransform(tileBounds.toOrigin(),
                                                                          pattern.viewBox);
  }
  return pattern.patternContentUnits == PatternContentUnits::ObjectBoundingBox
             ? Transform2d::Scale(pathBounds.size())
             : Transform2d();
}

/// Resolve pattern placement without changing renderer state or retaining component borrows.
std::optional<PatternPlacement> ResolvePatternPlacement(
    Registry& registry, const components::RenderingInstanceComponent& instance,
    const components::PaintResolvedReference& ref, EntityHandle target,
    const components::ComputedPatternComponent& pattern, Box2d rect) {
  if (components::ViewBoxDisablesRendering(pattern.viewBox)) {
    return std::nullopt;
  }

  const Box2d viewBox = components::LayoutSystem().getViewBox(instance.dataHandle(registry));
  // For paints inherited via `context-fill` / `context-stroke`, objectBoundingBox units resolve
  // against the context element's bounding box instead of the consuming shape's.
  const Box2d pathBounds =
      ref.contextRemap
          ? ref.contextRemap->contextBounds
          : RenderingObjectBoundingBox(registry, instance.styleHandle(registry)).value_or(Box2d());

  const bool objectBoundingBox = pattern.patternUnits == PatternUnits::ObjectBoundingBox;

  if (objectBoundingBox) {
    if (NearZero(pathBounds.width()) || NearZero(pathBounds.height())) {
      return std::nullopt;
    }

    const Vector2d rectSize = rect.size();
    rect.topLeft = rect.topLeft * pathBounds.size() + pathBounds.topLeft;
    rect.bottomRight = rectSize * pathBounds.size() + rect.topLeft;
  }

  const Transform2d patternContentFromPatternTile =
      PatternContentFromPatternTile(pattern, rect, pathBounds);

  // Resolve the pattern's own transform (patternTransform attribute).
  const auto* maybeTransformComponent =
      target.try_get<components::ComputedLocalTransformComponent>();
  Transform2d contextFromPattern;
  if (maybeTransformComponent) {
    const Vector2d origin = maybeTransformComponent->transformOrigin;
    // Pivot order matches shapes (LayoutSystem::getEntityFromParentTransform, #609):
    // `Translate(-origin)*M*Translate(origin)` (left-first `operator*`). The reversed order
    // offsets the pattern tile away from its `transform-origin` pivot (#621).
    const FontMetrics patternFontMetrics =
        components::LayoutSystem::resolveFontMetrics(*target.registry(), target.entity(), viewBox);
    const std::optional<Transform2d> maybeParentFromEntity =
        maybeTransformComponent->rawCssTransform.tryCompute(viewBox, patternFontMetrics);
    if (!maybeParentFromEntity.has_value()) {
      return std::nullopt;
    }
    contextFromPattern =
        Transform2d::Translate(-origin) * *maybeParentFromEntity * Transform2d::Translate(origin);
  }

  // Context paints are positioned in the context element's user space, then remapped into the
  // consuming entity's local space.
  const Transform2d entityFromContextTransform =
      ref.contextRemap ? ref.contextRemap->entityFromContextTransform : Transform2d();
  const Transform2d targetFromPattern =
      Transform2d::Translate(rect.topLeft) * contextFromPattern * entityFromContextTransform;
  if (!std::all_of(std::begin(targetFromPattern.data), std::end(targetFromPattern.data),
                   [](double value) { return std::isfinite(value); })) {
    return std::nullopt;
  }

  return PatternPlacement{rect.toOrigin(), patternContentFromPatternTile, targetFromPattern};
}

/// Build a cached path view, allowing deferred borrowing only while its geometry stays stable.
/// Scoped external-use styles can recompute the same child between draws.
PathShape toPathShape(EntityHandle sourceEntity,
                      const components::ComputedPathComponent& path UTILS_LIFETIME_BOUND,
                      const components::ComputedStyleComponent& style) {
  PathShape shape;
  shape.path = &path.spline;
  shape.fillRule = style.properties()->fillRule.get().value();
  shape.sourceEntity = sourceEntity;
  shape.allowDeferredGeometry =
      !sourceEntity.registry()->ctx().contains<components::ExternalUseStyleContext>();
  return shape;
}

StrokeParams toStrokeParams(Registry& registry,
                            const components::RenderingInstanceComponent& instance,
                            const components::ComputedStyleComponent& style,
                            NonScalingStrokeMode strokeMode) {
  StrokeParams stroke;
  const auto& properties = *style.properties();

  const EntityHandle dataHandle = instance.dataHandle(registry);
  const EntityHandle styleHandle = instance.styleHandle(registry);
  const EntityHandle geometryHandle = components::ShapeSystem::geometryHandle(styleHandle);

  components::ShapeStrokeLengths lengths = components::ResolveShapeStrokeLengths(
      dataHandle, styleHandle, properties,
      geometryHandle.try_get<components::ComputedPathComponent>(), strokeMode,
      instance.worldFromEntityTransform);
  stroke.strokeWidth = lengths.width;
  stroke.lineCap = properties.strokeLinecap.get().value();
  stroke.lineJoin = properties.strokeLinejoin.get().value();
  stroke.miterLimit = properties.strokeMiterlimit.get().value();
  stroke.dashArray = std::move(lengths.dashArray);
  stroke.dashOffset = lengths.dashOffset;
  return stroke;
}

/// Builds the paint remap that carries a `non-scaling-stroke` paint server from the element's
/// local space into host (root canvas) space.
///
/// The stroke centerline is transformed into host space and stroked there, but paint servers stay
/// authored in local space. The remap's `entityFromContextTransform` composes the forward
/// local-to-host transform onto the paint's resolved transform, and `contextBounds` preserves the
/// authored local bounding box so `objectBoundingBox` paint units still resolve against the
/// element's own box rather than the host-space geometry bounds.
components::PaintContextRemap ComposeStrokeHostRemap(
    const std::optional<components::PaintContextRemap>& existing, const Transform2d& hostFromLocal,
    const Box2d& localBounds) {
  components::PaintContextRemap remap;
  if (existing) {
    // An unresolved remap carries a placeholder transform that only the marker placement loop can
    // fill in, and a shape's own stroke pass never runs from inside that loop. Every draw site that
    // reaches a path stroke calls `applyDrawTimeContextRemaps` on the paint first, so the
    // invariant holds for authored content as well as for internally built paint.
    UTILS_RELEASE_ASSERT_MSG(!existing->resolveAtDrawTime,
                             "host-space stroke needs a resolved paint context transform");
    remap = *existing;
    remap.entityFromContextTransform = remap.entityFromContextTransform * hostFromLocal;
  } else {
    remap.contextBounds = localBounds;
    remap.entityFromContextTransform = hostFromLocal;
  }
  return remap;
}

/// Returns whether a pattern paints \p instance's stroke. A pattern's tile placement is built in
/// path-local space and is not part of the stroke pass, so such a stroke cannot be handed
/// host-space geometry.
bool StrokeIsPatternPainted(const components::RenderingInstanceComponent& instance) {
  const auto* strokeRef = std::get_if<components::PaintResolvedReference>(&instance.resolvedStroke);
  return strokeRef != nullptr &&
         strokeRef->reference.handle.try_get<components::ComputedPatternComponent>() != nullptr;
}

/// Resolves how a shape's stroke is realized under its CTM. @see NonScalingStrokeMode.
NonScalingStrokeMode ShapeNonScalingStrokeMode(
    const components::RenderingInstanceComponent& instance,
    const components::ComputedStyleComponent& style) {
  return ResolveNonScalingStrokeMode(style.properties()->vectorEffect.getOr(VectorEffect::None),
                                     instance.worldFromEntityTransform,
                                     StrokeIsPatternPainted(instance));
}

/// Returns whether a shape's stroke must be drawn by transforming its centerline into host (root
/// canvas) space before stroking.
bool UseHostSpaceStroke(const components::RenderingInstanceComponent& instance,
                        const components::ComputedStyleComponent& style, const PaintParams& paint) {
  return ShapeNonScalingStrokeMode(instance, style) == NonScalingStrokeMode::HostSpace &&
         paint.drawStrokeComponent && !std::holds_alternative<PaintServer::None>(paint.stroke) &&
         paint.strokeParams.strokeWidth > 0.0;
}

/// The canvas background painted into the root element group: its color and its rectangle in
/// canvas coordinates.
struct RootCanvasBackground {
  css::RGBA color;
  Box2d canvasRect;
};

/// CSS Backgrounds 3 section 2.11.1 propagates the root background to the canvas. Compositing 1
/// section 8.3 paints it into the root element group, so it is drawn as the root's first paint,
/// inside the root's opacity, mask, clip-path and filter layers (except a default-region filter
/// reference; see RootBackgroundIsBelowFilter), in canvas coordinates rather than the root's
/// viewBox user space. A range beginning at a descendant (a layer, mask or thumbnail)
/// retains its transparent backdrop and has no value here.
std::optional<RootCanvasBackground> ResolveRootCanvasBackground(Registry& registry,
                                                                Entity first = entt::null) {
  const Entity root = registry.ctx().get<components::SVGDocumentContext>().rootEntity;
  if (first != entt::null && first != root) {
    return std::nullopt;
  }
  const auto* style = registry.try_get<components::ComputedStyleComponent>(root);
  if (!style || !style->properties()) {
    return std::nullopt;
  }
  const auto& properties = *style->properties();
  // A root with `display: none` has no rendering instance and never reaches here; the check is
  // kept so the function stays correct on its own.
  if (!properties.backgroundColor.isSpecified() || properties.display.get() == Display::None) {
    return std::nullopt;
  }
  const auto color =
      properties.backgroundColor.get().value().resolve(ResolvedCurrentColor(properties), 1.0f);
  if (color.a == 0) {
    return std::nullopt;
  }
  const Vector2i size = components::LayoutSystem().calculateCanvasScaledDocumentSize(
      registry, components::LayoutSystem::InvalidSizeBehavior::ReturnDefault,
      /*allowMutation=*/false);
  if (size.x <= 0 || size.y <= 0) {
    return std::nullopt;
  }
  return RootCanvasBackground{color, Box2d::FromXYWH(0, 0, size.x, size.y)};
}

/// Sets a flag for the guard's lifetime and then restores its previous value, so nested scopes and
/// early returns leave it as they found it.
class ScopedFlag {
public:
  explicit ScopedFlag(bool& flag, bool value = true)
      : flag_(flag), saved_(std::exchange(flag, value)) {}
  ~ScopedFlag() { flag_ = saved_; }
  ScopedFlag(const ScopedFlag&) = delete;
  ScopedFlag& operator=(const ScopedFlag&) = delete;

private:
  bool& flag_;
  bool saved_;
};

/// Paints the canvas background when @p first is the root. Returns the root entity when it painted,
/// else null.
Entity PaintRootBackground(RendererInterface& renderer, Registry& registry,
                           const Transform2d& surfaceFromCanvas, Entity first = entt::null) {
  const std::optional<RootCanvasBackground> background =
      ResolveRootCanvasBackground(registry, first);
  if (!background.has_value()) {
    return entt::null;
  }
  PaintParams paint;
  paint.fill = PaintServer::Solid(css::Color(background->color));
  paint.viewBox = background->canvasRect;
  renderer.setTransform(surfaceFromCanvas);
  renderer.setPaint(paint);
  renderer.drawRect(paint.viewBox, {});
  return registry.ctx().get<components::SVGDocumentContext>().rootEntity;
}

/// Extends the scanned bounds of a range by the canvas background that the root paints when the
/// range begins at the root. The root's effects can only shrink that area, so the union stays a
/// superset. Unknown bounds stay unknown.
std::optional<Box2d> WithRootBackgroundBounds(Registry& registry, Entity firstEntity,
                                              const Transform2d& surfaceFromCanvas,
                                              const std::optional<Box2d>& scanned, bool unknown) {
  if (unknown) {
    return scanned;
  }
  const std::optional<RootCanvasBackground> background =
      ResolveRootCanvasBackground(registry, firstEntity);
  if (!background.has_value()) {
    return scanned;
  }
  Box2d bounds = surfaceFromCanvas.transformBox(background->canvasRect);
  if (scanned.has_value()) {
    bounds.addBox(*scanned);
  }
  return bounds;
}

PaintParams toPaintParams(Registry& registry,
                          const components::RenderingInstanceComponent& instance,
                          const components::ComputedStyleComponent& style) {
  PaintParams paint;
  const auto& properties = *style.properties();

  paint.opacity = properties.opacity.get().value();
  paint.fill = instance.resolvedFill;
  paint.fillOpacity = properties.fillOpacity.get().value();
  paint.stroke = instance.resolvedStroke;
  paint.spanContextFill = instance.spanContextFill;
  paint.spanContextStroke = instance.spanContextStroke;
  paint.strokeOpacity = properties.strokeOpacity.get().value();
  paint.currentColor = ResolvedCurrentColor(properties);
  paint.viewBox = components::LayoutSystem().getViewBox(instance.dataHandle(registry));

  paint.strokeParams =
      toStrokeParams(registry, instance, style, ShapeNonScalingStrokeMode(instance, style));

  return paint;
}

/// Charge the flattened records of \p clipPaths and the geometry they name to \p budget, stopping
/// at the first charge that does not fit.
[[nodiscard]] bool ReserveClipGeometry(const components::ComputedClipPathsComponent& clipPaths,
                                       RendererTextMaterializationBudget& budget,
                                       RendererDriver::SecurityStats* securityStats) {
  const std::size_t shapeCount = clipPaths.flattenedCount();
  if (shapeCount > std::numeric_limits<std::size_t>::max() / sizeof(ClipPathShape) ||
      !budget.reserve({.bytes = shapeCount * sizeof(ClipPathShape), .decodeWork = shapeCount})) {
    return false;
  }
  return clipPaths.forEachClipPath(
      [&](const components::ComputedClipPathsComponent::ClipPath& path) -> bool {
        if (securityStats) {
          ++securityStats->clipGeometryPathsPreflighted;
        }
        const std::size_t commands = path.path->commands().size();
        const std::size_t points = path.path->points().size();
        const std::optional<std::size_t> retainedBytes = path.path->retainedBytes();
        return retainedBytes.has_value() &&
               commands <= std::numeric_limits<std::size_t>::max() - points &&
               budget.reserve({.uniqueOutlines = 1,
                               .commands = commands,
                               .points = points,
                               .bytes = *retainedBytes,
                               .decodeWork = commands + points});
      });
}

/// Outer `<clipPath>` transforms split so root-space-reset nested clips exclude the outer
/// `<clipPath>`'s own transform.
struct OuterClipTransforms {
  Transform2d userFromObjectBox;
  Transform2d userFromClipPath;
  bool foldOuterClipTransform = false;
};

OuterClipTransforms ResolveOuterClipTransforms(
    const components::ComputedClipPathsComponent& clipPaths,
    const std::optional<components::ResolvedClipPath>& resolvedClip,
    const std::optional<Box2d>& objectBounds) {
  OuterClipTransforms result;
  if (resolvedClip && resolvedClip->valid()) {
    result.userFromClipPath = components::LayoutSystem()
                                  .getAbsoluteTransformComponent(resolvedClip->reference.handle)
                                  .worldFromEntity;
    if (resolvedClip->units == ClipPathUnits::ObjectBoundingBox && objectBounds.has_value()) {
      result.userFromObjectBox =
          Transform2d::Scale(objectBounds->size()) * Transform2d::Translate(objectBounds->topLeft);
    }
  }
  result.foldOuterClipTransform =
      clipPaths.hasRootSpaceReset() && !result.userFromClipPath.isIdentity();
  return result;
}

Transform2d FoldOuterClipShapeTransform(
    const components::ComputedClipPathsComponent::ClipPath& path,
    const OuterClipTransforms& outerTransforms) {
  if (!outerTransforms.foldOuterClipTransform || path.groupPathCount != 0) {
    return path.parentFromEntity;
  }
  const Transform2d userFromEntryBase =
      path.inRootSpace ? outerTransforms.userFromObjectBox
                       : (outerTransforms.userFromObjectBox * outerTransforms.userFromClipPath);
  return path.parentFromEntity * userFromEntryBase;
}

ResolvedClip toResolvedClip(const components::RenderingInstanceComponent& instance,
                            const components::ComputedStyleComponent& style, Registry& registry,
                            RendererTextMaterializationBudget& copyBudget,
                            RendererDriver::SecurityStats* securityStats) {
  ResolvedClip clip;
  clip.clipRect = instance.clipRect;
  // Note: mask is handled separately by the caller, not through ResolvedClip.

  if (const auto* clipPaths =
          instance.styleHandle(registry).try_get<components::ComputedClipPathsComponent>()) {
    // Compute objectBoundingBox and clipPath-self transform if needed. Keep the outer
    // `<clipPath>`'s own transform off root-space-reset nested clips so they stay in referencing
    // space, matching BoundingBoxQuery::ownClipRegion().
    const bool needsObjectBounds =
        instance.clipPath && instance.clipPath->units == ClipPathUnits::ObjectBoundingBox;
    const OuterClipTransforms outerTransforms = ResolveOuterClipTransforms(
        *clipPaths, instance.clipPath,
        needsObjectBounds ? RenderingObjectBoundingBox(registry, instance.styleHandle(registry))
                          : std::nullopt);
    clip.clipPathUnitsTransform =
        outerTransforms.foldOuterClipTransform
            ? Transform2d()
            : (outerTransforms.userFromObjectBox * outerTransforms.userFromClipPath);

    RendererTextMaterializationBudget candidateBudget = copyBudget;
    if (!ReserveClipGeometry(*clipPaths, candidateBudget, securityStats)) {
      copyBudget.reject();
      if (securityStats) {
        securityStats->clipGeometryCopyRejected = true;
      }
      clip.clipPaths.emplace_back();
      return clip;
    }

    copyBudget = std::move(candidateBudget);
    clip.sourceEntity = instance.styleHandle(registry);
    clip.clipPaths.reserve(clipPaths->flattenedCount());
    clipPaths->forEachClipPath([&](const components::ComputedClipPathsComponent::ClipPath& path) {
      ClipPathShape shape;
      shape.path = *path.path;
      // Per CSS Masking 1 section 6.2, `clip-rule` applies only to graphics elements inside
      // `<clipPath>` (and CSS basic shapes carry their own rule); the referencing element's
      // `clip-rule` never overrides the clip path's winding rule.
      shape.fillRule = path.clipRule == ClipRule::EvenOdd ? FillRule::EvenOdd : FillRule::NonZero;
      shape.parentFromEntity = FoldOuterClipShapeTransform(path, outerTransforms);
      shape.layer = path.layer;
      shape.groupPathCount = path.groupPathCount;
      clip.clipPaths.push_back(std::move(shape));
    });
  }

  // If clip-path is set but has no computed paths (e.g., empty <clipPath> element),
  // add an empty path to force a clip that hides everything.
  if (instance.hasClipPath() && clip.clipPaths.empty()) {
    clip.clipPaths.emplace_back();
  }

  return clip;
}

/// Draw order of the last instance among the mask, marker and pattern content drawn for
/// @p instance, or the instance's own draw order when it draws none. Content shared from an
/// earlier element lies before the instance and does not extend the result.
int DrawnContentLastDrawOrder(Registry& registry,
                              const components::RenderingInstanceComponent& instance) {
  int last = instance.drawOrder;
  instance.forEachDrawnContent([&](const components::SubtreeInfo& content) {
    if (const auto* contentLast =
            registry.try_get<components::RenderingInstanceComponent>(content.lastRenderedEntity)) {
      last = std::max(last, contentLast->drawOrder);
    }
  });
  return last;
}

/// Draw order of @p entity's rendering instance, or the largest draw order when it has none.
int DrawOrderOrLast(Registry& registry, Entity entity) {
  const auto* instance = registry.try_get<components::RenderingInstanceComponent>(entity);
  return instance != nullptr ? instance->drawOrder : std::numeric_limits<int>::max();
}

/// Whether a range draw that ends at draw order @p lastDrawOrder still has instances to draw. The
/// range's last entity is not always visited by the caller's loop: when it is content drawn for
/// an earlier instance, that instance consumes it, so the draw order ends the range too.
bool RangeDrawContinues(const RenderingInstanceView& view, bool reachedLast, int lastDrawOrder) {
  return !view.done() && !reachedLast && view.get().drawOrder <= lastDrawOrder;
}

/// Advances @p view to @p entity, or to its end when @p entity is not in it.
void SeekToEntity(RenderingInstanceView& view, Entity entity) {
  while (!view.done() && view.currentEntity() != entity) {
    view.advance();
  }
}

/// Finds shared mask, marker and pattern content that was instantiated before a range of instances,
/// visiting each content once.
class EarlierDrawnContent {
public:
  /// Finds content before @p firstDrawOrder.
  EarlierDrawnContent(Registry& registry, int firstDrawOrder)
      : registry_(registry), firstDrawOrder_(firstDrawOrder) {}

  /// Queue the earlier content that @p entity draws, unless it was queued before.
  void queueContentOf(Entity entity) {
    const auto& instance = registry_.get<components::RenderingInstanceComponent>(entity);
    instance.forEachDrawnContent([this](const components::SubtreeInfo& content) {
      const auto* first =
          registry_.try_get<components::RenderingInstanceComponent>(content.firstRenderedEntity);
      const auto* last =
          registry_.try_get<components::RenderingInstanceComponent>(content.lastRenderedEntity);
      if (first != nullptr && last != nullptr && first->drawOrder < firstDrawOrder_ &&
          queued_.insert(content.firstRenderedEntity).second) {
        pending_.emplace_back(first->drawOrder, last->drawOrder);
      }
    });
  }

  /// The queued content and the content that it draws in turn, in draw order and without
  /// @p excluded, which is sorted.
  std::vector<Entity> collect(std::span<const Entity> excluded) {
    if (pending_.empty()) {
      return {};
    }
    const auto drawOrder = [this](Entity entity) {
      return registry_.get<components::RenderingInstanceComponent>(entity).drawOrder;
    };
    const std::vector<Entity> before = instancesBefore(excluded);
    std::vector<bool> drawn(before.size());
    while (!pending_.empty()) {
      const auto [first, last] = pending_.back();
      pending_.pop_back();
      const auto begin = std::ranges::lower_bound(before, first, {}, drawOrder);
      const auto end = std::ranges::upper_bound(before, last, {}, drawOrder);
      for (auto it = begin; it < end; ++it) {
        const auto index = static_cast<std::size_t>(it - before.begin());
        if (!drawn[index]) {
          drawn[index] = true;
          queueContentOf(*it);
        }
      }
    }

    std::vector<Entity> result;
    for (std::size_t i = 0; i < before.size(); ++i) {
      if (drawn[i]) {
        result.push_back(before[i]);
      }
    }
    return result;
  }

private:
  std::vector<Entity> instancesBefore(std::span<const Entity> excluded) const {
    std::vector<Entity> result;
    for (RenderingInstanceView view(registry_);
         !view.done() && view.get().drawOrder < firstDrawOrder_; view.advance()) {
      if (!std::binary_search(excluded.begin(), excluded.end(), view.currentEntity())) {
        result.push_back(view.currentEntity());
      }
    }
    return result;
  }

  Registry& registry_;
  int firstDrawOrder_;
  std::vector<std::pair<int, int>> pending_;  ///< Draw order ranges that are still to be visited.
  std::unordered_set<Entity> queued_;         ///< First entities of the content queued so far.
};

/// \ref CollectRenderingSlice of the main pass, which leaves out offscreen feImage shadow instances
/// (see \ref CollectOffscreenFeImageShadowEntities).
std::vector<Entity> CollectMainEntities(
    Registry& registry, std::optional<std::pair<Entity, Entity>> range = std::nullopt) {
  return CollectRenderingSlice(registry, range, CollectOffscreenFeImageShadowEntities(registry));
}

css::Color resolveFillColor(const components::RenderingInstanceComponent& instance,
                            const components::ComputedStyleComponent& style) {
  const auto& properties = *style.properties();
  const css::RGBA currentColor = ResolvedCurrentColor(properties);
  const float fillOpacity = NarrowToFloat(properties.fillOpacity.get().value());

  const auto resolveSolid = [&](const PaintServer::Solid& solid) {
    return css::Color(solid.color.resolve(currentColor, fillOpacity));
  };

  if (const auto* resolved = std::get_if<PaintServer::Solid>(&instance.resolvedFill)) {
    return resolveSolid(*resolved);
  }

  const PaintServer fill = properties.fill.get().value();
  if (const auto* solid = std::get_if<PaintServer::Solid>(&fill.value)) {
    return resolveSolid(*solid);
  }

  return css::Color(css::RGBA(currentColor.r, currentColor.g, currentColor.b,
                              static_cast<uint8_t>(NarrowToFloat(currentColor.a) * fillOpacity)));
}

/// The `non-scaling-stroke` mode of a text element's stroke. A text stroke expands glyph outlines
/// in local space, so it can never be handed host-space geometry and always takes the scalar width
/// adjustment.
NonScalingStrokeMode TextNonScalingStrokeMode(
    const components::RenderingInstanceComponent& instance,
    const components::ComputedStyleComponent& style) {
  return ResolveNonScalingStrokeMode(style.properties()->vectorEffect.getOr(VectorEffect::None),
                                     instance.worldFromEntityTransform,
                                     /*geometryMustStayLocal=*/true);
}

/// The factor that `non-scaling-stroke` applies to a text element's stroke lengths, which
/// `toStrokeParams` applies to the text root's stroke and the span resolution to each span's.
double TextStrokeLengthScale(const components::RenderingInstanceComponent& instance,
                             const components::ComputedStyleComponent& style) {
  return EffectiveStrokeWidth(1.0, TextNonScalingStrokeMode(instance, style),
                              instance.worldFromEntityTransform);
}

double ResolveTextIndentPx(Registry& registry, Entity entity, const PropertyRegistry& properties,
                           double inlineSizePx, const Box2d& viewBox,
                           const FontMetrics& elementMetrics) {
  const Lengthd indent = properties.textIndent.get().value();
  const Box2d percentBox = Box2d::FromXYWH(0, 0, inlineSizePx, inlineSizePx);
  if (properties.textIndentAncestorHops == 0 || !indent.usesFontMetricUnit()) {
    return indent.toPixels(percentBox, elementMetrics, Lengthd::Extent::X);
  }
  Entity declaring = entity;
  for (uint16_t hop = 0; hop < properties.textIndentAncestorHops; ++hop) {
    const auto* tree = registry.try_get<donner::components::TreeComponent>(declaring);
    if (!tree || tree->parent() == entt::null || !registry.valid(tree->parent())) {
      break;
    }
    declaring = tree->parent();
  }
  FontMetrics declaringMetrics =
      components::LayoutSystem::resolveFontMetrics(registry, declaring, viewBox, true);
  if (!declaringMetrics.viewportSize.has_value()) {
    declaringMetrics.viewportSize = elementMetrics.viewportSize;
  }
  return indent.toPixels(percentBox, declaringMetrics, Lengthd::Extent::X);
}

TextParams toTextParams(Registry& registry, const components::RenderingInstanceComponent& instance,
                        const components::ComputedStyleComponent& style,
                        const components::TextComponent* textComp, EntityHandle textRootHandle) {
  TextParams params;
  const auto& properties = *style.properties();
  const css::RGBA currentColor = ResolvedCurrentColor(properties);

  params.fillColor = resolveFillColor(instance, style);

  if (const auto* stroke = std::get_if<PaintServer::Solid>(&instance.resolvedStroke)) {
    const float strokeOpacity = NarrowToFloat(properties.strokeOpacity.get().value());
    params.strokeColor = css::Color(stroke->color.resolve(currentColor, strokeOpacity));
  }

  // Always populate stroke params when there's any non-none stroke (solid, gradient, or pattern),
  // so that the renderer knows to stroke text outlines.
  if (!std::holds_alternative<PaintServer::None>(instance.resolvedStroke)) {
    params.strokeParams =
        toStrokeParams(registry, instance, style, TextNonScalingStrokeMode(instance, style));
  }

  params.fontFamilies = properties.fontFamily.get().value();
  params.fontSize = properties.fontSize.get().value();
  params.viewBox = components::LayoutSystem().getViewBox(textRootHandle);
  params.fontMetrics = components::LayoutSystem::resolveFontMetrics(
      registry, instance.styleHandle(registry).entity(), params.viewBox);
  if (!properties.lineHeight.get().value().isNormal()) {
    params.lineHeightPx = params.fontMetrics.lhPx;
  }
  params.textAnchor = properties.textAnchor.get().value();
  params.direction = properties.direction.get().value();
  params.bidiOverride = OverridesBidi(properties.unicodeBidi.get().value());
  params.bidiPlaintext = properties.unicodeBidi.get().value() == UnicodeBidi::Plaintext;
  params.textDecoration = properties.textDecoration.get().value();
  params.writingMode = properties.writingMode.get().value();

  // Resolve letter-spacing and word-spacing to pixels.
  params.letterSpacingPx = properties.letterSpacing.get().value().toPixels(
      params.viewBox, params.fontMetrics, Lengthd::Extent::X);
  params.wordSpacingPx = properties.wordSpacing.get().value().toPixels(
      params.viewBox, params.fontMetrics, Lengthd::Extent::X);

  // SVG2 inline-size auto-flow measure (inline/X axis). <= 0 means no wrapping area.
  params.inlineSizePx = properties.inlineSize.get().value().toPixels(
      params.viewBox, params.fontMetrics, Lengthd::Extent::X);

  if (textComp) {
    params.textLength = textComp->textLength;
    params.lengthAdjust = components::PresentedLengthAdjust(registry, textRootHandle.entity());
  }

  params.textIndentPx =
      ResolveTextIndentPx(registry, instance.styleHandle(registry).entity(), properties,
                          params.inlineSizePx, params.viewBox, params.fontMetrics);

  // Pass @font-face declarations so renderers can resolve custom fonts.
  if (auto* resourceManager = registry.ctx().find<components::ResourceManagerContext>()) {
    params.fontFaces = resourceManager->fontFaces();
  }

  // Pass the text root entity for cached layout lookup.
  params.textRootEntity = textRootHandle.entity();
  params.spanEffectOwner = instance.textSpanRoot != entt::null ? instance.dataEntity : entt::null;

  return params;
}

/**
 * @brief The root text entity whose laid-out spans this instance paints.
 *
 * A span instance paints part of another element's text, so it names that root explicitly; every
 * other instance paints its own text, if it has any.
 *
 * @param registry The registry to query.
 * @param instance The rendering instance.
 * @return The text root entity, or `entt::null` when this instance paints no text.
 */
Entity InstanceTextRootEntity(Registry& registry,
                              const components::RenderingInstanceComponent& instance) {
  if (instance.textSpanRoot != entt::null) {
    return instance.textSpanRoot;
  }

  return registry.all_of<components::ComputedTextComponent>(instance.dataEntity)
             ? instance.dataEntity
             : entt::null;
}

#ifdef DONNER_TEXT_ENABLED
/// The laid-out runs for @p textRootHandle: its cached geometry when that is current for the fonts
/// lent now, otherwise a fresh layout.
std::vector<TextRun> TextRootRuns(Registry& registry, TextEngine& textEngine,
                                  EntityHandle textRootHandle,
                                  const components::ComputedTextComponent& text,
                                  const TextParams& params) {
  const auto* fonts = registry.ctx().find<FontManager>();
  const uint64_t hostFontKey = fonts ? fonts->hostFontKey() : 0;
  const auto* cached =
      registry.try_get<components::ComputedTextGeometryComponent>(textRootHandle.entity());
  if (cached == nullptr) {
    return textEngine.layout(text, ToTextLayoutParams(params));
  }
  // Laid out under other lent fonts, its runs may name faces this occurrence does not see.
  if (cached->hostFontKey != hostFontKey || cached->retryAfterTextPathWorkRejection) {
    return textEngine.ensureComputedTextGeometryComponent(textRootHandle).runs;
  }
  return cached->runs.empty() ? textEngine.layout(text, ToTextLayoutParams(params)) : cached->runs;
}

/// Whether the renderers try the glyphs of run \p runIndex for SVG artwork: a visible span, no
/// stretched text path, and a font that renders at the run's size.
bool RendererTriesSvgGlyphsOfRun(TextEngine& textEngine,
                                 const components::ComputedTextComponent& text, const TextRun& run,
                                 size_t runIndex) {
  return run.font != FontHandle() && !run.stretchedTextPath &&
         (runIndex >= text.spans.size() ||
          text.spans[runIndex].visibility == Visibility::Visible) &&
         CanRenderTextRun(textEngine.isBitmapOnly(run.font),
                          textEngine.scaleForPixelHeight(run.font, run.usedFontSizePx));
}

/**
 * Choose the SVG glyphs of a whole text root in glyph order, visiting the glyphs the renderers
 * visit, so that drawing the root in several effect groups makes the choices one draw of the root
 * makes, under one set of per-root caps. Stops between runs once \p shouldCancel reports
 * cancellation; the draw that follows is cancelled too.
 */
std::shared_ptr<OpenTypeSvgGlyphSelector> SelectTextRootSvgGlyphs(
    Registry& registry, TextEngine& textEngine, const components::ComputedTextComponent& text,
    std::span<const TextRun> runs, const std::function<bool()>& shouldCancel) {
  auto selector = std::make_shared<OpenTypeSvgGlyphSelector>();
  const auto* fonts = registry.ctx().find<FontManager>();
  if (fonts == nullptr) {
    return selector;
  }
  for (size_t runIndex = 0; runIndex < runs.size(); ++runIndex) {
    if (shouldCancel && shouldCancel()) {
      break;
    }
    const TextRun& run = runs[runIndex];
    if (!RendererTriesSvgGlyphsOfRun(textEngine, text, run, runIndex)) {
      continue;
    }
    for (const TextGlyph& glyph : run.glyphs) {
      if (glyph.glyphIndex != 0) {
        (void)selector->select(registry, *fonts, GlyphFont(run, glyph), glyph.glyphIndex);
      }
    }
  }
  return selector;
}

void PrepareTextRoot(Registry& registry, EntityHandle textRootHandle,
                     components::ComputedTextComponent& text, const TextParams& params,
                     RendererDriverTextFrameCache::Root& preparedRoot,
                     RendererDriver::TextPreparationStats& stats) {
  ++stats.fullElementStylePasses;
  TextEngine& textEngine = registry.ctx().get<TextEngine>();
  textEngine.resolvePerSpanLayoutStyles(textRootHandle, text);
  const std::vector<TextRun> runs =
      TextRootRuns(registry, textEngine, textRootHandle, text, params);
  preparedRoot.elementBounds = ComputeTextBounds(textEngine, runs);
  preparedRoot.svgGlyphs =
      SelectTextRootSvgGlyphs(registry, textEngine, text, runs, params.shouldCancel);

  for (size_t runIndex = 0; runIndex < runs.size(); ++runIndex) {
    Entity owner = entt::null;
    if (runIndex < text.spans.size() && text.spans[runIndex].sourceEntity != entt::null) {
      auto& span = text.spans[runIndex];
      const SpanLayerOwnership ownership =
          ResolveSpanLayerOwnership(registry, textRootHandle.entity(), span.sourceEntity,
                                    /*spansHaveOwnEffectInstances=*/true);
      span.effectOwner = ownership.effectOwner;
      span.opacity = ownership.opacity;
      owner = span.effectOwner;
    }
    auto& group = preparedRoot.groups[owner];
    if (!group.prepared) {
      group.prepared = std::make_shared<PreparedTextDraw>();
      group.prepared->elementBounds = preparedRoot.elementBounds;
      group.text.spanPatternSlotsAssigned = text.spanPatternSlotsAssigned;
    }
    if (runIndex < text.spans.size()) {
      group.text.spans.push_back(text.spans[runIndex]);
    }
    group.prepared->runs.push_back(std::move(runs[runIndex]));
  }
  preparedRoot.prepared = true;
}

bool DrawPreparedInstanceText(RendererInterface& renderer, Registry& registry,
                              const components::RenderingInstanceComponent& instance,
                              Entity textRootEntity, EntityHandle textRootHandle,
                              components::ComputedTextComponent& text, const PaintParams& paint,
                              double strokeLengthScale, bool spansHaveOwnEffectInstances,
                              TextParams& textParams, RendererDriverTextFrameCache& textFrameCache,
                              RendererDriver::TextPreparationStats& textPreparationStats) {
  if (!spansHaveOwnEffectInstances || !registry.ctx().contains<TextEngine>()) {
    return false;
  }

  auto& preparedRoot = textFrameCache.roots[&registry][textRootEntity];
  if (!preparedRoot.prepared) {
    PrepareTextRoot(registry, textRootHandle, text, textParams, preparedRoot, textPreparationStats);
  }
  auto& group = preparedRoot.groups[textParams.spanEffectOwner];
  if (!group.prepared) {
    group.prepared = std::make_shared<PreparedTextDraw>();
    group.prepared->elementBounds = preparedRoot.elementBounds;
  }
  if (!group.stylesResolved) {
    textPreparationStats.spanStyleVisits += group.text.spans.size();
    resolvePerSpanStyles(registry, group.text, textRootHandle, paint.spanContextFill,
                         paint.spanContextStroke, strokeLengthScale,
                         /*spansHaveOwnEffectInstances=*/true,
                         /*refreshLayoutAndOwnership=*/false, instance.spanPatternPaints,
                         textFrameCache.spanPatternSlotBase(registry, instance));
    group.stylesResolved = true;
  }
  textParams.preparedTextDraw = group.prepared;
  textParams.svgGlyphSelector = preparedRoot.svgGlyphs;
  renderer.drawText(registry, group.text, textParams);
  return true;
}
#endif

/**
 * @brief Draw the spans of \p textRootEntity that \p instance is responsible for.
 *
 * @param renderer Backend to emit the draw to.
 * @param registry The registry to query.
 * @param instance The rendering instance being drawn.
 * @param entity Entity owning the instance, for font dependency capture.
 * @param textRootEntity Root text entity supplying the laid-out spans.
 * @param style Computed style of \p entity.
 * @param paint Paint already resolved for \p instance.
 * @param textFrameCache Prepared text shared by all effect instances in this traversal.
 * @param textPreparationStats Counter evidence for full-span style work.
 * @param shouldCancel Polled during glyph preparation and offscreen drawing.
 */
void DrawInstanceText(RendererInterface& renderer, Registry& registry,
                      const components::RenderingInstanceComponent& instance, Entity entity,
                      Entity textRootEntity, const components::ComputedStyleComponent& style,
                      const PaintParams& paint, RendererDriverTextFrameCache& textFrameCache,
                      RendererDriver::TextPreparationStats& textPreparationStats,
                      const std::function<bool()>& shouldCancel) {
  const EntityHandle textRootHandle(registry, textRootEntity);
  auto* text = textRootHandle.try_get<components::ComputedTextComponent>();
  if (text == nullptr) {
    return;
  }

  // A span instance carries the span's own style, which is what its effects and paint resolve
  // against, but the element-level layout parameters belong to the text root.
  const auto* textRootStyle = instance.textSpanRoot != entt::null
                                  ? textRootHandle.try_get<components::ComputedStyleComponent>()
                                  : &style;
  if (textRootStyle == nullptr || !textRootStyle->properties()) {
    return;
  }

  const CapturePaintFontDependencies captureFontDependencies(registry, entity,
                                                             /*preparesReferences=*/false);
  const auto* textComp = textRootHandle.try_get<components::TextComponent>();
  TextParams textParams =
      toTextParams(registry, instance, *textRootStyle, textComp, textRootHandle);
  textParams.shouldCancel = shouldCancel;
  const double strokeLengthScale = TextStrokeLengthScale(instance, *textRootStyle);

  // A shadow instance (from `<use>`) paints the light tree's text, but the span instances that
  // carry `clip-path` / `mask` / `filter` were only created for the light tree, so this draw is the
  // only one that paints the copy. Claiming spans for instances that do not exist in this copy
  // would drop them entirely, so the copy paints every span, without the span-level effects.
  const bool spansHaveOwnEffectInstances = !instance.isShadow(registry);
#ifdef DONNER_TEXT_ENABLED
  if (DrawPreparedInstanceText(renderer, registry, instance, textRootEntity, textRootHandle, *text,
                               paint, strokeLengthScale, spansHaveOwnEffectInstances, textParams,
                               textFrameCache, textPreparationStats)) {
    return;
  }
#else
  (void)textFrameCache;
#endif
  const TextStyleContext* styleContext = nullptr;
  if (!spansHaveOwnEffectInstances) {
#ifndef DONNER_TEXT_ENABLED
    return;
#else
    auto [found, inserted] = textFrameCache.shadowStyles[&registry].try_emplace(entity);
    if (inserted) {
      found->second = BuildShadowTextStyleContext(registry, entity, *text);
    }
    if (!found->second) {
      return;
    }
    styleContext = &*found->second;
    textParams.viewBox = components::LayoutSystem().getViewBox(EntityHandle(registry, entity));
    // Each instance can shape differently from the original text's cached geometry.
    textParams.textRootEntity = entt::null;
#endif
  }
  ++textPreparationStats.fullElementStylePasses;
  textPreparationStats.spanStyleVisits += text->spans.size();
  resolvePerSpanStyles(registry, *text, textRootHandle, paint.spanContextFill,
                       paint.spanContextStroke, strokeLengthScale, spansHaveOwnEffectInstances,
                       /*refreshLayoutAndOwnership=*/true, instance.spanPatternPaints,
                       textFrameCache.spanPatternSlotBase(registry, instance), styleContext);
  renderer.drawText(registry, *text, textParams);
}

const components::ComputedSizedElementComponent* ResolveInstanceSizedElement(
    Registry& registry, Entity entity, const components::RenderingInstanceComponent& instance) {
  if (const auto* sized = registry.try_get<components::ComputedSizedElementComponent>(entity)) {
    return sized;
  }
  return instance.dataHandle(registry).try_get<components::ComputedSizedElementComponent>();
}

std::optional<ImageParams> toImageParams(const components::RenderingInstanceComponent& instance,
                                         Entity entity,
                                         const components::ComputedStyleComponent& style,
                                         const components::LoadedImageComponent& image,
                                         Registry& registry) {
  if (!image.image.has_value()) {
    return std::nullopt;
  }

  const auto* sizedElement = ResolveInstanceSizedElement(registry, entity, instance);
  if (sizedElement == nullptr) {
    return std::nullopt;
  }

  ImageParams params;
  params.targetRect = Box2d::WithSize(Vector2d(image.image->width, image.image->height));
  params.sourceEntity = instance.dataHandle(registry);

  params.imageRendering = style.properties()->imageRendering.get().value();

  return params;
}

/// True when \p instance draws any marker.
bool HasMarkers(const components::RenderingInstanceComponent& instance) {
  return instance.markerStart.has_value() || instance.markerMid.has_value() ||
         instance.markerEnd.has_value();
}

bool IsPlainVisibleLeaf(const components::RenderingInstanceComponent& instance) {
  return instance.visible && !instance.subtreeInfo.has_value() &&
         !instance.resolvedFilter.has_value() && !instance.mask.has_value() &&
         !instance.hasClipPath() && !instance.clipRect.has_value() && !HasMarkers(instance);
}

/// Device bounds for viewport culling a shape, or nullopt when the shape must not be culled. A
/// shape with markers is never culled: its own bounds do not include the markers, which can reach
/// onto the canvas from a path that lies off it.
std::optional<Box2d> CullableDeviceBounds(Registry& registry,
                                          const components::RenderingInstanceComponent& instance,
                                          const EntityHandle& dataHandle,
                                          const components::ComputedStyleComponent& style,
                                          NonScalingStrokeMode strokeMode,
                                          const Transform2d& worldFromEntity,
                                          const Transform2d& surfaceFromCanvas) {
  if (HasMarkers(instance)) {
    return std::nullopt;
  }
  return DeviceDrawableBoundsWithStroke(registry, instance, dataHandle, style, strokeMode,
                                        worldFromEntity, surfaceFromCanvas);
}

bool HasNeutralLeafCompositing(const components::ComputedStyleComponent& style) {
  return style.properties()->opacity.get().value() == 1.0 &&
         style.properties()->mixBlendMode.get().value() == MixBlendMode::Normal &&
         style.properties()->isolation.get().value() != Isolation::Isolate;
}

/// Collect a masked host followed by its mask content, including masks shared with an earlier host.
std::vector<Entity> CollectMaskReplaySlice(Registry& registry, Entity maskedEntity,
                                           Entity maskFirst, Entity maskLast) {
  const std::vector<Entity> feImageShadowEntities = CollectOffscreenFeImageShadowEntities(registry);
  std::vector<Entity> sliceEntities{maskedEntity};
  RenderingInstanceView view(registry);
  while (!view.done() && view.currentEntity() != maskFirst) {
    view.advance();
  }
  for (; !view.done(); view.advance()) {
    const Entity entity = view.currentEntity();
    if (entity == maskedEntity) {
      return {};
    }
    if (!std::binary_search(feImageShadowEntities.begin(), feImageShadowEntities.end(), entity)) {
      sliceEntities.push_back(entity);
    }
    if (entity == maskLast) {
      return sliceEntities;
    }
  }
  return {};
}

}  // namespace

namespace renderer_detail {

void ReportRenderWarning(ParseWarningSink* warningSink, bool verbose, ParseDiagnostic&& warning) {
  if (warningSink != nullptr) {
    warningSink->add(std::move(warning));
  } else if (verbose) {
    std::cerr << warning << '\n';
  }
}

/// Return the SVG object bounding box used by objectBoundingBox effects.
///
/// ShapeSystem covers path-backed elements and their path-backed descendants, but text geometry
/// is produced by TextEngine instead of ComputedPathComponent. Falling back to an empty shape box
/// for text collapses objectBoundingBox filter regions to zero and clips the entire filter output.
/// @p shapeBudget, when given, bounds the work of measuring shape geometry.
std::optional<Box2d> RenderingObjectBoundingBox(Registry& registry, EntityHandle handle,
                                                components::CircleClipGeometryBudget* shapeBudget) {
#ifdef DONNER_TEXT_ENABLED
  if (const TextEngine* textEngine = ObjectBoxTextEngine(registry, handle)) {
    return textEngine->computedObjectBoundingBox(handle);
  }
#else
  (void)registry;
#endif

  return components::ShapeSystem().getShapeBounds(handle, shapeBudget);
}

/**
 * Returns the computed `color` property as RGBA, the value that `currentColor` paints with.
 *
 * The computed value may hold an HSLA color that was built in code, so it is converted here once
 * and renderers only ever see RGBA. `currentcolor` on `color` itself computes to the inherited
 * value during cascade; it falls back to the initial value, black, if it ever reaches this point.
 *
 * @param properties Computed properties of the element being painted.
 */
css::RGBA ResolvedCurrentColor(const PropertyRegistry& properties) {
  return properties.color.get().value().resolve(css::RGBA::RGB(0, 0, 0), /*opacity=*/1.0f);
}

/// Snapshot render instances in draw order, leaving out those in @p excluded, which is sorted.
/// Filter preparation can reorder rendering instance storage, so traversals iterate this snapshot
/// rather than a live view.
///
/// With @p range, the snapshot goes from `range->first` (empty when it is not found) through
/// `range->second` inclusive, or at the last instance when that is never reached. It then keeps
/// the mask, marker and pattern content drawn for the instances in the range: that content is
/// instantiated after the instance that draws it, so it can follow `range->second`, and a range
/// draw reaches it only through the instance. Content that an instance before the range shares with
/// it comes first, before `range->first`. Without @p range, the snapshot holds every instance.
std::vector<Entity> CollectRenderingSlice(Registry& registry,
                                          std::optional<std::pair<Entity, Entity>> range,
                                          std::span<const Entity> excluded) {
  std::vector<Entity> entities;
  RenderingInstanceView view(registry);
  if (range) {
    SeekToEntity(view, range->first);
  }
  bool reachedLast = false;
  // Draw order through which the range's instances draw content. Set by the first instance, so it
  // has a value once `range->second` is reached.
  int contentLastDrawOrder = std::numeric_limits<int>::min();
  while (!view.done()) {
    const Entity entity = view.currentEntity();
    const components::RenderingInstanceComponent& instance = view.get();
    if (reachedLast && instance.drawOrder > contentLastDrawOrder) {
      break;
    }
    if (range) {
      reachedLast = reachedLast || entity == range->second;
      contentLastDrawOrder =
          std::max(contentLastDrawOrder, DrawnContentLastDrawOrder(registry, instance));
    }
    if (!std::binary_search(excluded.begin(), excluded.end(), entity)) {
      entities.push_back(entity);
    }
    view.advance();
  }
  if (range && !entities.empty()) {
    const int firstDrawOrder =
        registry.get<components::RenderingInstanceComponent>(entities.front()).drawOrder;
    EarlierDrawnContent content(registry, firstDrawOrder);
    std::ranges::for_each(entities, [&](Entity entity) { content.queueContentOf(entity); });
    const std::vector<Entity> earlier = content.collect(excluded);
    entities.insert(entities.begin(), earlier.begin(), earlier.end());
  }
  return entities;
}

int SubtreeLastDrawOrder(Registry& registry,
                         const components::RenderingInstanceComponent& instance) {
  const auto* last =
      registry.try_get<components::RenderingInstanceComponent>(instance.subtreeLastEntity);
  return last != nullptr ? std::max(last->drawOrder, instance.drawOrder) : instance.drawOrder;
}

int ContentLastDrawOrder(Registry& registry,
                         const components::RenderingInstanceComponent& instance) {
  int last = SubtreeLastDrawOrder(registry, instance);
  const auto extend = [&](const components::SubtreeInfo& content) {
    if (const auto* contentLast =
            registry.try_get<components::RenderingInstanceComponent>(content.lastRenderedEntity)) {
      last = std::max(last, contentLast->drawOrder);
    }
  };
  if (instance.subtreeInfo.has_value()) {
    extend(*instance.subtreeInfo);
  }
  ForEachDrawnContent(instance, extend);
  return last;
}

std::uint64_t FilterImageContentRevision(const Registry& registry, std::uint64_t current) {
  const auto* occurrence = registry.ctx().find<FilterImageOccurrenceViewport>();
  return occurrence && occurrence->viewportRevision == current ? occurrence->contentRevision
                                                               : current;
}

}  // namespace renderer_detail

RendererDriver::RendererDriver(
    RendererInterface& renderer, bool verbose, SecurityStats* securityStats,
    std::shared_ptr<components::StyleResourceBudget> externalUseStyleWork,
    ParseWarningSink* warningSink, StylePassScheduler scheduler)
    : renderer_(renderer),
      verbose_(verbose),
      textFrameCache_(std::make_unique<RendererDriverTextFrameCache>()),
      externalUseStyleWork_(externalUseStyleWork
                                ? std::move(externalUseStyleWork)
                                : std::make_shared<components::StyleResourceBudget>()),
      filters_(CreateFilterState(renderer)),
      securityStats_(securityStats),
      warningSink_(warningSink),
      scheduler_(scheduler ? scheduler : renderer.preparationScheduler()) {}

RendererDriver::~RendererDriver() = default;

/// Collects the warnings of one draw and gives them to the host's sink when it goes out of scope.
/// Create it before taking document access, so that a streaming consumer runs without that access.
class RendererDriver::DeferredWarnings {
public:
  explicit DeferredWarnings(RendererDriver& driver)
      : driver_(driver),
        hostSink_(driver.warningSink_),
        warnings_(hostSink_ ? hostSink_->remainingAllowance() : ParseWarningSink::Disabled()) {
    if (hostSink_) {
      driver_.warningSink_ = &warnings_;
    }
  }

  ~DeferredWarnings() {
    if (hostSink_) {
      driver_.warningSink_ = hostSink_;
      hostSink_->merge(std::move(warnings_));
    }
  }

  DeferredWarnings(const DeferredWarnings&) = delete;
  DeferredWarnings& operator=(const DeferredWarnings&) = delete;

private:
  RendererDriver& driver_;
  ParseWarningSink* hostSink_;
  ParseWarningSink warnings_;
};

void RendererDriver::resetOwnedSecurityBudgets() {
  if (resetOwnedFilterBudget() && securityStats_) {
    *securityStats_ = {};
  }
  if (clipGeometryCopyBudget_ == &ownedClipGeometryCopyBudget_) {
    ownedClipGeometryCopyBudget_.reset();
    if (securityStats_) {
      securityStats_->clipGeometryPathsPreflighted = 0;
      securityStats_->clipGeometryCopyRejected = false;
    }
  }
}

void RendererDriver::draw(SVGDocument& document) {
  const DeferredWarnings deferredWarnings(*this);
  const components::StyleResourceBudget::OwnerScope styleWorkScope(*externalUseStyleWork_);
  if (document.threadingMode() == ThreadingMode::ConcurrentDom) {
    const ScopedFrameResourceScope resourceScope(renderer_);
    RenderSnapshot snapshot = captureRenderSnapshot(document);
    if (snapshot.fontPayloadLimitExceeded()) {
      // A bounded snapshot may omit fonts. Render directly while holding document access so
      // ordinary draw() remains complete even when the snapshot font budget rejects capture.
      std::optional<DocumentWriteAccess> access =
          acquireWriteAccessWithPrefetchedResources(document, {}, warningSink_);
      if (!access) {
        return;
      }
      const components::StyleResourceBudget::ActiveRegistryScope activeRegistry(
          *externalUseStyleWork_, document.registry());
      prepareDocument(document);
      drawPreparedDocument(document);
      return;
    }
    draw(snapshot);
    return;
  }

  DocumentWriteAccess access = document.writeAccess();
  const components::StyleResourceBudget::ActiveRegistryScope activeRegistry(*externalUseStyleWork_,
                                                                            document.registry());
  const ScopedTextPathMeasurementWorkEpoch textPathWorkEpoch(document.registry());

  prepareDocument(document);

  drawPreparedDocument(document);
}

namespace {

std::vector<std::string> CollectPendingExternalUseUrls(Registry& registry) {
  std::vector<std::string> urls;
  for (auto shadowView = registry.view<const components::ShadowTreeComponent>();
       const Entity entity : shadowView) {
    const auto& shadowTree = shadowView.get<const components::ShadowTreeComponent>(entity);
    if (const auto href = shadowTree.mainHref(); href && !shadowTree.mainTargetEntity(registry)) {
      const Reference ref(*href);
      if (ref.isExternal()) {
        urls.emplace_back(std::string_view(ref.documentUrl()));
      }
    }
  }
  return urls;
}

bool ReloadCachedStylesheetImports(Registry& registry,
                                   components::ResourceManagerContext& resourceManager,
                                   ParseWarningSink* warningSink) {
  ParseWarningSink importWarnings =
      warningSink != nullptr ? ParseWarningSink() : ParseWarningSink::Disabled();
  const bool importsReloaded = resourceManager.loadStylesheetImports(importWarnings);
  if (warningSink != nullptr) {
    warningSink->merge(std::move(importWarnings));
  }
  if (importsReloaded) {
    if (auto* renderState = registry.ctx().find<components::RenderTreeState>()) {
      renderState->requestFullStyleRecompute();
    }
    components::StyleSystem::discardComputedStyles(registry);
  }
  return importsReloaded;
}

components::ResourceManagerContext::PendingExternalFetches CollectReadyExternalBatch(
    Registry& registry, components::ResourceManagerContext& resourceManager,
    ParseWarningSink* fontWarnings) {
  components::StyleSystem::synchronizeDocumentFontFaces(registry);
  ParseWarningSink disabledFontSink = ParseWarningSink::Disabled();
  ParseWarningSink& targetFontSink = fontWarnings != nullptr ? *fontWarnings : disabledFontSink;
  const bool fontsReady = resourceManager.loadResourcesForFontQuery(
      targetFontSink, TextEngine::fontSourceCheck(registry));

  const std::vector<std::string> extraExternalUseUrls = CollectPendingExternalUseUrls(registry);
  std::vector<std::string_view> extraExternalUseViews;
  extraExternalUseViews.reserve(extraExternalUseUrls.size());
  for (const std::string& url : extraExternalUseUrls) {
    extraExternalUseViews.push_back(url);
  }
  return resourceManager.collectPendingExternalFetches(
      /*includeImages=*/true, /*includeStylesheetImports=*/false, /*includeFonts=*/!fontsReady,
      extraExternalUseViews);
}

bool FetchAndCommitExternalBatch(
    SVGDocument& document, std::optional<DocumentWriteAccess>& access,
    const components::ResourceManagerContext::PendingExternalFetches& pending,
    const std::function<bool()>& shouldCancel) {
  access.reset();
  size_t attemptedCount = 0;
  auto fetched = components::ResourceManagerContext::fetchPendingExternalResources(
      pending, shouldCancel, &attemptedCount);
  const bool cancelled = shouldCancel && shouldCancel();
  access.emplace(document.writeAccess());
  if (auto* resourceManager =
          document.registry().ctx().find<components::ResourceManagerContext>()) {
    if (pending.attemptsReserved) {
      resourceManager->releaseUnusedFetchAttempts(
          pending.cacheGeneration, pending.urls.size() - attemptedCount, attemptedCount);
    }
    if (!cancelled) {
      resourceManager->commitFetchedExternalResources(pending.cacheGeneration, pending.urls,
                                                      std::move(fetched), pending.attemptsReserved);
    }
  }
  return !cancelled;
}

}  // namespace

components::ResourceManagerContext::PendingExternalFetches
RendererDriver::collectPendingExternalResources(SVGDocument& document,
                                                ParseWarningSink* warningSink,
                                                ParseWarningSink* fontWarnings) {
  Registry& registry = document.registry();
  auto* resourceManager = registry.ctx().find<components::ResourceManagerContext>();
  if (resourceManager == nullptr) {
    return {};
  }

  for (;;) {
    // Prefetch and install stylesheet @imports first so any @font-face rules inside imported
    // sheets are visible before we inspect font sources.
    auto pendingImports = resourceManager->collectPendingExternalFetches(
        /*includeImages=*/false, /*includeStylesheetImports=*/true, /*includeFonts=*/false);
    if (!pendingImports.urls.empty()) {
      return pendingImports;
    }
    if (ReloadCachedStylesheetImports(registry, *resourceManager, warningSink)) {
      continue;
    }
    return CollectReadyExternalBatch(registry, *resourceManager, fontWarnings);
  }
}

std::optional<DocumentWriteAccess> RendererDriver::acquireWriteAccessWithPrefetchedResources(
    SVGDocument& document, const std::function<bool()>& shouldCancel,
    ParseWarningSink* warningSink) {
  if (document.threadingMode() != ThreadingMode::ConcurrentDom ||
      document.handle()->currentThreadHasAccess()) {
    return document.writeAccess();
  }

  ParseWarningSink pendingFontWarnings =
      warningSink != nullptr ? ParseWarningSink() : ParseWarningSink::Disabled();
  for (;;) {
    if (shouldCancel && shouldCancel()) {
      return std::nullopt;
    }
    std::optional<DocumentWriteAccess> access(document.writeAccess());
    const auto pending =
        collectPendingExternalResources(document, warningSink, &pendingFontWarnings);
    if (pending.urls.empty()) {
      if (warningSink != nullptr) {
        warningSink->merge(std::move(pendingFontWarnings));
      }
      return access;
    }
    if (!FetchAndCommitExternalBatch(document, access, pending, shouldCancel)) {
      return std::nullopt;
    }
  }
}

void RendererDriver::draw(SVGDocument& document, const RenderViewport& viewport,
                          const Transform2d& surfaceFromCanvas) {
  const DeferredWarnings deferredWarnings(*this);
  const components::StyleResourceBudget::OwnerScope styleWorkScope(*externalUseStyleWork_);
  if (document.threadingMode() == ThreadingMode::ConcurrentDom) {
    const ScopedFrameResourceScope resourceScope(renderer_);
    RenderSnapshot snapshot;
    {
      std::optional<DocumentWriteAccess> access =
          acquireWriteAccessWithPrefetchedResources(document, {}, warningSink_);
      if (!access) {
        return;
      }
      const components::StyleResourceBudget::ActiveRegistryScope activeRegistry(
          *externalUseStyleWork_, document.registry());

      prepareDocument(document);

      snapshot.setSourceRevision(document.handle()->revision());
      RenderSnapshotRecorder recorder(snapshot, renderer_);
      RendererDriver snapshotDriver(recorder, verbose_, nullptr, externalUseStyleWork_,
                                    warningSink_);
      shareFilterObservations(snapshotDriver);
      snapshotDriver.drawPreparedDocument(document, viewport, surfaceFromCanvas);
    }
    if (snapshot.fontPayloadLimitExceeded()) {
      std::optional<DocumentWriteAccess> access =
          acquireWriteAccessWithPrefetchedResources(document, {}, warningSink_);
      if (!access) {
        return;
      }
      const components::StyleResourceBudget::ActiveRegistryScope activeRegistry(
          *externalUseStyleWork_, document.registry());
      prepareDocument(document);
      drawPreparedDocument(document, viewport, surfaceFromCanvas);
      return;
    }
    draw(snapshot);
    return;
  }

  DocumentWriteAccess access = document.writeAccess();
  const components::StyleResourceBudget::ActiveRegistryScope activeRegistry(*externalUseStyleWork_,
                                                                            document.registry());

  prepareDocument(document);

  drawPreparedDocument(document, viewport, surfaceFromCanvas);
}

bool RendererDriver::drawInterruptibly(SVGDocument& document, const RenderViewport& viewport,
                                       const Transform2d& surfaceFromCanvas,
                                       const std::function<bool()>& shouldCancel,
                                       InterruptibleDrawTimings* timings) {
  const DeferredWarnings deferredWarnings(*this);
  const components::StyleResourceBudget::OwnerScope styleWorkScope(*externalUseStyleWork_);
  std::optional<DocumentWriteAccess> access =
      acquireWriteAccessWithPrefetchedResources(document, shouldCancel, warningSink_);
  if (!access) {
    return false;
  }
  const components::StyleResourceBudget::ActiveRegistryScope activeRegistry(*externalUseStyleWork_,
                                                                            document.registry());
  components::ScopedFontResourceRender fontRenderScope(
      document.registry(),
      document.registry().ctx().get<components::SVGDocumentContext>().rootEntity);

  const auto prepareStart = std::chrono::steady_clock::now();
  const bool prepared = prepareDocumentInterruptibly(document, shouldCancel);
  if (timings != nullptr) {
    timings->prepareMs =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - prepareStart)
            .count();
    timings->drawMs = 0.0;
  }
  if (!prepared || (shouldCancel && shouldCancel())) {
    return false;
  }

  const std::vector<Entity> mainEntities = CollectMainEntities(document.registry());

  const auto drawStart = std::chrono::steady_clock::now();
  bool completed = true;
  if (mainEntities.empty()) {
    renderer_.beginFrame(viewport);
    syncFilterPreparationStats();
    // No rendered entities means the root itself is not rendered (`display: none`, a false
    // conditional processing attribute, or a zero width or height, which Donner does not render),
    // so there is no canvas background to paint.
    renderer_.endFrame();
    fontRenderScope.finish();
  } else {
    completed =
        drawEntityRangeInterruptibly(document.registry(), mainEntities.front(), mainEntities.back(),
                                     viewport, surfaceFromCanvas, shouldCancel);
    fontRenderScope.finish(completed);
  }
  if (timings != nullptr) {
    timings->drawMs =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - drawStart)
            .count();
  }
  return completed;
}

RenderSnapshot RendererDriver::captureRenderSnapshot(SVGDocument& document) {
  const DeferredWarnings deferredWarnings(*this);
  const components::StyleResourceBudget::OwnerScope styleWorkScope(*externalUseStyleWork_);
  const ScopedFrameResourceScope resourceScope(renderer_);
  RenderSnapshot snapshot;
  std::optional<DocumentWriteAccess> access =
      acquireWriteAccessWithPrefetchedResources(document, {}, warningSink_);
  if (!access) {
    return snapshot;
  }
  const components::StyleResourceBudget::ActiveRegistryScope activeRegistry(*externalUseStyleWork_,
                                                                            document.registry());

  prepareDocument(document);

  snapshot.setSourceRevision(document.handle()->revision());

  RenderSnapshotRecorder recorder(snapshot, renderer_);
  RendererDriver snapshotDriver(recorder, verbose_, nullptr, externalUseStyleWork_, warningSink_);
  shareFilterObservations(snapshotDriver);
  snapshotDriver.drawPreparedDocument(document);
  return snapshot;
}

void RendererDriver::draw(const RenderSnapshot& snapshot) {
  snapshot.replay(renderer_);
  fontCollectionCache_.reset();
  activeFontSubDocuments_.reset();
  visitedFontSubDocuments_.reset();
  resetFrameEffectState();
}

void RendererDriver::drawPreparedDocument(SVGDocument& document) {
  renderingSize_ = document.canvasSize();
  RenderViewport viewport;
  viewport.size = Vector2d(renderingSize_.x, renderingSize_.y);
  viewport.devicePixelRatio = 1.0;
  drawPreparedDocument(document, viewport, Transform2d());
}

void RendererDriver::drawPreparedDocument(SVGDocument& document, const RenderViewport& viewport,
                                          const Transform2d& surfaceFromCanvas) {
  const components::StyleResourceBudget::ActiveRegistryScope activeRegistry(*externalUseStyleWork_,
                                                                            document.registry());
  const ScopedTextPathMeasurementWorkEpoch textPathWorkEpoch(document.registry());
  textFrameCache_->clearFrame();
  const components::StyleResourceBudget::OwnerScope styleWorkScope(*externalUseStyleWork_);
  components::ScopedFontResourceRender fontRenderScope(
      document.registry(),
      document.registry().ctx().get<components::SVGDocumentContext>().rootEntity);
  resetOwnedSecurityBudgets();
  renderingSize_ = CheckedRenderingSize(viewport);
  surfaceFromCanvasTransform_ = surfaceFromCanvas;

  renderer_.beginFrame(viewport);
  syncFilterPreparationStats();

  // INVARIANT: The entities to traverse are listed before the filter-graph pre-pass, so that shadow
  // entities created by feImage pre-rendering don't get picked up by the main traversal view.
  // `beginFrame` must come first - some callers (notably the RendererDriver unit tests) populate
  // the render tree inside a `beginFrame` hook.
  //
  // CollectMainEntities leaves out OffscreenFeImage shadow instances: a prior render's feImage
  // pre-pass leaves them in the global RenderingInstanceComponent pool (the render-tree fast path
  // skips a rebuild when nothing is dirty), so otherwise the 2nd+ render of a document containing
  // an feImage fragment reference would draw the referenced fragment as if it were main content.
  const std::vector<Entity> mainEntities = CollectMainEntities(document.registry());

  // Pre-pass: resolve + pre-render feImage fragments, caching per-entity. Must run before the
  // main traverse so the main view doesn't observe the storage mutation that
  // `createFeImageShadowTree` performs (it emplaces new rendering instances and sorts the global
  // pool).
  prepareFilterGraphs(document.registry(), mainEntities);

  RenderingInstanceView view(document.registry(), mainEntities);
  traverse(view, document.registry());
  renderer_.endFrame();
  fontRenderScope.finish(true);
  surfaceFromCanvasTransform_ = Transform2d();
  fontCollectionCache_.reset();
  activeFontSubDocuments_.reset();
  visitedFontSubDocuments_.reset();
  resetFrameEffectState();
}

void RendererDriver::drawEntityRange(Registry& registry, Entity firstEntity, Entity lastEntity,
                                     const RenderViewport& viewport,
                                     const Transform2d& surfaceFromCanvas) {
  const components::StyleResourceBudget::ActiveRegistryScope activeRegistry(*externalUseStyleWork_,
                                                                            registry);
  const ScopedTextPathMeasurementWorkEpoch textPathWorkEpoch(registry);
  textFrameCache_->clearFrame();
  const components::StyleResourceBudget::OwnerScope styleWorkScope(*externalUseStyleWork_);
  components::ScopedFontResourceRender fontRenderScope(registry);
  resetOwnedSecurityBudgets();
  renderingSize_ = CheckedRenderingSize(viewport);
  surfaceFromCanvasTransform_ = surfaceFromCanvas;

  renderer_.beginFrame(viewport);
  syncFilterPreparationStats();
  (void)drawPreparedEntityRange(registry, firstEntity, lastEntity, {});
  renderer_.endFrame();
  fontRenderScope.finish(true);
  surfaceFromCanvasTransform_ = Transform2d();
  fontCollectionCache_.reset();
  activeFontSubDocuments_.reset();
  visitedFontSubDocuments_.reset();
  resetFrameEffectState();
}

bool RendererDriver::drawEntityRangeInterruptibly(Registry& registry, Entity firstEntity,
                                                  Entity lastEntity, const RenderViewport& viewport,
                                                  const Transform2d& surfaceFromCanvas,
                                                  const std::function<bool()>& shouldCancel) {
  const components::StyleResourceBudget::ActiveRegistryScope activeRegistry(*externalUseStyleWork_,
                                                                            registry);
  const ScopedTextPathMeasurementWorkEpoch textPathWorkEpoch(registry);
  textFrameCache_->clearFrame();
  const components::StyleResourceBudget::OwnerScope styleWorkScope(*externalUseStyleWork_);
  components::ScopedFontResourceRender fontRenderScope(registry);
  resetOwnedSecurityBudgets();
  renderingSize_ = CheckedRenderingSize(viewport);
  surfaceFromCanvasTransform_ = surfaceFromCanvas;

  renderer_.beginFrame(viewport);
  syncFilterPreparationStats();
  allowDamageMaskElisionInRange_ = damageMaskElisionEnabled_ && viewport.devicePixelRatio == 1.0 &&
                                   renderer_.supportsTextureSnapshotCompositing();
  const bool completed = drawPreparedEntityRange(registry, firstEntity, lastEntity, shouldCancel);
  allowDamageMaskElisionInRange_ = false;
  renderer_.endFrame();
  fontRenderScope.finish(completed);
  surfaceFromCanvasTransform_ = Transform2d();
  fontCollectionCache_.reset();
  activeFontSubDocuments_.reset();
  visitedFontSubDocuments_.reset();
  resetFrameEffectState();
  return completed;
}

void RendererDriver::drawDocumentIntoCurrentFrame(SVGDocument& document,
                                                  const RenderViewport& viewport,
                                                  const Transform2d& surfaceFromCanvas) {
  const components::StyleResourceBudget::ActiveRegistryScope activeRegistry(*externalUseStyleWork_,
                                                                            document.registry());
  const ScopedTextPathMeasurementWorkEpoch textPathWorkEpoch(document.registry());
  // Atlas tiles never print: without a host sink their warnings are discarded even when verbose.
  ParseWarningSink disabledSink = ParseWarningSink::Disabled();
  RendererUtils::prepareDocumentForRendering(
      document, verbose_, warningSink_ != nullptr ? *warningSink_ : disabledSink, scheduler_);

  const std::vector<Entity> mainEntities = CollectMainEntities(document.registry());

  // A root that is not rendered has no box and no canvas background; see drawInterruptibly.
  if (mainEntities.empty()) {
    return;
  }

  drawEntityRangeIntoCurrentFrame(document.registry(), mainEntities.front(), mainEntities.back(),
                                  viewport, surfaceFromCanvas);
}

void RendererDriver::drawEntityRangeIntoCurrentFrame(Registry& registry, Entity firstEntity,
                                                     Entity lastEntity,
                                                     const RenderViewport& viewport,
                                                     const Transform2d& surfaceFromCanvas) {
  const components::StyleResourceBudget::ActiveRegistryScope activeRegistry(*externalUseStyleWork_,
                                                                            registry);
  const ScopedTextPathMeasurementWorkEpoch textPathWorkEpoch(registry);
  textFrameCache_->clearFrame();
  components::ScopedFontResourceRender fontRenderScope(registry);
  renderingSize_ = CheckedRenderingSize(viewport);
  surfaceFromCanvasTransform_ = surfaceFromCanvas;

  (void)drawPreparedEntityRange(registry, firstEntity, lastEntity, {});
  fontRenderScope.finish(true);
  surfaceFromCanvasTransform_ = Transform2d();
  fontCollectionCache_.reset();
  activeFontSubDocuments_.reset();
  visitedFontSubDocuments_.reset();
  resetFrameEffectState();
}

bool RendererDriver::drawEntityRangeIntoCurrentFrameInterruptibly(
    Registry& registry, Entity firstEntity, Entity lastEntity, const RenderViewport& viewport,
    const Transform2d& surfaceFromCanvas, const Box2d& cullingBounds,
    const std::function<bool()>& shouldCancel) {
  const components::StyleResourceBudget::ActiveRegistryScope activeRegistry(*externalUseStyleWork_,
                                                                            registry);
  const ScopedTextPathMeasurementWorkEpoch textPathWorkEpoch(registry);
  textFrameCache_->clearFrame();
  const components::StyleResourceBudget::OwnerScope styleWorkScope(*externalUseStyleWork_);
  components::ScopedFontResourceRender fontRenderScope(registry);
  resetOwnedSecurityBudgets();
  renderingSize_ = CheckedRenderingSize(viewport);
  surfaceFromCanvasTransform_ = surfaceFromCanvas;
  const std::optional<Box2d> savedCullingBounds = std::exchange(cullingBounds_, cullingBounds);

  syncFilterPreparationStats();
  allowDamageMaskElisionInRange_ = damageMaskElisionEnabled_ && viewport.devicePixelRatio == 1.0 &&
                                   renderer_.supportsTextureSnapshotCompositing();
  const bool completed = drawPreparedEntityRange(registry, firstEntity, lastEntity, shouldCancel);
  allowDamageMaskElisionInRange_ = false;
  cullingBounds_ = savedCullingBounds;
  fontRenderScope.finish(completed);
  surfaceFromCanvasTransform_ = Transform2d();
  fontCollectionCache_.reset();
  activeFontSubDocuments_.reset();
  visitedFontSubDocuments_.reset();
  resetFrameEffectState();
  return completed;
}

bool RendererDriver::drawUnderEntityMaskIntoCurrentFrame(Registry& registry, Entity maskedEntity,
                                                         const RenderViewport& viewport,
                                                         const Transform2d& surfaceFromCanvas,
                                                         const std::function<bool()>& drawContent) {
  const auto* maskedInstance =
      registry.try_get<components::RenderingInstanceComponent>(maskedEntity);
  if (maskedInstance == nullptr || !maskedInstance->mask.has_value() ||
      !maskedInstance->mask->valid() || !maskedInstance->mask->subtreeInfo.has_value()) {
    return false;
  }
  const std::vector<Entity> sliceEntities = CollectMaskReplaySlice(
      registry, maskedEntity, maskedInstance->mask->subtreeInfo->firstRenderedEntity,
      maskedInstance->mask->subtreeInfo->lastRenderedEntity);
  if (sliceEntities.empty() || sliceEntities.front() != maskedEntity) {
    return false;
  }

  const components::StyleResourceBudget::ActiveRegistryScope activeRegistry(*externalUseStyleWork_,
                                                                            registry);
  const ScopedTextPathMeasurementWorkEpoch textPathWorkEpoch(registry);
  textFrameCache_->clearFrame();
  components::ScopedFontResourceRender fontRenderScope(registry);
  renderingSize_ = CheckedRenderingSize(viewport);
  surfaceFromCanvasTransform_ = surfaceFromCanvas;
  // Filter preparation can reorder `RenderingInstanceComponent` storage, so the instance is
  // looked up again afterwards.
  prepareFilterGraphs(registry, sliceEntities);
  const auto& instance = registry.get<components::RenderingInstanceComponent>(maskedEntity);

  RenderingInstanceView view(registry, sliceEntities);
  view.advance();
  renderer_.setTransform(instance.worldFromEntityTransform * surfaceFromCanvasTransform_);
  const int maskDepth = renderMask(view, registry, instance, *instance.mask);
  bool drawn = false;
  if (maskDepth > 0) {
    renderer_.setTransform(Transform2d());
    drawn = drawContent();
    for (int i = 0; i < maskDepth; ++i) {
      renderer_.popMask();
    }
  }

  fontRenderScope.finish(true);
  surfaceFromCanvasTransform_ = Transform2d();
  fontCollectionCache_.reset();
  activeFontSubDocuments_.reset();
  visitedFontSubDocuments_.reset();
  resetFrameEffectState();
  return drawn;
}

namespace {

bool IsDocumentRoot(Registry& registry, const components::RenderingInstanceComponent& instance) {
  return instance.styleHandle(registry).entity() ==
         registry.ctx().get<components::SVGDocumentContext>().rootEntity;
}

}  // namespace

bool RendererDriver::pushViewportClip(Registry& registry,
                                      const components::RenderingInstanceComponent& instance) {
  if (!instance.clipRect.has_value() || IsDocumentRoot(registry, instance)) {
    return false;
  }
  ResolvedClip viewportClip;
  viewportClip.clipRect = instance.clipRect;
  renderer_.setTransform(instance.worldFromEntityTransform * surfaceFromCanvasTransform_);
  renderer_.pushClip(viewportClip);
  return true;
}

ResolvedClip RendererDriver::resolveElementClip(
    const components::RenderingInstanceComponent& instance,
    const components::ComputedStyleComponent& style, Registry& registry) {
  ResolvedClip clip =
      toResolvedClip(instance, style, registry, *clipGeometryCopyBudget_, securityStats_);
  applyExternalUseClipBounds(clip, registry, instance);
  if (!IsDocumentRoot(registry, instance)) {
    clip.clipRect = std::nullopt;
  }
  return clip;
}

void RendererDriver::popEndedSubtrees(std::vector<DeferredPop>& markers, Entity entity) {
  while (!markers.empty() && markers.back().lastEntity == entity) {
    const DeferredPop& deferred = markers.back();
    if (deferred.hasViewportClip) {
      renderer_.popClip();
    }
    popFilterStages(deferred.filterLayerCount);
    if (deferred.hasEntityClip) {
      renderer_.popClip();
    }
    for (int mi = 0; mi < deferred.maskDepth; ++mi) {
      renderer_.popMask();
    }
    if (deferred.hasIsolatedLayer) {
      renderer_.popIsolatedLayer();
    }
    markers.pop_back();
  }
}

bool RendererDriver::hasOpenFilterLayer(const std::vector<DeferredPop>& markers) const {
  return insideEnclosingFilterLayer_ ||
         std::any_of(markers.begin(), markers.end(),
                     [](const DeferredPop& marker) { return marker.filterLayerCount != 0; });
}

bool RendererDriver::cullsSurfaceBox(const Box2d& surfaceBox) const {
  const Transform2d rasterFromSurface = Transform2d::Scale(rasterFromSurfaceScale_);
  return ShouldCullDeviceBox(rasterFromSurface.transformBox(surfaceBox),
                             rasterFromSurface.transformBox(cullingSurfaceBounds()));
}

bool RendererDriver::shouldCullEarlyLeaf(Registry& registry,
                                         const components::RenderingInstanceComponent& instance,
                                         const components::ComputedStyleComponent& style,
                                         const std::vector<DeferredPop>& markers) const {
  if (!earlyLeafViewportCulling_ || !IsPlainVisibleLeaf(instance) ||
      !HasNeutralLeafCompositing(style) || hasOpenFilterLayer(markers)) {
    return false;
  }
  const auto bounds = DeviceDrawableBoundsWithStroke(
      registry, instance, components::ShapeSystem::geometryHandle(instance.styleHandle(registry)),
      style, ShapeNonScalingStrokeMode(instance, style), instance.worldFromEntityTransform,
      surfaceFromCanvasTransform_);
  return bounds.has_value() && cullsSurfaceBox(*bounds);
}

namespace {

/// The `preserveAspectRatio` of a sized element, or the default when it has none.
PreserveAspectRatio ElementPreserveAspectRatio(const EntityHandle& data) {
  return components::PresentedPreserveAspectRatio(*data.registry(), data.entity());
}

}  // namespace

void RendererDriver::drawElementContent(RenderingInstanceView& view, Registry& registry,
                                        const components::RenderingInstanceComponent& instance,
                                        Entity entity,
                                        const components::ComputedStyleComponent& style,
                                        const PaintParams& paint,
                                        const std::function<bool()>& shouldCancel) {
  const EntityHandle data = instance.dataHandle(registry);
  if (const auto* path = components::ShapeSystem::geometryHandle(instance.styleHandle(registry))
                             .try_get<components::ComputedPathComponent>()) {
    drawPathWithPaintOrder(view, registry, instance, *path, style, paint,
                           instance.worldFromEntityTransform * surfaceFromCanvasTransform_);
  } else if (const Entity textRootEntity = InstanceTextRootEntity(registry, instance);
             textRootEntity != entt::null) {
    DrawInstanceText(renderer_, registry, instance, entity, textRootEntity, style, paint,
                     *textFrameCache_, textPreparationStats_, shouldCancel);
  } else if (const auto* svgImage = data.try_get<components::LoadedSVGImageComponent>()) {
    drawElementSvgImage(registry, instance, entity, *svgImage);
  } else if (const auto* externalUse = data.try_get<components::ExternalUseComponent>()) {
    // External SVG sub-document referenced by <use>.
    if (externalUse->subDocument) {
      SVGDocument subDoc = SVGDocument::CreateFromHandle(externalUse->subDocument);
      drawExternalUse(subDoc, externalUse->fragment, instance, style, registry, entity);
    }
  } else if (const auto* image = data.try_get<components::LoadedImageComponent>()) {
    drawElementImage(registry, instance, entity, style, *image);
  } else {
    drawRenderTarget(registry, instance, entity, style);
  }
}

void RendererDriver::drawElementSvgImage(Registry& registry,
                                         const components::RenderingInstanceComponent& instance,
                                         Entity entity,
                                         const components::LoadedSVGImageComponent& svgImage) {
  // SVG sub-document referenced by <image>.
  if (!svgImage.subDocument) {
    return;
  }
  const EntityHandle data = instance.dataHandle(registry);
  const auto* sizedElement = ResolveInstanceSizedElement(registry, entity, instance);
  if (verbose_) {
    std::cout << "[svg-image] sizedElement=" << (sizedElement != nullptr);
    if (sizedElement) {
      std::cout << " bounds=" << sizedElement->bounds;
    }
    std::cout << "\n";
  }
  if (sizedElement != nullptr) {
    SVGDocument subDoc = SVGDocument::CreateFromHandle(svgImage.subDocument);
    drawSubDocument(subDoc, sizedElement->bounds, ElementPreserveAspectRatio(data),
                    instance.worldFromEntityTransform * surfaceFromCanvasTransform_, registry,
                    entity);
  }
}

void RendererDriver::drawElementImage(Registry& registry,
                                      const components::RenderingInstanceComponent& instance,
                                      Entity entity,
                                      const components::ComputedStyleComponent& style,
                                      const components::LoadedImageComponent& image) {
  const std::optional<ImageParams> imageParams =
      toImageParams(instance, entity, style, image, registry);
  if (!imageParams.has_value()) {
    return;
  }
  const EntityHandle data = instance.dataHandle(registry);
  const auto* sizedElement = ResolveInstanceSizedElement(registry, entity, instance);
  if (sizedElement == nullptr) {
    renderer_.drawImage(*image.image, *imageParams);
    return;
  }
  // The image is placed in, and clipped to, its viewport.
  ResolvedClip imageClip;
  imageClip.clipRect = sizedElement->bounds;
  renderer_.pushClip(imageClip);
  renderer_.pushTransform(ElementPreserveAspectRatio(data).elementContentFromViewBoxTransform(
      sizedElement->bounds, imageParams->targetRect));
  renderer_.drawImage(*image.image, *imageParams);
  renderer_.popTransform();
  renderer_.popClip();
}

bool RendererDriver::pushRangeEntityIsolatedLayer(Entity entity,
                                                  const components::ComputedStyleComponent& style,
                                                  bool filterHidesElement) {
  const double opacity = filterHidesElement ? 0.0 : style.properties()->opacity.get().value();
  const MixBlendMode blendMode = style.properties()->mixBlendMode.get().value();
  const Isolation isolation = style.properties()->isolation.get().value();
  if (entity == deferredRootOpacityEntity_ && !filterHidesElement &&
      blendMode == MixBlendMode::Normal && opacity > 0.0 && opacity < 1.0) {
    deferredRootOpacity_ = opacity;
    return false;
  }
  if (opacity < 1.0 || blendMode != MixBlendMode::Normal || isolation == Isolation::Isolate) {
    renderer_.pushIsolatedLayer(opacity, blendMode);
    return true;
  }
  return false;
}

namespace {

/// Latches one cancellation observation so nested glyph work and the outer traversal agree.
class RangeCancellation {
public:
  explicit RangeCancellation(const std::function<bool()>& callback) : callback_(callback) {}

  /// Poll the caller once while work remains, returning true after cancellation is latched.
  bool poll() {
    if (completed_ && callback_ && callback_()) {
      completed_ = false;
    }
    return !completed_;
  }

  bool& completedState() { return completed_; }

  /// Predicate borrowed by nested text preparation for this traversal only.
  std::function<bool()> nestedPredicate() {
    if (!callback_) {
      return {};
    }
    return [this] { return poll(); };
  }

private:
  const std::function<bool()>& callback_;
  bool completed_ = true;
};

}  // namespace

bool RendererDriver::drawPreparedEntityRange(Registry& registry, Entity firstEntity,
                                             Entity lastEntity,
                                             const std::function<bool()>& shouldCancel) {
  deferredRootOpacity_ = 1.0;
  RangeCancellation cancellation(shouldCancel);
  const auto cancelled = [&] { return cancellation.poll(); };
  if (cancelled()) {
    return false;
  }
  const bool ownsCacheWrites = beginPreparedFilterImageCacheWrites();
  // INVARIANT: Snapshot the slice [firstEntity, lastEntity] and pre-resolve filter graphs before
  // the main traversal, for the same reason as `draw()`: `preRenderFeImageFragments` mutates
  // `RenderingInstanceComponent` storage (emplace + sort inside `createFeImageShadowTree`), which
  // would invalidate a live-iterating view. Also filter out OffscreenFeImage shadow instances
  // left in the pool by a prior render's feImage pre-pass (see
  // `CollectOffscreenFeImageShadowEntities` + `draw()`); they are offscreen-only and must not be
  // drawn as main content on a re-render (e.g. an editor partial re-draw).
  const std::vector<Entity> rangeEntities =
      CollectMainEntities(registry, std::pair(firstEntity, lastEntity));

  prepareFilterGraphs(registry, rangeEntities);

  if (cancelled()) {
    finishPreparedFilterImageCacheWrites(/*commit=*/false, ownsCacheWrites);
    return false;
  }

  RenderingInstanceView view(registry, rangeEntities);

  // Advance to the first entity.
  while (!view.done() && view.currentEntity() != firstEntity) {
    view.advance();
  }

  // Traverse from first to last (inclusive).
  const int lastDrawOrder = DrawOrderOrLast(registry, lastEntity);
  bool reachedLast = false;
  bool& completed = cancellation.completedState();
  // A nested glyph can observe a one-shot cancellation even on the last entity. Latch the
  // result and let this iteration balance its layers before leaving the traversal.
  std::function<bool()> cancelText = cancellation.nestedPredicate();
  while (completed && RangeDrawContinues(view, reachedLast, lastDrawOrder)) {
    if (cancelled()) {
      break;
    }
    reachedLast = (view.currentEntity() == lastEntity);

    const components::RenderingInstanceComponent& instance = view.get();
    const Entity entity = view.currentEntity();
    view.advance();

    const auto& style = instance.styleHandle(registry).get<components::ComputedStyleComponent>();
    if (!style.properties()) {
      popEndedSubtrees(subtreeMarkers_, entity);
      continue;
    }

    if (shouldCullEarlyLeaf(registry, instance, style, subtreeMarkers_)) {
      components::ScopedFontResourceRender::recordDraw(registry, entity, /*culled=*/true);
      popEndedSubtrees(subtreeMarkers_, entity);
      continue;
    }

    // `Transform2d::operator*` is left-first: `A * B` means "apply A,
    // then B". The entity's coords need to go local → world via
    // worldFromEntityTransform, then world → tight-bitmap via
    // surfaceFromCanvasTransform_ (which is `Translate(-topLeft)` for
    // tight-bounded segments). Had this swapped; worked when
    // surfaceFromCanvasTransform_ was identity (non-tight) and for
    // pure-translation element transforms (translations commute) but
    // silently pushed rotated paths off the tight bitmap entirely -
    // regression guarded by TightBoundsRotatedEllipseWithRotatingGradient.
    renderer_.setTransform(instance.worldFromEntityTransform * surfaceFromCanvasTransform_);

    const std::optional<std::size_t> filterStages = preparedFilterStageCount(entity);
    const std::size_t filterLayerCount = filterStages.value_or(0);
    const bool filterHidesElement = instance.resolvedFilter.has_value() && !filterStages;
    const bool hasIsolatedLayer = pushRangeEntityIsolatedLayer(entity, style, filterHidesElement);

    int maskDepth = 0;

    if (instance.mask.has_value() && instance.mask->valid()) {
      maskDepth = renderRangeMask(view, registry, instance, style, entity, firstEntity, lastEntity);
    }

    const ResolvedClip entityClip = resolveElementClip(instance, style, registry);
    // Mask is handled separately from clip - access it directly from instance.
    const bool hasEntityClip = !entityClip.empty();
    if (hasEntityClip) {
      renderer_.pushClip(entityClip);
    }

    const bool drawsElement = instance.visible && !filterHidesElement;
    renderPaintPatterns(view, registry, instance, drawsElement);

    PaintParams paint = toPaintParams(registry, instance, style);
    applyDrawTimeContextRemaps(paint, instance);
    renderer_.setTransform(instance.worldFromEntityTransform * surfaceFromCanvasTransform_);
    renderer_.setPaint(paint);

    paintRootGroupBackground(registry, entity, instance, paint, filterHidesElement,
                             /*belowFilter=*/true);
    pushFilterStages(entity, static_cast<std::uint32_t>(hasIsolatedLayer) +
                                 static_cast<std::uint32_t>(maskDepth));
    paintRootGroupBackground(registry, entity, instance, paint, filterHidesElement,
                             /*belowFilter=*/false);
    const bool hasViewportClip = pushViewportClip(registry, instance);

    skipUndrawnMarkerContent(view, registry, instance, filterHidesElement, /*cullDraw=*/false);
    if (drawsElement) {
      drawElementContent(view, registry, instance, entity, style, paint, cancelText);
    }

    if (HasPendingSubtree(view, registry, instance)) {
      DeferredPop deferred;
      deferred.lastEntity = instance.subtreeInfo->lastRenderedEntity;
      deferred.hasViewportClip = hasViewportClip;
      deferred.hasIsolatedLayer = hasIsolatedLayer;
      deferred.filterLayerCount = filterLayerCount;
      deferred.hasEntityClip = hasEntityClip;
      deferred.maskDepth = maskDepth;
      subtreeMarkers_.push_back(deferred);
    } else {
      if (hasViewportClip) {
        renderer_.popClip();
      }
      popFilterStages(filterLayerCount);
      if (hasEntityClip) {
        renderer_.popClip();
      }
      for (int mi = 0; mi < maskDepth; ++mi) {
        renderer_.popMask();
      }
      if (hasIsolatedLayer) {
        renderer_.popIsolatedLayer();
      }
    }

    popEndedSubtrees(subtreeMarkers_, entity);
  }

  // Pop any remaining deferred layers (handles the case where lastEntity is
  // a subtree root whose deferred pop hasn't fired yet).
  while (!subtreeMarkers_.empty()) {
    const DeferredPop& deferred = subtreeMarkers_.back();
    if (deferred.hasViewportClip) {
      renderer_.popClip();
    }
    popFilterStages(deferred.filterLayerCount);
    if (deferred.hasEntityClip) {
      renderer_.popClip();
    }
    for (int mi = 0; mi < deferred.maskDepth; ++mi) {
      renderer_.popMask();
    }
    if (deferred.hasIsolatedLayer) {
      renderer_.popIsolatedLayer();
    }
    subtreeMarkers_.pop_back();
  }
  finishPreparedFilterImageCacheWrites(completed, ownsCacheWrites);
  return completed;
}

namespace {

struct RangeBoundContribution {
  bool unknown = false;
  std::optional<Box2d> bounds;
  std::optional<Entity> consumedSubtreeEnd;
};

bool TraceRangeBounds() {
  static const bool enabled = std::getenv("DONNER_TRACE_BOUNDS") != nullptr;
  return enabled;
}

void TraceBoundReason(Entity entity, const char* reason) {
  if (TraceRangeBounds()) {
    std::fprintf(stderr, "[bounds] entity=%u %s → BAIL\n", static_cast<unsigned>(entity), reason);
  }
}

void TraceBoundBox(Entity entity, const char* kind, const Box2d& box) {
  if (TraceRangeBounds()) {
    std::fprintf(stderr, "[bounds] entity=%u %s box=(%.1f,%.1f → %.1f,%.1f)\n",
                 static_cast<unsigned>(entity), kind, box.topLeft.x, box.topLeft.y,
                 box.bottomRight.x, box.bottomRight.y);
  }
}

std::vector<Entity> CollectMainPaintRange(Registry& registry, Entity firstEntity,
                                          Entity lastEntity) {
  // feImage shadow instances are offscreen-only even when interleaved in this storage.
  const std::vector<Entity> shadows = CollectOffscreenFeImageShadowEntities(registry);
  std::vector<Entity> entities;
  RenderingInstanceView view(registry);
  while (!view.done() && view.currentEntity() != firstEntity) {
    view.advance();
  }
  bool reachedLast = false;
  while (!view.done() && !reachedLast) {
    reachedLast = view.currentEntity() == lastEntity;
    if (!std::binary_search(shadows.begin(), shadows.end(), view.currentEntity())) {
      entities.push_back(view.currentEntity());
    }
    view.advance();
  }
  return entities;
}

bool SkipBoundedSubtree(RenderingInstanceView& view, Entity subtreeEnd, Entity rangeEnd) {
  bool skippedRangeEnd = false;
  while (!view.done() && view.currentEntity() != subtreeEnd) {
    skippedRangeEnd = skippedRangeEnd || view.currentEntity() == rangeEnd;
    view.advance();
  }
  if (!view.done()) {
    skippedRangeEnd = skippedRangeEnd || view.currentEntity() == rangeEnd;
    view.advance();
  }
  return skippedRangeEnd;
}

/// What a range bounds scan needs beyond the render tree itself.
struct RangeBoundsContext {
  /// Whether a masked element may be bounded by its unmasked content.
  bool allowMaskSuperset = false;
  /// The object bounding box a filtered element's region resolves against, when it needs one.
  /// Without it a filtered element cannot be bounded.
  renderer_detail::FilterObjectBoundsSource filterObjectBounds;
  /// Whether the bounds must stay valid when the whole range is later drawn at another scale. A
  /// stroke whose width does not scale with its geometry then cannot be bounded.
  bool scaleInvariant = false;
};

RangeBoundContribution BoundFilteredEntity(Registry& registry, Entity entity,
                                           const components::RenderingInstanceComponent& instance,
                                           const Transform2d& finalTransform,
                                           const RangeBoundsContext& context) {
  const renderer_detail::FilterOutputBounds output =
      renderer_detail::BoundFilterOutput(registry, entity, instance, context.filterObjectBounds);
  if (output.unknownReason != nullptr) {
    TraceBoundReason(entity, output.unknownReason);
    return {.unknown = true};
  }
  RangeBoundContribution result;
  if (output.region) {
    result.bounds = finalTransform.transformBox(*output.region);
    TraceBoundBox(entity, "filter", *result.bounds);
  }
  if (instance.subtreeInfo && entity != instance.subtreeInfo->lastRenderedEntity) {
    result.consumedSubtreeEnd = instance.subtreeInfo->lastRenderedEntity;
  }
  return result;
}

RangeBoundContribution BoundPathEntity(Registry& registry, Entity entity,
                                       const components::RenderingInstanceComponent& instance,
                                       const components::ComputedStyleComponent& style,
                                       const Transform2d& surfaceFromCanvas,
                                       const components::ComputedPathComponent& path,
                                       bool scaleInvariant) {
  // Marker geometry can extend beyond the path and is not bounded here.
  if (instance.markerStart || instance.markerMid || instance.markerEnd) {
    TraceBoundReason(entity, "marker");
    return {.unknown = true};
  }
  const NonScalingStrokeMode strokeMode = ShapeNonScalingStrokeMode(instance, style);
  if (scaleInvariant && strokeMode != NonScalingStrokeMode::Scaling &&
      components::HasPaint(instance.resolvedStroke)) {
    TraceBoundReason(entity, "non-scaling stroke");
    return {.unknown = true};
  }
  // The same stroke reach the viewport cull uses: square caps, miter-like joins and host-space
  // widths all reach past half the stroke width.
  const std::optional<Box2d> canvas = StrokedDeviceBox(
      path.localBounds(), style, instance.resolvedStroke,
      style.properties() ? ResolvedStrokeWidth(registry, instance, *style.properties()) : 0.0,
      strokeMode, instance.worldFromEntityTransform, surfaceFromCanvas);
  if (!canvas.has_value()) {
    return {.unknown = true};
  }
  TraceBoundBox(entity, "path/shape", *canvas);
  return {.bounds = *canvas};
}

/// The rectangle that the frame bound to the `foreignObject` element \p data fills, mapped to the
/// render surface by \p finalTransform.
RangeBoundContribution BoundRenderTarget(Entity entity, const EntityHandle& data,
                                         const Transform2d& finalTransform) {
  const auto* sizedElement =
      data.registry()->try_get<components::ComputedSizedElementComponent>(entity);
  if (sizedElement == nullptr) {
    sizedElement = data.try_get<components::ComputedSizedElementComponent>();
  }
  if (sizedElement == nullptr) {
    TraceBoundReason(entity, "render target without layout");
    return {.unknown = true};
  }
  const Box2d box = finalTransform.transformBox(sizedElement->bounds);
  TraceBoundBox(entity, "render target", box);
  return {.bounds = box};
}

/// The kind of content \p data draws that the bound scan does not model, or null: text, an image,
/// or external `<use>` content, which is drawn from its sub-document and so not visited here.
const char* UnmodeledContentKind(Registry& registry,
                                 const components::RenderingInstanceComponent& instance,
                                 const EntityHandle& data) {
  if (InstanceTextRootEntity(registry, instance) != entt::null) {
    return "text";
  }
  if (data.try_get<components::LoadedSVGImageComponent>()) {
    return "svg image";
  }
  if (data.try_get<components::LoadedImageComponent>()) {
    return "image";
  }
  if (data.try_get<components::ExternalUseComponent>()) {
    return "external use";
  }
  return nullptr;
}

RangeBoundContribution BoundVisibleEntity(Registry& registry, Entity entity,
                                          const components::RenderingInstanceComponent& instance,
                                          const components::ComputedStyleComponent& style,
                                          const Transform2d& surfaceFromCanvas,
                                          const RangeBoundsContext& context) {
  // Transform2d composes left-first: entity-local → canvas → render surface.
  const Transform2d finalTransform = instance.worldFromEntityTransform * surfaceFromCanvas;
  if (instance.resolvedFilter) {
    return BoundFilteredEntity(registry, entity, instance, finalTransform, context);
  }
  if (instance.mask && instance.mask->valid() && !context.allowMaskSuperset) {
    TraceBoundReason(entity, "mask");
    return {.unknown = true};
  }
  const EntityHandle data = instance.dataHandle(registry);
  if (const auto* path = components::ShapeSystem::geometryHandle(instance.styleHandle(registry))
                             .try_get<components::ComputedPathComponent>()) {
    return BoundPathEntity(registry, entity, instance, style, surfaceFromCanvas, *path,
                           context.scaleInvariant);
  }
  if (const char* reason = UnmodeledContentKind(registry, instance, data)) {
    TraceBoundReason(entity, reason);
    return {.unknown = true};
  }
  if (data.all_of<components::RenderTargetComponent>()) {
    return BoundRenderTarget(entity, data, finalTransform);
  }
  // Every remaining entity (containers, unresolved <use>, zero-sized shapes without a computed
  // path, unloaded <image>, etc.) draws nothing in `drawElementContent`.
  return {};
}

bool IsPaintedBoundsCandidate(const components::RenderingInstanceComponent& instance,
                              const components::ComputedStyleComponent& style) {
  return style.properties() && instance.visible &&
         style.properties()->display.get().value() != Display::None;
}

void AddRangeBound(std::optional<Box2d>& accumulated, const Box2d& box) {
  if (accumulated) {
    accumulated->addBox(box);
  } else {
    accumulated = box;
  }
}

struct ScannedRangeBounds {
  std::optional<Box2d> bounds;
  bool unknown = false;
};

ScannedRangeBounds ScanRangeBounds(Registry& registry, RenderingInstanceView& view,
                                   Entity lastEntity, const Transform2d& surfaceFromCanvas,
                                   const RangeBoundsContext& context) {
  std::optional<Box2d> accumulated;
  bool reachedLast = false;
  while (!view.done() && !reachedLast) {
    const Entity entity = view.currentEntity();
    reachedLast = entity == lastEntity;
    const components::RenderingInstanceComponent& instance = view.get();
    view.advance();
    const auto& style = instance.styleHandle(registry).get<components::ComputedStyleComponent>();
    if (!IsPaintedBoundsCandidate(instance, style)) {
      continue;
    }
    const RangeBoundContribution bound =
        BoundVisibleEntity(registry, entity, instance, style, surfaceFromCanvas, context);
    if (bound.unknown) {
      return {.bounds = std::nullopt, .unknown = true};
    }
    if (bound.bounds) {
      AddRangeBound(accumulated, *bound.bounds);
    }
    if (bound.consumedSubtreeEnd) {
      reachedLast = reachedLast || SkipBoundedSubtree(view, *bound.consumedSubtreeEnd, lastEntity);
    }
  }
  return {.bounds = accumulated, .unknown = false};
}

std::optional<Box2d> FinalizeRangeBounds(std::optional<Box2d> accumulated,
                                         const Vector2d& canvasSize, bool clipToCanvas) {
  if (!accumulated || !clipToCanvas) {
    return accumulated;
  }
  const Box2d canvasRect(Vector2d::Zero(), canvasSize);
  const Vector2d topLeft(std::max(accumulated->topLeft.x, canvasRect.topLeft.x),
                         std::max(accumulated->topLeft.y, canvasRect.topLeft.y));
  const Vector2d bottomRight(std::min(accumulated->bottomRight.x, canvasRect.bottomRight.x),
                             std::min(accumulated->bottomRight.y, canvasRect.bottomRight.y));
  if (topLeft.x >= bottomRight.x || topLeft.y >= bottomRight.y) {
    return std::nullopt;
  }
  if (TraceRangeBounds()) {
    std::fprintf(stderr, "[bounds] ---> final: (%.1f,%.1f → %.1f,%.1f)\n", topLeft.x, topLeft.y,
                 bottomRight.x, bottomRight.y);
  }
  return Box2d(topLeft, bottomRight);
}

std::optional<Box2d> MaskRegionBounds(EntityHandle maskHandle,
                                      const components::MaskComponent& mask,
                                      const Box2d& shapeLocalBounds);

bool HasPositiveBoxExtent(const Box2d& box) {
  return box.topLeft.x < box.bottomRight.x && box.topLeft.y < box.bottomRight.y;
}

std::optional<Box2d> TransformPositiveBox(const Transform2d& destFromSource, const Box2d& box) {
  if (!HasPositiveBoxExtent(box)) {
    return std::nullopt;
  }
  const Box2d transformed = destFromSource.transformBox(box);
  if (!HasPositiveBoxExtent(transformed)) {
    return std::nullopt;
  }
  return transformed;
}

std::optional<Box2d> IntersectRangeBoxes(const std::optional<Box2d>& lhs,
                                         const std::optional<Box2d>& rhs) {
  if (!lhs.has_value() || !rhs.has_value()) {
    return std::nullopt;
  }
  const Vector2d topLeft(std::max(lhs->topLeft.x, rhs->topLeft.x),
                         std::max(lhs->topLeft.y, rhs->topLeft.y));
  const Vector2d bottomRight(std::min(lhs->bottomRight.x, rhs->bottomRight.x),
                             std::min(lhs->bottomRight.y, rhs->bottomRight.y));
  if (!(topLeft.x < bottomRight.x && topLeft.y < bottomRight.y)) {
    return std::nullopt;
  }
  return Box2d(topLeft, bottomRight);
}

class ClipPathBoundsEvaluator {
public:
  ClipPathBoundsEvaluator(std::span<const components::ComputedClipPathsComponent::ClipPath> paths,
                          const Transform2d& entityFromClipPath,
                          const Transform2d& surfaceFromEntity)
      : paths_(paths),
        entityFromClipPath_(entityFromClipPath),
        surfaceFromEntity_(surfaceFromEntity),
        index_(static_cast<std::ptrdiff_t>(paths.size()) - 1) {}

  std::optional<Box2d> evaluate() {
    if (paths_.empty() || paths_.back().layer != 0) {
      return std::nullopt;
    }
    const std::optional<Box2d> result = buildLayer(0, 0);
    if (failed_ || index_ != -1) {
      return std::nullopt;
    }
    return result;
  }

private:
  std::optional<Box2d> renderShapeBounds(
      const components::ComputedClipPathsComponent::ClipPath& shape) const {
    if (!shape.path || shape.path->empty()) {
      return std::nullopt;
    }
    const Transform2d surfaceFromClipShape =
        shape.parentFromEntity * entityFromClipPath_ * surfaceFromEntity_;
    return TransformPositiveBox(surfaceFromClipShape, shape.path->bounds());
  }

  std::optional<Box2d> buildShapeBounds(
      const components::ComputedClipPathsComponent::ClipPath& shape, std::ptrdiff_t lowerBound) {
    if (shape.groupPathCount == 0) {
      return renderShapeBounds(shape);
    }
    if (shape.groupPathCount > static_cast<std::size_t>(index_ - lowerBound + 1) ||
        paths_[static_cast<std::size_t>(index_)].layer <= shape.layer) {
      failed_ = true;
      return std::nullopt;
    }
    const std::ptrdiff_t groupBegin =
        index_ + 1 - static_cast<std::ptrdiff_t>(shape.groupPathCount);
    const std::optional<Box2d> result =
        buildLayer(paths_[static_cast<std::size_t>(index_)].layer, groupBegin);
    failed_ = failed_ || index_ != groupBegin - 1;
    return result;
  }

  std::optional<Box2d> buildLayer(int layer, std::ptrdiff_t lowerBound) {
    if (depth_ >= RendererSurfaceBudget::kMaximumSurfaces) {
      failed_ = true;
      return std::nullopt;
    }
    ++depth_;
    std::optional<Box2d> layerBounds;
    while (!failed_ && index_ >= lowerBound &&
           paths_[static_cast<std::size_t>(index_)].layer == layer) {
      const auto& shape = paths_[static_cast<std::size_t>(index_--)];
      std::optional<Box2d> shapeBounds = buildShapeBounds(shape, lowerBound);
      if (!failed_ && index_ >= lowerBound &&
          paths_[static_cast<std::size_t>(index_)].layer > layer) {
        const std::optional<Box2d> nestedBounds =
            buildLayer(paths_[static_cast<std::size_t>(index_)].layer, lowerBound);
        shapeBounds = IntersectRangeBoxes(shapeBounds, nestedBounds);
      }
      if (shapeBounds.has_value()) {
        AddRangeBound(layerBounds, *shapeBounds);
      }
    }
    --depth_;
    return layerBounds;
  }

  std::span<const components::ComputedClipPathsComponent::ClipPath> paths_;
  Transform2d entityFromClipPath_;
  Transform2d surfaceFromEntity_;
  std::ptrdiff_t index_ = -1;
  std::size_t depth_ = 0;
  bool failed_ = false;
};

/// The work of one bounds scan, counting everything it reaches more than once. Once any limit
/// refuses a charge, the scan's result is unknown.
class RangeBoundsScanBudget {
public:
  explicit RangeBoundsScanBudget(RendererDriver::SecurityStats* securityStats)
      : securityStats_(securityStats) {}

  /// Charge one instance scanned or skipped.
  [[nodiscard]] bool reserveInstance() {
    if (!shapeWork_.reserve(kInstanceWork)) {
      return false;
    }
    if (securityStats_ != nullptr) {
      ++securityStats_->boundsInstancesReached;
    }
    return true;
  }

  /// Charge \p clipPaths what drawing charges for it, before it is expanded.
  [[nodiscard]] bool reserveClip(const components::ComputedClipPathsComponent& clipPaths) {
    if (!ReserveClipGeometry(clipPaths, clipGeometry_, /*securityStats=*/nullptr)) {
      clipGeometry_.reject();
      return false;
    }
    if (securityStats_ != nullptr) {
      securityStats_->clipBoundsPathsExpanded += clipPaths.flattenedCount();
    }
    return true;
  }

  /// Budget charged for measuring object bounding boxes.
  components::CircleClipGeometryBudget* shapeWork() { return &shapeWork_; }

  /// Whether any charge was refused.
  [[nodiscard]] bool rejected() const { return shapeWork_.rejected || clipGeometry_.rejected(); }

private:
  /// A scan reaches at most as many instances as reference expansion may generate.
  static constexpr std::size_t kInstanceWork =
      components::CircleClipGeometryBudget::kMaximumWork /
      components::ShadowTreeResourceBudget::kMaximumGeneratedEntities;

  RendererDriver::SecurityStats* securityStats_;
  components::CircleClipGeometryBudget shapeWork_;
  RendererTextMaterializationBudget clipGeometry_{RendererDriver::kClipGeometryCopyLimits};
};

class ScaleInvariantBoundsScanner {
public:
  ScaleInvariantBoundsScanner(Registry& registry, std::span<const Entity> entities,
                              RendererDriver::SecurityStats* securityStats)
      : registry_(registry), entities_(entities), budget_(securityStats) {
    indexByEntity_.reserve(entities.size());
    for (std::size_t i = 0; i < entities.size(); ++i) {
      indexByEntity_.emplace(entities[i], i);
    }
  }

  ScannedRangeBounds scan(Entity firstEntity, Entity lastEntity) {
    const auto found = indexByEntity_.find(firstEntity);
    if (found == indexByEntity_.end()) {
      return {};
    }
    std::size_t cursor = found->second;
    const ScannedRangeBounds scanned =
        scanSubtreeRange(cursor, lastEntity, Transform2d(), /*depth=*/0);
    if (budget_.rejected()) {
      return {.bounds = std::nullopt, .unknown = true};
    }
    return scanned;
  }

private:
  static constexpr int kMaximumMaskBoundsDepth = 64;

  void skipOwnOffscreenContent(std::size_t& cursor,
                               const components::RenderingInstanceComponent& instance) {
    int lastOffscreenOrder = DrawnContentLastDrawOrder(registry_, instance);
    while (cursor < entities_.size()) {
      const auto& nextInstance =
          registry_.get<components::RenderingInstanceComponent>(entities_[cursor]);
      if (nextInstance.drawOrder > lastOffscreenOrder || !budget_.reserveInstance()) {
        break;
      }
      lastOffscreenOrder =
          std::max(lastOffscreenOrder, DrawnContentLastDrawOrder(registry_, nextInstance));
      ++cursor;
    }
  }

  void skipSubtreeThroughEntity(std::size_t& cursor, Entity subtreeLastEntity) {
    const int maxOrder = DrawOrderOrLast(registry_, subtreeLastEntity);
    bool reachedEnd = false;
    while (!reachedEnd && cursor < entities_.size()) {
      const Entity current = entities_[cursor];
      const auto& currentInstance = registry_.get<components::RenderingInstanceComponent>(current);
      if (currentInstance.drawOrder > maxOrder || !budget_.reserveInstance()) {
        break;
      }
      reachedEnd = current == subtreeLastEntity;
      ++cursor;
      skipOwnOffscreenContent(cursor, currentInstance);
    }
  }

  std::optional<Box2d> objectBounds(const components::RenderingInstanceComponent& instance) {
    return RenderingObjectBoundingBox(registry_, instance.styleHandle(registry_),
                                      budget_.shapeWork());
  }

  /// Bound an instance's `clip-path`. The result is unknown when the clip is past a limit, and has
  /// no bounds when it hides everything.
  ScannedRangeBounds evaluateClipPathBounds(const components::RenderingInstanceComponent& instance,
                                            const Transform2d& surfaceFromEntity) {
    const auto* computed =
        instance.styleHandle(registry_).try_get<components::ComputedClipPathsComponent>();
    if (computed == nullptr || computed->empty()) {
      return {};
    }
    if (!budget_.reserveClip(*computed)) {
      return {.bounds = std::nullopt, .unknown = true};
    }
    std::optional<Box2d> clippedBox;
    if (instance.clipPath && instance.clipPath->valid() &&
        instance.clipPath->units == ClipPathUnits::ObjectBoundingBox) {
      clippedBox = objectBounds(instance);
      if (!clippedBox.has_value() || clippedBox->isEmpty()) {
        return {.bounds = std::nullopt, .unknown = budget_.rejected()};
      }
    }
    const OuterClipTransforms outerTransforms =
        ResolveOuterClipTransforms(*computed, instance.clipPath, clippedBox);
    const Transform2d entityFromClipPath =
        outerTransforms.foldOuterClipTransform
            ? Transform2d()
            : (outerTransforms.userFromObjectBox * outerTransforms.userFromClipPath);
    std::vector<components::ComputedClipPathsComponent::ClipPath> flattenedClipPaths =
        computed->flattenedClipPaths();
    for (auto& shape : flattenedClipPaths) {
      shape.parentFromEntity = FoldOuterClipShapeTransform(shape, outerTransforms);
    }
    return {
        .bounds = ClipPathBoundsEvaluator(flattenedClipPaths, entityFromClipPath, surfaceFromEntity)
                      .evaluate(),
        .unknown = false};
  }

  ScannedRangeBounds evaluateMaskBounds(const components::RenderingInstanceComponent& instance,
                                        const Transform2d& surfaceFromEntity, int depth) {
    const EntityHandle maskHandle = instance.mask->reference.handle;
    const auto* maskComponent =
        maskHandle.valid() ? maskHandle.try_get<components::MaskComponent>() : nullptr;
    if (maskComponent == nullptr || !instance.mask->subtreeInfo.has_value()) {
      return {};
    }
    const auto maskFirst = indexByEntity_.find(instance.mask->subtreeInfo->firstRenderedEntity);
    if (maskFirst == indexByEntity_.end()) {
      return {};
    }
    std::optional<Box2d> measuredBox;
    Transform2d surfaceFromMaskContent = surfaceFromEntity;
    if (maskComponent->maskContentUnits == MaskContentUnits::ObjectBoundingBox) {
      measuredBox = objectBounds(instance).value_or(Box2d());
      const Transform2d entityFromMaskContent =
          Transform2d::Scale(measuredBox->size()) * Transform2d::Translate(measuredBox->topLeft);
      surfaceFromMaskContent = entityFromMaskContent * surfaceFromEntity;
    }
    std::size_t maskCursor = maskFirst->second;
    const ScannedRangeBounds maskContent =
        scanSubtreeRange(maskCursor, instance.mask->subtreeInfo->lastRenderedEntity,
                         surfaceFromMaskContent, depth + 1);
    if (maskContent.unknown) {
      return {.bounds = std::nullopt, .unknown = true};
    }
    const Box2d shapeLocalBounds =
        measuredBox ? *measuredBox : objectBounds(instance).value_or(Box2d());
    if (shapeLocalBounds.isEmpty()) {
      return {};
    }
    const std::optional<Box2d> localMaskRegion =
        MaskRegionBounds(instance.mask->reference.handle, *maskComponent, shapeLocalBounds);
    const std::optional<Box2d> surfaceMaskRegion =
        localMaskRegion ? TransformPositiveBox(surfaceFromEntity, *localMaskRegion) : std::nullopt;
    return {.bounds = IntersectRangeBoxes(surfaceMaskRegion, maskContent.bounds), .unknown = false};
  }

  ScannedRangeBounds boundOwnVisibleContent(Entity entity,
                                            const components::RenderingInstanceComponent& instance,
                                            const components::ComputedStyleComponent& style,
                                            const Transform2d& surfaceFromCanvas,
                                            const Transform2d& surfaceFromEntity) const {
    if (!instance.visible) {
      return {};
    }
    const EntityHandle data = instance.dataHandle(registry_);
    if (const auto* path = components::ShapeSystem::geometryHandle(instance.styleHandle(registry_))
                               .try_get<components::ComputedPathComponent>()) {
      const RangeBoundContribution pathBound = BoundPathEntity(
          registry_, entity, instance, style, surfaceFromCanvas, *path, /*scaleInvariant=*/true);
      return {.bounds = pathBound.bounds, .unknown = pathBound.unknown};
    }
    if (const char* reason = UnmodeledContentKind(registry_, instance, data)) {
      TraceBoundReason(entity, reason);
      return {.bounds = std::nullopt, .unknown = true};
    }
    if (data.all_of<components::RenderTargetComponent>()) {
      const RangeBoundContribution targetBound = BoundRenderTarget(entity, data, surfaceFromEntity);
      return {.bounds = targetBound.bounds, .unknown = targetBound.unknown};
    }
    return {};
  }

  ScannedRangeBounds applyInstanceClipsAndMask(
      const components::RenderingInstanceComponent& instance, const Transform2d& surfaceFromEntity,
      std::optional<Box2d> subtreeBounds, int depth) {
    if (instance.clipRect.has_value()) {
      subtreeBounds = IntersectRangeBoxes(
          subtreeBounds, TransformPositiveBox(surfaceFromEntity, *instance.clipRect));
    }
    if (instance.hasClipPath()) {
      const ScannedRangeBounds clipBounds = evaluateClipPathBounds(instance, surfaceFromEntity);
      if (clipBounds.unknown) {
        return {.bounds = std::nullopt, .unknown = true};
      }
      subtreeBounds = IntersectRangeBoxes(subtreeBounds, clipBounds.bounds);
    }
    if (instance.mask.has_value() && instance.mask->valid()) {
      const ScannedRangeBounds maskBounds = evaluateMaskBounds(instance, surfaceFromEntity, depth);
      if (maskBounds.unknown) {
        return {.bounds = std::nullopt, .unknown = true};
      }
      subtreeBounds = IntersectRangeBoxes(subtreeBounds, maskBounds.bounds);
    }
    return {.bounds = subtreeBounds, .unknown = false};
  }

  static Entity SubtreeLastOrSelf(Entity entity,
                                  const components::RenderingInstanceComponent& instance) {
    return instance.subtreeLastEntity != entt::null ? instance.subtreeLastEntity : entity;
  }

  static bool IsDisplayNone(const components::ComputedStyleComponent& style) {
    return !style.properties() || style.properties()->display.get().value() == Display::None;
  }

  static void MergeOptionalRangeBound(std::optional<Box2d>& target,
                                      const std::optional<Box2d>& addition) {
    if (addition.has_value()) {
      AddRangeBound(target, *addition);
    }
  }

  Entity resolveDescendantScanEnd(Entity entity,
                                  const components::RenderingInstanceComponent& instance,
                                  Entity lastMainEntity, int maxMainDrawOrder,
                                  bool& reachedRangeEnd) const {
    if (reachedRangeEnd) {
      return entt::null;
    }
    const Entity subtreeLast = SubtreeLastOrSelf(entity, instance);
    if (subtreeLast == entity) {
      return entt::null;
    }
    if (DrawOrderOrLast(registry_, subtreeLast) >= maxMainDrawOrder) {
      reachedRangeEnd = true;
      return lastMainEntity;
    }
    return subtreeLast;
  }

  ScannedRangeBounds scanOneSubtreeEntity(Entity entity,
                                          const components::RenderingInstanceComponent& instance,
                                          std::size_t& cursor, Entity lastMainEntity,
                                          int maxMainDrawOrder, bool& reachedRangeEnd,
                                          const Transform2d& surfaceFromCanvas, int depth) {
    const Entity descendantLast = resolveDescendantScanEnd(entity, instance, lastMainEntity,
                                                           maxMainDrawOrder, reachedRangeEnd);
    const auto& style = instance.styleHandle(registry_).get<components::ComputedStyleComponent>();
    if (IsDisplayNone(style)) {
      if (descendantLast != entt::null) {
        skipSubtreeThroughEntity(cursor, descendantLast);
      }
      return {};
    }
    if (instance.resolvedFilter) {
      TraceBoundReason(entity, "filter (no object bounds source)");
      return {.bounds = std::nullopt, .unknown = true};
    }

    const Transform2d surfaceFromEntity = instance.worldFromEntityTransform * surfaceFromCanvas;
    ScannedRangeBounds result =
        boundOwnVisibleContent(entity, instance, style, surfaceFromCanvas, surfaceFromEntity);
    if (result.unknown) {
      return result;
    }
    if (descendantLast != entt::null) {
      const ScannedRangeBounds children =
          scanSubtreeRange(cursor, descendantLast, surfaceFromCanvas, depth + 1);
      if (children.unknown) {
        return {.bounds = std::nullopt, .unknown = true};
      }
      MergeOptionalRangeBound(result.bounds, children.bounds);
    }
    return applyInstanceClipsAndMask(instance, surfaceFromEntity, result.bounds, depth);
  }

  ScannedRangeBounds scanSubtreeRange(std::size_t& cursor, Entity lastMainEntity,
                                      const Transform2d& surfaceFromCanvas, int depth) {
    if (depth > kMaximumMaskBoundsDepth) {
      return {.bounds = std::nullopt, .unknown = true};
    }
    const int maxMainDrawOrder = DrawOrderOrLast(registry_, lastMainEntity);
    std::optional<Box2d> accumulated;
    bool reachedRangeEnd = false;
    while (!reachedRangeEnd && cursor < entities_.size()) {
      const Entity entity = entities_[cursor];
      const auto& instance = registry_.get<components::RenderingInstanceComponent>(entity);
      if (instance.drawOrder > maxMainDrawOrder) {
        break;
      }
      if (!budget_.reserveInstance()) {
        return {.bounds = std::nullopt, .unknown = true};
      }
      reachedRangeEnd = entity == lastMainEntity;
      ++cursor;
      skipOwnOffscreenContent(cursor, instance);

      const ScannedRangeBounds entityBounds =
          scanOneSubtreeEntity(entity, instance, cursor, lastMainEntity, maxMainDrawOrder,
                               reachedRangeEnd, surfaceFromCanvas, depth);
      if (entityBounds.unknown) {
        return {.bounds = std::nullopt, .unknown = true};
      }
      if (entityBounds.bounds.has_value()) {
        AddRangeBound(accumulated, *entityBounds.bounds);
      }
    }
    return {.bounds = accumulated, .unknown = false};
  }

  Registry& registry_;
  std::span<const Entity> entities_;
  RangeBoundsScanBudget budget_;
  std::unordered_map<Entity, std::size_t> indexByEntity_;
};

}  // namespace

std::optional<Box2d> RendererDriver::computeEntityRangeBounds(
    Registry& registry, Entity firstEntity, Entity lastEntity, const RenderViewport& viewport,
    const Transform2d& surfaceFromCanvas) {
  return computeEntityRangeBounds(registry, firstEntity, lastEntity, viewport, surfaceFromCanvas,
                                  EntityRangeBoundsOptions{});
}

std::optional<Box2d> RendererDriver::computeEntityRangeBounds(Registry& registry,
                                                              Entity firstEntity, Entity lastEntity,
                                                              const RenderViewport& viewport,
                                                              const Transform2d& surfaceFromCanvas,
                                                              EntityRangeBoundsOptions options) {
  if (options.outUnknown != nullptr) {
    *options.outUnknown = false;
  }
  const Vector2d canvasSize = viewport.size;
  if (canvasSize.x <= 0.0 || canvasSize.y <= 0.0) {
    if (options.outUnknown != nullptr) {
      *options.outUnknown = true;
    }
    return std::nullopt;
  }

  // Keep the main-paint slice to the range itself, as drawPreparedEntityRange draws it: content
  // drawn for the range's instances is reached through them. Shadow feImage instances are
  // rendered offscreen and must not expand an owner's bounds.
  std::vector<Entity> entities = CollectMainPaintRange(registry, firstEntity, lastEntity);
  RenderingInstanceView view(registry, entities);
  if (view.done() || view.currentEntity() != firstEntity) {
    return std::nullopt;
  }
  if (TraceRangeBounds()) {
    std::fprintf(stderr, "[bounds] --- computeEntityRangeBounds(first=%u, last=%u) ---\n",
                 static_cast<unsigned>(firstEntity), static_cast<unsigned>(lastEntity));
  }
  // Bounds measured here describe the document as it is now, not as the last frame drew it, so
  // the hosts' fonts are gathered again too.
  textFrameCache_->hostFonts.clear();
  const components::StyleResourceBudget::OwnerScope styleWorkScope(*externalUseStyleWork_);
  const components::StyleResourceBudget::ActiveRegistryScope activeRegistry(*externalUseStyleWork_,
                                                                            registry);
  forgetAllEffectBounds();
  const RangeBoundsContext context{
      .allowMaskSuperset = options.allowMaskSuperset,
      .filterObjectBounds = [&](Entity entity,
                                const components::RenderingInstanceComponent& instance) {
        return filterObjectBounds(registry, entity, instance);
      }};
  const ScannedRangeBounds scanned =
      ScanRangeBounds(registry, view, lastEntity, surfaceFromCanvas, context);
  if (options.outUnknown != nullptr) {
    *options.outUnknown = scanned.unknown;
  }
  const std::optional<Box2d> accumulated = WithRootBackgroundBounds(
      registry, firstEntity, surfaceFromCanvas, scanned.bounds, scanned.unknown);
  std::optional<Box2d> bounds = FinalizeRangeBounds(accumulated, canvasSize, options.clipToCanvas);
  forgetAllEffectBounds();
  textFrameCache_->hostFonts.clear();
  return bounds;
}

std::optional<Box2d> RendererDriver::ComputeScaleInvariantRangeBounds(
    Registry& registry, Entity firstEntity, Entity lastEntity, bool& outUnknown,
    SecurityStats* securityStats) {
  outUnknown = false;
  const std::vector<Entity> entities = CollectMainEntities(registry);
  const ScannedRangeBounds scanned =
      ScaleInvariantBoundsScanner(registry, entities, securityStats).scan(firstEntity, lastEntity);
  outUnknown = scanned.unknown;
  return scanned.bounds;
}

RendererBitmap RendererDriver::takeSnapshot() const {
  return renderer_.takeSnapshot();
}

namespace {

double EffectiveEntityOpacity(Registry& registry,
                              const components::RenderingInstanceComponent& instance,
                              const components::ComputedStyleComponent& style,
                              bool filterHidesElement) {
  if (instance.dataHandle(registry).get<components::ElementTypeComponent>().type() ==
      ElementType::Mask) {
    return 1.0;
  }
  return filterHidesElement ? 0.0 : style.properties()->opacity.get().value();
}

}  // namespace

void RendererDriver::traverse(RenderingInstanceView& view, Registry& registry) {
  while (!view.done()) {
    const components::RenderingInstanceComponent& instance = view.get();
    const Entity entity = view.currentEntity();
    view.advance();

    const auto& style = instance.styleHandle(registry).get<components::ComputedStyleComponent>();
    if (!style.properties()) {
      continue;
    }

    // Set the absolute transform for this entity. This uses setMatrix (no save/restore),
    // so it doesn't interact with the clip/layer save stack.
    // `Transform2d::operator*` is left-first: entity-local coords must map
    // through entity->canvas first, then canvas->surface.
    if (verbose_) {
      const Transform2d combined = instance.worldFromEntityTransform * surfaceFromCanvasTransform_;
      std::cout << "[traverse] entity=" << entt::to_integral(entity)
                << " visible=" << instance.visible << " maskDepth=" << instance.mask.has_value()
                << " hasSubtree=" << instance.subtreeInfo.has_value() << " transform=" << combined
                << "\n";
    }
    renderer_.setTransform(instance.worldFromEntityTransform * surfaceFromCanvasTransform_);

    const std::optional<std::size_t> filterStages = preparedFilterStageCount(entity);
    const std::size_t filterLayerCount = filterStages.value_or(0);
    const bool hasFilterLayer = filterLayerCount != 0;
    const bool filterHidesElement = instance.resolvedFilter.has_value() && !filterStages;
    const double opacity = EffectiveEntityOpacity(registry, instance, style, filterHidesElement);
    const MixBlendMode blendMode = style.properties()->mixBlendMode.get().value();
    const Isolation isolation = style.properties()->isolation.get().value();
    const bool hasIsolatedLayer =
        opacity < 1.0 || blendMode != MixBlendMode::Normal || isolation == Isolation::Isolate;
    if (hasIsolatedLayer) {
      renderer_.pushIsolatedLayer(opacity, blendMode);
    }

    int maskDepth = 0;

    if (instance.mask.has_value() && instance.mask->valid()) {
      maskDepth = renderMask(view, registry, instance, *instance.mask);
    }

    // Clip paths are in entity-local coordinates.
    // Per SVG spec, the rendering order is: paint → filter → clip-path → mask → opacity.
    // Push in reverse so pop order applies the effects in spec order: mask outermost,
    // then clip-path, then filter innermost.
    const ResolvedClip entityClip = resolveElementClip(instance, style, registry);
    const bool hasEntityClip = !entityClip.empty();
    if (hasEntityClip) {
      renderer_.pushClip(entityClip);
    }

    // Viewport + too-small culling. Safe to skip the draw when (a) we're not
    // inside a filter layer (a filter can pull pixels from outside the
    // original geometry back into view via blur / displacement, so culling
    // filter inputs is unsafe) and (b) we can compute a tight local AABB for
    // the drawable. Groups have no drawable content of their own, so the
    // culling block is a no-op for them; they still push/pop their own
    // clip/filter/isolation layers above.
    bool cullDraw = false;
    if (instance.visible && !filterHidesElement) {
      const bool insideFilterLayer = hasFilterLayer || hasOpenFilterLayer(subtreeMarkers_);
      if (!insideFilterLayer) {
        if (const auto deviceBounds = CullableDeviceBounds(
                registry, instance,
                components::ShapeSystem::geometryHandle(instance.styleHandle(registry)), style,
                ShapeNonScalingStrokeMode(instance, style), instance.worldFromEntityTransform,
                surfaceFromCanvasTransform_);
            deviceBounds.has_value()) {
          cullDraw = cullsSurfaceBox(*deviceBounds);
        }
      }
    }

    // Render pattern subtrees and set paint before pushing filter stages so
    // `FillPaint` and `StrokePaint` inputs can rasterize the target element's
    // resolved fill/stroke paint across the filter region.
    const bool drawsElement = instance.visible && !filterHidesElement && !cullDraw;
    renderPaintPatterns(view, registry, instance, drawsElement);

    PaintParams paint = toPaintParams(registry, instance, style);
    applyDrawTimeContextRemaps(paint, instance);
    renderer_.setTransform(instance.worldFromEntityTransform * surfaceFromCanvasTransform_);
    renderer_.setPaint(paint);

    paintRootGroupBackground(registry, entity, instance, paint, filterHidesElement,
                             /*belowFilter=*/true);
    pushFilterStages(entity, static_cast<std::uint32_t>(hasIsolatedLayer) +
                                 static_cast<std::uint32_t>(maskDepth));
    paintRootGroupBackground(registry, entity, instance, paint, filterHidesElement,
                             /*belowFilter=*/false);
    const bool hasViewportClip = pushViewportClip(registry, instance);

    components::ScopedFontResourceRender::recordDraw(registry, entity, cullDraw);
    skipUndrawnMarkerContent(view, registry, instance, filterHidesElement, cullDraw);
    if (drawsElement) {
      drawElementContent(view, registry, instance, entity, style, paint);
    }

    if (HasPendingSubtree(view, registry, instance)) {
      DeferredPop deferred;
      deferred.lastEntity = instance.subtreeInfo->lastRenderedEntity;
      deferred.hasViewportClip = hasViewportClip;
      deferred.hasIsolatedLayer = hasIsolatedLayer;
      deferred.filterLayerCount = filterLayerCount;
      deferred.hasEntityClip = hasEntityClip;
      deferred.maskDepth = maskDepth;
      subtreeMarkers_.push_back(deferred);
    } else {
      if (hasViewportClip) {
        renderer_.popClip();
      }
      popFilterStages(filterLayerCount);
      if (hasEntityClip) {
        renderer_.popClip();
      }
      for (int mi = 0; mi < maskDepth; ++mi) {
        renderer_.popMask();
      }
      if (hasIsolatedLayer) {
        renderer_.popIsolatedLayer();
      }
    }

    // Pop deferred subtree layers when we reach their last entity.
    while (!subtreeMarkers_.empty() && subtreeMarkers_.back().lastEntity == entity) {
      const DeferredPop& deferred = subtreeMarkers_.back();
      if (deferred.hasViewportClip) {
        renderer_.popClip();
      }
      popFilterStages(deferred.filterLayerCount);
      if (deferred.hasEntityClip) {
        renderer_.popClip();
      }
      for (int mi = 0; mi < deferred.maskDepth; ++mi) {
        renderer_.popMask();
      }
      if (deferred.hasIsolatedLayer) {
        renderer_.popIsolatedLayer();
      }
      subtreeMarkers_.pop_back();
    }
  }
}

void RendererDriver::traverseRange(RenderingInstanceView& view, Registry& registry,
                                   Entity startEntity, Entity endEntity) {
  // Advance to the start entity.
  while (!view.done() && view.currentEntity() != startEntity) {
    view.advance();
  }

  // Use a local deferred-pop stack for the marker subtree.
  std::vector<DeferredPop> localDeferred;

  // Draw until (and including) the end entity.
  bool foundEnd = false;
  while (!view.done() && !foundEnd) {
    foundEnd = view.currentEntity() == endEntity;

    const components::RenderingInstanceComponent& instance = view.get();
    const Entity entity = view.currentEntity();
    view.advance();

    const auto& style = instance.styleHandle(registry).get<components::ComputedStyleComponent>();
    if (!style.properties()) {
      popEndedSubtrees(localDeferred, entity);
      continue;
    }

    if (shouldCullEarlyLeaf(registry, instance, style, localDeferred)) {
      components::ScopedFontResourceRender::recordDraw(registry, entity, /*culled=*/true);
      popEndedSubtrees(localDeferred, entity);
      continue;
    }

    // Apply the layer base transform composed with the entity's world transform.
    if (verbose_) {
      const Transform2d combined = instance.worldFromEntityTransform * surfaceFromCanvasTransform_;
      std::cout << "[traverseRange] entity=" << entt::to_integral(entity)
                << " visible=" << instance.visible
                << "\n  surfaceFromCanvas=" << surfaceFromCanvasTransform_
                << "\n  worldFromEntity=" << instance.worldFromEntityTransform
                << "\n  combined=" << combined << "\n";
    }
    renderer_.setTransform(instance.worldFromEntityTransform * surfaceFromCanvasTransform_);

    const std::optional<std::size_t> filterStages = preparedFilterStageCount(entity);
    const std::size_t filterLayerCount = filterStages.value_or(0);
    const bool hasFilterLayer = filterLayerCount != 0;
    const bool filterHidesElement = instance.resolvedFilter.has_value() && !filterStages;
    const double opacity = EffectiveEntityOpacity(registry, instance, style, filterHidesElement);
    const MixBlendMode blendMode = style.properties()->mixBlendMode.get().value();
    const Isolation isolation = style.properties()->isolation.get().value();
    const bool hasIsolatedLayer =
        opacity < 1.0 || blendMode != MixBlendMode::Normal || isolation == Isolation::Isolate;
    if (hasIsolatedLayer) {
      renderer_.pushIsolatedLayer(opacity, blendMode);
    }

    int maskDepth = 0;
    if (instance.mask.has_value() && instance.mask->valid()) {
      maskDepth = renderMask(view, registry, instance, *instance.mask);
    }

    // Per SVG spec, apply paint → filter → clip-path → mask.
    const ResolvedClip entityClip = resolveElementClip(instance, style, registry);
    const bool hasEntityClip = !entityClip.empty();
    if (hasEntityClip) {
      renderer_.pushClip(entityClip);
    }

    // Viewport + too-small culling. Safe to skip the draw when (a) we're not
    // inside a filter layer (a filter can pull pixels from outside the
    // original geometry back into view via blur / displacement, so culling
    // filter inputs is unsafe) and (b) we can compute a tight local AABB for
    // the drawable. Groups have no drawable content of their own, so the
    // culling block is a no-op for them; they still push/pop their own
    // clip/filter/isolation layers above.
    bool cullDraw = false;
    if (instance.visible && !filterHidesElement) {
      const bool insideFilterLayer = hasFilterLayer || hasOpenFilterLayer(localDeferred);
      if (!insideFilterLayer) {
        if (const auto deviceBounds = CullableDeviceBounds(
                registry, instance,
                components::ShapeSystem::geometryHandle(instance.styleHandle(registry)), style,
                ShapeNonScalingStrokeMode(instance, style), instance.worldFromEntityTransform,
                surfaceFromCanvasTransform_);
            deviceBounds.has_value()) {
          cullDraw = cullsSurfaceBox(*deviceBounds);
        }
      }
    }

    // Render pattern subtrees and set paint before pushing filter stages so
    // `FillPaint` and `StrokePaint` inputs can rasterize the target element's
    // resolved fill/stroke paint across the filter region.
    const bool drawsElement = instance.visible && !filterHidesElement && !cullDraw;
    renderPaintPatterns(view, registry, instance, drawsElement);

    PaintParams paint = toPaintParams(registry, instance, style);
    applyDrawTimeContextRemaps(paint, instance);
    renderer_.setTransform(instance.worldFromEntityTransform * surfaceFromCanvasTransform_);
    renderer_.setPaint(paint);

    pushFilterStages(entity, static_cast<std::uint32_t>(hasIsolatedLayer) +
                                 static_cast<std::uint32_t>(maskDepth));
    const bool hasViewportClip = pushViewportClip(registry, instance);

    components::ScopedFontResourceRender::recordDraw(registry, entity, cullDraw);
    skipUndrawnMarkerContent(view, registry, instance, filterHidesElement, cullDraw);
    if (drawsElement) {
      drawElementContent(view, registry, instance, entity, style, paint);
    }

    DeferredPop deferred;
    deferred.lastEntity = instance.subtreeInfo ? instance.subtreeInfo->lastRenderedEntity : entity;
    deferred.hasViewportClip = hasViewportClip;
    deferred.hasIsolatedLayer = hasIsolatedLayer;
    deferred.filterLayerCount = filterLayerCount;
    deferred.hasEntityClip = hasEntityClip;
    deferred.maskDepth = maskDepth;
    localDeferred.push_back(deferred);

    popEndedSubtrees(localDeferred, entity);
  }
}

void RendererDriver::paintRootGroupBackground(
    Registry& registry, Entity entity, const components::RenderingInstanceComponent& instance,
    const PaintParams& paint, bool filterHidesElement, bool belowFilter) {
  // A root hidden by an unusable filter renders nothing, so its group holds no background. An
  // OpenType SVG glyph document or external `<use>` target has no canvas and paints none. Each
  // traversal calls this once below the filter layers and once inside them; only the call matching
  // RootBackgroundIsBelowFilter paints.
  if (entity != registry.ctx().get<components::SVGDocumentContext>().rootEntity ||
      filterHidesElement || drawingWithoutCanvas_ ||
      belowFilter != RootBackgroundIsBelowFilter(registry, instance) ||
      PaintRootBackground(renderer_, registry, surfaceFromCanvasTransform_, entity) == entt::null) {
    return;
  }
  renderer_.setTransform(instance.worldFromEntityTransform * surfaceFromCanvasTransform_);
  renderer_.setPaint(paint);
}

std::optional<Box2d> RendererDriver::CanvasBackgroundRect(Registry& registry, Entity firstEntity) {
  const std::optional<RootCanvasBackground> background =
      ResolveRootCanvasBackground(registry, firstEntity);
  if (!background.has_value()) {
    return std::nullopt;
  }
  return background->canvasRect;
}

int RendererDriver::LastDrawOrderOfDrawnContent(
    Registry& registry, const components::RenderingInstanceComponent& instance) {
  return DrawnContentLastDrawOrder(registry, instance);
}

void RendererDriver::skipDrawnContent(RenderingInstanceView& view, Registry& registry,
                                      const components::SubtreeInfo& subtree) {
  const auto* lastInstance =
      registry.try_get<components::RenderingInstanceComponent>(subtree.lastRenderedEntity);
  if (lastInstance == nullptr) {
    skipUntil(view, subtree.lastRenderedEntity);
    return;
  }
  int lastDrawOrder = lastInstance->drawOrder;
  while (!view.done()) {
    const auto& instance =
        registry.get<components::RenderingInstanceComponent>(view.currentEntity());
    if (instance.drawOrder > lastDrawOrder) {
      break;
    }
    lastDrawOrder = std::max(lastDrawOrder, ContentLastDrawOrder(registry, instance));
    view.advance();
  }
}

void RendererDriver::skipUntil(RenderingInstanceView& view, Entity endEntity) {
  while (!view.done()) {
    const bool isEnd = view.currentEntity() == endEntity;
    view.advance();
    if (isEnd) {
      break;
    }
  }
}

Transform2d RendererDriver::resolveRemapEntityFromContextTransform(
    const components::PaintContextRemap& remap, const Transform2d& surfaceFromEntity) const {
  if (!remap.resolveAtDrawTime) {
    return remap.entityFromContextTransform;
  }

  if (markerPaintContexts_.empty()) {
    // Marker content is being drawn outside a marker placement (should not happen); leave the
    // paint in the consuming entity's own space.
    return Transform2d();
  }

  const MarkerPaintContext& markerContext = markerPaintContexts_.back();
  const Transform2d& surfaceFromContext = remap.seededFromStroke
                                              ? markerContext.surfaceFromStrokeContextTransform
                                              : markerContext.surfaceFromFillContextTransform;
  // Context space -> surface, then surface -> entity local.
  return surfaceFromContext * surfaceFromEntity.inverse();
}

components::ResolvedPaintServer RendererDriver::resolvePaintContextRemap(
    const components::ResolvedPaintServer& paint, const Transform2d& surfaceFromEntity) const {
  const auto* ref = std::get_if<components::PaintResolvedReference>(&paint);
  if (!ref || !ref->contextRemap || !ref->contextRemap->resolveAtDrawTime) {
    return paint;
  }

  components::PaintResolvedReference concrete = *ref;
  concrete.contextRemap->entityFromContextTransform =
      resolveRemapEntityFromContextTransform(*ref->contextRemap, surfaceFromEntity);
  concrete.contextRemap->resolveAtDrawTime = false;
  return concrete;
}

void RendererDriver::applyDrawTimeContextRemaps(
    PaintParams& paint, const components::RenderingInstanceComponent& instance) const {
  const Transform2d surfaceFromEntity =
      instance.worldFromEntityTransform * surfaceFromCanvasTransform_;
  paint.fill = resolvePaintContextRemap(paint.fill, surfaceFromEntity);
  paint.stroke = resolvePaintContextRemap(paint.stroke, surfaceFromEntity);
  paint.spanContextFill = resolvePaintContextRemap(paint.spanContextFill, surfaceFromEntity);
  paint.spanContextStroke = resolvePaintContextRemap(paint.spanContextStroke, surfaceFromEntity);
}

namespace {

/// Resolve a mask region using the mask's definition viewport (for `userSpaceOnUse`) or the
/// masked element's bounds (for `objectBoundingBox`).
std::optional<Box2d> MaskRegionBounds(EntityHandle maskHandle,
                                      const components::MaskComponent& mask,
                                      const Box2d& shapeLocalBounds) {
  const bool objectBoundingBox = mask.maskUnits == MaskUnits::ObjectBoundingBox;
  const Box2d maskUnitsBounds = objectBoundingBox
                                    ? shapeLocalBounds
                                    : components::LayoutSystem().getViewBoxAround(maskHandle);
  const FontMetrics maskFontMetrics =
      maskHandle.valid() ? components::LayoutSystem::resolveFontMetrics(
                               *maskHandle.registry(), maskHandle.entity(), maskUnitsBounds)
                         : FontMetrics();

  const Lengthd x = mask.x.value_or(Lengthd(-10.0, Lengthd::Unit::Percent));
  const Lengthd y = mask.y.value_or(Lengthd(-10.0, Lengthd::Unit::Percent));
  const Lengthd width = mask.width.value_or(Lengthd(120.0, Lengthd::Unit::Percent));
  const Lengthd height = mask.height.value_or(Lengthd(120.0, Lengthd::Unit::Percent));

  // In an objectBoundingBox coordinate system, unitless values are fractions of the target
  // bounds and positions are relative to its origin. Percentages use the same origin, while
  // absolute lengths retain their CSS pixel conversion. The default -10%/-10%/120%/120%
  // region is real clipping state too, rather than an unbounded auto region.
  const auto resolveMaskLength = [&](const Lengthd& length, Lengthd::Extent extent,
                                     bool isPosition) {
    const double extentPixels =
        extent == Lengthd::Extent::X ? maskUnitsBounds.width() : maskUnitsBounds.height();
    double pixels = objectBoundingBox && length.unit == Lengthd::Unit::None
                        ? length.value * extentPixels
                        : length.toPixels(maskUnitsBounds, maskFontMetrics, extent);
    if (objectBoundingBox && isPosition) {
      pixels +=
          extent == Lengthd::Extent::X ? maskUnitsBounds.topLeft.x : maskUnitsBounds.topLeft.y;
    }
    return pixels;
  };

  const double xPx = resolveMaskLength(x, Lengthd::Extent::X, true);
  const double yPx = resolveMaskLength(y, Lengthd::Extent::Y, true);
  const double wPx = resolveMaskLength(width, Lengthd::Extent::X, false);
  const double hPx = resolveMaskLength(height, Lengthd::Extent::Y, false);
  return Box2d::FromXYWH(xPx, yPx, wPx, hPx);
}

/// Read the mask's resolved type and color space without changing cascade behavior.
std::pair<MaskType, ColorInterpolation> MaskPaintOptions(EntityHandle maskHandle) {
  MaskType maskType = MaskType::Luminance;
  ColorInterpolation colorInterpolation = ColorInterpolation::SRGB;
  if (const auto* maskStyle = maskHandle.try_get<components::ComputedStyleComponent>();
      maskStyle != nullptr && maskStyle->properties()) {
    maskType = maskStyle->properties()->maskType.get().value_or(MaskType::Luminance);
    colorInterpolation =
        maskStyle->properties()->colorInterpolation.get().value_or(ColorInterpolation::SRGB);
  }
  return {maskType, colorInterpolation};
}

/// Work in surface pixels. A three-pixel guard covers the analytic AA fringe, the adjacent
/// sample footprint of the mask composite, and rounding when Geode narrows its coordinates.
constexpr double kMaskInteriorMargin = 3.0;
constexpr double kMaximumMaskProofCoordinate = 8192.0;

bool SafeMaskProofPoint(const Vector2d& point) {
  return std::abs(point.x) <= kMaximumMaskProofCoordinate &&
         std::abs(point.y) <= kMaximumMaskProofCoordinate;
}

bool SafeMaskProofTransform(const Transform2d& surfaceFromEntity) {
  return surfaceFromEntity.data[1] == 0 && surfaceFromEntity.data[2] == 0 &&
         surfaceFromEntity.data[0] >= 0.0625 && surfaceFromEntity.data[0] <= 16 &&
         surfaceFromEntity.data[3] >= 0.0625 && surfaceFromEntity.data[3] <= 16 &&
         SafeMaskProofPoint(surfaceFromEntity.translation());
}

bool HullMissesMaskViewport(std::span<const Vector2d> points, const Box2d& viewport) {
  Box2d hull = Box2d::CreateEmpty(points.front());
  for (const Vector2d& point : points) {
    hull.addPoint(point);
  }
  return hull.bottomRight.x < viewport.topLeft.x || hull.topLeft.x > viewport.bottomRight.x ||
         hull.bottomRight.y < viewport.topLeft.y || hull.topLeft.y > viewport.bottomRight.y;
}

void AccumulateChordWinding(const Vector2d& first, const Vector2d& last, const Vector2d& point,
                            int& winding) {
  if ((first.y > point.y) != (last.y > point.y)) {
    const double side =
        (last.x - first.x) * (point.y - first.y) - (last.y - first.y) * (point.x - first.x);
    if ((side > 0) == (last.y > first.y)) {
      winding += (last.y > first.y) ? 1 : -1;
    }
  }
}

/// Both the Bézier and the replacement chord lie in their control hull. If it is
/// disjoint from the inflated viewport, replacing it cannot change interior winding.
bool ProveMaskSegment(std::array<Vector2d, 4> points, std::size_t count, const Box2d& viewport,
                      int& winding) {
  const Vector2d center = (viewport.topLeft + viewport.bottomRight) * 0.5;
  if (HullMissesMaskViewport(std::span(points).first(count), viewport)) {
    AccumulateChordWinding(points[0], points[count - 1], center, winding);
    return true;
  }
  if (count == 2) {
    // The line supporting this segment separates its hull from the rectangle even when
    // their axis-aligned boxes overlap. Leave a small guard around the arithmetic.
    const Vector2d direction = points[1] - points[0];
    const Vector2d fromStart = center - points[0];
    const Vector2d halfExtent = (viewport.bottomRight - viewport.topLeft) * 0.5;
    const double distance = std::abs(direction.x * fromStart.y - direction.y * fromStart.x);
    const double radius =
        std::abs(direction.x) * halfExtent.y + std::abs(direction.y) * halfExtent.x;
    if (distance <= radius + 1e-6) {
      return false;
    }
    AccumulateChordWinding(points[0], points[1], center, winding);
    return true;
  }
  // At most one de Casteljau split. An inconclusive hull always uses normal masking.
  std::array<Vector2d, 4> left;
  std::array<Vector2d, 4> right;
  left[0] = points[0];
  right[count - 1] = points[count - 1];
  for (std::size_t depth = 1; depth < count; ++depth) {
    for (std::size_t i = 0; i < count - depth; ++i) {
      points[i] = (points[i] + points[i + 1]) * 0.5;
    }
    left[depth] = points[0];
    right[count - 1 - depth] = points[count - 1 - depth];
  }
  if (!HullMissesMaskViewport(std::span(left).first(count), viewport) ||
      !HullMissesMaskViewport(std::span(right).first(count), viewport)) {
    return false;
  }
  AccumulateChordWinding(left[0], left[count - 1], center, winding);
  AccumulateChordWinding(right[0], right[count - 1], center, winding);
  return true;
}

std::size_t MaskSegmentPointCount(Path::Verb verb) {
  switch (verb) {
    case Path::Verb::LineTo: return 1;
    case Path::Verb::QuadTo: return 2;
    case Path::Verb::CurveTo: return 3;
    default: return 0;
  }
}

bool IsShortClosedMaskContour(const Path& path, const Transform2d& surfaceFromPath) {
  const auto commands = path.commands();
  return commands.size() >= 4 && commands.size() <= 64 && !path.points().empty() &&
         commands.front().verb == Path::Verb::MoveTo && commands.front().pointIndex == 0 &&
         commands.back().verb == Path::Verb::ClosePath && SafeMaskProofTransform(surfaceFromPath);
}

bool ReadMaskSegmentControls(std::span<const Vector2d> points, std::size_t first, std::size_t count,
                             const Transform2d& surfaceFromPath,
                             std::array<Vector2d, 4>& controls) {
  if (count == 0 || first > points.size() || count > points.size() - first) {
    return false;
  }
  for (std::size_t i = 0; i < count; ++i) {
    const Vector2d local = points[first + i];
    controls[i + 1] = surfaceFromPath.transformPosition(local);
    if (!SafeMaskProofPoint(local) || !SafeMaskProofPoint(controls[i + 1])) {
      return false;
    }
  }
  return true;
}

bool ClosedMaskContourCoversViewport(const Path& path, const Transform2d& surfaceFromPath,
                                     const Box2d& viewport, FillRule fillRule) {
  if (!IsShortClosedMaskContour(path, surfaceFromPath)) {
    return false;
  }
  const auto commands = path.commands();
  const auto points = path.points();
  const Vector2d first = surfaceFromPath.transformPosition(points.front());
  if (!SafeMaskProofPoint(points.front()) || !SafeMaskProofPoint(first)) {
    return false;
  }
  Vector2d current = first;
  int winding = 0;
  for (const Path::Command& command : commands.subspan(1, commands.size() - 2)) {
    const std::size_t count = MaskSegmentPointCount(command.verb);
    std::array<Vector2d, 4> controls{current};
    if (!ReadMaskSegmentControls(points, command.pointIndex, count, surfaceFromPath, controls) ||
        !ProveMaskSegment(controls, count + 1, viewport, winding)) {
      return false;
    }
    current = controls[count];
  }
  return ProveMaskSegment({current, first}, 2, viewport, winding) &&
         (fillRule == FillRule::EvenOdd ? winding % 2 != 0 : winding != 0);
}

bool MaskProofNodeIsNeutral(const components::RenderingInstanceComponent& node,
                            const components::ComputedStyleComponent* style) {
  return style && style->properties() && HasNeutralLeafCompositing(*style) && !node.hasClipPath() &&
         !node.clipRect && !node.mask && !node.resolvedFilter && !HasMarkers(node) &&
         node.textSpanRoot == entt::null &&
         !std::holds_alternative<components::PaintResolvedReference>(node.resolvedFill) &&
         !std::holds_alternative<components::PaintResolvedReference>(node.resolvedStroke);
}

bool OpaqueMaskFill(const components::RenderingInstanceComponent& node,
                    const components::ComputedStyleComponent& style, MaskType type) {
  const auto* fill = std::get_if<PaintServer::Solid>(&node.resolvedFill);
  if (!node.visible || !fill || !std::holds_alternative<PaintServer::None>(node.resolvedStroke) ||
      style.properties()->fillOpacity.get().value() != 1.0) {
    return false;
  }
  const css::RGBA color = fill->color.resolve(ResolvedCurrentColor(*style.properties()), 1.0f);
  return type == MaskType::Alpha ? color.a == 255 : color == css::RGBA();
}

bool IsMaskProofWrapper(ElementType type) {
  return type == ElementType::Use || type == ElementType::Mask || type == ElementType::G;
}

const components::ElementTypeComponent* KnownMaskProofType(const EntityHandle& data) {
  return data.all_of<components::ExternalUseComponent>()
             ? nullptr
             : data.try_get<components::ElementTypeComponent>();
}

bool MaskSubtreeIsOpaque(RenderingInstanceView& view, Registry& registry,
                         const components::SubtreeInfo& subtree, MaskType maskType,
                         const Transform2d& surfaceFromMask, const Box2d& viewport) {
  bool foundPath = false;
  for (int depth = 0; depth < 4 && !view.done(); ++depth, view.advance()) {
    const auto& node = view.get();
    const EntityHandle styleHandle = node.styleHandle(registry);
    const auto* style = styleHandle.try_get<components::ComputedStyleComponent>();
    const EntityHandle data = node.dataHandle(registry);
    const auto* type = KnownMaskProofType(data);
    if (!type || !MaskProofNodeIsNeutral(node, style)) {
      return false;
    }
    if (const auto* path = components::ShapeSystem::geometryHandle(styleHandle)
                               .try_get<components::ComputedPathComponent>()) {
      if (foundPath || !OpaqueMaskFill(node, *style, maskType) ||
          !ClosedMaskContourCoversViewport(path->spline,
                                           node.worldFromEntityTransform * surfaceFromMask,
                                           viewport, style->properties()->fillRule.get().value())) {
        return false;
      }
      foundPath = true;
    } else if (!IsMaskProofWrapper(type->type())) {
      return false;
    }
    if (view.currentEntity() == subtree.lastRenderedEntity) {
      return foundPath;
    }
  }
  return false;
}

std::optional<components::MaskComponent> UserSpaceMaskForProof(
    const components::ResolvedMask& mask) {
  if (!mask.reference.handle.valid()) {
    return std::nullopt;
  }
  const auto component = components::PresentedMaskComponent(*mask.reference.handle.registry(),
                                                            mask.reference.handle.entity());
  return component && component->maskUnits == MaskUnits::UserSpaceOnUse &&
                 component->maskContentUnits == MaskContentUnits::UserSpaceOnUse
             ? component
             : std::nullopt;
}

bool ValidDamageMaskInteriorInputs(const Box2d& cullingBounds, const Box2d& region,
                                   const Transform2d& surfaceFromHost) {
  return SafeMaskProofTransform(surfaceFromHost) && SafeMaskProofPoint(cullingBounds.topLeft) &&
         SafeMaskProofPoint(cullingBounds.bottomRight) && cullingBounds.width() > 0 &&
         cullingBounds.height() > 0 && SafeMaskProofPoint(region.topLeft) &&
         SafeMaskProofPoint(region.bottomRight);
}

std::optional<Box2d> DamageMaskInteriorViewport(const Box2d& cullingBounds, const Box2d& region,
                                                const Transform2d& surfaceFromHost) {
  if (!ValidDamageMaskInteriorInputs(cullingBounds, region, surfaceFromHost)) {
    return std::nullopt;
  }
  const Vector2d margin(kMaskInteriorMargin, kMaskInteriorMargin);
  const Box2d target(cullingBounds.topLeft - margin, cullingBounds.bottomRight + margin);
  const Vector2d regionMin = surfaceFromHost.transformPosition(region.topLeft);
  const Vector2d regionMax = surfaceFromHost.transformPosition(region.bottomRight);
  return regionMin.x < target.topLeft.x && regionMin.y < target.topLeft.y &&
                 regionMax.x > target.bottomRight.x && regionMax.y > target.bottomRight.y
             ? std::optional(target)
             : std::nullopt;
}

void PushMaskWithColorSpace(RendererInterface& renderer, const std::optional<Box2d>& bounds,
                            MaskType maskType, ColorInterpolation colorInterpolation) {
  if (colorInterpolation == ColorInterpolation::LinearRGB) {
    renderer.pushMask(bounds, maskType, colorInterpolation);
  } else {
    renderer.pushMask(bounds, maskType);
  }
}

void LogVerboseMaskStep(std::size_t chainSize, const std::optional<Box2d>& maskBounds,
                        const Transform2d& surfaceFromCanvas, const Transform2d& worldFromEntity,
                        MaskContentUnits maskContentUnits) {
  std::cout << "[renderMask] chain depth=" << chainSize
            << " maskBounds=" << (maskBounds ? "yes" : "none")
            << "\n  surfaceFromCanvas=" << surfaceFromCanvas
            << "\n  worldFromEntity=" << worldFromEntity << "\n  maskContentUnits="
            << (maskContentUnits == MaskContentUnits::ObjectBoundingBox ? "OBB" : "userSpace")
            << "\n";
}

bool MarkerNeedsOverflowClip(EntityHandle markerHandle) {
  const auto& markerStyle = markerHandle.get<components::ComputedStyleComponent>();
  const Overflow overflow = markerStyle.properties()->overflow.get().value();
  return overflow != Overflow::Visible && overflow != Overflow::Auto;
}

}  // namespace

int RendererDriver::renderRangeMask(RenderingInstanceView& view, Registry& registry,
                                    const components::RenderingInstanceComponent& instance,
                                    const components::ComputedStyleComponent& style, Entity entity,
                                    Entity first, Entity last) {
  // An opted-in complete damage owner is first on a newly cleared target. Its normal
  // blending sees the same transparent backdrop as the mask content texture.
  if (allowDamageMaskElisionInRange_ && entity == first && !instance.clipRect &&
      HasNeutralLeafCompositing(style) && !instance.hasClipPath() && !instance.resolvedFilter &&
      instance.subtreeLastEntity == last && skipOpaqueDamageMask(view, registry, instance)) {
    return 0;
  }
  return renderMask(view, registry, instance, *instance.mask);
}

bool RendererDriver::skipOpaqueDamageMask(RenderingInstanceView& view, Registry& registry,
                                          const components::RenderingInstanceComponent& instance) {
  const auto& mask = *instance.mask;
  if (!mask.subtreeInfo || view.done() ||
      view.currentEntity() != mask.subtreeInfo->firstRenderedEntity ||
      externalUseStyleWork_->rejected()) {
    return false;
  }
  const auto maskStyle = UserSpaceMaskForProof(mask);
  if (!maskStyle) {
    return false;
  }
  const Box2d shapeBounds = maskObjectBounds(registry, instance, *maskStyle);
  if (shapeBounds.isEmpty()) {
    return false;
  }
  const auto region = MaskRegionBounds(mask.reference.handle, *maskStyle, shapeBounds);
  const Transform2d surfaceFromHost =
      instance.worldFromEntityTransform * surfaceFromCanvasTransform_;
  const auto target =
      region ? DamageMaskInteriorViewport(cullingSurfaceBounds(), *region, surfaceFromHost)
             : std::nullopt;
  if (!target) {
    return false;
  }
  const auto saved = view.save();
  const MaskType type = MaskPaintOptions(mask.reference.handle).first;
  const bool opaque =
      MaskSubtreeIsOpaque(view, registry, *mask.subtreeInfo, type, surfaceFromHost, *target);
  view.restore(saved);
  if (opaque) {
    skipDrawnContent(view, registry, *mask.subtreeInfo);
  }
  return opaque;
}

void RendererDriver::renderMaskContents(RenderingInstanceView& view, Registry& registry,
                                        const components::RenderingInstanceComponent& instance,
                                        const components::ResolvedMask& mask,
                                        const Box2d& shapeLocalBounds) {
  const bool subtreeAhead =
      registry.get<components::RenderingInstanceComponent>(mask.subtreeInfo->firstRenderedEntity)
          .drawOrder > instance.drawOrder;
  if (!shapeLocalBounds.isEmpty()) {
    RendererDriverTextFrameCache::ScopedRegistryOccurrence textOccurrence(*textFrameCache_,
                                                                          registry);
    if (subtreeAhead) {
      traverseRange(view, registry, mask.subtreeInfo->firstRenderedEntity,
                    mask.subtreeInfo->lastRenderedEntity);
    } else {
      // Shared mask content has already passed the caller's forward-only draw cursor.
      const RenderingInstanceView::SavedState savedPosition = view.save();
      if (view.isFullSnapshot() && view.seek(mask.subtreeInfo->firstRenderedEntity)) {
        traverseRange(view, registry, mask.subtreeInfo->firstRenderedEntity,
                      mask.subtreeInfo->lastRenderedEntity);
        view.restore(savedPosition);
      } else {
        RenderingInstanceView replay(registry);
        traverseRange(replay, registry, mask.subtreeInfo->firstRenderedEntity,
                      mask.subtreeInfo->lastRenderedEntity);
      }
    }
  } else if (subtreeAhead) {
    skipDrawnContent(view, registry, *mask.subtreeInfo);
  }
}

int RendererDriver::renderMask(RenderingInstanceView& view, Registry& registry,
                               const components::RenderingInstanceComponent& instance,
                               const components::ResolvedMask& mask) {
  const EntityHandle maskHandle = mask.reference.handle;
  if (!maskHandle.valid()) {
    return 0;
  }

  const auto maskComponent =
      components::PresentedMaskComponent(*maskHandle.registry(), maskHandle.entity());
  if (!maskComponent) {
    return 0;
  }

  // Currently only a single mask is supported (no parentMask chain).
  SmallVector<const components::ResolvedMask*, 3> chain;
  chain.push_back(&mask);

  // Text geometry is not a computed path, so ask for the element's object bounding box rather than
  // the shape bounds, which would be empty for a text element or a text span.
  const Box2d shapeLocalBounds = maskObjectBounds(registry, instance, *maskComponent);

  for (const auto* m : chain) {
    const auto mc = m->reference.handle.valid()
                        ? components::PresentedMaskComponent(*m->reference.handle.registry(),
                                                             m->reference.handle.entity())
                        : std::nullopt;
    if (!mc) {
      continue;
    }

    const std::optional<Box2d> maskBounds =
        MaskRegionBounds(m->reference.handle, *mc, shapeLocalBounds);
    const auto [maskType, colorInterpolation] = MaskPaintOptions(m->reference.handle);

    if (verbose_) {
      LogVerboseMaskStep(chain.size(), maskBounds, surfaceFromCanvasTransform_,
                         instance.worldFromEntityTransform, mc->maskContentUnits);
    }
    PushMaskWithColorSpace(renderer_, maskBounds, maskType, colorInterpolation);

    const Transform2d savedSurfaceFromCanvas = surfaceFromCanvasTransform_;
    surfaceFromCanvasTransform_ = instance.worldFromEntityTransform * surfaceFromCanvasTransform_;

    if (mc->maskContentUnits == MaskContentUnits::ObjectBoundingBox) {
      const Transform2d userSpaceFromMaskContent = Transform2d::Scale(shapeLocalBounds.size()) *
                                                   Transform2d::Translate(shapeLocalBounds.topLeft);
      surfaceFromCanvasTransform_ = userSpaceFromMaskContent * surfaceFromCanvasTransform_;
    }

    if (m->subtreeInfo.has_value()) {
      renderMaskContents(view, registry, instance, *m, shapeLocalBounds);
    }

    surfaceFromCanvasTransform_ = savedSurfaceFromCanvas;
    renderer_.transitionMaskToContent();
  }

  renderer_.setTransform(instance.worldFromEntityTransform * surfaceFromCanvasTransform_);
  return static_cast<int>(chain.size());
}

void RendererDriver::renderPatternTileContents(RenderingInstanceView& view, Registry& registry,
                                               Entity pattern,
                                               const components::SubtreeInfo& subtree,
                                               bool subtreeAhead,
                                               const PatternTileSurface& surface) {
  struct ActivePatternScope {
    std::vector<ActivePatternTile>& tiles;
    ~ActivePatternScope() { tiles.pop_back(); }
  };
  activePatternTiles_.push_back(ActivePatternTile{&registry, pattern});
  const ActivePatternScope activePattern{activePatternTiles_};

  // A pattern tile has its own coordinate system. Neither a fragment raster window nor the
  // owner frame's damage rectangle describes the content visible inside the tile.
  const Transform2d savedSurfaceFromCanvas =
      std::exchange(surfaceFromCanvasTransform_, surface.surfaceFromCanvas);
  const Vector2d savedRasterFromSurfaceScale =
      std::exchange(rasterFromSurfaceScale_, surface.rasterFromSurfaceScale);
  const std::optional<Vector2i> savedDrawSurfaceSize =
      std::exchange(drawSurfaceSize_, std::nullopt);
  const std::optional<Box2d> savedCullingBounds =
      std::exchange(cullingBounds_, surface.visibleBounds);
  const std::optional<Box2d> savedFullSurfaceBounds =
      std::exchange(fullSurfaceBounds_, surface.visibleBounds);

  RendererDriverTextFrameCache::ScopedRegistryOccurrence textOccurrence(*textFrameCache_, registry);
  if (subtreeAhead) {
    traverseRange(view, registry, subtree.firstRenderedEntity, subtree.lastRenderedEntity);
  } else {
    // Re-render the shared subtree without disturbing the caller's cursor: rewind to the start
    // of the snapshot so traverseRange can locate the (already-passed) subtree entities.
    const RenderingInstanceView::SavedState savedPosition = view.save();
    view.restore(RenderingInstanceView::SavedState{0});
    traverseRange(view, registry, subtree.firstRenderedEntity, subtree.lastRenderedEntity);
    view.restore(savedPosition);
  }

  surfaceFromCanvasTransform_ = savedSurfaceFromCanvas;
  rasterFromSurfaceScale_ = savedRasterFromSurfaceScale;
  drawSurfaceSize_ = savedDrawSurfaceSize;
  cullingBounds_ = savedCullingBounds;
  fullSurfaceBounds_ = savedFullSurfaceBounds;
}

bool RendererDriver::isActivePatternTile(const Registry& registry, Entity pattern) const {
  return std::any_of(activePatternTiles_.begin(), activePatternTiles_.end(),
                     [&](const ActivePatternTile& tile) {
                       return tile.registry == &registry && tile.pattern == pattern;
                     });
}

RendererDriver::PaintBounds RendererDriver::paintBounds(
    Registry& registry, const components::RenderingInstanceComponent& instance) const {
  const EntityHandle styleHandle = instance.styleHandle(registry);
  const auto& style = styleHandle.get<components::ComputedStyleComponent>();
  const Box2d surface = fullSurfaceBounds();
  Box2d full =
      FillAndStrokeBounds(registry, instance, style, ShapeNonScalingStrokeMode(instance, style),
                          surfaceFromCanvasTransform_)
          .value_or(surface);

  const bool hasOwnFilter = preparedFilterStageCount(styleHandle.entity()).value_or(0) != 0;
  if (!hasOwnFilter && pushedFilterLayers_ == 0 && !insideEnclosingFilterLayer_) {
    const bool isShape = components::ShapeSystem::geometryHandle(styleHandle)
                             .all_of<components::ComputedPathComponent>();
    return PaintBounds{isShape ? ClampedIntersection(full, surface) : surface, false};
  }

  if (hasOwnFilter) {
    addPreparedFilterRegions(styleHandle.entity(),
                             instance.worldFromEntityTransform * surfaceFromCanvasTransform_, full);
  }
  return PaintBounds{full, true};
}

bool RendererDriver::drawPatternWindow(RenderingInstanceView& view, Registry& registry,
                                       const components::RenderingInstanceComponent& instance,
                                       const PlacedPatternTile& tile,
                                       const Transform2d& rasterFromTile) {
  const Transform2d rasterFromSurface = Transform2d::Scale(rasterFromSurfaceScale_);
  const PaintBounds bounds = paintBounds(registry, instance);
  const Vector2d surfaceSize = rasterFromSurface.transformBox(fullSurfaceBounds()).size();
  const std::optional<PatternTileWindow> window = ComputePatternTileWindow(PatternTileWindowParams{
      .tileRect = tile.bounds,
      .deviceFromPattern = rasterFromTile,
      .paintedBounds = rasterFromSurface.transformBox(bounds.box),
      .maxRasterSize = bounds.filtered ? FilteredPatternRasterLimit(surfaceSize)
                                       : kMaxPatternTileRasterDimension,
  });
  if (!window) {
    return false;
  }

  const Vector2d origin = window->rect.topLeft;
  const Box2d windowRect = window->rect.toOrigin();
  if (!renderer_.beginPatternWindow(windowRect,
                                    Transform2d::Translate(origin) * tile.targetFromPattern,
                                    window->rasterSize)) {
    return false;
  }

  bool subtreeAhead = tile.subtreeAhead;
  for (const Vector2d& tileOrigin : window->tileOrigins) {
    const Box2d tileRect = tile.bounds + (tileOrigin - origin);
    const bool needsClip = window->tileOrigins.size() > 1;
    if (needsClip) {
      ResolvedClip clip;
      clip.clipRect = tileRect;
      renderer_.setTransform(Transform2d());
      renderer_.pushClip(clip);
    }
    renderPatternTileContents(
        view, registry, tile.pattern, tile.subtree, subtreeAhead,
        PatternTileSurface{
            .visibleBounds = ClampedIntersection(tileRect, windowRect),
            .surfaceFromCanvas = tile.tileFromContent * Transform2d::Translate(tileRect.topLeft),
            .rasterFromSurfaceScale =
                Vector2d(window->rasterSize.x, window->rasterSize.y) / windowRect.size(),
        });
    subtreeAhead = false;
    if (needsClip) {
      renderer_.popClip();
    }
  }
  return true;
}

bool RendererDriver::drawPatternTile(RenderingInstanceView& view, Registry& registry,
                                     const components::RenderingInstanceComponent& instance,
                                     const PlacedPatternTile& tile) {
  const Transform2d rasterFromTile = tile.targetFromPattern * instance.worldFromEntityTransform *
                                     surfaceFromCanvasTransform_ *
                                     Transform2d::Scale(rasterFromSurfaceScale_);
  if (PatternTileNeedsWindow(tile.bounds, rasterFromTile)) {
    return drawPatternWindow(view, registry, instance, tile, rasterFromTile);
  }
  if (!renderer_.beginPatternTile(tile.bounds, tile.targetFromPattern)) {
    return false;
  }

  const std::optional<PatternTileRasterMetrics> metrics =
      ComputePatternTileRasterMetrics(tile.bounds, rasterFromTile);
  renderPatternTileContents(
      view, registry, tile.pattern, tile.subtree, tile.subtreeAhead,
      PatternTileSurface{
          .visibleBounds = tile.bounds,
          .surfaceFromCanvas = tile.tileFromContent,
          .rasterFromSurfaceScale = metrics ? metrics->rasterFromPatternScale : Vector2d(1.0, 1.0),
      });
  return true;
}

void RendererDriver::renderPattern(RenderingInstanceView& view, Registry& registry,
                                   const components::RenderingInstanceComponent& instance,
                                   const components::PaintResolvedReference& refIn, bool forStroke,
                                   std::optional<std::uint64_t> spanSlot) {
  if (!refIn.subtreeInfo) {
    return;
  }

  const EntityHandle target = refIn.reference.handle;
  if (!target.valid()) {
    return;
  }

  const auto* computedPattern = target.try_get<components::ComputedPatternComponent>();
  if (computedPattern == nullptr) {
    return;
  }

  // Resolve any draw-time context remap (`context-fill` / `context-stroke` inside marker
  // content) into a concrete transform for this placement.
  const Transform2d surfaceFromEntity =
      instance.worldFromEntityTransform * surfaceFromCanvasTransform_;
  const components::ResolvedPaintServer resolvedPaint =
      resolvePaintContextRemap(components::ResolvedPaintServer(refIn), surfaceFromEntity);
  const components::PaintResolvedReference& ref =
      std::get<components::PaintResolvedReference>(resolvedPaint);

  // A context paint shares the context element's pattern subtree, which sits *before* this
  // consumer in draw order and has already been consumed from the view; only inline subtrees
  // (ahead of the cursor) are consumed here.
  const bool subtreeAhead =
      registry.get<components::RenderingInstanceComponent>(ref.subtreeInfo->firstRenderedEntity)
          .drawOrder > instance.drawOrder;
  const auto skipSubtree = [&]() {
    if (subtreeAhead) {
      skipDrawnContent(view, registry, *ref.subtreeInfo);
    }
  };

  // A pending host pattern would override the child's fallback paint.
  if (instance.dataHandle(registry).all_of<components::ExternalUseComponent>()) {
    skipSubtree();
    return;
  }

  Box2d rect = computedPattern->tileRect;
  if (NearZero(rect.width()) || NearZero(rect.height())) {
    skipSubtree();
    return;
  }

  // A pattern already being rendered further up closes a cycle: this layer paints nothing.
  if (isActivePatternTile(registry, target.entity())) {
    skipSubtree();
    return;
  }

  const auto placement =
      ResolvePatternPlacement(registry, instance, ref, target, *computedPattern, rect);

  if (!placement ||
      !drawPatternTile(view, registry, instance,
                       PlacedPatternTile{
                           .pattern = target.entity(),
                           .subtree = *ref.subtreeInfo,
                           .subtreeAhead = subtreeAhead,
                           .bounds = placement->tileBounds,
                           .tileFromContent = placement->patternContentFromPatternTile,
                           .targetFromPattern = placement->targetFromPattern,
                       })) {
    skipSubtree();
    return;
  }

  renderer_.endPatternTile(forStroke, spanSlot);
}

void RendererDriver::renderPaintPatterns(RenderingInstanceView& view, Registry& registry,
                                         const components::RenderingInstanceComponent& instance,
                                         bool drawsElement) {
  for (const bool forStroke : {false, true}) {
    const auto* ref = std::get_if<components::PaintResolvedReference>(
        forStroke ? &instance.resolvedStroke : &instance.resolvedFill);
    if (ref != nullptr && ref->subtreeInfo &&
        ref->reference.handle.try_get<components::ComputedPatternComponent>()) {
      renderPattern(view, registry, instance, *ref, forStroke, std::nullopt);
    }
  }
  if (instance.spanPatternPaints.empty()) {
    return;
  }
  const std::uint64_t slotBase = textFrameCache_->spanPatternSlotBase(registry, instance);
  for (std::size_t slot = 0; slot < instance.spanPatternPaints.size(); ++slot) {
    const components::SpanPatternPaint& span = instance.spanPatternPaints[slot];
    if (drawsElement) {
      renderPattern(view, registry, instance, span.reference, span.forStroke,
                    slotBase | static_cast<std::uint64_t>(slot));
    } else {
      skipPatternContent(view, registry, instance, span.reference);
    }
  }
}

void RendererDriver::skipPatternContent(RenderingInstanceView& view, Registry& registry,
                                        const components::RenderingInstanceComponent& instance,
                                        const components::PaintResolvedReference& ref) {
  if (ref.subtreeInfo.has_value() &&
      registry.get<components::RenderingInstanceComponent>(ref.subtreeInfo->firstRenderedEntity)
              .drawOrder > instance.drawOrder) {
    skipDrawnContent(view, registry, *ref.subtreeInfo);
  }
}

void RendererDriver::drawPathWithPaintOrder(RenderingInstanceView& view, Registry& registry,
                                            const components::RenderingInstanceComponent& instance,
                                            const components::ComputedPathComponent& path,
                                            const components::ComputedStyleComponent& style,
                                            const PaintParams& paint,
                                            const Transform2d& deviceFromLocalForShape) {
  const PaintOrder paintOrder = style.properties()->paintOrder.get().value();
  const PathShape pathShape = toPathShape(
      components::ShapeSystem::geometryHandle(instance.styleHandle(registry)), path, style);

  // `vector-effect: non-scaling-stroke` strokes the centerline in host (root canvas) space, so an
  // anisotropic CTM or shear cannot distort the width or dash geometry. The fill still uses the
  // element's own CTM, so the stroke is drawn as a separate pass with the centerline transformed
  // forward into host space and its paint server remapped there.
  const bool hostSpaceStroke = UseHostSpaceStroke(instance, style, paint);

  // Fast path: canonical order (fill, stroke, markers) is the common case and lets a
  // single drawPath emit both fill and stroke together.
  if (paintOrder == PaintOrder{} && !hostSpaceStroke) {
    renderer_.drawPath(pathShape, paint.strokeParams);
    drawMarkers(view, registry, instance, path, style);
    return;
  }

  for (const PaintComponent component : paintOrder.order) {
    switch (component) {
      case PaintComponent::Fill: {
        PaintParams fillPaint = paint;
        fillPaint.drawFillComponent = true;
        fillPaint.drawStrokeComponent = false;
        renderer_.setPaint(fillPaint);
        renderer_.drawPath(pathShape, fillPaint.strokeParams);
        break;
      }
      case PaintComponent::Stroke: {
        PaintParams strokePaint = paint;
        strokePaint.drawFillComponent = false;
        strokePaint.drawStrokeComponent = true;

        if (hostSpaceStroke) {
          drawHostSpaceStroke(instance, path, pathShape, strokePaint);
        } else {
          renderer_.setPaint(strokePaint);
          renderer_.drawPath(pathShape, strokePaint.strokeParams);
        }
        break;
      }
      case PaintComponent::Markers:
        // Drawing markers sub-traverses the marker shadow tree, which leaves the
        // renderer's transform pointing at the last marker child. Restore the painted
        // shape's transform afterwards so any following fill/stroke pass draws in the
        // correct space.
        drawMarkers(view, registry, instance, path, style);
        renderer_.setTransform(deviceFromLocalForShape);
        break;
    }
  }

  // Restore the combined paint state so subsequent draw calls for this instance
  // (and the post-draw bookkeeping) see the unmodified params.
  renderer_.setPaint(paint);
}

void RendererDriver::drawHostSpaceStroke(const components::RenderingInstanceComponent& instance,
                                         const components::ComputedPathComponent& path,
                                         const PathShape& pathShape,
                                         const PaintParams& strokePaint) {
  // Draw the host-space path with the canvas-to-surface transform only, so the centerline is
  // stroked after the element CTM has been applied.
  const Transform2d hostFromLocal = instance.worldFromEntityTransform;
  const PathShape hostShape{&path.hostSpaceSpline(hostFromLocal), pathShape.fillRule,
                            pathShape.sourceEntity, hostFromLocal, pathShape.allowDeferredGeometry};

  PaintParams remappedPaint = strokePaint;
  if (auto* hostRef = std::get_if<components::PaintResolvedReference>(&remappedPaint.stroke)) {
    hostRef->contextRemap =
        ComposeStrokeHostRemap(hostRef->contextRemap, hostFromLocal, path.localBounds());
  }

  // The restore target is recomputed here rather than taken from the caller: it must match the
  // composition `traverse`/`traverseRange` hand to `setTransform` for this instance, and a
  // following fill pass under `paint-order: stroke fill` draws with whatever is left here.
  const Transform2d deviceFromLocalForShape = hostFromLocal * surfaceFromCanvasTransform_;

  renderer_.setTransform(surfaceFromCanvasTransform_);
  renderer_.setPaint(remappedPaint);
  renderer_.drawPath(hostShape, remappedPaint.strokeParams);
  renderer_.setTransform(deviceFromLocalForShape);
}

void RendererDriver::skipUndrawnMarkerContent(
    RenderingInstanceView& view, Registry& registry,
    const components::RenderingInstanceComponent& instance, bool filterHidesElement,
    bool cullDraw) {
  // A drawn path skips its inline marker content in drawMarkers.
  if (instance.visible && !filterHidesElement && !cullDraw) {
    return;
  }
  skipInlineMarkerContent(view, registry, instance);
}

void RendererDriver::skipInlineMarkerContent(
    RenderingInstanceView& view, Registry& registry,
    const components::RenderingInstanceComponent& instance) {
  if (!HasMarkers(instance)) {
    return;
  }
  // Skip past inline marker definition entities to avoid double-rendering. A subtree is inline
  // when it was instantiated by this shape (drawOrder ahead of the shape); subtrees shared from
  // an earlier instantiation lie behind the cursor and are left alone. Skip to the furthest
  // inline subtree.
  int skipToDrawOrder = instance.drawOrder;
  const auto considerMarkerSubtree = [&](const std::optional<components::ResolvedMarker>& marker) {
    if (!marker.has_value() || !marker->subtreeInfo) {
      return;
    }

    if (registry
            .get<components::RenderingInstanceComponent>(marker->subtreeInfo->firstRenderedEntity)
            .drawOrder <= instance.drawOrder) {
      return;  // Shared subtree instantiated earlier; not inline.
    }

    const int lastDrawOrder =
        registry
            .get<components::RenderingInstanceComponent>(marker->subtreeInfo->lastRenderedEntity)
            .drawOrder;
    skipToDrawOrder = std::max(skipToDrawOrder, lastDrawOrder);
  };
  considerMarkerSubtree(instance.markerStart);
  considerMarkerSubtree(instance.markerMid);
  considerMarkerSubtree(instance.markerEnd);

  // Marker render ranges intentionally exclude nested marker definitions because nested paths
  // render those definitions through drawMarker(). Walk the active traversal snapshot in draw
  // order and extend the cleanup frontier whenever an in-range instance owns another inline
  // marker subtree. Do not scan the registry: it can contain offscreen filter instances that are
  // deliberately absent from this view.
  RenderingInstanceView nestedView = view;
  while (!nestedView.done()) {
    const auto& nestedInstance = nestedView.get();
    if (nestedInstance.drawOrder > skipToDrawOrder) {
      break;
    }

    if (nestedInstance.drawOrder > instance.drawOrder) {
      considerMarkerSubtree(nestedInstance.markerStart);
      considerMarkerSubtree(nestedInstance.markerMid);
      considerMarkerSubtree(nestedInstance.markerEnd);
      // Pattern and mask content drawn by marker content is instantiated after the marker
      // subtree's last entity; it is drawn only through that content, so skip it too.
      skipToDrawOrder = std::max(skipToDrawOrder, ContentLastDrawOrder(registry, nestedInstance));
    }
    nestedView.advance();
  }

  while (!view.done() &&
         registry.get<components::RenderingInstanceComponent>(view.currentEntity()).drawOrder <=
             skipToDrawOrder) {
    view.advance();
  }
}

void RendererDriver::drawMarkers(RenderingInstanceView& view, Registry& registry,
                                 const components::RenderingInstanceComponent& instance,
                                 const components::ComputedPathComponent& path,
                                 const components::ComputedStyleComponent& style) {
  const bool hasMarkerStart = instance.markerStart.has_value();
  const bool hasMarkerMid = instance.markerMid.has_value();
  const bool hasMarkerEnd = instance.markerEnd.has_value();

  if (!hasMarkerStart && !hasMarkerMid && !hasMarkerEnd) {
    return;
  }

  if (path.spline.empty()) {
    skipInlineMarkerContent(view, registry, instance);
    return;
  }

  // The shape referencing the markers is the context element for `context-fill` /
  // `context-stroke` paints inside the marker content (SVG2). Record where each of the shape's
  // paints originated - chaining through the shape's own context remap if its paint was itself
  // inherited - so paint remaps can be resolved per marker placement.
  const Transform2d surfaceFromShape =
      instance.worldFromEntityTransform * surfaceFromCanvasTransform_;
  const auto surfaceFromPaintContext =
      [&](const components::ResolvedPaintServer& paint) -> Transform2d {
    if (const auto* ref = std::get_if<components::PaintResolvedReference>(&paint);
        ref && ref->contextRemap) {
      // Original context -> shape local, then shape local -> surface.
      return resolveRemapEntityFromContextTransform(*ref->contextRemap, surfaceFromShape) *
             surfaceFromShape;
    }
    return surfaceFromShape;
  };

  MarkerPaintContext markerContext;
  markerContext.surfaceFromFillContextTransform = surfaceFromPaintContext(instance.resolvedFill);
  markerContext.surfaceFromStrokeContextTransform =
      surfaceFromPaintContext(instance.resolvedStroke);
  markerPaintContexts_.push_back(markerContext);

  const RenderingInstanceView::SavedState viewSnapshot = view.save();
  const std::vector<Path::Vertex> vertices = path.spline.vertices();

  for (size_t i = 0; i < vertices.size(); ++i) {
    const Path::Vertex& vertex = vertices[i];

    if (i == 0) {
      if (hasMarkerStart) {
        drawMarker(view, registry, instance, instance.markerStart.value(), vertex.point,
                   vertex.orientation, MarkerOrient::MarkerType::Start, style);
      }
    } else if (i == vertices.size() - 1) {
      if (hasMarkerEnd) {
        drawMarker(view, registry, instance, instance.markerEnd.value(), vertex.point,
                   vertex.orientation, MarkerOrient::MarkerType::Default, style);
      }
    } else if (hasMarkerMid) {
      drawMarker(view, registry, instance, instance.markerMid.value(), vertex.point,
                 vertex.orientation, MarkerOrient::MarkerType::Default, style);
    }

    view.restore(viewSnapshot);
  }

  markerPaintContexts_.pop_back();

  skipInlineMarkerContent(view, registry, instance);
}

namespace {

Vector2d MarkerDimensions(const components::ResolvedMarker& marker,
                          const components::MarkerComponent& component, const Box2d& viewport,
                          const FontMetrics& fontMetrics) {
  if (marker.animatedLengths) {
    return {marker.animatedLengths->width, marker.animatedLengths->height};
  }
  return {component.markerWidth.toPixels(viewport, fontMetrics, Lengthd::Extent::X),
          component.markerHeight.toPixels(viewport, fontMetrics, Lengthd::Extent::Y)};
}

Vector2d MarkerReferencePoint(const components::ResolvedMarker& marker,
                              const components::MarkerComponent& component, const Box2d& viewport,
                              const FontMetrics& fontMetrics) {
  if (marker.animatedLengths) {
    return {marker.animatedLengths->refX, marker.animatedLengths->refY};
  }
  return {component.refX.toPixels(viewport, fontMetrics, Lengthd::Extent::X),
          component.refY.toPixels(viewport, fontMetrics, Lengthd::Extent::Y)};
}

/// Returns the marker's viewBox, or std::nullopt when it has none.
std::optional<Box2d> MarkerViewBox(components::LayoutSystem& layoutSystem,
                                   EntityHandle markerHandle) {
  if (!layoutSystem.overridesViewBox(markerHandle)) {
    return std::nullopt;
  }
  return layoutSystem.getViewBox(markerHandle);
}

}  // namespace

void RendererDriver::drawMarker(RenderingInstanceView& view, Registry& registry,
                                const components::RenderingInstanceComponent& instance,
                                const components::ResolvedMarker& marker,
                                const Vector2d& vertexPosition, const Vector2d& direction,
                                MarkerOrient::MarkerType markerOrientType,
                                const components::ComputedStyleComponent& style) {
  const EntityHandle markerHandle = marker.reference.handle;
  const auto markerComponent =
      markerHandle.valid()
          ? components::PresentedMarkerComponent(*markerHandle.registry(), markerHandle.entity())
          : std::nullopt;
  if (!markerComponent) {
    return;
  }

  components::LayoutSystem layoutSystem;
  // Marker percentages resolve against the viewport around the marker definition.
  const Box2d markerPercentViewport = layoutSystem.getViewBoxAround(markerHandle);
  const FontMetrics markerFontMetrics = components::LayoutSystem::resolveFontMetrics(
      *markerHandle.registry(), markerHandle.entity(), markerPercentViewport);
  const Vector2d dimensions =
      MarkerDimensions(marker, *markerComponent, markerPercentViewport, markerFontMetrics);

  if (dimensions.x <= 0.0 || dimensions.y <= 0.0) {
    return;
  }

  const Box2d markerSize = Box2d::FromXYWH(0, 0, dimensions.x, dimensions.y);

  const std::optional<Box2d> markerViewBox = MarkerViewBox(layoutSystem, markerHandle);
  if (components::ViewBoxDisablesRendering(markerViewBox)) {
    return;
  }

  // Per SVG2 §11.6.2, when the marker has a viewBox, refX/refY percentages (and the
  // left/center/right / top/center/bottom keywords the parser maps to percentages) resolve
  // against that viewBox's width/height. Without a viewBox there is no such basis, so they fall
  // back to the referencing element's viewport - the same basis markerWidth/markerHeight use, and
  // the behavior the resvg reference expects (e.g. painting/marker/percent-values).
  const Box2d refPercentViewport = markerViewBox.value_or(markerPercentViewport);
  const Vector2d referencePoint =
      MarkerReferencePoint(marker, *markerComponent, refPercentViewport, markerFontMetrics);
  const PreserveAspectRatio preserveAspectRatio =
      components::PresentedPreserveAspectRatio(*markerHandle.registry(), markerHandle.entity());

  const double angleRadians =
      markerComponent->orient.computeAngleRadians(direction, markerOrientType);

  double markerScale = 1.0;
  if (markerComponent->markerUnits == MarkerUnits::StrokeWidth) {
    const double strokeWidth = ResolvedStrokeWidth(registry, instance, *style.properties());
    markerScale = strokeWidth;
  }

  const Transform2d markerUnitsFromViewBox =
      preserveAspectRatio.elementContentFromViewBoxTransform(markerSize, markerViewBox);

  const Transform2d markerOffsetFromVertex =
      Transform2d::Translate(-referencePoint.x * markerUnitsFromViewBox.data[0],
                             -referencePoint.y * markerUnitsFromViewBox.data[3]);

  const Transform2d vertexFromEntity = Transform2d::Scale(markerScale) *
                                       Transform2d::Rotate(angleRadians) *
                                       Transform2d::Translate(vertexPosition);

  const Transform2d vertexFromWorld =
      vertexFromEntity * instance.worldFromEntityTransform * surfaceFromCanvasTransform_;

  const Transform2d markerUserSpaceFromWorld =
      Transform2d::Scale(markerUnitsFromViewBox.data[0], markerUnitsFromViewBox.data[3]) *
      markerOffsetFromVertex * vertexFromWorld;

  // Save the current layer base transform and override it for the marker subtree.
  const Transform2d savedSurfaceFromCanvas = surfaceFromCanvasTransform_;
  surfaceFromCanvasTransform_ = markerUserSpaceFromWorld;

  // Apply overflow clipping if needed. The clip rect is in the marker's content coordinates, so it
  // turns with the marker.
  const bool needsClip = MarkerNeedsOverflowClip(markerHandle);

  if (needsClip) {
    renderer_.setTransform(markerUserSpaceFromWorld);
    ResolvedClip markerClip;
    // The clip is the marker's viewport (SVG 2 section 13.7.4), which differs from its viewBox
    // whenever preserveAspectRatio letterboxes (`meet`) or crops (`slice`) the content.
    markerClip.clipRect = markerUnitsFromViewBox.inverse().transformBox(markerSize);
    // Where a renderer cannot intersect this clip exactly with an enclosing turned clip, it may
    // keep the enclosing clip and clip to this viewport's device-space bounds; before the marker
    // clip turned with the marker, it was always the device-space bounds of the viewBox rectangle.
    markerClip.boundsFallbackWhenStacked = true;
    renderer_.pushClip(markerClip);
  }

  if (marker.subtreeInfo) {
    RendererDriverTextFrameCache::ScopedRegistryOccurrence textOccurrence(*textFrameCache_,
                                                                          registry);
    // The marker subtree may lie *behind* the caller's cursor when it is shared with an earlier
    // instantiation (e.g. the same shape stamped through several marker branches reuses one
    // cached offscreen subtree). Rewind to the start of the snapshot so traverseRange can locate
    // it, then restore the caller's position - drawMarkers consumes inline subtrees separately.
    const RenderingInstanceView::SavedState savedPosition = view.save();
    view.restore(RenderingInstanceView::SavedState{0});
    traverseRange(view, registry, marker.subtreeInfo->firstRenderedEntity,
                  marker.subtreeInfo->lastRenderedEntity);
    view.restore(savedPosition);
  }

  if (needsClip) {
    renderer_.popClip();
  }

  surfaceFromCanvasTransform_ = savedSurfaceFromCanvas;
}

components::FontResourceGraphCache& RendererDriver::fontCollectionCache() {
  if (!fontCollectionCache_) {
    if (securityStats_) {
      securityStats_->nestedFontResources = {};
    }
    fontCollectionCache_ = std::make_shared<components::FontResourceGraphCache>(
        securityStats_ ? &securityStats_->nestedFontResources : nullptr);
  }
  return *fontCollectionCache_;
}

void RendererDriver::prepareSubDocument(SVGDocument& document) {
  Registry& registry = document.registry();
  // One child registry can be traversed by several external uses with different context paints.
  textFrameCache_->roots.erase(&registry);
  textFrameCache_->shadowStyles.erase(&registry);
  details::DropStaleSubDocumentWarnings(registry);
  const auto* state = registry.ctx().find<components::RenderTreeState>();
  if (!state || !state->hasBeenBuilt || document.hasPendingRenderInvalidation()) {
    components::InvalidateFontResourcePreparation(registry);
  }
  // Warnings from preparing the referenced subtree, such as an unresolved `<use>` inside it, reach
  // the host sink once. A warning dropped by a resource limit, here or in the collecting sink,
  // marks the host sink truncated so it does not look complete; as with any sink limit, the host
  // sink then drops the rest of this draw's warnings. Without a collecting host sink the warnings
  // are held for a later draw with one, and not printed even when verbose, since printing would
  // repeat them for every traversal.
  const bool collecting = warningSink_ != nullptr && warningSink_->isEnabled();
  if (collecting) {
    details::DeliverHeldSubDocumentWarnings(registry, *warningSink_);
  }
  const auto deliver = [&](const ParseWarningSink& warnings) {
    if (collecting) {
      details::ReportSubDocumentWarnings(registry, warnings, *warningSink_);
    } else {
      details::HoldSubDocumentWarnings(registry, warnings);
    }
  };
  ParseWarningSink warnings;
  RendererUtils::prepareDocumentForRendering(document, verbose_, warnings, scheduler_);
  deliver(warnings);
  if (components::ExternalUseStyleRetention::RestoreOtherSubtreesIfReadingOutside(registry)) {
    ParseWarningSink restoredWarnings;
    RendererUtils::prepareDocumentForRendering(document, verbose_, restoredWarnings, scheduler_);
    deliver(restoredWarnings);
  }
}

void RendererDriver::prepareDocument(SVGDocument& document) {
  std::ignore = prepareDocumentInterruptibly(document, {});
}

bool RendererDriver::prepareDocumentInterruptibly(SVGDocument& document,
                                                  const std::function<bool()>& shouldCancel) {
  if (warningSink_ != nullptr) {
    return RendererUtils::prepareDocumentForRenderingInterruptibly(
        document, verbose_, *warningSink_, shouldCancel, scheduler_);
  }
  // Without a host sink, only verbose mode pays for formatting warnings.
  ParseWarningSink warnings = verbose_ ? ParseWarningSink() : ParseWarningSink::Disabled();
  const bool prepared = RendererUtils::prepareDocumentForRenderingInterruptibly(
      document, verbose_, warnings, shouldCancel, scheduler_);
  if (prepared) {
    for (const ParseDiagnostic& warning : warnings.warnings()) {
      std::cerr << warning << '\n';
    }
  }
  return prepared;
}

void RendererDriver::recordChildFontDependencies(SVGDocument& child, Entity target,
                                                 Registry& hostRegistry, Entity host) {
  if (!hostRegistry.valid(host)) {
    return;
  }
  auto& paint = hostRegistry.get_or_emplace<components::FontPaintDependenciesComponent>(host);
  paint.prepared = true;
  const auto handle = child.handle();
  const auto previous = std::find_if(
      paint.children.begin(), paint.children.end(),
      [&](const auto& entry) { return entry.document.lock() == handle && entry.target == target; });
  if (previous == paint.children.end() &&
      paint.children.size() >= components::kMaximumFontChildDocuments) {
    paint.resourceLimit = true;
    components::InvalidateFontResourcePreparation(hostRegistry);
    return;
  }
  auto full = fontCollectionCache().collect(handle, target);
  auto rendered = fontCollectionCache().collect(
      handle, target, components::FontResourceGraph::Purpose::RenderedFrame);
  components::ChildFontPaintDependencies snapshot{
      .document = handle,
      .target = target,
      .preparationEpoch =
          child.registry().ctx().emplace<components::FontResourcePreparationState>().epoch,
      .renderScopeToken =
          child.registry().ctx().emplace<components::RenderedFontResourceScope>().token,
      .fontDependencies = std::move(full.dependencies),
      .renderedFontDependencies = std::move(rendered.dependencies),
      .renderedNeedsRender = rendered.needsRender,
      .renderedResourceLimit = rendered.resourceLimit,
      .fontResourceRevision = child.fontResourceRevision(),
      .needsRender = full.needsRender,
      .resourceLimit = full.resourceLimit,
  };
  const bool changed =
      previous == paint.children.end() || !SameChildFontEvidence(*previous, snapshot);
  if (previous == paint.children.end()) {
    paint.children.push_back(std::move(snapshot));
  } else {
    *previous = std::move(snapshot);
  }
  if (changed) {
    components::InvalidateFontResourcePreparation(hostRegistry);
  }
}

bool RendererDriver::beginSubDocumentFontTraversal(const SVGDocumentHandle& child,
                                                   Registry& hostRegistry, Entity hostEntity) {
  if (!activeFontSubDocuments_) {
    activeFontSubDocuments_ = std::make_shared<std::vector<const DocumentState*>>();
    visitedFontSubDocuments_ = std::make_shared<std::vector<const DocumentState*>>();
  }
  if (child) {
    // The handle already carries the same weak identity as SVGDocumentContext. Avoid
    // consulting a child registry before entering its document access scope.
    observePreparedFilterImageDocument(child);
  }
  if (!child || &child->registry() == &hostRegistry ||
      externalUseStyleWork_->isRegistryActive(child->registry()) ||
      VectorContains(*activeFontSubDocuments_, child.get()) ||
      (!VectorContains(*visitedFontSubDocuments_, child.get()) &&
       visitedFontSubDocuments_->size() >= components::kMaximumFontChildDocuments)) {
    auto& paint =
        hostRegistry.get_or_emplace<components::FontPaintDependenciesComponent>(hostEntity);
    paint.prepared = true;
    paint.resourceLimit = true;
    return false;
  }
  VectorInsertUnique(*visitedFontSubDocuments_, child.get());
  VectorInsertUnique(*activeFontSubDocuments_, child.get());
  return true;
}

namespace {

/// Which frame allowance an external-use occurrence's layout work is charged to.
enum class ExternalWorkCharge : std::uint8_t {
  Draw,     ///< Drawing the occurrence, against the external instance allowance.
  Measure,  ///< Measuring it for a host effect, against the separate measurement allowance.
};

/// Charge @p entities of layout work for one occurrence to the allowance @p charge names.
bool ReserveExternalWork(components::StyleResourceBudget& work, ExternalWorkCharge charge,
                         std::size_t entities) {
  return charge == ExternalWorkCharge::Draw ? work.reserveExternalInstanceWork(entities)
                                            : work.reserveExternalMeasureWork(entities);
}

/// Lends fonts to the referenced document for one occurrence and restores what it lent before;
/// see \ref FontManager::HostFontOverlay. Constructed only for an admitted occurrence, so a
/// document drawn as an image, on its own, or refused by the work budget is lent nothing.
class ExternalUseHostFontScope {
public:
  ExternalUseHostFontScope(Registry& child,
                           std::shared_ptr<const FontManager::HostFontOverlay> overlay)
      : manager_(child.ctx().contains<FontManager>() ? child.ctx().get<FontManager>()
                                                     : child.ctx().emplace<FontManager>(child)),
        previous_(manager_.hostFontOverlay()) {
    manager_.setHostFontOverlay(std::move(overlay));
  }

  // Restoring a non-null previous overlay is unreachable today: a document is never re-entered
  // while one of its occurrences is drawing. It is restored anyway so nesting stays correct.
  ~ExternalUseHostFontScope() { manager_.setHostFontOverlay(std::move(previous_)); }

  ExternalUseHostFontScope(const ExternalUseHostFontScope&) = delete;
  ExternalUseHostFontScope& operator=(const ExternalUseHostFontScope&) = delete;

  /// Identity of the fonts lent while this scope is installed.
  std::uint64_t key() const { return manager_.hostFontKey(); }

private:
  FontManager& manager_;
  std::shared_ptr<const FontManager::HostFontOverlay> previous_;
};

/// Supplies an occurrence's lent fonts once the occurrence is admitted.
using HostFontSource = std::function<std::shared_ptr<const FontManager::HostFontOverlay>()>;

class ExternalUseStyleScope {
public:
  ExternalUseStyleScope(Registry& child, Entity root, Registry& host,
                        const components::ComputedStyleComponent& style,
                        const components::ResolvedPaintServer& fill,
                        const components::ResolvedPaintServer& stroke,
                        std::shared_ptr<components::StyleResourceBudget> work,
                        ParseWarningSink* warningSink, bool verbose,
                        const HostFontSource& hostFonts,
                        ExternalWorkCharge charge = ExternalWorkCharge::Draw)
      : registry_(child),
        warningSink_(warningSink),
        verbose_(verbose),
        hostLease_(
            EntityHandle(host, host.ctx().get<components::SVGDocumentContext>().rootEntity)) {
    const auto* treeStorage = std::as_const(child).storage<donner::components::TreeComponent>();
    const std::size_t treeSize = treeStorage != nullptr ? treeStorage->size() : 0;
    if (!style.style || child.ctx().contains<components::ExternalUseStyleContext>() ||
        !ReserveExternalWork(*work, charge, treeSize)) {
      return;
    }
    if (auto overlay = hostFonts()) {
      hostFonts_.emplace(child, std::move(overlay));
    }
    child.ctx()
        .emplace<components::ExternalUseStyleContext>(root, style.style, fill, stroke,
                                                      std::move(work))
        .hostFontKey = hostFonts_ ? hostFonts_->key() : 0;
    retainPaintOwner(fill, resourceLeases_[0]);
    retainPaintOwner(stroke, resourceLeases_[1]);
    components::ExternalUseStyleRetention::PrepareOccurrence(child);
    installed_ = true;
  }

  ~ExternalUseStyleScope() {
    if (!installed_) {
      return;
    }
    auto& context = registry_.ctx().get<components::ExternalUseStyleContext>();
    if (context.unsupportedResource && context.work->reportExternalResourceWarning()) {
      ReportRenderWarning(warningSink_, verbose_,
                          ParseDiagnostic::Warning(
                              "External-use inherited cross-document URL resource is unsupported",
                              FileOffset::EndOfString()));
    }
    components::ExternalUseStyleRetention::FinishOccurrence(registry_);
    if (auto* budget = registry_.ctx().find<components::StyleResourceBudget>()) {
      budget->setAggregateWorkBudget(nullptr);
    }
    registry_.ctx().erase<components::ExternalUseStyleContext>();
  }

  bool installed() const { return installed_; }

  ExternalUseStyleScope(const ExternalUseStyleScope&) = delete;
  ExternalUseStyleScope& operator=(const ExternalUseStyleScope&) = delete;

private:
  static void retainPaintOwner(const components::ResolvedPaintServer& paint, ElementAnchor& owner) {
    const auto* reference = std::get_if<components::PaintResolvedReference>(&paint);
    if (reference && reference->reference.handle.valid()) {
      owner = ElementAnchor(reference->reference.handle);
    }
  }

  Registry& registry_;
  ParseWarningSink* warningSink_;
  bool verbose_;
  ElementAnchor hostLease_;
  /// Restores the previously lent fonts when the scope ends, after the context is removed.
  std::optional<ExternalUseHostFontScope> hostFonts_;
  std::array<ElementAnchor, 2> resourceLeases_;
  bool installed_ = false;
};

/**
 * Makes the element an external `<use>` references the root of an instance in its own document for
 * one occurrence: layout places it relative to the use rather than its ancestors, and a referenced
 * `<symbol>` or `<svg>` gets the viewport the use establishes.
 */
class ExternalUseInstanceScope {
public:
  ExternalUseInstanceScope(Registry& child, Entity root, EntityHandle use) : root_(child, root) {
    // Cached absolute transforms in the root's subtree differ between an instance, placed by the
    // <use> with the viewport it establishes, and the document's own layout, so entering and
    // leaving an instance drops them. Only those caches and the use-established viewport are
    // occurrence state; skipping the drop requires a key covering the root and that viewport.
    resetInstanceLayout();
    const Box2d hostViewport = Box2d::WithSize(components::LayoutSystem().getViewBox(use).size());
    child.ctx().emplace<components::ExternalUseInstanceContext>(root, hostViewport);
    ParseWarningSink disabledSink = ParseWarningSink::Disabled();
    (void)components::LayoutSystem().createShadowSizedElementComponent(
        child, root, use, root, components::ShadowBranchType::Main, disabledSink);
  }

  ~ExternalUseInstanceScope() {
    root_.registry()->ctx().erase<components::ExternalUseInstanceContext>();
    resetInstanceLayout();
  }

  ExternalUseInstanceScope(const ExternalUseInstanceScope&) = delete;
  ExternalUseInstanceScope& operator=(const ExternalUseInstanceScope&) = delete;

private:
  void resetInstanceLayout() {
    root_.remove<components::ComputedShadowSizedElementComponent>();
    components::LayoutSystem().invalidateAbsoluteTransforms(root_);
  }

  EntityHandle root_;
};

}  // namespace

std::shared_ptr<const FontManager::HostFontOverlay> RendererDriver::hostFontOverlay(
    Registry& host, Registry& child) {
#ifdef DONNER_TEXT_ENABLED
  // Text reads lent fonts, and a `<use>` may pass them on to a document it references; the check
  // is per document and constant time. Font-relative shape lengths (`ex`, `ch`) also read fonts:
  // in a document with neither text nor `<use>` they resolve against its own fonts only.
  const auto* textStorage = std::as_const(child).storage<components::TextComponent>();
  const auto* shadowStorage = std::as_const(child).storage<components::ShadowTreeComponent>();
  if ((textStorage == nullptr || textStorage->empty()) &&
      (shadowStorage == nullptr || shadowStorage->empty())) {
    return nullptr;
  }
  const auto* hostFonts = host.ctx().find<FontManager>();
  const auto inherited = hostFonts ? hostFonts->hostFontOverlay() : nullptr;
  const auto key =
      std::pair<const Registry*, std::uint64_t>(&host, inherited ? inherited->digest : 0);
  auto [it, inserted] = textFrameCache_->hostFonts.try_emplace(key);
  if (inserted) {
    const auto* resources = host.ctx().find<components::ResourceManagerContext>();
    it->second = FontManager::HostFontOverlay::Make(
        resources ? std::span<const css::FontFace>(resources->fontFaces())
                  : std::span<const css::FontFace>(),
        hostFonts);
    ++textPreparationStats_.hostFontOverlayBuilds;
  }
  return it->second;
#else
  (void)host;
  (void)child;
  return nullptr;
#endif
}

void RendererDriver::drawRenderTarget(Registry& registry,
                                      const components::RenderingInstanceComponent& instance,
                                      Entity entity,
                                      const components::ComputedStyleComponent& style) {
  const EntityHandle data = instance.dataHandle(registry);
  const auto* target = data.try_get<components::RenderTargetComponent>();
  const auto* sizedElement = ResolveInstanceSizedElement(registry, entity, instance);
  if (target == nullptr || sizedElement == nullptr) {
    return;
  }

  // Hold the frame for the whole draw: a host that binds a newer one replaces the component, not
  // these pixels.
  const std::shared_ptr<const components::RenderTargetFrame> frame = target->frame;
  const ImageRendering imageRendering = style.properties()->imageRendering.get().value();

  const Overflow overflow = style.properties()->overflow.get().value();
  const bool clips = overflow != Overflow::Visible && overflow != Overflow::Auto;
  if (clips) {
    ResolvedClip clip;
    clip.clipRect = sizedElement->bounds;
    renderer_.pushClip(clip);
  }
  bool drawn = true;
  if (frame->pixels.has_value()) {
    ImageParams params;
    params.targetRect = sizedElement->bounds;
    params.sourceEntity = data;
    params.imageRendering = imageRendering;
    renderer_.drawImage(*frame->pixels, params);
  } else {
    // A GPU frame is sampled where it lives; a renderer that cannot sample it draws nothing.
    drawn = renderer_.drawTextureSnapshot(
        *frame->texture, sizedElement->bounds, /*opacity=*/1.0,
        ImageSamplingKernelFor(imageRendering) == ImageSamplingKernel::Nearest);
  }
  if (clips) {
    renderer_.popClip();
  }
  if (!drawn) {
    // Emplacing returns the counters setRenderTarget created.
    ++registry.ctx().emplace<components::RenderTargetCounters>().skippedTextureDraws;
  }
}

namespace {

/// Evaluate the media queries of a document that \p host draws against the host's settings and
/// \p viewport. For an SVG embedded through `<image>` or `<feImage>`, \p viewport is the image's
/// positioning box in user units before `preserveAspectRatio` applies (matching CSS Images 3
/// concrete object size, Media Queries 4, and Chromium, and avoiding a cycle when `@media` rules
/// change the root `<svg>` dimensions). Prepared state is kept unless this changes which
/// stylesheet rules apply.
void SetSubDocumentMedia(SVGDocument& subDocument, const Registry& host, const Vector2d& viewport) {
  Registry& registry = subDocument.registry();
  DocumentMutationBatch mutation(*subDocument.handle(), true);
  if (!components::RenderingContext(registry).setMedia(
          components::DocumentMediaEnvironment(host).settings, viewport)) {
    mutation.cancel();
    return;
  }
  // The root element's size can depend on the rules that apply.
  registry.clear<components::ComputedViewBoxComponent>();
  registry.clear<components::ComputedSizedElementComponent>();
}

}  // namespace

void RendererDriver::drawExternalUse(SVGDocument& subDocument, std::string_view fragment,
                                     const components::RenderingInstanceComponent& instance,
                                     const components::ComputedStyleComponent& style,
                                     Registry& hostRegistry, Entity hostEntity) {
  const auto access = subDocument.writeAccess();
  Registry& child = subDocument.registry();
  const auto childHandle = subDocument.handle();
  if (!beginSubDocumentFontTraversal(childHandle, hostRegistry, hostEntity)) {
    return;
  }
  const ActiveFontSubDocument active(*activeFontSubDocuments_, childHandle.get());
  const components::StyleResourceBudget::ActiveRegistryScope activeRegistry(*externalUseStyleWork_,
                                                                            child);
  SetSubDocumentMedia(subDocument, hostRegistry,
                      components::DocumentMediaEnvironment(hostRegistry).viewportSize);
  const Entity root = fragment.empty()
                          ? child.ctx().get<components::SVGDocumentContext>().rootEntity
                          : components::FindAttachedEntityByFragment(child, RcString(fragment));
  if (root == entt::null || !style.properties()) {
    return;
  }
  ExternalUseStyleScope scope(child, root, hostRegistry, style, instance.resolvedFill,
                              instance.resolvedStroke, externalUseStyleWork_, warningSink_,
                              verbose_, [&] { return hostFontOverlay(hostRegistry, child); });
  if (!scope.installed()) {
    return;
  }
  textFrameCache_->roots.erase(&child);
  textFrameCache_->shadowStyles.erase(&child);
  setSubDocumentContextPaint(subDocument, instance.resolvedFill, instance.resolvedStroke);
  const Transform2d surfaceFromHost =
      instance.worldFromEntityTransform * surfaceFromCanvasTransform_;
  const ScopedFlag withoutCanvas(drawingWithoutCanvas_);
  if (!fragment.empty()) {
    const ExternalUseInstanceScope instanceScope(child, root,
                                                 EntityHandle(hostRegistry, hostEntity));
    components::ExternalUseStyleRetention::PrepareInstance(child);
    drawExternalUseInstance(subDocument, fragment, surfaceFromHost, hostRegistry, hostEntity);
  } else {
    components::ExternalUseStyleRetention::PrepareInstance(child);
    const Vector2i size = subDocument.canvasSize();
    drawAdmittedSubDocument(subDocument, Box2d::WithSize(Vector2d(size.x, size.y)),
                            PreserveAspectRatio::Default(), surfaceFromHost, hostRegistry,
                            hostEntity);
  }
  textFrameCache_->roots.erase(&child);
  textFrameCache_->shadowStyles.erase(&child);
}

void RendererDriver::drawSubDocument(SVGDocument& subDocument, const Box2d& viewportBounds,
                                     const PreserveAspectRatio& aspectRatio,
                                     const Transform2d& parentAbsoluteTransform,
                                     Registry& hostRegistry, Entity hostEntity) {
  const auto childAccess = subDocument.writeAccess();
  const auto child = subDocument.handle();
  if (!beginSubDocumentFontTraversal(child, hostRegistry, hostEntity)) {
    return;
  }
  const ActiveFontSubDocument active(*activeFontSubDocuments_, child.get());
  const components::StyleResourceBudget::ActiveRegistryScope activeRegistry(*externalUseStyleWork_,
                                                                            child->registry());
  const ScopedFlag withCanvas(drawingWithoutCanvas_, false);
  SetSubDocumentMedia(subDocument, hostRegistry, viewportBounds.size());
  drawAdmittedSubDocument(subDocument, viewportBounds, aspectRatio, parentAbsoluteTransform,
                          hostRegistry, hostEntity);
}

namespace {

int ClampViewportDimension(double dimension) {
  if (!std::isfinite(dimension) || dimension <= 1.0) {
    return 1;
  }
  constexpr double kMaxInt = static_cast<double>(std::numeric_limits<int>::max());
  if (dimension >= kMaxInt) {
    return std::numeric_limits<int>::max();
  }
  return static_cast<int>(std::lround(dimension));
}

/// Sets an embedded SVG sub-document's viewport (`canvasSize`) to the referencing `<image>`
/// element's concrete bounds when the sub-document has neither a `viewBox` nor an intrinsic
/// aspect ratio from definite root `width` and `height` (SVG 2 sections 7.8 and 12.3).
/// Leaves `canvasSize` in place across draws so equal-sized occurrences reuse the prepared
/// render tree and font-resource graph while distinct `<image>` sizes re-prepare on demand.
void EnsureSubDocumentOccurrenceViewport(SVGDocument& subDocument, const Box2d& viewportBounds) {
  Registry& subRegistry = subDocument.registry();
  const auto& ctx = subRegistry.ctx().get<components::SVGDocumentContext>();
  if (!subRegistry.valid(ctx.rootEntity)) {
    return;
  }
  if (components::PresentedViewBox(subRegistry, ctx.rootEntity).has_value()) {
    return;
  }
  const std::optional<float> intrinsicRatio = components::LayoutSystem().intrinsicAspectRatio(
      EntityHandle(subRegistry, ctx.rootEntity), /*allowMutation=*/false);
  if (intrinsicRatio.has_value() && std::isfinite(*intrinsicRatio) && *intrinsicRatio > 0.0f) {
    return;
  }
  const Vector2i occurrenceViewport(ClampViewportDimension(viewportBounds.width()),
                                    ClampViewportDimension(viewportBounds.height()));
  if (ctx.canvasSize != occurrenceViewport) {
    const auto before = ctx.mutationRevision();
    const auto content = FilterImageContentRevision(subRegistry, before);
    subDocument.setCanvasSize(occurrenceViewport.x, occurrenceViewport.y);
    const auto after = ctx.mutationRevision();
    if (after == before + 1) {
      subRegistry.ctx().insert_or_assign(FilterImageOccurrenceViewport{content, after});
    }
    subRegistry.clear<components::ComputedViewBoxComponent>();
    subRegistry.clear<components::ComputedSizedElementComponent>();
  }
}

}  // namespace

std::optional<Box2d> RendererDriver::ImagePaintedRect(
    Registry& registry, Entity entity, const components::RenderingInstanceComponent& instance) {
  const EntityHandle data = instance.dataHandle(registry);
  const auto* sizedElement = ResolveInstanceSizedElement(registry, entity, instance);
  if (sizedElement == nullptr || sizedElement->bounds.isEmpty()) {
    return std::nullopt;
  }
  const Box2d& viewport = sizedElement->bounds;

  Vector2i imageSize;
  if (const auto* svgImage = data.try_get<components::LoadedSVGImageComponent>()) {
    if (!svgImage->subDocument) {
      return std::nullopt;
    }
    SVGDocument subDocument = SVGDocument::CreateFromHandle(svgImage->subDocument);
    const auto access = subDocument.writeAccess();
    SetSubDocumentMedia(subDocument, registry, viewport.size());
    EnsureSubDocumentOccurrenceViewport(subDocument, viewport);
    imageSize = subDocument.canvasSize();
  } else if (const auto* image = data.try_get<components::LoadedImageComponent>();
             image != nullptr && image->image.has_value()) {
    imageSize = Vector2i(image->image->width, image->image->height);
  }
  if (imageSize.x <= 0 || imageSize.y <= 0) {
    return std::nullopt;
  }

  const Box2d imageRect = Box2d::WithSize(Vector2d(imageSize.x, imageSize.y));
  const Box2d placed = ElementPreserveAspectRatio(data)
                           .elementContentFromViewBoxTransform(viewport, imageRect)
                           .transformBox(imageRect);
  const Vector2d topLeft(std::max(placed.topLeft.x, viewport.topLeft.x),
                         std::max(placed.topLeft.y, viewport.topLeft.y));
  const Vector2d bottomRight(std::min(placed.bottomRight.x, viewport.bottomRight.x),
                             std::min(placed.bottomRight.y, viewport.bottomRight.y));
  if (!(topLeft.x < bottomRight.x && topLeft.y < bottomRight.y)) {
    return std::nullopt;
  }
  return Box2d(topLeft, bottomRight);
}

void RendererDriver::drawAdmittedSubDocument(SVGDocument& subDocument, const Box2d& viewportBounds,
                                             const PreserveAspectRatio& aspectRatio,
                                             const Transform2d& parentAbsoluteTransform,
                                             Registry& hostRegistry, Entity hostEntity) {
  if (!std::isfinite(viewportBounds.width()) || !std::isfinite(viewportBounds.height()) ||
      viewportBounds.width() <= 0.0 || viewportBounds.height() <= 0.0) {
    return;
  }
  EnsureSubDocumentOccurrenceViewport(subDocument, viewportBounds);
  // Prepare the sub-document's render tree (styles, layout, resources).
  prepareSubDocument(subDocument);
  components::ScopedFontResourceRender fontRenderScope(
      subDocument.registry(),
      subDocument.registry().ctx().get<components::SVGDocumentContext>().rootEntity);

  // Determine the sub-document's intrinsic size for preserveAspectRatio mapping.
  const Vector2i subDocSize = subDocument.canvasSize();
  const Box2d subDocRect = Box2d::WithSize(Vector2d(subDocSize.x, subDocSize.y));

  // Clip to the <image> element's bounds.
  ResolvedClip imageClip;
  imageClip.clipRect = viewportBounds;
  renderer_.pushClip(imageClip);

  // Each sub-document instance's worldFromEntityTransform already maps entity coordinates to the
  // sub-document canvas, so composing hostEntityFromSubCanvas with parentAbsoluteTransform maps
  // the sub-document canvas (including its root background) to the render surface.
  const Transform2d hostEntityFromSubCanvas =
      aspectRatio.elementContentFromViewBoxTransform(viewportBounds, subDocRect);
  const Transform2d surfaceFromSubCanvas = hostEntityFromSubCanvas * parentAbsoluteTransform;

  // Save and override surfaceFromCanvasTransform for sub-document rendering.
  const Transform2d savedSurfaceFromCanvas = surfaceFromCanvasTransform_;
  surfaceFromCanvasTransform_ = surfaceFromSubCanvas;

  // Traverse the sub-document's render tree, emitting draw calls to the same renderer.
  traverseSubDocument(subDocument.registry());
  fontRenderScope.finish();
  recordChildFontDependencies(
      subDocument, subDocument.registry().ctx().get<components::SVGDocumentContext>().rootEntity,
      hostRegistry, hostEntity);

  surfaceFromCanvasTransform_ = savedSurfaceFromCanvas;

  renderer_.popClip();
}

void RendererDriver::drawExternalUseInstance(SVGDocument& subDocument, std::string_view fragmentId,
                                             const Transform2d& parentAbsoluteTransform,
                                             Registry& hostRegistry, Entity hostEntity) {
  hostRegistry.get_or_emplace<components::FontPaintDependenciesComponent>(hostEntity).prepared =
      true;
  // Prepare the sub-document's render tree.
  prepareSubDocument(subDocument);
  components::ScopedFontResourceRender fontRenderScope(subDocument.registry());

  // Find the referenced element by ID.
  const Entity targetEntity =
      components::FindAttachedEntityByFragment(subDocument.registry(), RcString(fragmentId));
  if (targetEntity == entt::null) {
    fontRenderScope.finish();
    recordChildFontDependencies(subDocument, entt::null, hostRegistry, hostEntity);
    if (verbose_) {
      std::cerr << "[drawExternalUseInstance] Fragment '" << fragmentId << "' not found\n";
    }
    return;
  }

  // Find the target's RenderingInstanceComponent in the sub-document's render tree.
  const auto* targetInstance =
      subDocument.registry().try_get<components::RenderingInstanceComponent>(targetEntity);
  if (targetInstance == nullptr) {
    fontRenderScope.finish();
    recordChildFontDependencies(subDocument, entt::null, hostRegistry, hostEntity);
    if (verbose_) {
      std::cerr << "[drawExternalUseInstance] No RenderingInstanceComponent for fragment '"
                << fragmentId << "'\n";
    }
    return;
  }

  if (HasCompleteFragmentRange(subDocument.registry(), targetEntity, *targetInstance)) {
    fontRenderScope.setCoverageRoot(targetEntity);
  }

  // Layout places the instance relative to the <use> element, so its transforms map directly into
  // the use's space.
  const Transform2d savedSurfaceFromCanvas = surfaceFromCanvasTransform_;
  surfaceFromCanvasTransform_ = parentAbsoluteTransform;

  // The render tree holds only the instance, so a full traversal applies every layer and viewport
  // clip a same-document instance gets. The target's viewport clip is in the <use> element's space.
  renderer_.setTransform(parentAbsoluteTransform);
  const ScopedFlag subDocumentScope(drawingWithoutCanvas_);
  traverseSubDocument(subDocument.registry());
  fontRenderScope.finish();
  recordChildFontDependencies(subDocument, targetEntity, hostRegistry, hostEntity);

  surfaceFromCanvasTransform_ = savedSurfaceFromCanvas;
}

std::optional<Box2d> RendererDriver::objectBoundingBox(Registry& registry, Entity entity) {
  if (const auto cached = objectBoundsCache_[&registry].find(entity);
      cached != objectBoundsCache_[&registry].end()) {
    return cached->second;
  }
  const auto& instance = registry.get<components::RenderingInstanceComponent>(entity);
  std::optional<Box2d> bounds =
      RenderingObjectBoundingBox(registry, instance.styleHandle(registry));
  const Transform2d entityFromWorld = instance.worldFromEntityTransform.inverse();
  for (const auto& [drawOrder, use] : externalUsesInSubtree(registry, instance)) {
    const auto& useInstance = registry.get<components::RenderingInstanceComponent>(use);
    const std::optional<Box2d> content = components::BoundGeometryPieces(
        externalUseGeometry(registry, use), useInstance.worldFromEntityTransform * entityFromWorld);
    if (content) {
      bounds = bounds ? Box2d::Union(*bounds, *content) : *content;
    }
  }
  objectBoundsCache_[&registry][entity] = bounds;
  return bounds;
}

void RendererDriver::collectObjectGeometry(Registry& registry, Entity entity,
                                           const Transform2d& spaceFromEntity,
                                           std::vector<components::BoundsGeometryPiece>& pieces) {
  const auto& instance = registry.get<components::RenderingInstanceComponent>(entity);
  CollectRenderingObjectGeometry(registry, instance.styleHandle(registry), spaceFromEntity,
                                 geometryCollector(pieces));
  const Transform2d entityFromWorld = instance.worldFromEntityTransform.inverse();
  for (const auto& [drawOrder, use] : externalUsesInSubtree(registry, instance)) {
    const auto& useInstance = registry.get<components::RenderingInstanceComponent>(use);
    const Transform2d spaceFromUse =
        useInstance.worldFromEntityTransform * entityFromWorld * spaceFromEntity;
    for (const components::BoundsGeometryPiece& piece : externalUseGeometry(registry, use)) {
      pieces.push_back(components::BoundsGeometryPiece{
          .spaceFromPiece = piece.spaceFromPiece * spaceFromUse, .geometry = piece.geometry});
    }
  }
}

Box2d RendererDriver::maskObjectBounds(Registry& registry,
                                       const components::RenderingInstanceComponent& instance,
                                       const components::MaskComponent& mask) {
  const EntityHandle styleHandle = instance.styleHandle(registry);
  const bool needsBounds = mask.maskUnits == MaskUnits::ObjectBoundingBox ||
                           mask.maskContentUnits == MaskContentUnits::ObjectBoundingBox;
  return (needsBounds ? objectBoundingBox(registry, styleHandle.entity())
                      : RenderingObjectBoundingBox(registry, styleHandle))
      .value_or(Box2d());
}

std::span<const std::pair<int, Entity>> RendererDriver::externalUsesInSubtree(
    Registry& registry, const components::RenderingInstanceComponent& instance) {
  const std::vector<std::pair<int, Entity>>& uses = externalUseInstances(registry);
  const auto first =
      std::lower_bound(uses.begin(), uses.end(), std::pair(instance.drawOrder, Entity()));
  const int lastDrawOrder = SubtreeLastDrawOrder(registry, instance);
  const auto last = std::partition_point(
      first, uses.end(), [lastDrawOrder](const auto& use) { return use.first <= lastDrawOrder; });
  return std::span<const std::pair<int, Entity>>(first, last);
}

const std::vector<std::pair<int, Entity>>& RendererDriver::externalUseInstances(
    Registry& registry) {
  const auto [entry, inserted] = externalUseInstances_.try_emplace(&registry);
  const auto externalUses = std::as_const(registry).view<const components::ExternalUseComponent>();
  if (!inserted || externalUses.begin() == externalUses.end()) {
    return entry->second;
  }
  // Offscreen feImage shadows number their own draw orders and are not drawn in the main tree.
  const std::vector<Entity> feImageShadowEntities = CollectOffscreenFeImageShadowEntities(registry);
  for (auto view = std::as_const(registry).view<const components::RenderingInstanceComponent>();
       const Entity entity : view) {
    const auto& instance = view.get<const components::RenderingInstanceComponent>(entity);
    if (instance.dataHandle(registry).all_of<components::ExternalUseComponent>() &&
        !std::binary_search(feImageShadowEntities.begin(), feImageShadowEntities.end(), entity)) {
      entry->second.emplace_back(instance.drawOrder, entity);
    }
  }
  std::sort(entry->second.begin(), entry->second.end());
  return entry->second;
}

void RendererDriver::forgetEffectBounds(const Registry& registry) {
  objectBoundsCache_.erase(&registry);
  externalUseGeometryCache_.erase(&registry);
  externalUseInstances_.erase(&registry);
}

void RendererDriver::forgetAllEffectBounds() {
  objectBoundsCache_.clear();
  externalUseGeometryCache_.clear();
  externalUseGeometryPaths_.clear();
  externalUseInstances_.clear();
}

void RendererDriver::resetFrameEffectState() {
  clearPreparedFilters();
  forgetAllEffectBounds();
  pushedFilterLayers_ = 0;
}

void RendererDriver::applyExternalUseClipBounds(
    ResolvedClip& clip, Registry& registry,
    const components::RenderingInstanceComponent& instance) {
  const auto externalUses = std::as_const(registry).view<const components::ExternalUseComponent>();
  if (!instance.clipPath || instance.clipPath->units != ClipPathUnits::ObjectBoundingBox ||
      externalUses.begin() == externalUses.end()) {
    return;
  }
  if (const auto bounds = objectBoundingBox(registry, instance.styleHandle(registry).entity())) {
    const auto* clipPaths =
        instance.styleHandle(registry).try_get<components::ComputedClipPathsComponent>();
    if (!clipPaths) {
      return;
    }
    const OuterClipTransforms outerTransforms =
        ResolveOuterClipTransforms(*clipPaths, instance.clipPath, bounds);
    if (!outerTransforms.foldOuterClipTransform) {
      clip.clipPathUnitsTransform =
          outerTransforms.userFromObjectBox * outerTransforms.userFromClipPath;
      return;
    }
    clip.clipPathUnitsTransform = Transform2d();
    std::size_t index = 0;
    clipPaths->forEachClipPath([&](const components::ComputedClipPathsComponent::ClipPath& path) {
      if (index < clip.clipPaths.size()) {
        clip.clipPaths[index].parentFromEntity = FoldOuterClipShapeTransform(path, outerTransforms);
      }
      ++index;
    });
  }
}

components::BoundsGeometryCollector RendererDriver::geometryCollector(
    std::vector<components::BoundsGeometryPiece>& pieces) {
  return components::BoundsGeometryCollector{
      .pieces = pieces, .paths = externalUseGeometryPaths_, .budget = *externalUseStyleWork_};
}

const std::vector<components::BoundsGeometryPiece>& RendererDriver::externalUseGeometry(
    Registry& hostRegistry, Entity hostEntity) {
  if (const auto cached = externalUseGeometryCache_[&hostRegistry].find(hostEntity);
      cached != externalUseGeometryCache_[&hostRegistry].end()) {
    return cached->second;
  }
  std::vector<components::BoundsGeometryPiece> geometry =
      measureExternalUseGeometry(hostRegistry, hostEntity);
  // Measuring can add entries for other registries, so look this one up again.
  return externalUseGeometryCache_[&hostRegistry][hostEntity] = std::move(geometry);
}

std::vector<components::BoundsGeometryPiece> RendererDriver::measureExternalUseGeometry(
    Registry& hostRegistry, Entity hostEntity) {
  const auto& instance = hostRegistry.get<components::RenderingInstanceComponent>(hostEntity);
  const auto* externalUse =
      instance.dataHandle(hostRegistry).try_get<components::ExternalUseComponent>();
  if (externalUse == nullptr || !externalUse->subDocument || externalUse->fragment.empty()) {
    return {};
  }
  const auto& style = instance.styleHandle(hostRegistry).get<components::ComputedStyleComponent>();
  SVGDocument subDocument = SVGDocument::CreateFromHandle(externalUse->subDocument);
  const auto access = subDocument.writeAccess();
  Registry& child = subDocument.registry();
  if (!beginSubDocumentFontTraversal(subDocument.handle(), hostRegistry, hostEntity)) {
    return {};
  }
  const ActiveFontSubDocument active(*activeFontSubDocuments_, subDocument.handle().get());
  const components::StyleResourceBudget::ActiveRegistryScope activeRegistry(*externalUseStyleWork_,
                                                                            child);
  SetSubDocumentMedia(subDocument, hostRegistry,
                      components::DocumentMediaEnvironment(hostRegistry).viewportSize);
  const Entity root = components::FindAttachedEntityByFragment(child, externalUse->fragment);
  if (root == entt::null || !style.properties()) {
    return {};
  }
  // Lay the fragment out with the occurrence's styles, exactly as drawing it does. Measuring is
  // charged to its own frame allowance rather than the external instance work drawing charges;
  // style matching for both still shares the frame's rule budget. Measuring recurses into the
  // occurrence's own external uses and forgets those results afterwards, so the allowance is what
  // bounds a family of documents that each use the next several times.
  ExternalUseStyleScope scope(
      child, root, hostRegistry, style, instance.resolvedFill, instance.resolvedStroke,
      externalUseStyleWork_, warningSink_, verbose_,
      [&] { return hostFontOverlay(hostRegistry, child); }, ExternalWorkCharge::Measure);
  if (!scope.installed()) {
    return {};
  }
  const ExternalUseInstanceScope instanceScope(child, root, EntityHandle(hostRegistry, hostEntity));
  // The render tree may hold another occurrence's instance, as drawing finds it.
  components::ExternalUseStyleRetention::PrepareInstance(child);
  prepareSubDocument(subDocument);
  // The instance is laid out relative to the <use> element, so its world space is the use's. Its
  // own external uses are measured in this layout too, then forgotten with it.
  forgetEffectBounds(child);
  const EntityHandle target(child, root);
  std::vector<components::BoundsGeometryPiece> geometry;
  if (const auto* rootInstance = child.try_get<components::RenderingInstanceComponent>(root)) {
    // Includes the viewBox transform of a document root, which the layout helper leaves out.
    const Transform2d useFromRoot = rootInstance->worldFromEntityTransform;
    collectObjectGeometry(child, root, useFromRoot, geometry);
  } else {
    // The layout helper's result maps the root into the use's space.
    const Transform2d useFromRoot = components::LayoutSystem().getEntityFromWorldTransform(target);
    (void)components::ShapeSystem().collectShapeGeometry(target, useFromRoot,
                                                         geometryCollector(geometry));
  }
  forgetEffectBounds(child);
  return geometry;
}

void RendererDriver::traverseSubDocument(Registry& registry) {
  // Snapshot before preparing filters: feImage preparation can reorder instance storage.
  const std::vector<Entity> entities = CollectMainEntities(registry);
  // Bounds measured in this registry belong to the layout of another occurrence.
  forgetEffectBounds(registry);
  std::shared_ptr<void> hostFilters = suspendFilters();
  std::vector<DeferredPop> hostSubtreeMarkers = std::exchange(subtreeMarkers_, {});
  // A filter layer the host has open can pull off-surface sub-document content into view, so the
  // sub-document must not cull against the surface while one is open.
  const bool hostInsideFilterLayer =
      std::exchange(insideEnclosingFilterLayer_, pushedFilterLayers_ != 0);
  prepareFilterGraphs(registry, entities);
  RenderingInstanceView view(registry, entities);
  traverse(view, registry);
  // A subtree whose last entity was never visited would leave its layers open; close them here so
  // the host's layer stack stays balanced.
  while (!subtreeMarkers_.empty()) {
    popEndedSubtrees(subtreeMarkers_, subtreeMarkers_.back().lastEntity);
  }
  forgetEffectBounds(registry);
  insideEnclosingFilterLayer_ = hostInsideFilterLayer;
  subtreeMarkers_ = std::move(hostSubtreeMarkers);
  hostFilters.reset();
}

void RendererDriver::setSubDocumentContextPaint(
    SVGDocument& subDocument, const components::ResolvedPaintServer& contextFill,
    const components::ResolvedPaintServer& contextStroke) {
  components::InvalidateFontResourcePreparation(subDocument.registry());
  if (!subDocument.registry().ctx().contains<components::RenderingContext>()) {
    subDocument.registry().ctx().emplace<components::RenderingContext>(subDocument.registry());
  }
  auto& renderCtx = subDocument.registry().ctx().get<components::RenderingContext>();
  renderCtx.setInitialContextPaint(contextFill, contextStroke);
}

}  // namespace donner::svg
