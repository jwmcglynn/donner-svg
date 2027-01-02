#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <iostream>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

#include "donner/base/Length.h"
#include "donner/base/MathUtils.h"
#include "donner/base/ParseDiagnostic.h"
#include "donner/base/RelativeLengthMetrics.h"
#include "donner/base/Utils.h"
#include "donner/base/xml/components/TreeComponent.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/components/AttachedIdLookup.h"
#include "donner/svg/components/AttributePayload.h"
#include "donner/svg/components/ComputedClipPathsComponent.h"
#include "donner/svg/components/DocumentMedia.h"
#include "donner/svg/components/DocumentResourceFamilyBudget.h"
#include "donner/svg/components/ElementTypeComponent.h"
#include "donner/svg/components/FontPaintDependenciesComponent.h"
#include "donner/svg/components/FontResourceGraph.h"
#include "donner/svg/components/RenderingInstanceComponent.h"
#include "donner/svg/components/SVGDocumentContext.h"
#include "donner/svg/components/animation/AnimationResourceBudget.h"
#include "donner/svg/components/animation/AnimationValueSampler.h"
#include "donner/svg/components/filter/ComputedFilterResourceBudget.h"
#include "donner/svg/components/filter/FilterComponent.h"
#include "donner/svg/components/layout/LayoutSystem.h"
#include "donner/svg/components/resources/ResourceManagerContext.h"
#include "donner/svg/components/shadow/ComputedShadowTreeComponent.h"
#include "donner/svg/components/shadow/ShadowBranch.h"
#include "donner/svg/components/shadow/ShadowEntityComponent.h"
#include "donner/svg/components/shadow/ShadowTreeComponent.h"
#include "donner/svg/components/shape/ComputedPathComponent.h"
#include "donner/svg/components/shape/ShapeSystem.h"
#include "donner/svg/components/style/ComputedStyleComponent.h"
#include "donner/svg/components/style/ExternalUseStyleContext.h"
#include "donner/svg/components/style/StyleSystem.h"
#include "donner/svg/graph/Reference.h"
#include "donner/svg/properties/PaintServer.h"
#include "donner/svg/renderer/FilterRegionContext.h"
#include "donner/svg/renderer/PaintLoss.h"
#include "donner/svg/renderer/RendererDriver.h"
#include "donner/svg/renderer/RendererDriverInternal.h"
#include "donner/svg/renderer/RendererUtils.h"
#include "donner/svg/renderer/RenderingContext.h"
#include "donner/svg/renderer/common/RenderingInstanceView.h"

namespace donner::svg {

using renderer_detail::CapturePaintFontDependencies;
using renderer_detail::CollectRenderingSlice;
using renderer_detail::ContentLastDrawOrder;
using renderer_detail::FilterImageContentRevision;
using renderer_detail::ForEachDrawnContent;
using renderer_detail::RendererFilterImageCacheKey;
using renderer_detail::RendererFilterImageDocumentRevision;
using renderer_detail::RendererFilterPreparedImage;
using renderer_detail::RenderingObjectBoundingBox;
using renderer_detail::ReportRenderWarning;
using renderer_detail::ResolvedCurrentColor;
using renderer_detail::SubtreeLastDrawOrder;
using renderer_detail::VectorContains;
using renderer_detail::VectorEraseValue;
using renderer_detail::VectorInsertUnique;

namespace {

/// Maximum nesting depth for chained `<feImage>` fragment references
/// (filter1->rect3->filter2->rect4->...). The visited-set guard already stops a true
/// *cycle*, but an arbitrarily long *acyclic* chain would otherwise recurse once
/// per link - each level standing up a GPU offscreen instance - and can exhaust
/// the native stack (issue #552, segfault on macOS/Metal). Past this depth the
/// over-deep fragment is rendered as empty/transparent instead of recursing
/// further. Real documents nest at most a couple of levels (resvg's
/// `chained-feImage` is depth 2); 32 is far above any legitimate use while still
/// safely bounding stack growth.
inline constexpr int kMaxFeImageFragmentDepth = 32;

bool IsNonDrawingContainer(const EntityHandle& dataHandle) {
  const auto* type = dataHandle.try_get<components::ElementTypeComponent>();
  if (type == nullptr) {
    return false;
  }

  // INVARIANT: A mask/clipPath or <use> root contributes through its shadow children, not a direct
  // path on the root instance. Walking those children gives a conservative bound (including extra
  // mask geometry is safe because a mask can only remove source coverage).
  switch (type->type()) {
    case ElementType::A:
    case ElementType::ClipPath:
    case ElementType::Defs:
    case ElementType::G:
    case ElementType::Mask:
    case ElementType::SVG:
    case ElementType::Switch:
    case ElementType::Symbol:
    case ElementType::Use: return true;
    default: return false;
  }
}

/// Convert a Lengthd to pixel value, resolving relative units (em, ex, rem, etc.) via font
/// metrics.
double lengthToPixels(const Lengthd& length, const Box2d& viewBox, const FontMetrics& fontMetrics) {
  return length.toPixels(viewBox, fontMetrics);
}

/// Closed draw-order ranges, for finding the shared content that a visible element draws.
class DrawOrderRanges {
public:
  /// Add the range of rendered instances in @p content, if both its ends are rendered.
  void add(Registry& registry, const components::SubtreeInfo& content) {
    const auto* first =
        registry.try_get<components::RenderingInstanceComponent>(content.firstRenderedEntity);
    const auto* last =
        registry.try_get<components::RenderingInstanceComponent>(content.lastRenderedEntity);
    if (first != nullptr && last != nullptr) {
      ranges_.emplace_back(first->drawOrder, std::max(first->drawOrder, last->drawOrder));
    }
  }

  /// Sort and merge the ranges; required before \ref contains and comparison.
  void normalize() {
    std::sort(ranges_.begin(), ranges_.end());
    std::vector<std::pair<int, int>> merged;
    for (const auto& range : ranges_) {
      if (!merged.empty() && range.first <= merged.back().second) {
        merged.back().second = std::max(merged.back().second, range.second);
      } else {
        merged.push_back(range);
      }
    }
    ranges_ = std::move(merged);
  }

  /// Whether @p drawOrder lies in a range. The ranges must be normalized.
  [[nodiscard]] bool contains(int drawOrder) const {
    const auto it = std::upper_bound(
        ranges_.begin(), ranges_.end(), drawOrder,
        [](int order, const std::pair<int, int>& range) { return order < range.first; });
    return it != ranges_.begin() && drawOrder <= std::prev(it)->second;
  }

  bool operator==(const DrawOrderRanges&) const = default;

private:
  std::vector<std::pair<int, int>> ranges_;
};

/// Whether @p instance paints nothing itself and contributes nothing through its subtree or its
/// content: a zero `opacity` hides it and everything drawn for it, and a hidden leaf draws neither
/// its geometry nor the markers, mask or pattern content drawn for it.
///
/// A hidden leaf's filter therefore never runs, even a filter that would paint with no source
/// (`feFlood`), as browsers do. A visible descendant of a hidden group is not a leaf of that group
/// and keeps its filter. `visibility` hides graphics, not a container's own filter output, so an
/// empty hidden container such as `<g>` with a filter keeps it; without a filter it draws nothing,
/// and neither does the mask content drawn for it.
bool IsInvisibleInstance(Registry& registry,
                         const components::RenderingInstanceComponent& instance) {
  const bool filteredContainer =
      instance.resolvedFilter.has_value() && IsNonDrawingContainer(instance.dataHandle(registry));
  if (!instance.visible && SubtreeLastDrawOrder(registry, instance) == instance.drawOrder &&
      !filteredContainer) {
    return true;
  }
  const EntityHandle styleHandle = instance.styleHandle(registry);
  const auto& style = styleHandle.get<components::ComputedStyleComponent>();
  return style.properties() && style.properties()->opacity.get().value() <= 0.0;
}

/// Filtered instances that reach the frame in one pass over @p entities, and the shared content
/// those reaching instances draw.
struct VisibilityPass {
  std::vector<Entity> filtered;  ///< Filtered instances that reach the frame, in draw order.
  DrawOrderRanges reached;       ///< Shared content drawn by instances that reach the frame.
};

/// Whether @p instance, at a draw order inside a hidden element's range, still reaches the frame:
/// only when a visible element also draws it as shared content and it is not invisible itself.
bool ReachesFrameFromHiddenRange(Registry& registry,
                                 const components::RenderingInstanceComponent& instance,
                                 const DrawOrderRanges& shownContent) {
  return shownContent.contains(instance.drawOrder) && !IsInvisibleInstance(registry, instance);
}

/// One pass of \ref VisibleFilteredEntities, keeping content in @p shownContent even when it was
/// instantiated under a hidden element.
VisibilityPass ScanVisibleInstances(Registry& registry, std::span<const Entity> entities,
                                    const DrawOrderRanges& shownContent) {
  VisibilityPass pass;
  std::optional<int> hiddenThroughDrawOrder;
  for (const Entity entity : entities) {
    const auto* instance = registry.try_get<components::RenderingInstanceComponent>(entity);
    if (instance == nullptr) {
      continue;
    }
    if (hiddenThroughDrawOrder && instance->drawOrder <= *hiddenThroughDrawOrder) {
      // INVARIANT: Content drawn for hidden content is hidden too, and can end after the hidden
      // subtree, unless a visible element also draws it.
      hiddenThroughDrawOrder =
          std::max(*hiddenThroughDrawOrder, ContentLastDrawOrder(registry, *instance));
      if (!ReachesFrameFromHiddenRange(registry, *instance, shownContent)) {
        continue;
      }
    } else {
      hiddenThroughDrawOrder.reset();
      if (IsInvisibleInstance(registry, *instance)) {
        hiddenThroughDrawOrder = ContentLastDrawOrder(registry, *instance);
        continue;
      }
    }
    ForEachDrawnContent(*instance, [&](const components::SubtreeInfo& content) {
      pass.reached.add(registry, content);
    });
    if (instance->resolvedFilter.has_value()) {
      pass.filtered.push_back(entity);
    }
  }
  pass.reached.normalize();
  return pass;
}

/// The filtered instances among @p entities, in draw order, whose output can reach the frame.
///
/// Rendered but invisible content (anything drawn for a zero-opacity element, or for a hidden
/// leaf) is left out, so its filters neither run nor spend the frame's filter budget; an
/// unprepared filter hides its element, which was invisible anyway. A `<use>` copy is a separate
/// instance under its referencing element and stays in. Marker, mask and pattern content is shared
/// by every element that draws it, so content that a visible element draws stays in even when it
/// was instantiated under a hidden one; within it, only instances that are themselves invisible
/// are left out.
std::vector<Entity> VisibleFilteredEntities(Registry& registry, std::span<const Entity> entities) {
  const bool anyFilter = std::any_of(entities.begin(), entities.end(), [&](Entity entity) {
    const auto* instance = registry.try_get<components::RenderingInstanceComponent>(entity);
    return instance != nullptr && instance->resolvedFilter.has_value();
  });
  if (!anyFilter) {
    return {};
  }
  // INVARIANT: Shared content that a visible element draws can make more content visible, including
  // content it draws in turn, so repeat until the shared content drawn by visible elements stops
  // growing. The hidden ranges are the same on every pass and the shown set only grows, so this
  // ends.
  DrawOrderRanges shownContent;
  while (true) {
    VisibilityPass pass = ScanVisibleInstances(registry, entities, shownContent);
    if (pass.reached == shownContent) {
      return std::move(pass.filtered);
    }
    shownContent = std::move(pass.reached);
  }
}

void SamplePreparedImageDimension(components::FilterNode& node, std::size_t index,
                                  std::optional<Lengthd>& dimension,
                                  const components::AnimationValueContext& context,
                                  double defaultSize, components::AnimationResourceBudget& budget) {
  const auto recipe = std::exchange(node.animatedRegion[index], nullptr);
  if (!recipe || !budget.reserveContextualWork(recipe->evaluationWork)) {
    return;
  }
  if (const auto sampled = components::SampleContextualLengthRecipe(
          *recipe, dimension.value_or(Lengthd(defaultSize, Lengthd::Unit::Px)), context)) {
    dimension = *sampled;
  }
}

void SamplePreparedImageDimensions(const components::FilterGraph& graph,
                                   components::FilterNode& node, Registry& registry) {
  const Box2d region = graph.filterRegion.value_or(Box2d::FromXYWH(0, 0, 1, 1));
  const bool objectBounds = graph.primitiveUnits == PrimitiveUnits::ObjectBoundingBox &&
                            graph.elementBoundingBox.has_value();
  components::AnimationValueContext context;
  context.viewBox =
      objectBounds ? *graph.elementBoundingBox : graph.primitiveViewport.value_or(region);
  context.mappedLengths = true;
  auto& budget = registry.ctx().emplace<components::AnimationResourceBudget>();
  context.extent = Lengthd::Extent::X;
  context.unitlessScale = objectBounds ? context.viewBox.width() : 1;
  SamplePreparedImageDimension(node, 2, node.width, context, region.width(), budget);
  context.extent = Lengthd::Extent::Y;
  context.unitlessScale = objectBounds ? context.viewBox.height() : 1;
  SamplePreparedImageDimension(node, 3, node.height, context, region.height(), budget);
}

/// Resolve one feImage primitive subregion length in user space; an absent length uses the
/// default subregion's extent.
double resolveFeImageSubregionLength(const std::optional<Lengthd>& length, Lengthd::Extent extent,
                                     const Box2d& defaultSubregion, const Box2d& referenceBox,
                                     bool isObjectBoundingBox, const FontMetrics& fontMetrics) {
  const bool isX = extent == Lengthd::Extent::X;
  if (!length.has_value()) {
    return isX ? defaultSubregion.width() : defaultSubregion.height();
  }

  const double refSize = isX ? referenceBox.width() : referenceBox.height();
  if (isObjectBoundingBox && length->unit == Lengthd::Unit::None) {
    return length->value * refSize;
  }
  if (length->unit == Lengthd::Unit::Percent) {
    return refSize * length->value / 100.0;
  }
  return length->toPixels(referenceBox, fontMetrics, extent);
}

/// Resolve an feImage primitive subregion's size in user space.
std::optional<Vector2d> resolveFeImageSubregionSize(const components::FilterGraph& filterGraph,
                                                    const components::FilterNode& node) {
  const Box2d defaultSubregion =
      filterGraph.filterRegion.value_or(Box2d::FromXYWH(0.0, 0.0, 1.0, 1.0));
  const bool isOBB = filterGraph.primitiveUnits == PrimitiveUnits::ObjectBoundingBox &&
                     filterGraph.elementBoundingBox.has_value();
  const Box2d referenceBox = isOBB ? *filterGraph.elementBoundingBox
                                   : filterGraph.primitiveViewport.value_or(defaultSubregion);

  const double widthUser = resolveFeImageSubregionLength(
      node.width, Lengthd::Extent::X, defaultSubregion, referenceBox, isOBB, node.fontMetrics);
  const double heightUser = resolveFeImageSubregionLength(
      node.height, Lengthd::Extent::Y, defaultSubregion, referenceBox, isOBB, node.fontMetrics);
  if (!std::isfinite(widthUser) || !std::isfinite(heightUser) || widthUser <= 0.0 ||
      heightUser <= 0.0) {
    return std::nullopt;
  }
  return Vector2d(widthUser, heightUser);
}

/// Computes a uniform scale factor (<= 1.0) so \p desiredSize fits within
/// \ref components::kMaximumFilterSurfaceDimension and \p maxPixels.
double ComputeFilterImageBudgetScale(Vector2d desiredSize, std::uint64_t maxPixels) {
  const double maxDim = static_cast<double>(components::kMaximumFilterSurfaceDimension);
  double scale = std::min({1.0, maxDim / desiredSize.x, maxDim / desiredSize.y});
  const double scaledPixels = (desiredSize.x * scale) * (desiredSize.y * scale);
  const double maxPixelsDouble = static_cast<double>(maxPixels);
  if (scaledPixels > maxPixelsDouble) {
    scale *= std::sqrt(maxPixelsDouble / scaledPixels);
  }
  return scale;
}

/// Trims \p size down so `size.x * size.y <= maxPixels` after rounding or extreme aspect-ratio
/// clamping, preserving positive dimensions.
Vector2i ClampFilterImageExtentToPixels(Vector2i size, std::uint64_t maxPixels) {
  while (static_cast<std::uint64_t>(size.x) * static_cast<std::uint64_t>(size.y) > maxPixels) {
    if (size.x >= size.y && size.x > 1) {
      size.x = std::max(1, static_cast<int>(std::min<std::uint64_t>(
                               static_cast<std::uint64_t>(size.x - 1),
                               maxPixels / static_cast<std::uint64_t>(size.y))));
    } else {
      size.y = std::max(1, static_cast<int>(std::min<std::uint64_t>(
                               static_cast<std::uint64_t>(size.y - 1),
                               maxPixels / static_cast<std::uint64_t>(size.x))));
    }
  }
  return size;
}

/// Returns whether \p size has finite, strictly positive width and height.
bool IsPositiveFiniteSize(Vector2d size) {
  return std::isfinite(size.x) && std::isfinite(size.y) && size.x > 0.0 && size.y > 0.0;
}

/// Scales positive pixel dimensions \p desiredSize down uniformly to the largest integer extent
/// whose RGBA8 footprint fits within \p maxBytes and the filter surface limits. Returns
/// `std::nullopt` when \p desiredSize is non-positive/non-finite or \p maxBytes cannot hold a 1x1
/// pixel.
std::optional<Vector2i> FitFilterImageSizeToBudget(Vector2d desiredSize, std::uint64_t maxBytes) {
  const std::uint64_t maxPixels =
      std::min<std::uint64_t>(maxBytes / 4u, components::kMaximumFilterSurfacePixels);
  if (!IsPositiveFiniteSize(desiredSize) || maxPixels == 0) {
    return std::nullopt;
  }

  const double scale = ComputeFilterImageBudgetScale(desiredSize, maxPixels);
  const int rawWidth = scale >= 1.0 ? static_cast<int>(std::ceil(desiredSize.x))
                                    : static_cast<int>(std::floor(desiredSize.x * scale));
  const int rawHeight = scale >= 1.0 ? static_cast<int>(std::ceil(desiredSize.y))
                                     : static_cast<int>(std::floor(desiredSize.y * scale));
  const Vector2i clamped(std::clamp(rawWidth, 1, components::kMaximumFilterSurfaceDimension),
                         std::clamp(rawHeight, 1, components::kMaximumFilterSurfaceDimension));
  return ClampFilterImageExtentToPixels(clamped, maxPixels);
}

/// Counts unprepared `feImage` nodes (external SVG sub-documents and same-document fragments) in
/// \p filterGraph so a multi-`feImage` graph can split its remaining frame image budget without
/// the first large image starving later images.
std::size_t CountUnpreparedFeImages(const components::FilterGraph& filterGraph) {
  std::size_t count = 0;
  for (const components::FilterNode& node : filterGraph.nodes) {
    const auto* image = std::get_if<components::filter_primitive::Image>(&node.primitive);
    if (image && !image->hasPreparedImage() &&
        (image->svgSubDocument || !image->fragmentId.empty())) {
      ++count;
    }
  }
  return count;
}

/// Share of remaining frame image bytes available for the next unprepared `feImage` in
/// \p filterGraph.
std::uint64_t AffordableFeImageBytes(const components::FilterGraph& filterGraph,
                                     const RendererFilterPreparationBudget& budget) {
  const std::size_t remainingImages =
      std::max<std::size_t>(1, CountUnpreparedFeImages(filterGraph));
  return budget.remainingImageBytes() / remainingImages;
}

/// Raster size in pixels that shows an feImage of \p userSize user units at full resolution.
std::optional<Vector2d> resolveFeImageDesiredPixelSize(const components::FilterGraph& filterGraph,
                                                       const std::optional<Vector2d>& userSize) {
  if (!userSize.has_value()) {
    return std::nullopt;
  }
  const double scaleX = filterGraph.userToPixelScale.x > 0.0 ? filterGraph.userToPixelScale.x : 1.0;
  const double scaleY = filterGraph.userToPixelScale.y > 0.0 ? filterGraph.userToPixelScale.y : 1.0;
  const double pixelWidth = userSize->x * scaleX;
  const double pixelHeight = userSize->y * scaleY;
  if (!std::isfinite(pixelWidth) || !std::isfinite(pixelHeight) || pixelWidth <= 0.0 ||
      pixelHeight <= 0.0) {
    return std::nullopt;
  }
  return Vector2d(pixelWidth, pixelHeight);
}

std::optional<std::uint64_t> BoundedRgbaBytes(Vector2i size) {
  if (size.x <= 0 || size.y <= 0 || size.x > components::kMaximumFilterSurfaceDimension ||
      size.y > components::kMaximumFilterSurfaceDimension) {
    return std::nullopt;
  }
  const std::uint64_t pixels =
      static_cast<std::uint64_t>(size.x) * static_cast<std::uint64_t>(size.y);
  if (pixels > components::kMaximumFilterSurfacePixels) {
    return std::nullopt;
  }
  return pixels * 4u;
}

RendererFilterImageDocumentRevision FilterImageDocumentRevision(const Registry& registry) {
  const auto& context = registry.ctx().get<components::SVGDocumentContext>();
  const auto* resources = registry.ctx().find<components::ResourceManagerContext>();
#ifdef DONNER_TEXT_ENABLED
  const auto* fonts = registry.ctx().find<FontManager>();
#endif
  return RendererFilterImageDocumentRevision{
      .document = context.documentIdentity(),
      .mutation = context.mutationRevision(),
#ifdef DONNER_TEXT_ENABLED
      .fonts = fonts ? fonts->fontResourceRevision() : 0,
      .hostFonts = fonts ? fonts->hostFontKey() : 0,
#endif
      .resources = resources != nullptr ? resources->cacheGeneration() : 0,
  };
}

void SetFilterImageSourceRevision(RendererFilterImageCacheKey& key, const Registry& registry) {
  key.source = FilterImageDocumentRevision(registry);
  key.source.mutation = FilterImageContentRevision(registry, key.source.mutation);
  key.sourceIdentity =
      entt::to_integral(registry.ctx().get<components::SVGDocumentContext>().rootEntity);
}

std::vector<RendererFilterImageDocumentRevision> ActiveFilterImageDocumentRevisions(
    const std::shared_ptr<std::vector<const DocumentState*>>& active) {
  std::vector<RendererFilterImageDocumentRevision> result;
  if (active == nullptr) {
    return result;
  }
  result.reserve(active->size());
  for (const DocumentState* document : *active) {
    if (document != nullptr) {
      result.push_back(FilterImageDocumentRevision(document->registry()));
    }
  }
  return result;
}

void ApplyPreparedFilterImage(const RendererFilterPreparedImage& prepared,
                              components::filter_primitive::Image& image) {
  image.imageData = prepared.pixels;
  image.imageTexture = prepared.texture;
  image.imageWidth = prepared.width;
  image.imageHeight = prepared.height;
}

RendererFilterPreparedImage PreparedFilterImage(const components::filter_primitive::Image& image) {
  return RendererFilterPreparedImage{image.imageData, image.imageTexture, image.imageWidth,
                                     image.imageHeight};
}

/// Canvas-pixel window that a same-document feImage reference is rasterized into, together with
/// the actual raster pixel extent (which may be scaled down from \ref size to stay within the
/// frame's filter preparation image-byte budget).
struct FragmentRasterWindow {
  Vector2i offset;      ///< Canvas pixel at the window's top-left corner.
  Vector2i size;        ///< Window extent in canvas pixels.
  Vector2i rasterSize;  ///< Offscreen raster size in pixels (<= size when scaled down).
};

/// Whether a raster window corner, in whole canvas pixels, fits comfortably in an `int`.
bool isRepresentableRasterOrigin(double left, double top) {
  constexpr double kMaxOffset = static_cast<double>(std::numeric_limits<int>::max() / 2);
  return std::isfinite(left) && std::isfinite(top) && std::abs(left) <= kMaxOffset &&
         std::abs(top) <= kMaxOffset;
}

/// Whether a raster of \p width by \p height whole pixels is within the filter surface limits.
bool fitsFilterSurface(double width, double height) {
  return std::isfinite(width) && std::isfinite(height) && width >= 1.0 && height >= 1.0 &&
         width <= components::kMaximumFilterSurfaceDimension &&
         height <= components::kMaximumFilterSurfaceDimension &&
         width * height <= static_cast<double>(components::kMaximumFilterSurfacePixels);
}

/// The whole-pixel canvas window covering \p fragmentRegion, a rectangle in the referenced
/// content's user space, or `std::nullopt` when it is empty or exceeds the filter surface limits.
std::optional<FragmentRasterWindow> fragmentWindowFor(const Box2d& fragmentRegion,
                                                      const Transform2d& canvasFromDocument) {
  const Box2d canvasBox = canvasFromDocument.transformBox(fragmentRegion);
  const double left = std::floor(canvasBox.topLeft.x);
  const double top = std::floor(canvasBox.topLeft.y);
  const double width = std::ceil(canvasBox.bottomRight.x) - left;
  const double height = std::ceil(canvasBox.bottomRight.y) - top;
  if (!isRepresentableRasterOrigin(left, top) || !fitsFilterSurface(width, height)) {
    return std::nullopt;
  }
  const Vector2i size(static_cast<int>(width), static_cast<int>(height));
  return FragmentRasterWindow{Vector2i(static_cast<int>(left), static_cast<int>(top)), size, size};
}

/// Whether a raster window's RGBA bytes fit within \p affordableBytes.
bool isAffordableWindow(const std::optional<FragmentRasterWindow>& window,
                        std::uint64_t affordableBytes) {
  if (!window.has_value()) {
    return false;
  }
  const std::optional<std::uint64_t> bytes = BoundedRgbaBytes(window->size);
  return bytes.has_value() && *bytes <= affordableBytes;
}

/// Inputs for choosing an feImage element reference's raster window.
struct FragmentWindowRequest {
  Transform2d canvasFromDocument;  ///< Document user space to canvas pixels.
  Vector2i canvasSize;             ///< Canvas size, the fallback window.
  /// Visible draw surface in the filtered element's user space, when known.
  std::optional<Box2d> visibleUser;
  /// \ref visibleUser widened by the filter graph's sampling reach, when that reach is bounded.
  std::optional<Box2d> widenedVisibleUser;
  std::uint64_t affordableBytes = 0;  ///< Source-image bytes left in the frame's budget.
};

/// The part of the primitive subregion, in fragment user space, that can land on the visible draw
/// surface. Only known when the placement origin is the filter region's corner, which holds when
/// the primitive has no `x`, `y` or animated region.
std::optional<Box2d> visibleFragmentRegion(const components::FilterGraph& filterGraph,
                                           const components::FilterNode& node,
                                           const Box2d& subregion,
                                           const std::optional<Box2d>& visibleUser) {
  if (!visibleUser.has_value() || !filterGraph.filterRegion.has_value() || node.x.has_value() ||
      node.y.has_value() || node.hasAnimatedRegion()) {
    return std::nullopt;
  }
  const Vector2d origin = filterGraph.filterRegion->topLeft;
  const Box2d visible(visibleUser->topLeft - origin, visibleUser->bottomRight - origin);
  const Box2d clipped(Vector2d(std::max(subregion.topLeft.x, visible.topLeft.x),
                               std::max(subregion.topLeft.y, visible.topLeft.y)),
                      Vector2d(std::min(subregion.bottomRight.x, visible.bottomRight.x),
                               std::min(subregion.bottomRight.y, visible.bottomRight.y)));
  if (clipped.width() <= 0.0 || clipped.height() <= 0.0) {
    return std::nullopt;
  }
  return clipped;
}

/// Scales \p candidate's raster extent down to fit within \p affordableBytes when needed.
FragmentRasterWindow FitFragmentWindowToBudget(FragmentRasterWindow candidate,
                                               std::uint64_t affordableBytes) {
  if (const std::optional<Vector2i> fitted = FitFilterImageSizeToBudget(
          Vector2d(candidate.size.x, candidate.size.y), affordableBytes)) {
    candidate.rasterSize = *fitted;
  }
  return candidate;
}

/// Finds the first visible fragment window (widened by sampling reach, then plain), returning it
/// immediately if it fits \p byteLimit, or recording the first valid window in \p bestVisible.
std::optional<FragmentRasterWindow> FindAffordableVisibleFragmentWindow(
    const components::FilterGraph& filterGraph, const components::FilterNode& node,
    const Box2d& subregion, const FragmentWindowRequest& request, std::uint64_t byteLimit,
    std::optional<FragmentRasterWindow>& bestVisible) {
  for (const std::optional<Box2d>& visibleUser :
       {request.widenedVisibleUser, request.visibleUser}) {
    const std::optional<Box2d> visible =
        visibleFragmentRegion(filterGraph, node, subregion, visibleUser);
    if (!visible.has_value()) {
      continue;
    }
    const std::optional<FragmentRasterWindow> window =
        fragmentWindowFor(*visible, request.canvasFromDocument);
    if (isAffordableWindow(window, byteLimit)) {
      return *window;
    }
    if (!bestVisible.has_value() && window.has_value()) {
      bestVisible = window;
    }
  }
  return std::nullopt;
}

/// Chooses the tightest fallback window when no full-resolution candidate fits \p affordableBytes.
FragmentRasterWindow ChooseScaledFragmentWindow(
    const std::optional<FragmentRasterWindow>& bestVisible,
    const std::optional<FragmentRasterWindow>& whole, const FragmentRasterWindow& canvasWindow,
    std::uint64_t affordableBytes) {
  if (bestVisible.has_value()) {
    return FitFragmentWindowToBudget(*bestVisible, affordableBytes);
  }
  const std::optional<std::uint64_t> wholeBytes =
      whole.has_value() ? BoundedRgbaBytes(whole->size) : std::nullopt;
  const std::optional<std::uint64_t> canvasBytes = BoundedRgbaBytes(canvasWindow.size);
  if (wholeBytes.has_value() && canvasBytes.has_value() && *wholeBytes <= *canvasBytes) {
    return FitFragmentWindowToBudget(*whole, affordableBytes);
  }
  return FitFragmentWindowToBudget(canvasWindow, affordableBytes);
}

/// Choose the canvas-pixel window and raster extent for an feImage element reference. The
/// referenced content is placed with its user-space origin at the primitive subregion's origin and
/// the result is clipped to that subregion, so only user-space points from the origin to the
/// subregion size can reach the output. Rasterize that rectangle rather than the canvas: the
/// filtered element's transform can bring content into view that lies outside the canvas in
/// document coordinates. A chosen window never needs more bytes than the canvas window: no frame
/// whose canvas-sized rasters fit the filter preparation budget can be pushed over it. When the
/// whole subregion is larger, keep the part that can land on the visible surface after the graph's
/// sampling reach, then without it, and otherwise fall back to the canvas. When even the chosen
/// window exceeds the remaining image-byte budget, scale \ref FragmentRasterWindow::rasterSize
/// down uniformly to the largest extent that fits the budget so the filtered element still renders
/// within the 4 MiB preparation ceiling.
FragmentRasterWindow resolveFragmentRasterWindow(const components::FilterGraph& filterGraph,
                                                 const components::FilterNode& node,
                                                 const FragmentWindowRequest& request) {
  const FragmentRasterWindow canvasWindow{Vector2i(0, 0), request.canvasSize, request.canvasSize};
  const std::optional<Vector2d> userSize = resolveFeImageSubregionSize(filterGraph, node);
  if (!userSize.has_value() || node.animatedRegion[2] || node.animatedRegion[3]) {
    return FitFragmentWindowToBudget(canvasWindow, request.affordableBytes);
  }

  const std::uint64_t byteLimit =
      std::min(request.affordableBytes,
               BoundedRgbaBytes(request.canvasSize).value_or(request.affordableBytes));
  const Box2d subregion(Vector2d::Zero(), *userSize);
  const std::optional<FragmentRasterWindow> whole =
      fragmentWindowFor(subregion, request.canvasFromDocument);
  if (isAffordableWindow(whole, byteLimit)) {
    return *whole;
  }
  std::optional<FragmentRasterWindow> bestVisible;
  if (const std::optional<FragmentRasterWindow> visible = FindAffordableVisibleFragmentWindow(
          filterGraph, node, subregion, request, byteLimit, bestVisible)) {
    return *visible;
  }
  if (isAffordableWindow(canvasWindow, request.affordableBytes)) {
    return canvasWindow;
  }
  return ChooseScaledFragmentWindow(bestVisible, whole, canvasWindow, request.affordableBytes);
}

/// The visible draw surface, widened by \p reach device pixels on each side, mapped back into the
/// filtered element's user space, or `std::nullopt` when that mapping is not invertible.
std::optional<Box2d> visibleUserRegion(const Transform2d& surfaceFromUser, Vector2i surfaceSize,
                                       Vector2d reach) {
  const double determinant = surfaceFromUser.determinant();
  if (!std::isfinite(determinant) || determinant == 0.0) {
    return std::nullopt;
  }
  const Box2d visible = surfaceFromUser.inverse().transformBox(
      Box2d(-reach, Vector2d(surfaceSize.x, surfaceSize.y) + reach));
  if (!std::isfinite(visible.topLeft.x) || !std::isfinite(visible.topLeft.y) ||
      !std::isfinite(visible.bottomRight.x) || !std::isfinite(visible.bottomRight.y)) {
    return std::nullopt;
  }
  return visible;
}

/// The visible draw surface in a filtered element's user space, plain and widened by the filter
/// graph's sampling reach.
struct HostVisibleRegions {
  std::optional<Box2d> visible;  ///< Surface mapped back through the element's transform.
  /// Surface widened by how far the graph reads past each output pixel, so a later primitive that
  /// pulls content into view still finds it, plus any tile source rectangle and what its inputs
  /// read. Absent when the reach is the whole region.
  std::optional<Box2d> widened;
};

/// Map the visible draw surface back into a filtered element's user space, read from its
/// rendering instance.
HostVisibleRegions hostVisibleUserRegions(Registry& registry, Entity hostEntity,
                                          const components::FilterGraph& filterGraph,
                                          const Transform2d& surfaceFromCanvas,
                                          Vector2i surfaceSize) {
  const auto* hostInstance = registry.try_get<components::RenderingInstanceComponent>(hostEntity);
  if (hostInstance == nullptr) {
    return {};
  }
  const Transform2d surfaceFromUser = hostInstance->worldFromEntityTransform * surfaceFromCanvas;
  HostVisibleRegions regions;
  regions.visible = visibleUserRegion(surfaceFromUser, surfaceSize, Vector2d::Zero());
  const FilterInputMargin reach = ComputeFilterSamplingReach(filterGraph, surfaceFromUser);
  if (reach.wholeRegion) {
    return regions;
  }
  regions.widened = visibleUserRegion(surfaceFromUser, surfaceSize, reach.pixels);
  if (regions.widened.has_value() && reach.userCapture.has_value()) {
    const Box2d source = surfaceFromUser.transformBox(*reach.userCapture);
    const Box2d read(source.topLeft - reach.captureReach, source.bottomRight + reach.captureReach);
    regions.widened = Box2d::Union(*regions.widened, surfaceFromUser.inverse().transformBox(read));
  }
  return regions;
}

bool HasCompleteSnapshotRows(const RendererBitmap& snapshot) {
  if (snapshot.empty()) {
    return false;
  }
  const std::size_t tightRowBytes = static_cast<std::size_t>(snapshot.dimensions.x) * 4u;
  const std::size_t height = static_cast<std::size_t>(snapshot.dimensions.y);
  return snapshot.rowBytes >= tightRowBytes && height <= snapshot.pixels.size() / snapshot.rowBytes;
}

components::ComputedFilterResourceBudget& GetDriverComputedFilterResourceBudget(
    Registry& registry) {
  if (!registry.ctx().contains<components::ComputedFilterResourceBudget>()) {
    std::shared_ptr<components::DocumentResourceFamilyBudget> family;
    if (const auto* context = registry.ctx().find<components::DocumentResourceFamilyContext>()) {
      family = context->budget;
    }
    registry.ctx().emplace<components::ComputedFilterResourceBudget>(std::move(family));
  }
  return registry.ctx().get<components::ComputedFilterResourceBudget>();
}

std::optional<std::uint64_t> ExistingFilterImageBytes(const components::FilterGraph& filterGraph) {
  std::uint64_t bytes = 0;
  for (const components::FilterNode& node : filterGraph.nodes) {
    const auto* image = std::get_if<components::filter_primitive::Image>(&node.primitive);
    if (!image) {
      continue;
    }
    const std::uint64_t imageBytes = image->preparedImageBytes();
    if (imageBytes > RendererDriver::kMaximumPreparedFilterImageBytes - bytes) {
      return std::nullopt;
    }
    bytes += imageBytes;
  }
  return bytes;
}

/// Counts the entities that \ref BoundedShadowTreeEntityCount visits.
class ShadowTreeEntityCounter {
public:
  ShadowTreeEntityCounter(Registry& registry, std::size_t maximumCount)
      : registry_(registry), maximumCount_(maximumCount) {}

  std::optional<std::size_t> count(Entity root) {
    stack_.push_back({root, false});
    std::size_t count = 0;
    while (!stack_.empty()) {
      const WorkItem work = stack_.back();
      stack_.pop_back();
      if (work.leaving) {
        VectorEraseValue(activeReferences_, work.entity);
        continue;
      }
      if (work.entity == entt::null || !VectorInsertUnique(activeReferences_, work.entity)) {
        continue;
      }
      if (count >= maximumCount_) {
        return std::nullopt;
      }
      ++count;
      stack_.push_back({work.entity, true});
      if (!scheduleReferenceOrChildren(work.entity)) {
        return std::nullopt;
      }
    }
    return count;
  }

private:
  struct WorkItem {
    Entity entity = entt::null;
    bool leaving = false;
  };

  /// Returns false if that is one entity too many.
  bool schedule(Entity entity) {
    if (scheduledEntities_ >= maximumCount_) {
      return false;
    }
    ++scheduledEntities_;
    stack_.push_back({entity, false});
    return true;
  }

  bool scheduleReferenceOrChildren(Entity entity) {
    if (const auto* shadow = registry_.try_get<components::ShadowTreeComponent>(entity)) {
      const std::optional<ResolvedReference> target = shadow->mainTargetEntity(registry_);
      return !target || schedule(target->handle);
    }

    const auto* tree = registry_.try_get<donner::components::TreeComponent>(entity);
    if (!tree) {
      return true;
    }
    for (Entity child = tree->lastChild(); child != entt::null;
         child = registry_.get<donner::components::TreeComponent>(child).previousSibling()) {
      if (!schedule(child)) {
        return false;
      }
    }
    return true;
  }

  Registry& registry_;
  std::size_t maximumCount_;
  std::vector<WorkItem> stack_;
  std::vector<Entity> activeReferences_;
  std::size_t scheduledEntities_ = 1;
};

/// Returns nullopt if there are more than \p maximumCount entities.
std::optional<std::size_t> BoundedShadowTreeEntityCount(Registry& registry, Entity root,
                                                        std::size_t maximumCount) {
  return ShadowTreeEntityCounter(registry, maximumCount).count(root);
}

std::optional<components::FilterGraph> resolveFilterGraph(
    Registry& registry, const components::ResolvedFilterEffect& filter, css::RGBA currentColor,
    const Box2d& viewBox, const FontMetrics& fontMetrics) {
  if (const auto* effects = std::get_if<std::vector<FilterEffect>>(&filter)) {
    // SPEC: https://drafts.fxtf.org/filter-effects/#FilterProperty - shorthand filter functions
    // interpolate in sRGB, unlike filter elements, which default to linearRGB.
    if (effects->size() > components::kMaximumFilterGraphNodes) {
      return std::nullopt;
    }
    components::FilterGraph graph;
    graph.colorInterpolationFilters = ColorInterpolationFilters::SRGB;
    for (const FilterEffect& effect : *effects) {
      std::visit(
          [&](const auto& e) {
            using T = std::decay_t<decltype(e)>;
            if constexpr (std::is_same_v<T, FilterEffect::None>) {
            } else if constexpr (std::is_same_v<T, FilterEffect::Blur>) {
              components::FilterNode node;
              node.primitive = components::filter_primitive::GaussianBlur{
                  .stdDeviationX = lengthToPixels(e.stdDeviationX, viewBox, fontMetrics),
                  .stdDeviationY = lengthToPixels(e.stdDeviationY, viewBox, fontMetrics),
              };
              node.inputs.push_back(components::FilterInput{});
              graph.nodes.push_back(std::move(node));

            } else if constexpr (std::is_same_v<T, FilterEffect::HueRotate>) {
              components::FilterNode node;
              node.primitive = components::filter_primitive::ColorMatrix{
                  .type = components::filter_primitive::ColorMatrix::Type::HueRotate,
                  .values = {e.angleDegrees},
              };
              node.inputs.push_back(components::FilterInput{});
              graph.nodes.push_back(std::move(node));

            } else if constexpr (std::is_same_v<T, FilterEffect::Brightness>) {
              components::FilterNode node;
              components::filter_primitive::ComponentTransfer ct;
              ct.funcR = {.type = components::filter_primitive::ComponentTransfer::FuncType::Linear,
                          .slope = e.amount,
                          .intercept = 0.0};
              ct.funcG = ct.funcR;
              ct.funcB = ct.funcR;
              node.primitive = std::move(ct);
              node.inputs.push_back(components::FilterInput{});
              graph.nodes.push_back(std::move(node));

            } else if constexpr (std::is_same_v<T, FilterEffect::Contrast>) {
              components::FilterNode node;
              components::filter_primitive::ComponentTransfer ct;
              ct.funcR = {.type = components::filter_primitive::ComponentTransfer::FuncType::Linear,
                          .slope = e.amount,
                          .intercept = -(0.5 * e.amount) + 0.5};
              ct.funcG = ct.funcR;
              ct.funcB = ct.funcR;
              node.primitive = std::move(ct);
              node.inputs.push_back(components::FilterInput{});
              graph.nodes.push_back(std::move(node));

            } else if constexpr (std::is_same_v<T, FilterEffect::Grayscale>) {
              components::FilterNode node;
              node.primitive = components::filter_primitive::ColorMatrix{
                  .type = components::filter_primitive::ColorMatrix::Type::Saturate,
                  .values = {1.0 - e.amount},
              };
              node.inputs.push_back(components::FilterInput{});
              graph.nodes.push_back(std::move(node));

            } else if constexpr (std::is_same_v<T, FilterEffect::Invert>) {
              components::FilterNode node;
              components::filter_primitive::ComponentTransfer ct;
              ct.funcR = {
                  .type = components::filter_primitive::ComponentTransfer::FuncType::Table,
                  .tableValues = {e.amount, 1.0 - e.amount},
              };
              ct.funcG = ct.funcR;
              ct.funcB = ct.funcR;
              node.primitive = std::move(ct);
              node.inputs.push_back(components::FilterInput{});
              graph.nodes.push_back(std::move(node));

            } else if constexpr (std::is_same_v<T, FilterEffect::FilterOpacity>) {
              components::FilterNode node;
              components::filter_primitive::ComponentTransfer ct;
              ct.funcA = {.type = components::filter_primitive::ComponentTransfer::FuncType::Linear,
                          .slope = e.amount,
                          .intercept = 0.0};
              node.primitive = std::move(ct);
              node.inputs.push_back(components::FilterInput{});
              graph.nodes.push_back(std::move(node));

            } else if constexpr (std::is_same_v<T, FilterEffect::Saturate>) {
              components::FilterNode node;
              node.primitive = components::filter_primitive::ColorMatrix{
                  .type = components::filter_primitive::ColorMatrix::Type::Saturate,
                  .values = {e.amount},
              };
              node.inputs.push_back(components::FilterInput{});
              graph.nodes.push_back(std::move(node));

            } else if constexpr (std::is_same_v<T, FilterEffect::Sepia>) {
              const double s = e.amount;
              components::FilterNode node;
              // clang-format off
              node.primitive = components::filter_primitive::ColorMatrix{
                  .type = components::filter_primitive::ColorMatrix::Type::Matrix,
                  .values = {
                      0.393 + 0.607 * (1.0 - s), 0.769 - 0.769 * (1.0 - s), 0.189 - 0.189 * (1.0 - s), 0, 0,
                      0.349 - 0.349 * (1.0 - s), 0.686 + 0.314 * (1.0 - s), 0.168 - 0.168 * (1.0 - s), 0, 0,
                      0.272 - 0.272 * (1.0 - s), 0.534 - 0.534 * (1.0 - s), 0.131 + 0.869 * (1.0 - s), 0, 0,
                      0, 0, 0, 1, 0,
                  },
              };
              // clang-format on
              node.inputs.push_back(components::FilterInput{});
              graph.nodes.push_back(std::move(node));

            } else if constexpr (std::is_same_v<T, FilterEffect::DropShadow>) {
              const css::RGBA resolvedRGBA = e.color.resolve(currentColor, 1.0f);
              components::FilterNode node;
              node.primitive = components::filter_primitive::DropShadow{
                  .dx = lengthToPixels(e.offsetX, viewBox, fontMetrics),
                  .dy = lengthToPixels(e.offsetY, viewBox, fontMetrics),
                  .stdDeviationX = lengthToPixels(e.stdDeviation, viewBox, fontMetrics),
                  .stdDeviationY = lengthToPixels(e.stdDeviation, viewBox, fontMetrics),
                  .floodColor = css::Color(resolvedRGBA),
                  // INVARIANT: The color already carries its alpha; flood-opacity is an independent
                  // factor.
                  .floodOpacity = 1.0,
              };
              node.inputs.push_back(components::FilterInput{});
              graph.nodes.push_back(std::move(node));
            }
          },
          effect.value);
      if (graph.nodes.size() > components::kMaximumFilterGraphNodes) {
        return std::nullopt;
      }
    }
    return graph;
  }

  if (const auto* reference = std::get_if<ResolvedReference>(&filter)) {
    if (const auto* computed = registry.try_get<components::ComputedFilterComponent>(*reference)) {
      return computed->filterGraph;
    }
  }

  return std::nullopt;
}

/// Compute the filter region bounds in entity-local coordinates from a resolved filter reference.
/// A negative width or height gives an empty region, which draws nothing.
/// @param objectBounds The element's object bounding box when the caller already has it.
std::optional<Box2d> computeFilterRegion(Registry& registry,
                                         const components::ResolvedFilterEffect& filter,
                                         const components::RenderingInstanceComponent& instance,
                                         const std::optional<Box2d>& objectBounds = std::nullopt) {
  const auto* reference = std::get_if<ResolvedReference>(&filter);
  if (!reference) {
    return std::nullopt;
  }

  const auto* computed = registry.try_get<components::ComputedFilterComponent>(*reference);
  if (!computed) {
    return std::nullopt;
  }

  const Box2d shapeBounds =
      objectBounds
          ? *objectBounds
          : RenderingObjectBoundingBox(registry, instance.styleHandle(registry)).value_or(Box2d());

  const Box2d viewBox = components::LayoutSystem().getViewBox(instance.dataHandle(registry));
  const FontMetrics filterMetrics = components::LayoutSystem::resolveFontMetrics(
      *reference->handle.registry(), reference->handle.entity(), viewBox);

  if (computed->filterUnits == FilterUnits::ObjectBoundingBox) {
    // INVARIANT: In objectBoundingBox mode a unitless value is a fraction of the bbox dimension;
    // toPixels divides percentages by 100.
    auto resolveOBB = [&](const Lengthd& len, double bboxDim) -> double {
      if (len.unit == Lengthd::Unit::None) {
        return len.value * bboxDim;
      }
      return len.toPixels(shapeBounds, filterMetrics,
                          bboxDim == shapeBounds.width() ? Lengthd::Extent::X : Lengthd::Extent::Y);
    };
    const double xPx = resolveOBB(computed->x, shapeBounds.width()) + shapeBounds.topLeft.x;
    const double yPx = resolveOBB(computed->y, shapeBounds.height()) + shapeBounds.topLeft.y;
    const double wPx = resolveOBB(computed->width, shapeBounds.width());
    const double hPx = resolveOBB(computed->height, shapeBounds.height());
    return Box2d::FromXYWH(xPx, yPx, std::max(0.0, wPx), std::max(0.0, hPx));
  }

  const double xPx = computed->x.toPixels(viewBox, filterMetrics, Lengthd::Extent::X);
  const double yPx = computed->y.toPixels(viewBox, filterMetrics, Lengthd::Extent::Y);
  const double wPx = computed->width.toPixels(viewBox, filterMetrics, Lengthd::Extent::X);
  const double hPx = computed->height.toPixels(viewBox, filterMetrics, Lengthd::Extent::Y);
  return Box2d::FromXYWH(xPx, yPx, std::max(0.0, wPx), std::max(0.0, hPx));
}

/// Resolve SVG filters, including valid filters whose preparation failed closed.
std::optional<ResolvedReference> resolveFilterReference(
    Registry& registry, const FilterEffect::ElementReference& effect) {
  auto reference = effect.reference.resolve(registry);
  if (!reference || !components::HasSvgNamespace(registry, *reference) ||
      !reference->handle.any_of<components::FilterComponent, components::ComputedFilterComponent,
                                components::FilterPrimitiveLimitExceededComponent>()) {
    return std::nullopt;
  }
  return reference;
}

/// Outcome of collecting or resolving an element's filter stages.
enum class FilterStageStatus {
  /// Stages resolved normally (empty when the filter has no active stages).
  Resolved,
  /// A filter primitive count limit was exceeded; render the element unfiltered.
  PrimitiveLimitExceeded,
  /// Filter preparation failed closed (for example, a per-primitive limit or invalid state).
  Rejected,
};

struct CollectedFilterStages {
  FilterStageStatus status = FilterStageStatus::Resolved;
  std::vector<components::ResolvedFilterEffect> stages;
  /// True when the renderer still needs to emit the primitive-limit warning.
  bool needsWarning = false;
};

struct FilterStageResult {
  FilterStageStatus status = FilterStageStatus::Rejected;
  std::vector<components::FilterGraph> stages;
  /// True when the renderer still needs to emit the primitive-limit warning.
  bool needsWarning = false;
};

/// Returns true when @p stage references a filter already marked over the primitive count limit.
bool IsFilterOverPrimitiveLimit(const Registry& registry,
                                const components::ResolvedFilterEffect& stage) {
  const auto* reference = std::get_if<ResolvedReference>(&stage);
  return reference != nullptr &&
         registry.all_of<components::FilterPrimitiveLimitExceededComponent>(*reference);
}

/// Returns true when @p stage references a filter whose preparation failed closed.
bool IsFilterRejected(const Registry& registry, const components::ResolvedFilterEffect& stage) {
  const auto* reference = std::get_if<ResolvedReference>(&stage);
  return reference != nullptr &&
         !registry.any_of<components::ComputedFilterComponent,
                          components::FilterPrimitiveLimitExceededComponent>(*reference);
}

/// Group adjacent CSS functions while retaining one stage per referenced filter.
CollectedFilterStages collectFilterStages(Registry& registry,
                                          const components::ResolvedFilterEffect& filter) {
  const auto* effects = std::get_if<std::vector<FilterEffect>>(&filter);
  if (!effects) {
    return {.status = FilterStageStatus::Resolved, .stages = {filter}};
  }
  if (effects->size() > components::kMaximumFilterGraphNodes) {
    return {.status = FilterStageStatus::PrimitiveLimitExceeded, .needsWarning = true};
  }
  std::vector<components::ResolvedFilterEffect> stages;
  std::vector<FilterEffect> functions;
  for (const FilterEffect& effect : *effects) {
    if (effect.is<FilterEffect::ElementReference>()) {
      const auto reference =
          resolveFilterReference(registry, effect.get<FilterEffect::ElementReference>());
      if (!reference && components::IsReferenceLost(
                            registry, effect.get<FilterEffect::ElementReference>().reference)) {
        return {.status = FilterStageStatus::Rejected};
      }
      if (!reference) {
        // INVARIANT: One invalid URL invalidates the entire CSS filter chain.
        return {.status = FilterStageStatus::Resolved};
      }
      if (!functions.empty()) {
        stages.emplace_back(std::move(functions));
        functions.clear();
      }
      stages.emplace_back(*reference);
    } else if (!effect.is<FilterEffect::None>()) {
      functions.push_back(effect);
    }
  }
  if (!functions.empty()) {
    stages.emplace_back(std::move(functions));
  }
  return {.status = FilterStageStatus::Resolved, .stages = std::move(stages)};
}

/// Whether any referenced filter of @p filter needs the element's object bounding box:
/// for `objectBoundingBox` filter/primitive units, or for `FillPaint`/`StrokePaint`
/// `objectBoundingBox` gradient resolution.
bool FilterResolvesAgainstObjectBounds(Registry& registry,
                                       const components::ResolvedFilterEffect& filter) {
  const CollectedFilterStages collected = collectFilterStages(registry, filter);
  if (collected.status != FilterStageStatus::Resolved) {
    return false;
  }
  return std::any_of(collected.stages.begin(), collected.stages.end(), [&](const auto& stage) {
    const auto* reference = std::get_if<ResolvedReference>(&stage);
    const auto* computed =
        reference ? registry.try_get<components::ComputedFilterComponent>(*reference) : nullptr;
    if (computed == nullptr) {
      return false;
    }
    const components::FilterStandardInputUsage usage =
        components::StandardInputUsage(computed->filterGraph);
    return computed->filterUnits == FilterUnits::ObjectBoundingBox ||
           computed->primitiveUnits == PrimitiveUnits::ObjectBoundingBox || usage.fillPaint ||
           usage.strokePaint;
  });
}

/// Whether a filter that \p entity refers to lacks an animation because of a limit.
bool LacksFilterAnimation(Registry& registry, Entity entity) {
  const auto* instance = registry.try_get<components::RenderingInstanceComponent>(entity);
  if (!instance || !instance->resolvedFilter.has_value()) {
    return false;
  }
  return std::ranges::any_of(
      collectFilterStages(registry, *instance->resolvedFilter).stages, [&](const auto& stage) {
        const auto* reference = std::get_if<ResolvedReference>(&stage);
        const auto* computed =
            reference ? registry.try_get<components::ComputedFilterComponent>(*reference) : nullptr;
        return computed != nullptr && computed->lacksAnimation;
      });
}

/// Populate per-node font metrics for a resolved filter stage.
void AssignStageFontMetrics(Registry& registry, components::FilterGraph& graph,
                            const Box2d& viewBox, const FontMetrics& fontMetrics) {
  for (components::FilterNode& node : graph.nodes) {
    if (node.primitiveEntity != entt::null && registry.valid(node.primitiveEntity)) {
      node.fontMetrics =
          components::LayoutSystem::resolveFontMetrics(registry, node.primitiveEntity, viewBox);
    } else {
      node.fontMetrics = fontMetrics;
    }
  }
}

/// Resolve each referenced filter in its own input, result-name, region and units scope.
FilterStageResult resolveFilterStages(Registry& registry,
                                      const components::ResolvedFilterEffect& filter,
                                      const components::RenderingInstanceComponent& instance,
                                      css::RGBA currentColor, const Box2d& viewBox,
                                      const FontMetrics& fontMetrics,
                                      const std::optional<Box2d>& objectBounds) {
  const CollectedFilterStages resolved = collectFilterStages(registry, filter);
  if (resolved.status != FilterStageStatus::Resolved) {
    return {.status = resolved.status, .needsWarning = resolved.needsWarning};
  }
  // INVARIANT: One rejected filter hides the element wherever it is in the chain, so this comes
  // before the primitive count, which only leaves the element unfiltered.
  if (std::any_of(resolved.stages.begin(), resolved.stages.end(),
                  [&](const auto& stage) { return IsFilterRejected(registry, stage); })) {
    return {.status = FilterStageStatus::Rejected};
  }
  std::vector<components::FilterGraph> stages;
  std::size_t nodeCount = 0;
  for (const components::ResolvedFilterEffect& stage : resolved.stages) {
    if (IsFilterOverPrimitiveLimit(registry, stage)) {
      return {.status = FilterStageStatus::PrimitiveLimitExceeded};
    }
    std::optional<components::FilterGraph> graph =
        resolveFilterGraph(registry, stage, currentColor, viewBox, fontMetrics);
    if (!graph) {
      return {.status = FilterStageStatus::Rejected};
    }
    if (graph->empty()) {
      components::FilterNode transparent;
      transparent.primitive = components::filter_primitive::Flood{.floodOpacity = 0.0};
      graph->nodes.push_back(std::move(transparent));
    }
    if (graph->nodes.size() > components::kMaximumFilterGraphNodes - nodeCount) {
      return {.status = FilterStageStatus::PrimitiveLimitExceeded, .needsWarning = true};
    }
    AssignStageFontMetrics(registry, *graph, viewBox, fontMetrics);
    nodeCount += graph->nodes.size();
    graph->filterRegion = computeFilterRegion(registry, stage, instance, objectBounds);
    stages.push_back(std::move(*graph));
  }
  return {.status = FilterStageStatus::Resolved, .stages = std::move(stages)};
}

/// The part of the surface that can be drawn into a filter layer: what the filter reads for the
/// pixels of the target, inside its region. A CSS filter function has no region, but its input has
/// bounds if the filter can move it into view.
///
/// @param target The part of the surface that can be drawn into what is below the filter layer.
/// @param stage The filter.
/// @param surfaceFromFilter Transform from the user space of the filter to the surface.
/// @param rasterFromSurfaceScale Raster pixels per surface unit.
Box2d FilterCaptureBounds(const Box2d& target, const components::FilterGraph& stage,
                          const Transform2d& surfaceFromFilter,
                          const Vector2d& rasterFromSurfaceScale) {
  const std::optional<Box2d>& inputBounds =
      stage.filterRegion ? stage.filterRegion : stage.contentBounds;
  if (!inputBounds) {
    return target;
  }
  const Transform2d rasterFromSurface = Transform2d::Scale(rasterFromSurfaceScale);
  const Transform2d rasterFromFilter = surfaceFromFilter * rasterFromSurface;
  const Box2d targetRaster = rasterFromSurface.transformBox(target);
  // INVARIANT: The bounds are finite for input bounds of any size. A filter raster that holds a
  // mask is upright and overlaps the target, so it cannot reach farther than its longest side.
  const Box2d reachable =
      targetRaster.inflatedBy(static_cast<double>(components::kMaximumFilterSurfaceDimension));
  const Box2d region = rasterFromFilter.transformBox(*inputBounds);
  const std::optional<Box2d> reachableRegion =
      HasKnownPlace(region) ? IntersectFilterBoxes(region, reachable) : reachable;
  if (!reachableRegion) {
    return target;
  }
  const std::optional<Box2d> captured =
      FilterInputRasterBox(ComputeFilterInputMargin(stage, rasterFromFilter), *reachableRegion,
                           targetRaster, rasterFromFilter);
  if (!captured) {
    return target;
  }
  // INVARIANT: The renderers keep every pixel that the filter region touches, and round the raster
  // of a filter without a region outward.
  const Box2d wholePixels(
      Vector2d(std::floor(captured->topLeft.x), std::floor(captured->topLeft.y)),
      Vector2d(std::ceil(captured->bottomRight.x), std::ceil(captured->bottomRight.y)));
  return Box2d::Union(target, rasterFromSurface.inverse().transformBox(wholePixels));
}

}  // namespace

namespace renderer_detail {

/// Collect every entity that belongs to an `OffscreenFeImage` shadow branch.
///
/// `createFeImageShadowTree` instantiates the referenced fragment's subtree as an
/// offscreen shadow tree and emplaces a `RenderingInstanceComponent` per shadow
/// entity into the global pool (so the feImage pre-pass can rasterize it). Those
/// instances are offscreen-only - they are consumed by the feImage pre-render and
/// must never be drawn by the main pass. They are NOT torn down between renders
/// (the render-tree fast path skips a rebuild when nothing is dirty), so on any
/// re-draw they linger in the `RenderingInstanceComponent` storage. Unlike
/// mask/marker/paint offscreen subtrees, no main-pool host instance owns them via
/// `subtreeInfo`, so the main traversal would otherwise pick them up as top-level
/// content. We filter them out of the main-entity snapshot by entity identity. The same holds
/// for the paint, mask and marker content instantiated while building a fragment, which
/// `RenderingInstanceComponent::feImageFragment` marks.
std::vector<Entity> CollectOffscreenFeImageShadowEntities(Registry& registry) {
  std::vector<Entity> result;
  for (auto view = std::as_const(registry).view<const components::RenderingInstanceComponent>();
       const Entity entity : view) {
    if (view.get<const components::RenderingInstanceComponent>(entity).feImageFragment) {
      result.push_back(entity);
    }
  }
  for (auto view = std::as_const(registry).view<const components::ComputedShadowTreeComponent>();
       auto hostEntity : view) {
    const auto& shadow = view.get<const components::ComputedShadowTreeComponent>(hostEntity);
    for (const auto& branch : shadow.branches) {
      if (branch.branchType != components::ShadowBranchType::OffscreenFeImage) {
        continue;
      }
      for (const Entity shadowEntity : branch.shadowEntities) {
        result.push_back(shadowEntity);
      }
    }
  }
  std::sort(result.begin(), result.end());
  result.erase(std::unique(result.begin(), result.end()), result.end());
  return result;
}

/// Whether the canvas background is painted below the root's filter rather than inside it. That
/// holds only for a single `filter: url()` reference whose filter region keeps the default
/// objectBoundingBox units and extent. Compositing 1 section 8.3 puts the background inside the
/// root group, but such a region is a fraction of the root's object bounding box, and CSS Masking's
/// mapping for an element with a layout box could instead read that box as the viewport. With the
/// spec ambiguous there, Donner follows Chromium, which (like Firefox and WebKit, as measured)
/// leaves the background unfiltered. The background stays inside the root's opacity, clip-path and
/// mask either way, as the spec describes; no measured browser applies root opacity to it. The
/// region counts as default when its computed values equal the defaults, so `x="-10%"` qualifies
/// while the equivalent `x="-0.1"` keeps the spec model.
bool RootBackgroundIsBelowFilter(Registry& registry,
                                 const components::RenderingInstanceComponent& instance) {
  const auto* reference = instance.resolvedFilter.has_value()
                              ? std::get_if<ResolvedReference>(&*instance.resolvedFilter)
                              : nullptr;
  const auto* filter =
      reference ? registry.try_get<components::ComputedFilterComponent>(*reference) : nullptr;
  if (!filter) {
    return false;
  }
  const components::ComputedFilterComponent defaults;
  return filter->filterUnits == FilterUnits::ObjectBoundingBox && filter->x == defaults.x &&
         filter->y == defaults.y && filter->width == defaults.width &&
         filter->height == defaults.height;
}

FilterOutputBounds BoundFilterOutput(Registry& registry, Entity entity,
                                     const components::RenderingInstanceComponent& instance,
                                     const FilterObjectBoundsSource& objectBounds) {
  if (const auto* reference = std::get_if<ResolvedReference>(&*instance.resolvedFilter);
      reference != nullptr && !registry.all_of<components::ComputedFilterComponent>(*reference)) {
    if (registry.all_of<components::FilterPrimitiveLimitExceededComponent>(*reference)) {
      return {.unknownReason = "filter (primitive limit exceeded)"};
    }
    return {};
  }
  if (!objectBounds) {
    return {.unknownReason = "filter (no object bounds source)"};
  }
  const std::optional<Box2d> region = computeFilterRegion(registry, *instance.resolvedFilter,
                                                          instance, objectBounds(entity, instance));
  if (!region) {
    return {.unknownReason = "filter (no region)"};
  }
  return {.region = region};
}

}  // namespace renderer_detail

/// One prepared image that waits for its frame to finish before it enters the cache.
struct RendererDriver::PreparedFilterImageCacheWrite {
  RendererFilterImageCacheKey key;
  RendererFilterPreparedImage image;
  std::uint64_t bytes = 0;
};

/// Whether the content of one prepared image can be reused.
struct RendererDriver::PreparedFilterImageDependencyObservation {
  std::weak_ptr<const void> rootDocument;  ///< Immediate source the candidate key covers.
  bool cannotReuse = false;          ///< Revision drift, a descendant document or borrowed styles.
  std::uint64_t refusalsBefore = 0;  ///< Refusals of the frame when the candidate was started.
};

/// Filter preparation of one driver.
struct RendererDriver::FilterState {
  explicit FilterState(RendererFilterPreparationBudget* sharedBudget)
      : budget(sharedBudget ? sharedBudget : &ownedBudget) {}

  FilterState(const FilterState&) = delete;
  FilterState& operator=(const FilterState&) = delete;

  /// Filter graphs resolved and pre-rendered by \ref prepareFilterGraphs. Keyed by the entity
  /// whose filter produced the graph. Populated in a pre-pass before \ref traverse so the main
  /// traversal never mutates \ref components::RenderingInstanceComponent storage mid-iteration.
  std::unordered_map<Entity, std::vector<components::FilterGraph>> graphs;

  /// Entities that \ref prepareFilterGraphs prepared and whose filter lost content to a limit: the
  /// filter was refused, or an `feImage` in it is incomplete. An invalid filter is not among them.
  std::unordered_set<Entity> withLostContent;

  /// Recursion guard for feImage fragment rendering. Tracks entity IDs currently being rendered
  /// as feImage fragments to prevent infinite recursion. Shared across nested RendererDriver
  /// instances via pointer.
  std::vector<entt::id_type>* fragmentGuard = nullptr;

  /// Nesting depth of the current feImage fragment pre-render. The visited-set above stops a
  /// *cyclic* reference (A->A, A->B->A) because it keys on the light-tree entity, but a long
  /// *acyclic* chain (filter1->rect3->filter2->rect4->...) still recurses once per link and could
  /// exhaust the native stack, where every nested fragment pre-render also stands up an offscreen
  /// renderer. This counter caps the chain length so an over-deep fragment renders as empty
  /// (transparent) rather than crashing. Shared across nested \ref RendererDriver instances by
  /// copying the parent's value into the sub-driver (see \ref preRenderFeImageFragments).
  int fragmentDepth = 0;

  RendererFilterPreparationBudget ownedBudget;  ///< Budget of a renderer that shares none.
  RendererFilterPreparationBudget* budget;      ///< Budget in use.
  std::vector<PreparedFilterImageCacheWrite> ownedCacheWrites;        ///< Writes of this driver.
  std::vector<PreparedFilterImageCacheWrite>* cacheWrites = nullptr;  ///< Writes to stage, or null.
  /// Observations that this driver started.
  std::vector<PreparedFilterImageDependencyObservation*> ownedObservations;
  /// Observations in progress, or null.
  std::vector<PreparedFilterImageDependencyObservation*>* observations = nullptr;
};

std::shared_ptr<RendererDriver::FilterState> RendererDriver::CreateFilterState(
    RendererInterface& renderer) {
  return std::make_shared<FilterState>(renderer.filterPreparationBudget());
}

RendererFilterPreparationBudget* RendererDriver::activeFilterBudget() const {
  return filters_->budget;
}

bool RendererDriver::resetOwnedFilterBudget() {
  if (filters_->budget != &filters_->ownedBudget) {
    return false;
  }
  filters_->ownedBudget = {};
  return true;
}

void RendererDriver::clearPreparedFilters() {
  filters_->graphs.clear();
  filters_->withLostContent.clear();
}

void RendererDriver::shareFilterObservations(RendererDriver& nested) const {
  nested.filters_->observations = filters_->observations;
}

std::shared_ptr<void> RendererDriver::suspendFilters() {
  struct Suspended {
    explicit Suspended(FilterState& state)
        : state(state),
          graphs(std::exchange(state.graphs, {})),
          withLostContent(std::exchange(state.withLostContent, {})),
          fragmentGuard(std::exchange(state.fragmentGuard, nullptr)) {}
    ~Suspended() {
      state.graphs = std::move(graphs);
      state.withLostContent = std::move(withLostContent);
      state.fragmentGuard = fragmentGuard;
    }

    Suspended(const Suspended&) = delete;
    Suspended& operator=(const Suspended&) = delete;

    FilterState& state;
    std::unordered_map<Entity, std::vector<components::FilterGraph>> graphs;
    std::unordered_set<Entity> withLostContent;
    std::vector<entt::id_type>* fragmentGuard;
  };
  return std::make_shared<Suspended>(*filters_);
}

void RendererDriver::syncFilterPreparationStats() {
  if (!securityStats_) {
    return;
  }
  securityStats_->filterPreparationAttempts = filters_->budget->attempts();
  securityStats_->preparedFilterGraphs = filters_->budget->graphs();
  securityStats_->preparedFilterNodes = filters_->budget->nodes();
  securityStats_->preparedFilterImageBytes = filters_->budget->imageBytes();
  securityStats_->preparedFilterMaterializationBytes = filters_->budget->materializationBytes();
  securityStats_->preparedFilterPayloadBytes = filters_->budget->payloadBytes();
  securityStats_->preparedFilterShadowEntities = filters_->budget->shadowEntities();
  securityStats_->filterPreparationRejected = filters_->budget->rejected();
}

std::optional<std::size_t> RendererDriver::preparedFilterStageCount(Entity entity) const {
  const auto it = filters_->graphs.find(entity);
  return it != filters_->graphs.end() ? std::optional(it->second.size()) : std::nullopt;
}

components::FilterStandardInputUsage RendererDriver::preparedFilterInputs(Entity entity) const {
  components::FilterStandardInputUsage result;
  const auto it = filters_->graphs.find(entity);
  if (it == filters_->graphs.end()) {
    return result;
  }
  for (const components::FilterGraph& graph : it->second) {
    const components::FilterStandardInputUsage usage = components::StandardInputUsage(graph);
    result.sourceAlpha |= usage.sourceAlpha;
    result.fillPaint |= usage.fillPaint;
    result.strokePaint |= usage.strokePaint;
    result.backgroundImage |= usage.backgroundImage;
    result.backgroundAlpha |= usage.backgroundAlpha;
  }
  return result;
}

bool RendererDriver::preparedFilterLostContent(
    Registry& registry, Entity entity, const components::RenderingInstanceComponent& instance) {
  return filters_->withLostContent.contains(entity) ||
         (instance.resolvedFilter.has_value() && boxLacksContent(registry, instance) &&
          FilterResolvesAgainstObjectBounds(registry, *instance.resolvedFilter));
}

std::uint64_t RendererDriver::preparedFilterReplayWork(Entity entity) const {
  const auto it = filters_->graphs.find(entity);
  if (it == filters_->graphs.end()) {
    return 0;
  }
  std::uint64_t nodeCount = 0;
  std::uint64_t payloadBytes = 0;
  for (const components::FilterGraph& graph : it->second) {
    nodeCount += static_cast<std::uint64_t>(graph.nodes.size());
    for (const components::FilterNode& node : graph.nodes) {
      payloadBytes += components::FilterPrimitivePayloadBytes(node.primitive);
    }
  }
  return std::max(nodeCount, payloadBytes / 256u);
}

void RendererDriver::addPreparedFilterRegions(Entity entity, const Transform2d& surfaceFromEntity,
                                              Box2d& bounds) const {
  const auto it = filters_->graphs.find(entity);
  if (it == filters_->graphs.end()) {
    return;
  }
  for (const components::FilterGraph& stage : it->second) {
    if (stage.filterRegion) {
      bounds.addBox(surfaceFromEntity.transformBox(*stage.filterRegion));
    }
  }
}

void RendererDriver::pushFilterStages(Entity entity, const Transform2d& surfaceFromEntity,
                                      std::uint32_t elementLayers) {
  const auto prepared = filters_->graphs.find(entity);
  if (prepared == filters_->graphs.end()) {
    return;
  }
  const bool live = !currentEntityMaskSuppressed_;
  pushedFilterStageLive_.insert(pushedFilterStageLive_.end(), prepared->second.size(), live);
  if (!live) {
    return;
  }
  std::uint32_t backdropLayerSkip = elementLayers;
  for (auto it = prepared->second.rbegin(); it != prepared->second.rend(); ++it) {
    it->backdropLayerSkip = backdropLayerSkip++;
    renderer_.pushFilterLayer(*it, it->filterRegion);
    filterCaptureBounds_.push_back(FilterCaptureBounds(targetSurfaceBounds(), *it,
                                                       surfaceFromEntity, rasterFromSurfaceScale_));
  }
  pushedFilterLayers_ += prepared->second.size();
}

void RendererDriver::popFilterStages(std::size_t count) {
  for (std::size_t i = 0; i < count; ++i) {
    const bool live = !pushedFilterStageLive_.empty() && pushedFilterStageLive_.back();
    if (!pushedFilterStageLive_.empty()) {
      pushedFilterStageLive_.pop_back();
    }
    if (live) {
      renderer_.popFilterLayer();
      filterCaptureBounds_.pop_back();
      --pushedFilterLayers_;
    }
  }
}

bool RendererDriver::reservePreparedFilterGraph(const components::FilterGraph& filterGraph) {
  std::uint64_t payloadBytes = 0;
  for (const components::FilterNode& node : filterGraph.nodes) {
    const std::uint64_t nodeBytes = components::FilterPrimitivePayloadBytes(node.primitive);
    if (nodeBytes > kMaximumPreparedFilterPayloadBytes - payloadBytes) {
      const bool accepted =
          filters_->budget->reservePayloadBytes(kMaximumPreparedFilterPayloadBytes + 1);
      syncFilterPreparationStats();
      return accepted;
    }
    payloadBytes += nodeBytes;
  }
  if (!filters_->budget->reservePayloadBytes(payloadBytes)) {
    syncFilterPreparationStats();
    return false;
  }
  const std::optional<std::uint64_t> decodedImageBytes = ExistingFilterImageBytes(filterGraph);
  if (!decodedImageBytes.has_value() || !filters_->budget->reserveImageBytes(*decodedImageBytes)) {
    syncFilterPreparationStats();
    return false;
  }
  const bool accepted = filters_->budget->reserveNodes(filterGraph.nodes.size());
  syncFilterPreparationStats();
  return accepted;
}

bool RendererDriver::reservePreparedFilterMaterialization(
    const components::FilterGraph& filterGraph) {
  const std::optional<std::uint64_t> imageBytes = ExistingFilterImageBytes(filterGraph);
  const std::uint64_t materializationBytes =
      !imageBytes.has_value() || *imageBytes > kMaximumPreparedFilterMaterializationBytes / 2u
          ? kMaximumPreparedFilterMaterializationBytes + 1u
          : *imageBytes * 2u;
  const bool accepted = filters_->budget->reserveMaterializationBytes(materializationBytes);
  syncFilterPreparationStats();
  return accepted;
}

std::optional<std::uint64_t> RendererDriver::reservePreparedFilterImage(Vector2i size) {
  const std::optional<std::uint64_t> bytes = BoundedRgbaBytes(size);
  if (!bytes.has_value() || !filters_->budget->reserveImageBytes(*bytes)) {
    syncFilterPreparationStats();
    return std::nullopt;
  }
  syncFilterPreparationStats();
  return bytes;
}

bool RendererDriver::reservePreparedFilterShadowTree(Registry& registry, Entity targetEntity) {
  const std::optional<std::size_t> entityCount =
      BoundedShadowTreeEntityCount(registry, targetEntity, kMaximumPreparedFilterShadowEntities);
  if (!entityCount.has_value()) {
    cssMaskWorkBudget_->recordRefusal();
    return false;
  }
  const bool accepted = filters_->budget->reserveShadowEntities(*entityCount);
  syncFilterPreparationStats();
  if (!accepted) {
    cssMaskWorkBudget_->recordRefusal();
  }
  return accepted;
}

bool RendererDriver::reserveRebuiltFilterShadowEntities(std::size_t count) {
  const bool accepted = filters_->budget->reserveRebuiltShadowEntities(count);
  syncFilterPreparationStats();
  if (!accepted) {
    cssMaskWorkBudget_->recordRefusal();
  }
  return accepted;
}

std::shared_ptr<const std::vector<std::uint8_t>> RendererDriver::adoptPreparedFilterSnapshot(
    RendererBitmap snapshot, std::uint64_t reservedBytes, Registry& registry) {
  const std::optional<std::uint64_t> actualBytes = BoundedRgbaBytes(snapshot.dimensions);
  if (!HasCompleteSnapshotRows(snapshot) || !actualBytes.has_value() ||
      *actualBytes > reservedBytes) {
    return nullptr;
  }
  const std::size_t tightRowBytes = static_cast<std::size_t>(snapshot.dimensions.x) * 4u;
  if (snapshot.rowBytes == tightRowBytes) {
    return GetDriverComputedFilterResourceBudget(registry).adoptImage(std::move(snapshot.pixels));
  }
  std::vector<uint8_t> tightPixels(tightRowBytes * snapshot.dimensions.y);
  for (int y = 0; y < snapshot.dimensions.y; ++y) {
    std::memcpy(tightPixels.data() + y * tightRowBytes,
                snapshot.pixels.data() + y * snapshot.rowBytes, tightRowBytes);
  }
  return GetDriverComputedFilterResourceBudget(registry).adoptImage(std::move(tightPixels));
}

void RendererDriver::adoptPreparedFilterRaster(RendererInterface& offscreen,
                                               components::filter_primitive::Image& image,
                                               std::uint64_t reservedBytes, Registry& registry) {
  if (!renderer_.supportsTextureSnapshotCompositing()) {
    RendererBitmap snapshot = offscreen.takeSnapshot();
    const Vector2i snapshotDimensions = snapshot.dimensions;
    image.imageData = adoptPreparedFilterSnapshot(std::move(snapshot), reservedBytes, registry);
    if (image.imageData) {
      image.imageWidth = snapshotDimensions.x;
      image.imageHeight = snapshotDimensions.y;
    }
    return;
  }

  // INVARIANT: The consumer samples the offscreen target where it was rendered; a failed capture is
  // not read back instead.
  std::shared_ptr<const RendererTextureSnapshot> texture = offscreen.takeTextureSnapshot();
  if (!texture || texture->alphaType() != AlphaType::Premultiplied) {
    return;
  }
  const std::optional<std::uint64_t> actualBytes = BoundedRgbaBytes(texture->dimensions());
  if (!actualBytes.has_value() || *actualBytes > reservedBytes) {
    return;
  }
  std::shared_ptr<const void> charge =
      GetDriverComputedFilterResourceBudget(registry).admitExternalImage(*actualBytes);
  if (!charge) {
    return;
  }
  // INVARIANT: Members are destroyed in reverse order, so the texture is released before its
  // charge, as the byte path frees its pixels before their reservation.
  struct ChargedTexture {
    std::shared_ptr<const void> charge;
    std::shared_ptr<const RendererTextureSnapshot> texture;
  };
  auto charged =
      std::make_shared<const ChargedTexture>(ChargedTexture{std::move(charge), std::move(texture)});
  const RendererTextureSnapshot* snapshot = charged->texture.get();
  image.imageWidth = snapshot->dimensions().x;
  image.imageHeight = snapshot->dimensions().y;
  image.imageTexture = std::shared_ptr<const RendererTextureSnapshot>(std::move(charged), snapshot);
}

std::optional<RendererFilterPreparedImage> RendererDriver::findPreparedFilterImage(
    const RendererFilterImageCacheKey& key) {
  if (filters_->cacheWrites != nullptr) {
    const auto pending = std::ranges::find_if(
        *filters_->cacheWrites, [&](const auto& entry) { return entry.key.matches(key); });
    if (pending != filters_->cacheWrites->end()) {
      return pending->image;
    }
  }
  return filters_->budget->findCachedImage(key);
}

void RendererDriver::stagePreparedFilterImage(RendererFilterImageCacheKey key,
                                              RendererFilterPreparedImage image,
                                              std::uint64_t bytes) {
  if (filters_->cacheWrites == nullptr) {
    filters_->budget->storeCachedImage(std::move(key), std::move(image), bytes);
    return;
  }
  if (auto existing = std::ranges::find_if(
          *filters_->cacheWrites, [&](const auto& entry) { return entry.key.matches(key); });
      existing != filters_->cacheWrites->end()) {
    *existing = PreparedFilterImageCacheWrite{std::move(key), std::move(image), bytes};
  } else {
    filters_->cacheWrites->push_back(
        PreparedFilterImageCacheWrite{std::move(key), std::move(image), bytes});
  }
}

bool RendererDriver::beginPreparedFilterImageCacheWrites() {
  if (filters_->cacheWrites != nullptr) {
    return false;
  }
  filters_->ownedCacheWrites.clear();
  filters_->cacheWrites = &filters_->ownedCacheWrites;
  return true;
}

void RendererDriver::finishPreparedFilterImageCacheWrites(bool commit, bool ownsCacheWrites) {
  if (!ownsCacheWrites) {
    return;
  }
  UTILS_RELEASE_ASSERT(filters_->cacheWrites == &filters_->ownedCacheWrites);
  if (commit) {
    for (PreparedFilterImageCacheWrite& entry : filters_->ownedCacheWrites) {
      filters_->budget->storeCachedImage(std::move(entry.key), std::move(entry.image), entry.bytes);
    }
  }
  filters_->ownedCacheWrites.clear();
  filters_->cacheWrites = nullptr;
}

bool RendererDriver::reusePreparedFilterImage(const RendererFilterImageCacheKey& key,
                                              components::filter_primitive::Image& image) {
  const std::optional<RendererFilterPreparedImage> cached = findPreparedFilterImage(key);
  if (!cached.has_value()) {
    return false;
  }
  observePreparedFilterImageDocument(key.source.document);
  ApplyPreparedFilterImage(*cached, image);
  return true;
}

void RendererDriver::publishPreparedFilterImage(RendererFilterImageCacheKey key,
                                                const components::filter_primitive::Image& image,
                                                std::uint64_t bytes) {
  if (image.hasPreparedImage()) {
    stagePreparedFilterImage(std::move(key), PreparedFilterImage(image), bytes);
  }
}

bool RendererDriver::beginPreparedFilterImageDependencyObservation(
    PreparedFilterImageDependencyObservation& observation) {
  const bool ownsObservations = filters_->observations == nullptr;
  if (ownsObservations) {
    filters_->ownedObservations.clear();
    filters_->observations = &filters_->ownedObservations;
  }
  filters_->observations->push_back(&observation);
  observation.refusalsBefore = cssMaskWorkBudget_->refusals;
  return ownsObservations;
}

void RendererDriver::finishPreparedFilterImageDependencyObservation(
    PreparedFilterImageDependencyObservation& observation, bool ownsObservations) {
  UTILS_RELEASE_ASSERT(filters_->observations != nullptr);
  UTILS_RELEASE_ASSERT(!filters_->observations->empty());
  UTILS_RELEASE_ASSERT(filters_->observations->back() == &observation);
  filters_->observations->pop_back();
  if (ownsObservations) {
    UTILS_RELEASE_ASSERT(filters_->observations->empty());
    filters_->ownedObservations.clear();
    filters_->observations = nullptr;
  }
}

void RendererDriver::finishPreparedFilterImageCandidate(
    PreparedFilterImageDependencyObservation& observation, bool ownsObservations,
    RendererFilterImageCacheKey key, const components::filter_primitive::Image& image,
    std::uint64_t bytes) {
  finishPreparedFilterImageDependencyObservation(observation, ownsObservations);
  if (!image.hasPreparedImage()) {
    cssMaskWorkBudget_->recordRefusal();
  }
  // INVARIANT: An image that lost content to a limit is not kept. A later frame would draw it
  // without a refusal, and a mask that contains it would show what the missing content hides.
  if (!observation.cannotReuse && cssMaskWorkBudget_->refusals == observation.refusalsBefore) {
    publishPreparedFilterImage(std::move(key), image, bytes);
  }
}

void RendererDriver::observePreparedFilterImageDocument(const std::weak_ptr<const void>& document) {
  if (filters_->observations == nullptr) {
    return;
  }
  for (PreparedFilterImageDependencyObservation* observation : *filters_->observations) {
    if (observation != nullptr && (observation->rootDocument.owner_before(document) ||
                                   document.owner_before(observation->rootDocument))) {
      observation->cannotReuse = true;
    }
  }
}

bool RendererDriver::configureFilterStages(std::vector<components::FilterGraph>& stages,
                                           const Box2d& viewBox,
                                           const std::optional<Box2d>& elementBounds) {
  for (components::FilterGraph& graph : stages) {
    if (!reservePreparedFilterGraph(graph)) {
      return false;
    }
    graph.primitiveViewport = viewBox;
    graph.paintBoundingBox = elementBounds;
    if (graph.primitiveUnits == PrimitiveUnits::ObjectBoundingBox) {
      graph.elementBoundingBox = elementBounds;
    }
    if (viewBox.width() > 0 && viewBox.height() > 0) {
      graph.userToPixelScale =
          Vector2d(renderingSize_.x / viewBox.width(), renderingSize_.y / viewBox.height());
    }
  }
  return true;
}

bool RendererDriver::materializeFilterStages(std::vector<components::FilterGraph>& stages,
                                             Registry& registry, Entity entity) {
  // INVARIANT: All configuration was copied before feImage preparation can mutate instance storage.
  for (components::FilterGraph& graph : stages) {
    preRenderSvgFeImages(graph, registry, entity);
    preRenderFeImageFragments(graph, registry, entity, graph.filterRegion);
    if (!reservePreparedFilterMaterialization(graph)) {
      return false;
    }
  }
  return true;
}

namespace {

/// Content an instance draws again out of draw order: mask and marker content, which the driver
/// replays at the referencing instance. Pattern content draws into its own tile surface instead.
struct ReplayedContent {
  int replayedAt = 0;  ///< Draw order of the referencing instance.
  int first = 0;       ///< Draw order of the first instance of the content.
  int last = 0;        ///< Draw order of the last instance of the content.
};

/// Collect every mask and marker content range and the instance that replays it.
std::vector<ReplayedContent> CollectReplayedContent(Registry& registry) {
  std::vector<ReplayedContent> replays;
  const auto add = [&](int replayedAt, const std::optional<components::SubtreeInfo>& content) {
    if (!content) {
      return;
    }
    const auto* first =
        registry.try_get<components::RenderingInstanceComponent>(content->firstRenderedEntity);
    const auto* last =
        registry.try_get<components::RenderingInstanceComponent>(content->lastRenderedEntity);
    if (first == nullptr || last == nullptr) {
      return;
    }
    replays.push_back({replayedAt, first->drawOrder, last->drawOrder});
  };
  for (auto&& [entity, instance] :
       std::as_const(registry).view<const components::RenderingInstanceComponent>().each()) {
    if (instance.mask) {
      add(instance.drawOrder, instance.mask->subtreeInfo);
      for (const auto& layer : instance.mask->layers()) {
        add(instance.drawOrder, layer.subtreeInfo);
      }
    }
    for (const auto* marker : {&instance.markerStart, &instance.markerMid, &instance.markerEnd}) {
      if (marker->has_value()) {
        add(instance.drawOrder, (*marker)->subtreeInfo);
      }
    }
  }
  return replays;
}

/// Treat every instance that replays content containing turbulence as containing it, repeating
/// until stable, since replayed content can itself replay content.
void AddReplayedTurbulence(std::vector<int>& turbulenceDrawOrders,
                           const std::vector<ReplayedContent>& replays) {
  const auto contains = [&](int drawOrder) {
    return std::find(turbulenceDrawOrders.begin(), turbulenceDrawOrders.end(), drawOrder) !=
           turbulenceDrawOrders.end();
  };
  for (bool changed = true; changed;) {
    changed = false;
    for (const ReplayedContent& replay : replays) {
      const bool replaysTurbulence = std::any_of(
          turbulenceDrawOrders.begin(), turbulenceDrawOrders.end(),
          [&](int drawOrder) { return drawOrder >= replay.first && drawOrder <= replay.last; });
      if (replaysTurbulence && !contains(replay.replayedAt)) {
        turbulenceDrawOrders.push_back(replay.replayedAt);
        changed = true;
      }
    }
  }
}

/// Whether a single draw uses a vector path and paint independent of the device raster.
bool SupportsFilterSpacePaint(Registry& registry,
                              const components::RenderingInstanceComponent& instance) {
  if (std::holds_alternative<components::PaintResolvedReference>(instance.resolvedFill) ||
      std::holds_alternative<components::PaintResolvedReference>(instance.resolvedStroke)) {
    return false;
  }
  const EntityHandle styleHandle = instance.styleHandle(registry);
  const auto* style = styleHandle.try_get<components::ComputedStyleComponent>();
  return style != nullptr && style->properties() &&
         style->properties()->vectorEffect.getOr(VectorEffect::None) == VectorEffect::None &&
         components::ShapeSystem::geometryHandle(styleHandle)
             .all_of<components::ComputedPathComponent>();
}

/// Whether a draw replays or clips other geometry within the active capture.
bool HasFilterCaptureSubtreeEffects(const components::RenderingInstanceComponent& instance) {
  return instance.clipRect || instance.hasClipPath() || instance.mask || instance.markerStart ||
         instance.markerMid || instance.markerEnd;
}

/// Complex layers, resource subtrees and device-dependent paint keep the existing capture.
bool SupportsFilterSpaceVectorCapture(Registry& registry,
                                      const components::RenderingInstanceComponent& instance) {
  if (HasFilterCaptureSubtreeEffects(instance) || instance.isShadow(registry) ||
      (instance.isolatedLayer && !instance.resolvedFilter)) {
    return false;
  }
  const auto* type = instance.dataHandle(registry).try_get<components::ElementTypeComponent>();
  return (type != nullptr && type->type() == ElementType::G) ||
         SupportsFilterSpacePaint(registry, instance);
}

/// Whether a single-stage transformed blur can paint its own source in filter space.
bool IsFilterSpaceCaptureCandidate(Registry& registry, const Transform2d& surfaceFromCanvas,
                                   Entity entity, const components::FilterGraph& graph) {
  if (graph.keepsViewportAlignedCapture) {
    return false;
  }
  const auto& instance = registry.get<components::RenderingInstanceComponent>(entity);
  const Transform2d deviceFromFilter = instance.worldFromEntityTransform * surfaceFromCanvas;
  return UsesTransformedBlurPath(graph, graph.filterRegion, deviceFromFilter,
                                 /*fullExecutionFits=*/true) &&
         FilterOutputIsBlurred(graph, FilterDeviceAxisScale(deviceFromFilter)) &&
         SupportsFilterSpaceVectorCapture(registry, instance);
}

components::FilterGraph* FindEligibleSingleFilterCapture(
    std::unordered_map<Entity, std::vector<components::FilterGraph>>& preparedGraphs,
    Entity entity) {
  const auto it = preparedGraphs.find(entity);
  if (it == preparedGraphs.end() || it->second.size() != 1 ||
      !it->second.front().canCaptureSourceInFilterSpace) {
    return nullptr;
  }
  return &it->second.front();
}

/// Validate tentative captures in draw order. A nested filter rules out the enclosing
/// capture before its own range starts, so only one range can remain eligible at a time.
void RejectBlockedFilterCaptureRanges(
    Registry& registry,
    std::unordered_map<Entity, std::vector<components::FilterGraph>>& preparedGraphs) {
  components::FilterGraph* active = nullptr;
  int lastDrawOrder = 0;
  // INVARIANT: RenderingContext sorts this entire storage, including replayed content, by draw
  // order. This pass only reads the storage. It must also see descendants outside any draw slice.
  const auto* storage = std::as_const(registry).storage<components::RenderingInstanceComponent>();
  if (storage == nullptr) {
    return;
  }
  for (const auto& instance : *storage) {
    if (active && instance.drawOrder > lastDrawOrder) {
      active = nullptr;
    }
    if (active &&
        (instance.resolvedFilter || !SupportsFilterSpaceVectorCapture(registry, instance))) {
      active->canCaptureSourceInFilterSpace = false;
      active = nullptr;
    }
    if (instance.resolvedFilter) {
      if (auto* candidate = FindEligibleSingleFilterCapture(preparedGraphs,
                                                            entt::to_entity(*storage, instance))) {
        active = candidate;
        lastDrawOrder = SubtreeLastDrawOrder(registry, instance);
      }
    }
  }
}

void MarkFilterSpaceVectorCaptures(
    Registry& registry, const Transform2d& surfaceFromCanvas,
    std::unordered_map<Entity, std::vector<components::FilterGraph>>& preparedGraphs) {
  bool hasCandidate = false;
  for (auto& [entity, stages] : preparedGraphs) {
    if (stages.size() == 1) {
      auto& graph = stages.front();
      graph.canCaptureSourceInFilterSpace =
          IsFilterSpaceCaptureCandidate(registry, surfaceFromCanvas, entity, graph);
      hasCandidate |= graph.canCaptureSourceInFilterSpace;
    }
  }
  if (hasCandidate) {
    RejectBlockedFilterCaptureRanges(registry, preparedGraphs);
  }
}

/// Mark every prepared filter layer that contains feTurbulence, or encloses a filter layer that
/// does, directly or through replayed mask or marker content, to keep its input capture aligned
/// with the viewport. Both backends size feTurbulence stitchTiles periods from the capture raster
/// extent, so an input margin on any enclosing layer, or on an outer stage of the same element,
/// would change stitched tile dimensions. Stages of one element nest, and a
/// descendant's draw order lies within its ancestor's subtree range.
void MarkViewportAlignedFilterCaptures(
    Registry& registry,
    std::unordered_map<Entity, std::vector<components::FilterGraph>>& preparedGraphs) {
  std::vector<int> turbulenceDrawOrders;
  for (const auto& [entity, stages] : preparedGraphs) {
    if (std::any_of(stages.begin(), stages.end(), components::FilterGraphHasTurbulence)) {
      turbulenceDrawOrders.push_back(
          registry.get<components::RenderingInstanceComponent>(entity).drawOrder);
    }
  }
  if (turbulenceDrawOrders.empty()) {
    return;
  }
  AddReplayedTurbulence(turbulenceDrawOrders, CollectReplayedContent(registry));
  for (auto& [entity, stages] : preparedGraphs) {
    const auto& instance = registry.get<components::RenderingInstanceComponent>(entity);
    const auto* last =
        registry.try_get<components::RenderingInstanceComponent>(instance.subtreeLastEntity);
    const int lastDrawOrder = last != nullptr ? last->drawOrder : instance.drawOrder;
    const bool enclosesTurbulence =
        std::any_of(turbulenceDrawOrders.begin(), turbulenceDrawOrders.end(), [&](int drawOrder) {
          return drawOrder >= instance.drawOrder && drawOrder <= lastDrawOrder;
        });
    for (components::FilterGraph& stage : stages) {
      stage.keepsViewportAlignedCapture = stage.keepsViewportAlignedCapture || enclosesTurbulence;
    }
  }
}

/// Whether \p stages has a CSS filter function that can move content from outside the surface into
/// view.
bool ReadsPastSurface(std::span<const components::FilterGraph> stages,
                      const Transform2d& deviceFromFilter) {
  return std::ranges::any_of(stages, [&](const components::FilterGraph& stage) {
    if (stage.filterRegion) {
      return false;
    }
    const Vector2d reach = ComputeFilterInputMargin(stage, deviceFromFilter).pixels;
    return reach.x > 0.0 || reach.y > 0.0;
  });
}

/// Set the content bounds of every stage without a region. The first stage filters \p input, and
/// each later one filters the output of the stage before it.
void AssignStageContentBounds(std::span<components::FilterGraph> stages, Box2d input) {
  for (components::FilterGraph& stage : stages) {
    if (stage.filterRegion) {
      input = *stage.filterRegion;
      continue;
    }
    // INVARIANT: Neighboring functions are one stage, so the stage before this one, if any, has a
    // region that holds all of its output.
    stage.contentBounds = input;
  }
}

/// Measure what the CSS filter functions of \p filtered read past the surface, so that a renderer
/// can enlarge their rasters. Costs nothing for filters that read only their own pixel.
void MeasureFunctionContent(
    Registry& registry, std::span<const Entity> entities, std::span<const Entity> filtered,
    const Transform2d& surfaceFromCanvas,
    const renderer_detail::FilterObjectBoundsSource& objectBounds,
    std::unordered_map<Entity, std::vector<components::FilterGraph>>& preparedGraphs) {
  const auto deviceFromFilter = [&](Entity entity) {
    return registry.get<components::RenderingInstanceComponent>(entity).worldFromEntityTransform *
           surfaceFromCanvas;
  };
  std::vector<Entity> measured;
  std::ranges::copy_if(filtered, std::back_inserter(measured), [&](Entity entity) {
    const auto it = preparedGraphs.find(entity);
    return it != preparedGraphs.end() && ReadsPastSurface(it->second, deviceFromFilter(entity));
  });
  const std::vector<Box2d> inputs =
      renderer_detail::MeasureFilterInputs(registry, entities, measured, objectBounds);
  for (std::size_t i = 0; i < measured.size(); ++i) {
    AssignStageContentBounds(preparedGraphs[measured[i]], inputs[i]);
  }
}

}  // namespace

void RendererDriver::prepareFilterGraphs(Registry& registry, std::span<const Entity> entities) {
  // INVARIANT: Iterate a caller-provided snapshot of entity IDs so that mid-loop storage mutation
  // (from `createFeImageShadowTree` inside `preRenderFeImageFragments`) cannot invalidate the
  // iteration. Each iteration re-reads the component from storage via `storage.get(entity)`, so
  // references are re-bound after any previous iteration's mutation.
  const auto filtered = VisibleFilteredEntities(registry, entities);
  for (const Entity entity : filtered) {
    const std::uint64_t refusalsBefore = cssMaskWorkBudget_->refusals;
    const bool prepared = prepareFilterGraph(registry, entity);
    if (!prepared || cssMaskWorkBudget_->refusals != refusalsBefore ||
        LacksFilterAnimation(registry, entity)) {
      filters_->withLostContent.insert(entity);
    } else {
      filters_->withLostContent.erase(entity);
    }
    // INVARIANT: What a filter lost counts where its element is drawn, see `pushFilterLoss`. A mask
    // can be open now that does not show the element.
    cssMaskWorkBudget_->refusals = refusalsBefore;
  }
  MarkViewportAlignedFilterCaptures(registry, filters_->graphs);
  MarkFilterSpaceVectorCaptures(registry, surfaceFromCanvasTransform_, filters_->graphs);
  MeasureFunctionContent(
      registry, entities, filtered, surfaceFromCanvasTransform_,
      [&](Entity entity, const components::RenderingInstanceComponent& instance) {
        return filterObjectBounds(registry, entity, instance);
      },
      filters_->graphs);
}

bool RendererDriver::prepareFilterGraph(Registry& registry, Entity entity) {
  const auto* instance = registry.try_get<components::RenderingInstanceComponent>(entity);
  if (!instance || !instance->resolvedFilter.has_value()) {
    return true;
  }
  const bool admitted = filters_->budget->beginGraph();
  syncFilterPreparationStats();
  if (!admitted) {
    return false;
  }
  const auto& style = instance->styleHandle(registry).get<components::ComputedStyleComponent>();
  if (!style.properties()) {
    return true;
  }
  // INVARIANT: Even an empty/unsupported URL graph has completed its preparation attempt.
  // Preserve any referenced-font dependencies until the render tree or prepared pixels are
  // invalidated.
  const CapturePaintFontDependencies captureFontDependencies(registry, entity,
                                                             /*preparesReferences=*/true);

  const Box2d filterViewBox = components::LayoutSystem().getViewBox(instance->dataHandle(registry));
  const FontMetrics filterFontMetrics = components::LayoutSystem::resolveFontMetrics(
      registry, instance->styleHandle(registry).entity(), filterViewBox);

  const std::optional<Box2d> elementBounds = filterObjectBounds(registry, entity, *instance);
  FilterStageResult result = resolveFilterStages(
      registry, instance->resolvedFilter.value(), *instance,
      ResolvedCurrentColor(*style.properties()), filterViewBox, filterFontMetrics, elementBounds);
  if (result.status == FilterStageStatus::PrimitiveLimitExceeded) {
    if (result.needsWarning) {
      ReportRenderWarning(
          warningSink_, verbose_,
          ParseDiagnostic::Warning("Filter primitive limit exceeded", FileOffset::Offset(0)));
    }
    filters_->graphs[entity] = {};
    return false;
  }
  if (result.status != FilterStageStatus::Resolved ||
      !configureFilterStages(result.stages, filterViewBox, elementBounds) ||
      !materializeFilterStages(result.stages, registry, entity)) {
    return false;
  }
  filters_->graphs[entity] = std::move(result.stages);
  return true;
}

std::optional<Box2d> RendererDriver::filterObjectBounds(
    Registry& registry, Entity entity, const components::RenderingInstanceComponent& instance) {
  return FilterResolvesAgainstObjectBounds(registry, *instance.resolvedFilter)
             ? objectBoundingBox(registry, entity)
             : std::nullopt;
}

void RendererDriver::materializeSvgFeImage(SVGDocument& subDocument,
                                           components::filter_primitive::Image& image,
                                           RendererFilterImageCacheKey cacheKey,
                                           Vector2i targetSize, std::uint64_t imageBytes,
                                           Registry& hostRegistry, Entity hostEntity) {
  {
    // INVARIANT: Key lookup and consumption of a hit must see the same revision. Leave the access
    // scope before asking the backend to allocate an offscreen target.
    const auto access = subDocument.writeAccess();
    SetFilterImageSourceRevision(cacheKey, subDocument.registry());
    if (reusePreparedFilterImage(cacheKey, image)) {
      image.svgSubDocument.reset();
      return;
    }
  }

  auto offscreen = renderer_.createOffscreenInstance();
  if (!offscreen) {
    if (verbose_) {
      std::cerr << "[preRenderSvgFeImages] Backend does not support offscreen rendering\n";
    }
    cssMaskWorkBudget_->recordRefusal();
    return;
  }

  PreparedFilterImageDependencyObservation dependencyObservation{.rootDocument =
                                                                     cacheKey.source.document};
  const bool ownsDependencyObservations =
      beginPreparedFilterImageDependencyObservation(dependencyObservation);

  RenderViewport viewport;
  viewport.size = Vector2d(targetSize.x, targetSize.y);
  viewport.devicePixelRatio = 1.0;
  offscreen->beginFrame(viewport);

  RendererDriver subDriver(*offscreen, verbose_, nullptr, externalUseStyleWork_, warningSink_);
  subDriver.renderingSize_ = targetSize;
  subDriver.openOffscreenReferences_ = openOffscreenReferences_;
  subDriver.filters_->budget = filters_->budget;
  subDriver.filters_->cacheWrites = filters_->cacheWrites;
  subDriver.filters_->observations = filters_->observations;
  subDriver.clipGeometryCopyBudget_ = clipGeometryCopyBudget_;
  subDriver.cssMaskWorkBudget_ = cssMaskWorkBudget_;
  subDriver.activeCancelPoll_ = activeCancelPoll_;
  subDriver.securityStats_ = securityStats_;
  (void)fontCollectionCache();
  subDriver.fontCollectionCache_ = fontCollectionCache_;
  if (!activeFontSubDocuments_) {
    activeFontSubDocuments_ = std::make_shared<std::vector<const DocumentState*>>();
    visitedFontSubDocuments_ = std::make_shared<std::vector<const DocumentState*>>();
  }
  subDriver.activeFontSubDocuments_ = activeFontSubDocuments_;
  subDriver.visitedFontSubDocuments_ = visitedFontSubDocuments_;
  {
    // INVARIANT: Allocation can yield to an editor. Bind publication to the revision actually
    // rendered, under the same reentrant access as drawSubDocument. A canvas-only layout update has
    // its own occurrence dimensions in the key. Other changes during drawing preclude reuse.
    const auto access = subDocument.writeAccess();
    SetFilterImageSourceRevision(cacheKey, subDocument.registry());
    // INVARIANT: Draw in user units, as for an <image>, so that layout and media queries do not
    // depend on the size of the raster.
    const Vector2d userSize = cacheKey.media.viewportSize;
    const Transform2d rasterFromUser =
        Transform2d::Scale(Vector2d(targetSize.x, targetSize.y) / userSize);
    offscreen->setTransform(rasterFromUser);
    subDriver.drawSubDocument(subDocument, cacheKey.media.settings, Box2d::WithSize(userSize),
                              image.preserveAspectRatio, rasterFromUser, hostRegistry, hostEntity);
    const auto rendered = cacheKey.source;
    SetFilterImageSourceRevision(cacheKey, subDocument.registry());
    if (!rendered.matches(cacheKey.source)) {
      dependencyObservation.cannotReuse = true;
    }
  }
  offscreen->endFrame();
  adoptPreparedFilterRaster(*offscreen, image, imageBytes, hostRegistry);
  finishPreparedFilterImageCandidate(dependencyObservation, ownsDependencyObservations,
                                     std::move(cacheKey), image, imageBytes);

  image.svgSubDocument.reset();
}

void RendererDriver::preRenderSvgFeImages(components::FilterGraph& filterGraph, Registry& registry,
                                          Entity hostEntity) {
  for (auto& node : filterGraph.nodes) {
    auto* imageNode = std::get_if<components::filter_primitive::Image>(&node.primitive);
    if (imageNode && imageNode->refusedByLimit) {
      cssMaskWorkBudget_->recordRefusal();
    }
    if (!imageNode || !imageNode->svgSubDocument || imageNode->hasPreparedImage()) {
      continue;
    }

    SamplePreparedImageDimensions(filterGraph, node, registry);
    SVGDocument subDoc = SVGDocument::CreateFromHandle(imageNode->svgSubDocument);
    const std::optional<Vector2d> userSize = resolveFeImageSubregionSize(filterGraph, node);
    const std::optional<Vector2d> desiredSize =
        resolveFeImageDesiredPixelSize(filterGraph, userSize);
    if (!desiredSize.has_value()) {
      imageNode->svgSubDocument.reset();
      continue;
    }
    const std::uint64_t affordableBytes = AffordableFeImageBytes(filterGraph, *filters_->budget);
    const std::optional<Vector2i> fittedSize =
        FitFilterImageSizeToBudget(*desiredSize, affordableBytes);
    std::optional<std::uint64_t> imageBytes;
    if (fittedSize.has_value()) {
      imageBytes = reservePreparedFilterImage(*fittedSize);
    } else {
      (void)filters_->budget->reserveImageBytes(kMaximumPreparedFilterImageBytes + 1u);
      syncFilterPreparationStats();
    }
    if (!imageBytes.has_value()) {
      cssMaskWorkBudget_->recordRefusal();
      auto& paint = registry.get_or_emplace<components::FontPaintDependenciesComponent>(hostEntity);
      paint.resourceLimit = true;
      imageNode->svgSubDocument.reset();
      continue;
    }
    const Vector2i targetSize = *fittedSize;

    RendererFilterImageCacheKey cacheKey{
        .kind = RendererFilterImageCacheKey::Kind::SvgDocument,
        .textureCompositing = renderer_.supportsTextureSnapshotCompositing(),
        .host = FilterImageDocumentRevision(registry),
        .hostIdentity = entt::to_integral(hostEntity),
        .rasterSize = targetSize,
        .windowSize = targetSize,
        .userToPixelScale = filterGraph.userToPixelScale,
        .preserveAspectRatio = imageNode->preserveAspectRatio,
        .media = {components::DocumentMediaEnvironment(registry).settings, *userSize},
        .activeDocuments = ActiveFilterImageDocumentRevisions(activeFontSubDocuments_),
        .openOffscreenReferences = openOffscreenReferences_,
    };
    materializeSvgFeImage(subDoc, *imageNode, std::move(cacheKey), targetSize, *imageBytes,
                          registry, hostEntity);
    if (imageNode->hasPreparedImage()) {
      // INVARIANT: The raster covers the whole subregion and has the aspect ratio applied already.
      imageNode->preserveAspectRatio = PreserveAspectRatio::None();
    }
  }
}

namespace {

/// RAII scope guarding a filtered host entity (and its light entity when shadowed) in the active
/// feImage recursion stack so cycles returning to the host drop only the cycle-closing link.
class ScopedFeImageHostGuard {
public:
  ScopedFeImageHostGuard(std::vector<entt::id_type>* guard, const Registry& registry,
                         Entity hostEntity)
      : guard_(guard) {
    if (guard_ == nullptr || hostEntity == entt::null) {
      return;
    }
    insertId(entt::to_integral(hostEntity));
    if (const auto* shadow = registry.try_get<components::ShadowEntityComponent>(hostEntity);
        shadow && shadow->lightEntity != entt::null) {
      insertId(entt::to_integral(shadow->lightEntity));
    }
  }

  ScopedFeImageHostGuard(const ScopedFeImageHostGuard&) = delete;
  ScopedFeImageHostGuard& operator=(const ScopedFeImageHostGuard&) = delete;
  ScopedFeImageHostGuard(ScopedFeImageHostGuard&&) = delete;
  ScopedFeImageHostGuard& operator=(ScopedFeImageHostGuard&&) = delete;

  ~ScopedFeImageHostGuard() {
    for (auto it = inserted_.rbegin(); it != inserted_.rend(); ++it) {
      VectorEraseValue(*guard_, *it);
    }
  }

private:
  void insertId(entt::id_type id) {
    if (!VectorContains(*guard_, id)) {
      guard_->push_back(id);
      inserted_.push_back(id);
    }
  }

  std::vector<entt::id_type>* guard_ = nullptr;
  std::vector<entt::id_type> inserted_;
};

/// A visible `<feImage>` target can be drawn directly only when it was laid out in the same
/// viewport as the filtered element; otherwise it needs an offscreen shadow copy at the host's
/// place so percentages resolve against the filtered element's viewport.
bool CanReuseVisibleFeImageTarget(Registry& registry, Entity hostEntity, Entity targetEntity) {
  if (!registry.all_of<components::RenderingInstanceComponent>(targetEntity)) {
    return false;
  }
  components::LayoutSystem layout;
  return layout.getViewBoxAround(EntityHandle(registry, targetEntity)) ==
         layout.getViewBoxAround(EntityHandle(registry, hostEntity));
}

/// A cached raster replaces drawing, not the construction of the fragment's style and
/// instance tree. A full rebuild can discard the offscreen branch without changing the
/// document revision. Let the ordinary preparation path rebuild it on the next draw.
std::optional<std::uint64_t> PreparedFragmentRoot(Registry& registry, Entity host, Entity target) {
  if (CanReuseVisibleFeImageTarget(registry, host, target)) {
    return entt::to_integral(target);
  }
  if (const auto* shadow = registry.try_get<components::ComputedShadowTreeComponent>(host)) {
    for (const auto& branch : shadow->branches) {
      if (branch.branchType == components::ShadowBranchType::OffscreenFeImage &&
          branch.lightTarget == target && branch.shadowRoot() != entt::null &&
          registry.all_of<components::RenderingInstanceComponent>(branch.shadowRoot())) {
        return entt::to_integral(branch.shadowRoot());
      }
    }
  }
  return std::nullopt;
}

std::optional<std::pair<Entity, Entity>> ResolveFeImageSliceRange(
    Registry& registry, Entity hostEntity, Entity targetEntity, bool verbose,
    const std::function<bool(Registry&, Entity)>& reserveShadowTree,
    const std::function<bool(std::size_t)>& reserveRebuiltEntities) {
  if (CanReuseVisibleFeImageTarget(registry, hostEntity, targetEntity)) {
    const auto& targetInstance = registry.get<components::RenderingInstanceComponent>(targetEntity);
    const Entity lastEntity = targetInstance.subtreeLastEntity != entt::null
                                  ? targetInstance.subtreeLastEntity
                                  : targetEntity;
    return std::make_pair(targetEntity, lastEntity);
  }
  if (!reserveShadowTree(registry, targetEntity)) {
    return std::nullopt;
  }
  if (!registry.ctx().contains<components::RenderingContext>()) {
    registry.ctx().emplace<components::RenderingContext>(registry);
  }
  auto& renderCtx = registry.ctx().get<components::RenderingContext>();
  const auto shadowResult = renderCtx.createFeImageShadowTree(hostEntity, targetEntity, verbose);
  if (!shadowResult || !reserveRebuiltEntities(shadowResult->rebuiltEntities)) {
    return std::nullopt;
  }
  return std::make_pair(shadowResult->firstEntity, shadowResult->lastEntity);
}

}  // namespace

void RendererDriver::renderFeImageFragmentNode(
    components::FilterGraph& filterGraph, components::FilterNode& node,
    components::filter_primitive::Image& imageNode, Registry& registry, Entity hostEntity,
    Entity targetEntity, const std::optional<Box2d>& hostVisible,
    const std::optional<Box2d>& hostWidened, const std::optional<Box2d>& filterRegion) {
  const Transform2d canvasFromDocument =
      components::LayoutSystem().getCanvasFromDocumentTransform(registry);
  const FragmentRasterWindow window = resolveFragmentRasterWindow(
      filterGraph, node,
      FragmentWindowRequest{canvasFromDocument, renderingSize_, hostVisible, hostWidened,
                            AffordableFeImageBytes(filterGraph, *filters_->budget)});
  const std::optional<std::uint64_t> imageBytes = reservePreparedFilterImage(window.rasterSize);
  if (!imageBytes.has_value()) {
    cssMaskWorkBudget_->recordRefusal();
    imageNode.fragmentId = RcString();
    return;
  }

  const double rasterScaleX =
      static_cast<double>(window.rasterSize.x) / static_cast<double>(window.size.x);
  const double rasterScaleY =
      static_cast<double>(window.rasterSize.y) / static_cast<double>(window.size.y);
  imageNode.fragmentUserFromPixel = Transform2d::Scale(1.0 / rasterScaleX, 1.0 / rasterScaleY) *
                                    Transform2d::Translate(window.offset.x, window.offset.y) *
                                    canvasFromDocument.inverse();
  if (filterRegion.has_value()) {
    imageNode.fragmentRegionTopLeft = Vector2d(filterRegion->topLeft.x, filterRegion->topLeft.y);
  }

  std::vector<std::uint64_t> activeFragments;
  activeFragments.reserve(filters_->fragmentGuard->size());
  for (entt::id_type entity : *filters_->fragmentGuard) {
    activeFragments.push_back(static_cast<std::uint64_t>(entity));
  }
  const auto documentRevision = FilterImageDocumentRevision(registry);
  RendererFilterImageCacheKey cacheKey{
      .kind = RendererFilterImageCacheKey::Kind::Fragment,
      .textureCompositing = renderer_.supportsTextureSnapshotCompositing(),
      .host = documentRevision,
      .source = documentRevision,
      .hostIdentity = entt::to_integral(hostEntity),
      .sourceIdentity = entt::to_integral(targetEntity),
      .fragmentRoot = PreparedFragmentRoot(registry, hostEntity, targetEntity),
      .rasterSize = window.rasterSize,
      .windowOffset = window.offset,
      .windowSize = window.size,
      .sourceUserFromPixel = *imageNode.fragmentUserFromPixel,
      .userToPixelScale = filterGraph.userToPixelScale,
      .preserveAspectRatio = imageNode.preserveAspectRatio,
      .media = components::DocumentMediaEnvironment(registry),
      .activeDocuments = ActiveFilterImageDocumentRevisions(activeFontSubDocuments_),
      .activeFragments = std::move(activeFragments),
      .openOffscreenReferences = openOffscreenReferences_,
  };
  // INVARIANT: External <use> lends its inherited paints to this document without changing its
  // revision. The same target can have a different fill even in the next occurrence of this frame.
  const bool occurrenceStyled = registry.ctx().contains<components::ExternalUseStyleContext>();
  if (!occurrenceStyled && reusePreparedFilterImage(cacheKey, imageNode)) {
    imageNode.fragmentId = RcString();
    return;
  }

  auto offscreen = renderer_.createOffscreenInstance();
  if (!offscreen) {
    cssMaskWorkBudget_->recordRefusal();
    return;
  }

  const auto entityId = entt::to_integral(targetEntity);
  VectorInsertUnique(*filters_->fragmentGuard, entityId);

  const auto sliceRange = ResolveFeImageSliceRange(
      registry, hostEntity, targetEntity, verbose_,
      [this](Registry& reg, Entity target) { return reservePreparedFilterShadowTree(reg, target); },
      [this](std::size_t count) { return reserveRebuiltFilterShadowEntities(count); });
  if (!sliceRange.has_value()) {
    const auto* trees = registry.try_get<components::ComputedShadowTreeComponent>(hostEntity);
    if (trees && trees->isRefused(components::ShadowBranchType::OffscreenFeImage)) {
      cssMaskWorkBudget_->recordRefusal();
    }
    VectorEraseValue(*filters_->fragmentGuard, entityId);
    imageNode.fragmentId = RcString();
    return;
  }

  // INVARIANT: Publish with the resolved root, never the missing identity used for a cold lookup.
  cacheKey.fragmentRoot = entt::to_integral(sliceRange->first);
  PreparedFilterImageDependencyObservation dependencyObservation{
      .rootDocument = cacheKey.source.document, .cannotReuse = occurrenceStyled};
  const bool ownsDependencyObservations =
      beginPreparedFilterImageDependencyObservation(dependencyObservation);

  RenderViewport viewport;
  viewport.size = Vector2d(window.rasterSize.x, window.rasterSize.y);
  viewport.devicePixelRatio = 1.0;
  offscreen->beginFrame(viewport);

  RendererDriver subDriver(*offscreen, verbose_, nullptr, externalUseStyleWork_, warningSink_);
  subDriver.renderingSize_ = renderingSize_;
  subDriver.openOffscreenReferences_ = openOffscreenReferences_;
  subDriver.filters_->fragmentGuard = filters_->fragmentGuard;
  subDriver.filters_->fragmentDepth = filters_->fragmentDepth + 1;
  subDriver.filters_->budget = filters_->budget;
  subDriver.filters_->cacheWrites = filters_->cacheWrites;
  subDriver.filters_->observations = filters_->observations;
  subDriver.clipGeometryCopyBudget_ = clipGeometryCopyBudget_;
  subDriver.cssMaskWorkBudget_ = cssMaskWorkBudget_;
  subDriver.activeCancelPoll_ = activeCancelPoll_;
  subDriver.securityStats_ = securityStats_;
  (void)fontCollectionCache();
  subDriver.fontCollectionCache_ = fontCollectionCache_;

  subDriver.surfaceFromCanvasTransform_ =
      Transform2d::Translate(-window.offset.x, -window.offset.y) *
      Transform2d::Scale(rasterScaleX, rasterScaleY);
  subDriver.drawSurfaceSize_ = window.rasterSize;

  const std::vector<Entity> subEntities =
      CollectRenderingSlice(registry, sliceRange, /*excluded=*/{});
  subDriver.prepareFilterGraphs(registry, subEntities);
  {
    RenderingInstanceView subView(registry, subEntities);
    subDriver.traverseRange(subView, registry, sliceRange->first, sliceRange->second);
  }

  offscreen->endFrame();
  adoptPreparedFilterRaster(*offscreen, imageNode, *imageBytes, registry);
  finishPreparedFilterImageCandidate(dependencyObservation, ownsDependencyObservations,
                                     std::move(cacheKey), imageNode, *imageBytes);
  VectorEraseValue(*filters_->fragmentGuard, entityId);
  imageNode.fragmentId = RcString();
}

void RendererDriver::preRenderFeImageFragments(components::FilterGraph& filterGraph,
                                               Registry& registry, Entity hostEntity,
                                               const std::optional<Box2d>& filterRegion) {
  std::vector<entt::id_type> localGuard;
  const bool ownsGuard = (filters_->fragmentGuard == nullptr);
  if (ownsGuard) {
    filters_->fragmentGuard = &localGuard;
  }
  struct OwnedGuardReset {
    std::vector<entt::id_type>*& slot;
    bool owns;
    ~OwnedGuardReset() {
      if (owns) {
        slot = nullptr;
      }
    }
  } ownedGuardReset{filters_->fragmentGuard, ownsGuard};

  const ScopedFeImageHostGuard hostGuard(filters_->fragmentGuard, registry, hostEntity);
  const HostVisibleRegions hostVisible = hostVisibleUserRegions(
      registry, hostEntity, filterGraph, surfaceFromCanvasTransform_, cullingSurfaceSize());

  for (auto& node : filterGraph.nodes) {
    auto* imageNode = std::get_if<components::filter_primitive::Image>(&node.primitive);
    if (!imageNode || imageNode->fragmentId.empty() || imageNode->hasPreparedImage()) {
      continue;
    }
    const Entity targetEntity =
        components::FindAttachedEntityByFragment(registry, imageNode->fragmentId);
    if (targetEntity == entt::null ||
        VectorContains(*filters_->fragmentGuard, entt::to_integral(targetEntity))) {
      imageNode->fragmentId = RcString();
      continue;
    }
    if (filters_->fragmentDepth >= kMaxFeImageFragmentDepth) {
      cssMaskWorkBudget_->recordRefusal();
      imageNode->fragmentId = RcString();
      continue;
    }
    renderFeImageFragmentNode(filterGraph, node, *imageNode, registry, hostEntity, targetEntity,
                              hostVisible.visible, hostVisible.widened, filterRegion);
  }
}

}  // namespace donner::svg
