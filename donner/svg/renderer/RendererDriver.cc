#include "donner/svg/renderer/RendererDriver.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <functional>
#include <initializer_list>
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
#include "donner/svg/components/AttributePayload.h"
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
#include "donner/svg/components/animation/AnimatedValuesComponent.h"
#include "donner/svg/components/filter/FilterGraph.h"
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
#include "donner/svg/components/resources/SubDocumentCache.h"
#include "donner/svg/components/shadow/ComputedShadowTreeComponent.h"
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
#include "donner/svg/components/text/TextCopyBytes.h"
#include "donner/svg/components/text/TextRootComponent.h"
#include "donner/svg/core/FontMetricsProvider.h"
#include "donner/svg/core/ImageRendering.h"
#include "donner/svg/core/NonScalingStroke.h"
#include "donner/svg/core/Overflow.h"
#include "donner/svg/core/SupportedColorSchemes.h"
#include "donner/svg/graph/Reference.h"
#include "donner/svg/properties/PaintServer.h"
#include "donner/svg/renderer/CssMaskImage.h"
#include "donner/svg/renderer/DashWork.h"
#include "donner/svg/renderer/ExternalUseStyleRetention.h"
#include "donner/svg/renderer/ImageSampling.h"
#include "donner/svg/renderer/ImportedGradients.h"
#include "donner/svg/renderer/PaintLoss.h"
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

/// Normalizes `-0.0` to `+0.0` for cache-key equality and hashing.
double NormalizeCacheZero(double value) {
  return value == 0.0 ? 0.0 : value;
}

/// Returns whether every value in \p values is finite (rejecting NaN and infinity).
bool AreAllFinite(std::initializer_list<double> values) {
  return std::ranges::all_of(values, [](double value) { return std::isfinite(value); });
}

/// Frame-scoped cache of resolved decoration font metrics and used fonts, keyed canonically
/// across spans and `<use>` occurrences so repeated decorated spans avoid rescanning font lists.
struct DecorationFontCache {
  static constexpr std::size_t kMaxEntries = 2048;

  struct ResolvedEntry {
    FontMetrics metrics;
    std::optional<ResolvedTextFont> font;
    bool hasMetrics = false;
    bool hasFont = false;
  };

  struct BaseMetricsKey {
    double fontSize = 12.0;
    double rootFontSize = 12.0;
    bool hasLhPx = false;
    double lhPx = 0.0;
    bool hasRootLhPx = false;
    double rootLhPx = 0.0;
    double exUnitInEm = 0.5;
    double capUnitInEm = 0.7;
    double chUnitInEm = 0.5;
    double icUnitInEm = 1.0;
    double rootExUnitInEm = 0.5;
    double rootCapUnitInEm = 0.7;
    double rootChUnitInEm = 0.5;
    double rootIcUnitInEm = 1.0;
    bool rootVerticalWritingMode = false;
    bool hasViewport = false;
    double viewportW = 0.0;
    double viewportH = 0.0;
    bool operator==(const BaseMetricsKey&) const = default;
  };

  struct DocumentContextKey {
    const components::ComputedStyle* rootStyle = nullptr;
    bool hasAutoViewport = false;
    double autoViewportW = 0.0;
    double autoViewportH = 0.0;
    bool operator==(const DocumentContextKey&) const = default;
  };

  struct CanonicalKey {
    const Registry* registry = nullptr;
    DocumentContextKey docContext;
    const SmallVector<RcString, 1>* fontFamilies = nullptr;
    Entity parentRelativeProvider = entt::null;
    double fontSizeValue = 0.0;
    Lengthd::Unit fontSizeUnit = Lengthd::Unit::None;
    LineHeight::Kind lineHeightKind = LineHeight::Kind::Normal;
    double lineHeightValue = 0.0;
    Lengthd::Unit lineHeightUnit = Lengthd::Unit::None;
    int fontWeight = 400;
    FontStyleValue fontStyle;
    int fontStretch = 100;
    bool fontOpticalSizing = true;
    bool hasFontSizeAdjust = false;
    double fontSizeAdjust = 0.0;
    WritingMode writingMode = WritingMode::HorizontalTb;
    TextOrientation textOrientation = TextOrientation::Mixed;
    double viewBoxMinX = 0.0;
    double viewBoxMinY = 0.0;
    double viewBoxMaxX = 0.0;
    double viewBoxMaxY = 0.0;
    BaseMetricsKey baseMetrics;
    bool operator==(const CanonicalKey&) const = default;
  };

  struct EntityKey {
    const Registry* registry = nullptr;
    DocumentContextKey docContext;
    Entity provider = entt::null;
    double viewBoxMinX = 0.0;
    double viewBoxMinY = 0.0;
    double viewBoxMaxX = 0.0;
    double viewBoxMaxY = 0.0;
    BaseMetricsKey baseMetrics;
    bool operator==(const EntityKey&) const = default;
  };

  static void combineHash(std::size_t& seed, std::size_t value) noexcept {
    seed ^= value + 0x9e3779b9u + (seed << 6) + (seed >> 2);
  }

  static void combineBaseMetricsHash(std::size_t& h, const BaseMetricsKey& key) noexcept {
    combineHash(h, std::hash<double>()(key.fontSize));
    combineHash(h, std::hash<double>()(key.rootFontSize));
    combineHash(h, std::hash<double>()(key.lhPx));
    combineHash(h, std::hash<double>()(key.rootLhPx));
    combineHash(h, std::hash<double>()(key.exUnitInEm));
    combineHash(h, std::hash<double>()(key.capUnitInEm));
    combineHash(h, std::hash<double>()(key.chUnitInEm));
    combineHash(h, std::hash<double>()(key.icUnitInEm));
    combineHash(h, std::hash<double>()(key.rootExUnitInEm));
    combineHash(h, std::hash<double>()(key.rootCapUnitInEm));
    combineHash(h, std::hash<double>()(key.rootChUnitInEm));
    combineHash(h, std::hash<double>()(key.rootIcUnitInEm));
    combineHash(h, static_cast<std::size_t>(key.rootVerticalWritingMode) |
                       (static_cast<std::size_t>(key.hasViewport) << 1) |
                       (static_cast<std::size_t>(key.hasLhPx) << 2) |
                       (static_cast<std::size_t>(key.hasRootLhPx) << 3));
    combineHash(h, std::hash<double>()(key.viewportW));
    combineHash(h, std::hash<double>()(key.viewportH));
  }

  static void combineDocContextHash(std::size_t& h, const DocumentContextKey& key) noexcept {
    combineHash(h, std::hash<const components::ComputedStyle*>()(key.rootStyle));
    combineHash(h, static_cast<std::size_t>(key.hasAutoViewport));
    combineHash(h, std::hash<double>()(key.autoViewportW));
    combineHash(h, std::hash<double>()(key.autoViewportH));
  }

  struct CanonicalKeyHash {
    std::size_t operator()(const CanonicalKey& key) const noexcept {
      std::size_t h = std::hash<const Registry*>()(key.registry);
      combineDocContextHash(h, key.docContext);
      combineHash(h, std::hash<const SmallVector<RcString, 1>*>()(key.fontFamilies));
      combineHash(h, std::hash<Entity>()(key.parentRelativeProvider));
      combineHash(h, std::hash<double>()(key.fontSizeValue));
      combineHash(h, static_cast<std::size_t>(key.fontSizeUnit));
      combineHash(h, static_cast<std::size_t>(key.lineHeightKind));
      combineHash(h, std::hash<double>()(key.lineHeightValue));
      combineHash(h, static_cast<std::size_t>(key.lineHeightUnit));
      combineHash(h, std::hash<int>()(key.fontWeight));
      combineHash(h, static_cast<std::size_t>(key.fontStyle.style));
      combineHash(h, std::hash<double>()(key.fontStyle.obliqueAngleDeg));
      combineHash(h, std::hash<int>()(key.fontStretch));
      combineHash(h, static_cast<std::size_t>(key.fontOpticalSizing) |
                         (static_cast<std::size_t>(key.hasFontSizeAdjust) << 1));
      combineHash(h, std::hash<double>()(key.fontSizeAdjust));
      combineHash(h, static_cast<std::size_t>(key.writingMode));
      combineHash(h, static_cast<std::size_t>(key.textOrientation));
      combineHash(h, std::hash<double>()(key.viewBoxMinX));
      combineHash(h, std::hash<double>()(key.viewBoxMinY));
      combineHash(h, std::hash<double>()(key.viewBoxMaxX));
      combineHash(h, std::hash<double>()(key.viewBoxMaxY));
      combineBaseMetricsHash(h, key.baseMetrics);
      return h;
    }
  };

  struct EntityKeyHash {
    std::size_t operator()(const EntityKey& key) const noexcept {
      std::size_t h = std::hash<const Registry*>()(key.registry);
      combineDocContextHash(h, key.docContext);
      combineHash(h, std::hash<Entity>()(key.provider));
      combineHash(h, std::hash<double>()(key.viewBoxMinX));
      combineHash(h, std::hash<double>()(key.viewBoxMinY));
      combineHash(h, std::hash<double>()(key.viewBoxMaxX));
      combineHash(h, std::hash<double>()(key.viewBoxMaxY));
      combineBaseMetricsHash(h, key.baseMetrics);
      return h;
    }
  };

  struct CanonicalEntry {
    std::weak_ptr<const SmallVector<RcString, 1>> familiesGuard;
    std::weak_ptr<const components::ComputedStyle> rootStyleGuard;
    ResolvedEntry value;
  };

  struct EntityEntry {
    std::weak_ptr<const components::ComputedStyle> rootStyleGuard;
    ResolvedEntry value;
  };

  std::unordered_map<CanonicalKey, CanonicalEntry, CanonicalKeyHash> canonical;
  std::unordered_map<EntityKey, EntityEntry, EntityKeyHash> entities;
  /// Searches of a full map for expired entries, over the lifetime of the cache.
  std::size_t sweeps = 0;
  bool canonicalSwept = false;  ///< Whether \ref hasRoom searched \ref canonical.
  bool entitiesSwept = false;   ///< Whether \ref hasRoom searched \ref entities.

  /// Returns whether \p map can take another entry. A full map first drops the entries that
  /// \p isExpired selects, but only once until \ref eraseRegistry or \ref clear: text with more
  /// elements than entries would otherwise search the whole map for each of them.
  template <typename Map, typename IsExpired>
  bool hasRoom(Map& map, bool& swept, const IsExpired& isExpired) {
    if (map.size() >= kMaxEntries && !swept) {
      swept = true;
      ++sweeps;
      std::erase_if(map, isExpired);
    }
    return map.size() < kMaxEntries;
  }

  /// Looks up or inserts a bounded canonical entry guarded by \p families and \p rootStyle, or
  /// returns null if the cache is full. The entry belongs to this cache and is valid until the next
  /// call, \ref eraseRegistry or \ref clear.
  ResolvedEntry* getOrInsertCanonical(
      const CanonicalKey& key, const std::shared_ptr<const SmallVector<RcString, 1>>& families,
      const std::shared_ptr<const components::ComputedStyle>& rootStyle) UTILS_LIFETIME_BOUND {
    if (const auto it = canonical.find(key); it != canonical.end()) {
      if (it->second.familiesGuard.lock() == families &&
          it->second.rootStyleGuard.lock() == rootStyle) {
        return &it->second.value;
      }
      canonical.erase(it);
    }
    if (!hasRoom(canonical, canonicalSwept, [](const auto& item) {
          return item.second.familiesGuard.expired() ||
                 (item.first.docContext.rootStyle != nullptr &&
                  item.second.rootStyleGuard.expired());
        })) {
      return nullptr;
    }
    auto [it, inserted] = canonical.emplace(key, CanonicalEntry{families, rootStyle, {}});
    (void)inserted;
    return &it->second.value;
  }

  /// Looks up or inserts a bounded entity-keyed entry guarded by \p rootStyle, or returns null if
  /// the cache is full. The entry belongs to this cache and is valid until the next call, \ref
  /// eraseRegistry or \ref clear.
  ResolvedEntry* getOrInsertEntity(
      const EntityKey& key,
      const std::shared_ptr<const components::ComputedStyle>& rootStyle) UTILS_LIFETIME_BOUND {
    if (const auto it = entities.find(key); it != entities.end()) {
      if (it->second.rootStyleGuard.lock() == rootStyle) {
        return &it->second.value;
      }
      entities.erase(it);
    }
    if (!hasRoom(entities, entitiesSwept, [](const auto& item) {
          return item.first.docContext.rootStyle != nullptr && item.second.rootStyleGuard.expired();
        })) {
      return nullptr;
    }
    auto [it, inserted] = entities.emplace(key, EntityEntry{rootStyle, {}});
    (void)inserted;
    return &it->second.value;
  }

  /// Drops cached decoration entries belonging to \p registry.
  void eraseRegistry(const Registry* registry) {
    std::erase_if(canonical,
                  [registry](const auto& item) { return item.first.registry == registry; });
    std::erase_if(entities,
                  [registry](const auto& item) { return item.first.registry == registry; });
    canonicalSwept = false;
    entitiesSwept = false;
  }

  /// Clears all cached decoration entries for a new frame.
  void clear() {
    canonical.clear();
    entities.clear();
    canonicalSwept = false;
    entitiesSwept = false;
  }
};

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
    bool lostText = false;  ///< Whether the text is not drawn because its copy was refused.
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
  /// Resolved decoration font metrics and used fonts reused across spans and occurrences.
  DecorationFontCache decorationFonts;
  /// Bytes reserved for local \ref components::ComputedTextComponent copies in this frame.
  std::size_t localTextCopyBytes = 0;
  /// Whether an instance drew no text because its copy was refused. The next instance resets it.
  bool lostText = false;

  /// Forget what the previous frame prepared and numbered.
  void clearFrame() {
    roots.clear();
    shadowStyles.clear();
    hostFonts.clear();
    spanPatternDocuments.clear();
    decorationFonts.clear();
    localTextCopyBytes = 0;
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

  /// Gives one visit of a registry its own text preparations, then restores the previous ones. A
  /// pattern or marker can revisit text in the same registry with a different paint context while
  /// the caller still needs its own.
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

/// Makes the documents of one draw share one allowance of text path measurement and one of clip
/// bitmap decoding.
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
    family_->beginClipBitmapDecodeEpoch();
  }

  ~ScopedTextPathMeasurementWorkEpoch() {
    family_->endClipBitmapDecodeEpoch();
    family_->endTextPathMeasurementWorkEpoch();
  }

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
  // INVARIANT: A text root draws its whole span layout itself, so its child elements must not make
  // the range incomplete.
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

/// Gives back the surfaces that a snapshot capture took from the budget of a renderer. The capture
/// draws filter images into offscreen instances, which are gone when it ends, and the images that
/// it keeps have a budget of their own. Without this, a capture that uses up the budget leaves no
/// target for the frame, and the whole document stays blank.
class ScopedCaptureSurfaces {
public:
  explicit ScopedCaptureSurfaces(RendererInterface& renderer)
      : budget_(renderer.surfaceBudget()),
        before_(budget_ != nullptr ? *budget_ : RendererSurfaceBudget()) {}

  ~ScopedCaptureSurfaces() {
    if (budget_ != nullptr) {
      budget_->releaseReservationsSince(before_);
    }
  }

  ScopedCaptureSurfaces(const ScopedCaptureSurfaces&) = delete;
  ScopedCaptureSurfaces& operator=(const ScopedCaptureSurfaces&) = delete;

private:
  RendererSurfaceBudget* budget_;
  RendererSurfaceBudget before_;
};

/// Whether @p view has yet to visit part of the subtree of @p instance. A mask can consume its own
/// shadow tree while the children of the group it masks remain.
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
/// children's shapes. The text engine has an empty box for it.
const TextEngine* ObjectBoxTextEngine(Registry& registry, EntityHandle handle) {
  const auto* textEngine = registry.ctx().find<TextEngine>();
  return textEngine && textEngine->textRootEntity(handle) != entt::null ? textEngine : nullptr;
}
#endif

/// Collect the geometry \ref RenderingObjectBoundingBox bounds into @p collector, placed in a
/// measurement space by @p spaceFromEntity. A text box is collected as a box. An empty text and
/// geometry that cannot be bounded collect nothing, as in-document bounds skip them.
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

  (void)components::ShapeSystem().collectShapeGeometry(handle, spaceFromEntity, collector);
}

/// Returns true if the transformed AABB should be skipped because it falls
/// outside the render target or because it's below the sub-pixel visible
/// threshold. Device-pixel coordinates assumed. A box without a known place is
/// kept, see \ref HasKnownPlace, so that the renderer can record the loss of
/// the shape for a mask.
bool ShouldCullDeviceBox(const Box2d& deviceBox, const Box2d& renderingBounds) {
  if (!HasKnownPlace(deviceBox)) {
    return false;
  }
  const double minX = deviceBox.topLeft.x;
  const double minY = deviceBox.topLeft.y;
  const double maxX = deviceBox.bottomRight.x;
  const double maxY = deviceBox.bottomRight.y;

  // INVARIANT: A box beyond one of the four edges is culled only with a slack of one device pixel,
  // because its coordinates can drift at the boundary.
  if (maxX < renderingBounds.topLeft.x - kViewportCullSlackDevicePx ||
      maxY < renderingBounds.topLeft.y - kViewportCullSlackDevicePx ||
      minX > renderingBounds.bottomRight.x + kViewportCullSlackDevicePx ||
      minY > renderingBounds.bottomRight.y + kViewportCullSlackDevicePx) {
    return true;
  }

  // INVARIANT: Both axes must be below the threshold. A line has no extent along one axis, and its
  // stroke must still render.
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
    // INVARIANT: Only a gradient or pattern paints. A reference to any other element takes the
    // fallback or paints nothing, as it does for a shape.
    auto resolvedRef = ref.reference.resolve(registry);
    if (!resolvedRef) {
      resolvedRef = components::ImportedGradients::Find(registry, ref.reference);
    }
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
                                                      const PropertyRegistry* fontOverride,
                                                      const Box2d& viewBox,
                                                      const FontMetrics& fontMetrics) {
  const auto* engine = registry.ctx().find<TextEngine>();
  if (!engine) {
    return std::nullopt;
  }
  return fontOverride != nullptr
             ? engine->resolveUsedFont(*fontOverride, viewBox, fontMetrics)
             : engine->resolveUsedFont(EntityHandle(registry, source), viewBox, fontMetrics);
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

std::size_t DecorationFontFamilyPropertyIndex() {
  static const std::size_t kIndex = []() {
    PropertyRegistry proto;
    std::size_t found = 0;
    const auto tuple = proto.allProperties();
    PropertyRegistry::forEachProperty<0, PropertyRegistry::numProperties()>([&](auto index) {
      if (static_cast<const void*>(&std::get<index.value>(tuple)) ==
          static_cast<const void*>(&proto.fontFamily)) {
        found = index.value;
      }
    });
    return found;
  }();
  return kIndex;
}

bool HasStaticPseudoFontFamilyLayer(const std::shared_ptr<const PropertyRegistry>& rawLayer,
                                    const std::shared_ptr<const PropertyRegistry>& resolvedLayer) {
  return resolvedLayer && resolvedLayer->fontFamily.isSpecified() && rawLayer &&
         rawLayer->fontFamily.state == PropertyState::Set &&
         !rawLayer->unparsedProperties.contains("font-family");
}

std::shared_ptr<const SmallVector<RcString, 1>> AliasStoredFontFamilies(
    const std::shared_ptr<const PropertyRegistry>& owner) {
  if (!owner) {
    return nullptr;
  }
  const auto* stored = owner->fontFamily.getStoredValue();
  return stored ? std::shared_ptr<const SmallVector<RcString, 1>>(owner, stored) : nullptr;
}

std::shared_ptr<const SmallVector<RcString, 1>> AliasProviderFontFamilies(
    const components::ComputedStyleComponent* providerStyle) {
  if (!providerStyle || !providerStyle->style) {
    return nullptr;
  }
  const auto* stored = providerStyle->style->properties.fontFamily.getStoredValue();
  return stored ? std::shared_ptr<const SmallVector<RcString, 1>>(providerStyle->style, stored)
                : nullptr;
}

std::shared_ptr<const SmallVector<RcString, 1>> SelectPseudoFamilyOwner(
    bool isOccurrence, const std::shared_ptr<const PropertyRegistry>& rawLayer,
    const std::shared_ptr<const PropertyRegistry>& resolvedLayer) {
  if (!isOccurrence || HasStaticPseudoFontFamilyLayer(rawLayer, resolvedLayer)) {
    return AliasStoredFontFamilies(resolvedLayer);
  }
  return nullptr;
}

/// Per-`resolvePerSpanStyles` cache of occurrence pseudo-decoration merges and pointer fast paths,
/// backed by the frame-scoped \ref DecorationFontCache.
struct SpanDecorationDrawCache {
  using PseudoPropertyMask = components::ComputedTextComponent::TextSpan::PseudoPropertyMask;

  /// Constructor. \p frame must outlive this cache.
  explicit SpanDecorationDrawCache(DecorationFontCache& frame UTILS_LIFETIME_BOUND)
      : frameCache(frame) {}

  struct OverrideKey {
    Entity provider = entt::null;
    const PropertyRegistry* overrideProps = nullptr;
    bool operator==(const OverrideKey&) const = default;
  };

  struct OverrideKeyHash {
    std::size_t operator()(const OverrideKey& key) const noexcept {
      std::size_t h = std::hash<Entity>()(key.provider);
      DecorationFontCache::combineHash(h, std::hash<const PropertyRegistry*>()(key.overrideProps));
      return h;
    }
  };

  struct OccurrenceKey {
    Entity styleEntity = entt::null;
    Entity sourceEntity = entt::null;
    Entity provider = entt::null;
    bool isFirstLine = false;
    bool applyFirstLine = false;
    PseudoPropertyMask firstLineMask;
    PseudoPropertyMask firstLetterMask;
    bool operator==(const OccurrenceKey&) const = default;
  };

  struct OccurrenceKeyHash {
    std::size_t operator()(const OccurrenceKey& key) const noexcept {
      std::size_t h = std::hash<Entity>()(key.styleEntity);
      DecorationFontCache::combineHash(h, std::hash<Entity>()(key.sourceEntity));
      DecorationFontCache::combineHash(h, std::hash<Entity>()(key.provider));
      DecorationFontCache::combineHash(h, static_cast<std::size_t>(key.isFirstLine) |
                                              (static_cast<std::size_t>(key.applyFirstLine) << 1));
      DecorationFontCache::combineHash(h, std::hash<PseudoPropertyMask>()(key.firstLineMask));
      DecorationFontCache::combineHash(h, std::hash<PseudoPropertyMask>()(key.firstLetterMask));
      return h;
    }
  };

  struct OccurrenceEntry {
    std::optional<PropertyRegistry> mergedStyle;
    Entity provider = entt::null;
    bool overridesFill = false;
    bool overridesStroke = false;
    bool valid = false;
  };

  struct PaintStyleKey {
    Entity sourceEntity = entt::null;
    Entity styleEntity = entt::null;
    bool hasFirstLine = false;
    bool hasFirstLetter = false;
    PseudoPropertyMask firstLineMask;
    PseudoPropertyMask firstLetterMask;
    bool operator==(const PaintStyleKey&) const = default;
  };

  struct PaintStyleKeyHash {
    std::size_t operator()(const PaintStyleKey& key) const noexcept {
      std::size_t h = std::hash<Entity>()(key.sourceEntity);
      DecorationFontCache::combineHash(h, std::hash<Entity>()(key.styleEntity));
      DecorationFontCache::combineHash(h, static_cast<std::size_t>(key.hasFirstLine) |
                                              (static_cast<std::size_t>(key.hasFirstLetter) << 1));
      DecorationFontCache::combineHash(h, std::hash<PseudoPropertyMask>()(key.firstLineMask));
      DecorationFontCache::combineHash(h, std::hash<PseudoPropertyMask>()(key.firstLetterMask));
      return h;
    }
  };

  struct PaintStyleEntry {
    std::optional<PropertyRegistry> mergedStyle;
    std::optional<double> pseudoOpacity;
    bool overridesFill = false;
    bool overridesStroke = false;
  };

  DecorationFontCache& frameCache;
  std::unordered_map<OverrideKey, DecorationFontCache::ResolvedEntry, OverrideKeyHash> byOverride;
  std::unordered_map<OccurrenceKey, OccurrenceEntry, OccurrenceKeyHash> occurrenceDecorations;
  std::unordered_map<PaintStyleKey, PaintStyleEntry, PaintStyleKeyHash> occurrencePaintStyles;

  /// Looks up or inserts the entry for \p provider with \p overrideProps, or returns null if the
  /// cache is full. The entry belongs to this cache and is valid while the cache exists.
  DecorationFontCache::ResolvedEntry* getOrInsertOverride(
      Entity provider, const PropertyRegistry* overrideProps) UTILS_LIFETIME_BOUND {
    const OverrideKey key{provider, overrideProps};
    if (const auto it = byOverride.find(key); it != byOverride.end()) {
      return &it->second;
    }
    if (byOverride.size() >= DecorationFontCache::kMaxEntries) {
      return nullptr;
    }
    auto [it, inserted] = byOverride.emplace(key, DecorationFontCache::ResolvedEntry{});
    (void)inserted;
    return &it->second;
  }
};

struct DecorationCacheContext {
  SpanDecorationDrawCache* cache = nullptr;
  Entity textRootEntity = entt::null;
  const components::ComputedTextComponent::TextSpan* span = nullptr;
  bool isPseudo = false;
  bool isFirstLine = false;
  bool isOccurrence = false;
  components::ComputedTextComponent::TextSpan::PseudoPropertyMask overrideMask;
  bool isTransientOverride = false;
};

std::shared_ptr<const SmallVector<RcString, 1>> SelectPseudoDecorationFamilyOwner(
    const components::ComputedTextPseudoStylesComponent* pseudoStyles,
    const components::ComputedTextComponent::TextSpan& span, bool isFirstLine, bool isOccurrence,
    const components::ComputedTextComponent::TextSpan::PseudoPropertyMask& overrideMask) {
  if (!pseudoStyles) {
    return nullptr;
  }
  const std::size_t fontFamilyIdx = DecorationFontFamilyPropertyIndex();
  if (overrideMask.test(fontFamilyIdx)) {
    return isFirstLine ? SelectPseudoFamilyOwner(isOccurrence, pseudoStyles->firstLineRaw,
                                                 pseudoStyles->firstLine)
                       : SelectPseudoFamilyOwner(isOccurrence, pseudoStyles->firstLetterRaw,
                                                 pseudoStyles->firstLetter);
  }
  if (!isFirstLine && span.hasFirstLinePseudoStyle &&
      span.firstLineOverrideMask.test(fontFamilyIdx)) {
    return SelectPseudoFamilyOwner(isOccurrence, pseudoStyles->firstLineRaw,
                                   pseudoStyles->firstLine);
  }
  return nullptr;
}

bool PseudoOverridesDecorationFamily(const DecorationCacheContext& cacheCtx) {
  const std::size_t fontFamilyIdx = DecorationFontFamilyPropertyIndex();
  if (cacheCtx.overrideMask.test(fontFamilyIdx)) {
    return true;
  }
  return !cacheCtx.isFirstLine && cacheCtx.span->hasFirstLinePseudoStyle &&
         cacheCtx.span->firstLineOverrideMask.test(fontFamilyIdx);
}

std::shared_ptr<const SmallVector<RcString, 1>> ResolveDecorationSharedFamilies(
    const Registry& registry, Entity provider, const DecorationCacheContext* cacheCtx) {
  const auto* providerStyle = registry.try_get<components::ComputedStyleComponent>(provider);
  if (cacheCtx == nullptr || !cacheCtx->isPseudo || cacheCtx->span == nullptr) {
    return AliasProviderFontFamilies(providerStyle);
  }
  const auto* pseudoStyles =
      registry.try_get<components::ComputedTextPseudoStylesComponent>(cacheCtx->textRootEntity);
  if (auto pseudoOwner =
          SelectPseudoDecorationFamilyOwner(pseudoStyles, *cacheCtx->span, cacheCtx->isFirstLine,
                                            cacheCtx->isOccurrence, cacheCtx->overrideMask)) {
    return pseudoOwner;
  }
  return PseudoOverridesDecorationFamily(*cacheCtx) ? nullptr
                                                    : AliasProviderFontFamilies(providerStyle);
}

std::optional<DecorationFontCache::BaseMetricsKey> TryBuildBaseMetricsKey(const FontMetrics& fm) {
  const bool hasLhPx = fm.lhPx.has_value();
  const double lhPx = hasLhPx ? *fm.lhPx : 0.0;
  const bool hasRootLhPx = fm.rootLhPx.has_value();
  const double rootLhPx = hasRootLhPx ? *fm.rootLhPx : 0.0;
  const bool hasViewport = fm.viewportSize.has_value();
  const double vw = hasViewport ? fm.viewportSize->x : 0.0;
  const double vh = hasViewport ? fm.viewportSize->y : 0.0;
  if (!AreAllFinite({fm.fontSize, fm.rootFontSize, lhPx, rootLhPx, fm.exUnitInEm, fm.capUnitInEm,
                     fm.chUnitInEm, fm.icUnitInEm, fm.rootExUnitInEm, fm.rootCapUnitInEm,
                     fm.rootChUnitInEm, fm.rootIcUnitInEm, vw, vh})) {
    return std::nullopt;
  }
  return DecorationFontCache::BaseMetricsKey{
      .fontSize = NormalizeCacheZero(fm.fontSize),
      .rootFontSize = NormalizeCacheZero(fm.rootFontSize),
      .hasLhPx = hasLhPx,
      .lhPx = NormalizeCacheZero(lhPx),
      .hasRootLhPx = hasRootLhPx,
      .rootLhPx = NormalizeCacheZero(rootLhPx),
      .exUnitInEm = NormalizeCacheZero(fm.exUnitInEm),
      .capUnitInEm = NormalizeCacheZero(fm.capUnitInEm),
      .chUnitInEm = NormalizeCacheZero(fm.chUnitInEm),
      .icUnitInEm = NormalizeCacheZero(fm.icUnitInEm),
      .rootExUnitInEm = NormalizeCacheZero(fm.rootExUnitInEm),
      .rootCapUnitInEm = NormalizeCacheZero(fm.rootCapUnitInEm),
      .rootChUnitInEm = NormalizeCacheZero(fm.rootChUnitInEm),
      .rootIcUnitInEm = NormalizeCacheZero(fm.rootIcUnitInEm),
      .rootVerticalWritingMode = fm.rootVerticalWritingMode,
      .hasViewport = hasViewport,
      .viewportW = NormalizeCacheZero(vw),
      .viewportH = NormalizeCacheZero(vh),
  };
}

struct DecorationDocumentContext {
  DecorationFontCache::DocumentContextKey key;
  std::shared_ptr<const components::ComputedStyle> rootStyle;
};

std::optional<DecorationDocumentContext> TryResolveDecorationDocumentContext(
    const Registry& registry) {
  DecorationDocumentContext result;
  if (const auto* docCtx = registry.ctx().find<components::SVGDocumentContext>();
      docCtx && registry.valid(docCtx->rootEntity)) {
    if (const auto* styleComp =
            registry.try_get<components::ComputedStyleComponent>(docCtx->rootEntity)) {
      result.rootStyle = styleComp->style;
      result.key.rootStyle = styleComp->style.get();
    }
  }
  if (const auto autoViewport = components::StyleSystem::resolveAutomaticViewportSize(registry)) {
    if (!AreAllFinite({autoViewport->x, autoViewport->y})) {
      return std::nullopt;
    }
    result.key.hasAutoViewport = true;
    result.key.autoViewportW = NormalizeCacheZero(autoViewport->x);
    result.key.autoViewportH = NormalizeCacheZero(autoViewport->y);
  }
  return result;
}

bool IsIndependentDecorationLineHeight(const LineHeight& lh) {
  if (lh.isNormal()) {
    return true;
  }
  if (lh.isNumber()) {
    return lh.number.isConstant() && std::isfinite(lh.number.constantValue);
  }
  return lh.isLength() && lh.ancestorHops == 0 && !lh.length.hasMathExpr() &&
         std::isfinite(lh.length.value) && lh.length.unit != Lengthd::Unit::Lh;
}

bool HasCanonicalDecorationInputs(const PropertyRegistry& props, const Lengthd& fontSize,
                                  const LineHeight& lineHeight,
                                  const std::shared_ptr<const SmallVector<RcString, 1>>& families) {
  if (!families || families->empty() || fontSize.hasMathExpr() || !std::isfinite(fontSize.value)) {
    return false;
  }
  if (lineHeight.isLength() && lineHeight.length.hasMathExpr()) {
    return false;
  }
  if (lineHeight.isNumber() && !lineHeight.number.isConstant()) {
    return false;
  }
  return props.fontVariationSettings.get().value().empty();
}

std::pair<double, Lengthd::Unit> LineHeightCacheFields(const LineHeight& lineHeight) {
  if (lineHeight.isLength()) {
    return {lineHeight.length.value, lineHeight.length.unit};
  }
  if (lineHeight.isNumber()) {
    return {lineHeight.number.constantValue, Lengthd::Unit::None};
  }
  return {0.0, Lengthd::Unit::None};
}

std::optional<DecorationFontCache::CanonicalKey> TryBuildCanonicalDecorationKey(
    const Registry& registry, const DecorationDocumentContext& docContext, Entity provider,
    const PropertyRegistry& props, const Box2d& viewBox,
    const DecorationFontCache::BaseMetricsKey& baseMetrics,
    const std::shared_ptr<const SmallVector<RcString, 1>>& families) {
  const Lengthd fontSize = props.fontSize.get().value();
  const LineHeight lineHeight = props.lineHeight.get().value();
  if (!HasCanonicalDecorationInputs(props, fontSize, lineHeight, families)) {
    return std::nullopt;
  }
  const auto [lhValue, lhUnit] = LineHeightCacheFields(lineHeight);
  const std::optional<double> sizeAdjust = props.fontSizeAdjust.get().value();
  const double sizeAdjustValue = sizeAdjust.value_or(0.0);
  if (!AreAllFinite({fontSize.value, lhValue, sizeAdjustValue})) {
    return std::nullopt;
  }
  DecorationFontCache::CanonicalKey key;
  key.registry = &registry;
  key.docContext = docContext.key;
  key.fontFamilies = families.get();
  key.parentRelativeProvider =
      IsIndependentDecorationLineHeight(lineHeight) ? entt::null : provider;
  key.fontSizeValue = NormalizeCacheZero(fontSize.value);
  key.fontSizeUnit = fontSize.unit;
  key.lineHeightKind = lineHeight.kind;
  key.lineHeightValue = NormalizeCacheZero(lhValue);
  key.lineHeightUnit = lhUnit;
  key.fontWeight = props.fontWeight.get().value();
  key.fontStyle = props.fontStyle.get().value();
  key.fontStretch = props.fontStretch.get().value();
  key.fontOpticalSizing = props.fontOpticalSizing.get().value();
  key.hasFontSizeAdjust = sizeAdjust.has_value();
  key.fontSizeAdjust = NormalizeCacheZero(sizeAdjustValue);
  key.writingMode = props.writingMode.get().value();
  key.textOrientation = props.textOrientation.get().value();
  key.viewBoxMinX = NormalizeCacheZero(viewBox.topLeft.x);
  key.viewBoxMinY = NormalizeCacheZero(viewBox.topLeft.y);
  key.viewBoxMaxX = NormalizeCacheZero(viewBox.bottomRight.x);
  key.viewBoxMaxY = NormalizeCacheZero(viewBox.bottomRight.y);
  key.baseMetrics = baseMetrics;
  return key;
}

FontMetrics ComputeDecorationMetricsUncached(
    Registry& registry, Entity provider, const Box2d& viewBox,
    const PropertyRegistry* paintAndFontOverride,
    const std::shared_ptr<const SmallVector<RcString, 1>>& sharedFamilies) {
  if (paintAndFontOverride != nullptr) {
    if (const auto* metricsProvider = registry.ctx().find<FontMetricsProvider>();
        metricsProvider && metricsProvider->resolveForPropertiesReadOnly) {
      std::optional<text_engine_detail::ScopedSharedFontFamilies> guard;
      if (sharedFamilies != nullptr) {
        guard.emplace(&paintAndFontOverride->fontFamily, sharedFamilies);
      }
      FontMetrics decMetrics = metricsProvider->resolveForPropertiesReadOnly(
          registry, provider, *paintAndFontOverride, viewBox);
      decMetrics.fontSize = paintAndFontOverride->fontSize.get().value().toPixels(
          viewBox, decMetrics, Lengthd::Extent::Mixed);
      return decMetrics;
    }
  }
  FontMetrics decMetrics =
      components::LayoutSystem::resolveFontMetrics(registry, provider, viewBox);
  if (paintAndFontOverride != nullptr) {
    decMetrics.fontSize = paintAndFontOverride->fontSize.get().value().toPixels(
        viewBox, decMetrics, Lengthd::Extent::Mixed);
  }
  return decMetrics;
}

/// Looks up or inserts the entry of \p frameCache that elements with the same font inputs share, or
/// returns null if the inputs cannot be cached or the cache is full. The entry belongs to \p
/// frameCache; \ref DecorationFontCache::getOrInsertCanonical says how long it is valid.
DecorationFontCache::ResolvedEntry* LookupCanonicalDecorationEntry(
    const Registry& registry, const DecorationDocumentContext& docContext, Entity provider,
    const PropertyRegistry& paintAndFontOverride, const Box2d& viewBox,
    const DecorationFontCache::BaseMetricsKey& baseMetrics,
    const std::shared_ptr<const SmallVector<RcString, 1>>& sharedFamilies,
    DecorationFontCache& frameCache UTILS_LIFETIME_BOUND) {
  const auto* metricsProvider = registry.ctx().find<FontMetricsProvider>();
  if (!metricsProvider || !metricsProvider->resolveForPropertiesReadOnly) {
    return nullptr;
  }
  const auto canonicalKey = TryBuildCanonicalDecorationKey(
      registry, docContext, provider, paintAndFontOverride, viewBox, baseMetrics, sharedFamilies);
  if (!canonicalKey) {
    return nullptr;
  }
  return frameCache.getOrInsertCanonical(*canonicalKey, sharedFamilies, docContext.rootStyle);
}

/// Looks up or inserts the entry for \p paintAndFontOverride, or returns null if the override is
/// absent or temporary, or the cache is full. The entry belongs to the cache that \p cacheCtx
/// points to.
DecorationFontCache::ResolvedEntry* FallbackOverrideCacheEntry(
    const DecorationCacheContext* cacheCtx, Entity provider,
    const PropertyRegistry* paintAndFontOverride) {
  if (paintAndFontOverride == nullptr || cacheCtx->isTransientOverride) {
    return nullptr;
  }
  return cacheCtx->cache->getOrInsertOverride(provider, paintAndFontOverride);
}

/// Finds the cache entry for the decoration metrics of \p provider, or returns null if they cannot
/// be cached. The entry belongs to the cache that \p cacheCtx points to, or to its frame cache. Use
/// it only until the next lookup.
DecorationFontCache::ResolvedEntry* FindDecorationCacheEntry(
    const Registry& registry, Entity provider, const Box2d& viewBox,
    const PropertyRegistry* paintAndFontOverride, const FontMetrics& baseFm,
    const DecorationCacheContext* cacheCtx,
    const std::shared_ptr<const SmallVector<RcString, 1>>& sharedFamilies) {
  if (cacheCtx == nullptr || cacheCtx->cache == nullptr ||
      !AreAllFinite(
          {viewBox.topLeft.x, viewBox.topLeft.y, viewBox.bottomRight.x, viewBox.bottomRight.y})) {
    return nullptr;
  }
  const auto baseMetrics = TryBuildBaseMetricsKey(baseFm);
  const auto docContext = TryResolveDecorationDocumentContext(registry);
  if (!baseMetrics || !docContext) {
    return FallbackOverrideCacheEntry(cacheCtx, provider, paintAndFontOverride);
  }
  if (paintAndFontOverride == nullptr) {
    return cacheCtx->cache->frameCache.getOrInsertEntity(
        DecorationFontCache::EntityKey{
            &registry, docContext->key, provider, NormalizeCacheZero(viewBox.topLeft.x),
            NormalizeCacheZero(viewBox.topLeft.y), NormalizeCacheZero(viewBox.bottomRight.x),
            NormalizeCacheZero(viewBox.bottomRight.y), *baseMetrics},
        docContext->rootStyle);
  }
  if (auto* entry = LookupCanonicalDecorationEntry(registry, *docContext, provider,
                                                   *paintAndFontOverride, viewBox, *baseMetrics,
                                                   sharedFamilies, cacheCtx->cache->frameCache)) {
    return entry;
  }
  return FallbackOverrideCacheEntry(cacheCtx, provider, paintAndFontOverride);
}

FontMetrics ResolveDecorationMetrics(
    Registry& registry, Entity provider, const Box2d& viewBox,
    const PropertyRegistry* paintAndFontOverride,
    DecorationFontCache::ResolvedEntry* cacheEntry = nullptr,
    const std::shared_ptr<const SmallVector<RcString, 1>>& sharedFamilies = nullptr) {
  if (cacheEntry != nullptr && cacheEntry->hasMetrics) {
    return cacheEntry->metrics;
  }
  const FontMetrics decMetrics = ComputeDecorationMetricsUncached(
      registry, provider, viewBox, paintAndFontOverride, sharedFamilies);
  if (cacheEntry != nullptr) {
    cacheEntry->metrics = decMetrics;
    cacheEntry->hasMetrics = true;
  }
  return decMetrics;
}

std::optional<ResolvedTextFont> ResolveCachedDecorationFont(
    Registry& registry, Entity provider, const PropertyRegistry* fontOverride, const Box2d& viewBox,
    const FontMetrics& baseFm, DecorationFontCache::ResolvedEntry* cacheEntry,
    const std::shared_ptr<const SmallVector<RcString, 1>>& sharedFamilies) {
  if (cacheEntry != nullptr && cacheEntry->hasFont) {
    return cacheEntry->font;
  }
  std::optional<text_engine_detail::ScopedSharedFontFamilies> guard;
  if (fontOverride != nullptr && sharedFamilies != nullptr) {
    guard.emplace(&fontOverride->fontFamily, sharedFamilies);
  }
  const std::optional<ResolvedTextFont> resolved =
      ResolveDecorationFont(registry, provider, fontOverride, viewBox, baseFm);
  if (cacheEntry != nullptr) {
    cacheEntry->font = resolved;
    cacheEntry->hasFont = true;
  }
  return resolved;
}

double ResolveDecorationStrokeWidth(Registry& registry, Entity provider, const Box2d& viewBox,
                                    double strokeScale, const FontMetrics& decMetrics,
                                    const Lengthd& strokeWidth,
                                    const PropertyRegistry* paintAndFontOverride) {
  if (paintAndFontOverride != nullptr) {
    return strokeWidth.toPixels(viewBox, decMetrics, Lengthd::Extent::Mixed) * strokeScale;
  }
  return StrokeLengthResolver(EntityHandle(registry, provider), viewBox, strokeScale)(strokeWidth);
}

double ResolveDecorationLengthValue(const Lengthd& length, double usedSize, const Box2d& viewBox,
                                    const FontMetrics& decMetrics) {
  if (length.hasMathExpr()) {
    const CssMathExprPtr bound = length.mathExpr->bindDeclaringLengths(
        decMetrics.fontSize, decMetrics.rootFontSize, usedSize);
    return bound->evaluate(viewBox, decMetrics, LengthExtent::Mixed);
  }
  if (length.unit == Lengthd::Unit::Percent) {
    return length.value * usedSize / 100.0;
  }
  return length.toPixels(viewBox, decMetrics);
}

void ResolveDecorationThicknessLength(components::TextDecorationOrigin& origin,
                                      const PropertyRegistry& props, const Box2d& viewBox,
                                      const FontMetrics& decMetrics) {
  const double usedSize =
      origin.font ? origin.font->usedSizePx : props.fontSize.get().value().value;
  if (origin.thickness.kind == TextDecorationThickness::Kind::Length) {
    origin.thickness.value =
        Lengthd(ResolveDecorationLengthValue(origin.thickness.value, usedSize, viewBox, decMetrics),
                Lengthd::Unit::Px);
  }
  if (origin.underlineOffset.kind == TextUnderlineOffset::Kind::Length) {
    origin.underlineOffset.value = Lengthd(
        ResolveDecorationLengthValue(origin.underlineOffset.value, usedSize, viewBox, decMetrics),
        Lengthd::Unit::Px);
  }
}

components::ResolvedPaintServer ResolveCurrentColorInPaint(components::ResolvedPaintServer paint,
                                                           const css::RGBA& currentColor) {
  if (auto* solid = std::get_if<PaintServer::Solid>(&paint);
      solid != nullptr && solid->color.isCurrentColor()) {
    solid->color = css::Color(currentColor);
  } else if (auto* ref = std::get_if<components::PaintResolvedReference>(&paint);
             ref != nullptr && ref->fallback.has_value() && ref->fallback->isCurrentColor()) {
    ref->fallback = css::Color(currentColor);
  }
  return paint;
}

/// Give the line of a spelling or grammar error its look. Other lines stay as they are.
void ApplyErrorLineLook(components::TextDecorationOrigin& origin) {
  const bool spelling = hasFlag(origin.lines, TextDecoration::SpellingError);
  if (!spelling && !hasFlag(origin.lines, TextDecoration::GrammarError)) {
    return;
  }
  // SPEC: CSS Text Decoration 4, section 2.1: the look of these lines is up to the user agent,
  // "often" a red or green wavy underline. They disregard the other decoration properties and the
  // paint of the text, so only the font is kept.
  components::TextDecorationOrigin look;
  look.lines = TextDecoration::Underline;
  look.style = TextDecorationStyle::Wavy;
  look.fill = PaintServer::Solid(
      css::Color(spelling ? css::RGBA(0xFF, 0, 0, 0xFF) : css::RGBA(0, 0x80, 0, 0xFF)));
  look.font = std::move(origin.font);
  origin = std::move(look);
}

template <typename ResolvePaint>
std::optional<components::TextDecorationOrigin> BuildDecorationOrigin(
    Registry& registry, Entity provider, const PropertyRegistry& declaringProperties,
    const Box2d& viewBox, const FontMetrics& baseFm, double strokeScale,
    const std::unordered_map<std::uint64_t, std::uint64_t>& patternSlots,
    const ResolvePaint& resolveSpanPaint, const PropertyRegistry* paintAndFontOverride = nullptr,
    bool overrideExternalFill = false, bool overrideExternalStroke = false,
    const DecorationCacheContext* cacheCtx = nullptr) {
  const auto* providerStyle = registry.try_get<components::ComputedStyleComponent>(provider);
  if (!providerStyle || !providerStyle->properties()) {
    return std::nullopt;
  }
  {
    const auto& props =
        paintAndFontOverride != nullptr ? *paintAndFontOverride : *providerStyle->properties();
    const bool externalFill = !overrideExternalFill && providerStyle->externalFill;
    const bool externalStroke = !overrideExternalStroke && providerStyle->externalStroke;
    const PaintServer fillPaint = props.fill.get().value();
    const PaintServer strokePaint = props.stroke.get().value();
    const auto sharedFamilies = ResolveDecorationSharedFamilies(registry, provider, cacheCtx);
    DecorationFontCache::ResolvedEntry* cacheEntry = FindDecorationCacheEntry(
        registry, provider, viewBox, paintAndFontOverride, baseFm, cacheCtx, sharedFamilies);
    const FontMetrics decMetrics = ResolveDecorationMetrics(
        registry, provider, viewBox, paintAndFontOverride, cacheEntry, sharedFamilies);
    const css::RGBA decorationCurrentColor = ResolvedCurrentColor(props);
    components::TextDecorationOrigin origin;
    origin.lines = declaringProperties.textDecoration.get().value();
    origin.fill = ResolveCurrentColorInPaint(resolveSpanPaint(fillPaint, externalFill, false),
                                             decorationCurrentColor);
    origin.stroke = ResolveCurrentColorInPaint(resolveSpanPaint(strokePaint, externalStroke, true),
                                               decorationCurrentColor);
    origin.fillOpacity = props.fillOpacity.get().value();
    origin.strokeOpacity = props.strokeOpacity.get().value();
    origin.strokeWidth =
        ResolveDecorationStrokeWidth(registry, provider, viewBox, strokeScale, decMetrics,
                                     props.strokeWidth.get().value(), paintAndFontOverride);
    origin.paintOrder = props.paintOrder.get().value();
    origin.style =
        declaringProperties.textDecorationStyle.get().value_or(TextDecorationStyle::Solid);
    // SPEC: SVG 2, section 11.11, paints the decoration with the fill and stroke where it is
    // declared. An author-specified text-decoration-color (CSS Text Decoration 3) replaces that
    // fill paint, and its currentcolor is the color of the declaring element.
    if (const auto color = declaringProperties.textDecorationColor.get()) {
      const css::RGBA currentColor = declaringProperties.color.get()
                                         .value_or(css::Color(css::RGBA(0, 0, 0, 0xFF)))
                                         .resolve(css::RGBA(0, 0, 0, 0xFF), 1.0f);
      origin.fill = PaintServer::Solid(css::Color(color->resolve(currentColor, 1.0f)));
    }
    origin.fillPatternSlot = ResolveDecorationPatternSlot(patternSlots, origin.fill, fillPaint,
                                                          externalFill, /*forStroke=*/false);
    origin.strokePatternSlot = ResolveDecorationPatternSlot(
        patternSlots, origin.stroke, strokePaint, externalStroke, /*forStroke=*/true);
    origin.font = ResolveCachedDecorationFont(registry, provider, paintAndFontOverride, viewBox,
                                              baseFm, cacheEntry, sharedFamilies);
    origin.thickness = declaringProperties.textDecorationThickness.get().value();
    origin.underlineOffset = declaringProperties.textUnderlineOffset.get().value();
    origin.underlinePosition = declaringProperties.textUnderlinePosition.get().value();
    ResolveDecorationThicknessLength(origin, props, viewBox, decMetrics);
    ApplyErrorLineLook(origin);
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
    span.decorations =
        components::TextDecorationData::Create(family.budget, std::span(origins).first(count));
    if (!span.decorations) {
      span.lostDecorations = true;
    } else {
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

struct ResolvedPseudoDecoration {
  /// Style of the decoration, or null if there is none. It belongs to the span, to the
  /// \ref SpanDecorationDrawCache or to the storage that the caller passed.
  const PropertyRegistry* properties = nullptr;
  Entity provider = entt::null;
  bool overridesFill = false;
  bool overridesStroke = false;
};

Entity OccurrenceTextRootEntity(const Registry& registry, Entity textRootEntity,
                                Entity spanSourceEntity, Entity styleEntity) {
  std::size_t depth = 0;
  for (Entity cur = spanSourceEntity; cur != entt::null && cur != textRootEntity;) {
    ++depth;
    const auto* tree = registry.try_get<donner::components::TreeComponent>(cur);
    cur = tree ? tree->parent() : entt::null;
  }
  Entity occCur = styleEntity;
  for (std::size_t i = 0; i < depth && occCur != entt::null; ++i) {
    const auto* tree = registry.try_get<donner::components::TreeComponent>(occCur);
    occCur = tree ? tree->parent() : entt::null;
  }
  return occCur != entt::null ? occCur : styleEntity;
}

ResolvedPseudoDecoration ResolveLightTreePseudoDecoration(
    const components::ComputedTextComponent::TextSpan::PseudoDecorationStyle& decStyle,
    Entity provider) {
  if (!decStyle.style || !hasDrawableDecoration(decStyle.style->textDecoration.get().value())) {
    return {};
  }
  return {decStyle.style.get(), provider, decStyle.overridesFill, decStyle.overridesStroke};
}

struct OccurrenceDecorationTarget {
  Entity styleEntity = entt::null;
  Entity sourceEntity = entt::null;
  Entity provider = entt::null;
  bool hasLayer = false;
  bool applyFirstLine = false;
};

OccurrenceDecorationTarget ResolveOccurrenceDecorationTarget(
    const Registry& registry, Entity textRootEntity, Entity styleEntity, Entity provider,
    const components::ComputedTextComponent::TextSpan& span, bool isFirstLine) {
  if (isFirstLine) {
    const Entity occRoot =
        OccurrenceTextRootEntity(registry, textRootEntity, span.sourceEntity, styleEntity);
    return {occRoot, textRootEntity, occRoot, span.hasFirstLinePseudoStyle, true};
  }
  return {styleEntity, span.sourceEntity, provider, span.hasFirstLetterPseudoStyle,
          span.hasFirstLinePseudoStyle};
}

std::pair<components::ComputedTextComponent::TextSpan::PseudoPropertyMask,
          components::ComputedTextComponent::TextSpan::PseudoPropertyMask>
PseudoDecorationMasks(
    const components::ComputedTextComponent::TextSpan& span,
    const components::ComputedTextComponent::TextSpan::PseudoDecorationStyle& decStyle,
    bool isFirstLine) {
  if (isFirstLine) {
    return {decStyle.style ? decStyle.overrideMask : span.firstLineOverrideMask, {}};
  }
  return {span.firstLineOverrideMask,
          decStyle.style ? decStyle.overrideMask : span.firstLetterOverrideMask};
}

ResolvedPseudoDecoration ResolvedPseudoFromEntry(
    const SpanDecorationDrawCache::OccurrenceEntry& entry) {
  if (!entry.valid || !entry.mergedStyle) {
    return {};
  }
  return {&*entry.mergedStyle, entry.provider, entry.overridesFill, entry.overridesStroke};
}

std::shared_ptr<const SmallVector<RcString, 1>> MatchDecorationFamilyOwner(
    const std::shared_ptr<const PropertyRegistry>& owner, const SmallVector<RcString, 1>& target) {
  if (!owner) {
    return nullptr;
  }
  const auto* stored = owner->fontFamily.getStoredValue();
  if (!stored || !std::ranges::equal(*stored, target)) {
    return nullptr;
  }
  return std::shared_ptr<const SmallVector<RcString, 1>>(owner, stored);
}

std::shared_ptr<const SmallVector<RcString, 1>> ResolveOccurrenceMetricsSharedFamilies(
    const Registry& registry, Entity textRootEntity, Entity resolveEntity,
    const PropertyRegistry& effectiveProps) {
  const auto* target = effectiveProps.fontFamily.getStoredValue();
  if (!target) {
    return nullptr;
  }
  if (const auto* pseudoStyles =
          registry.try_get<components::ComputedTextPseudoStylesComponent>(textRootEntity)) {
    if (auto match = MatchDecorationFamilyOwner(pseudoStyles->firstLetter, *target)) {
      return match;
    }
    if (auto match = MatchDecorationFamilyOwner(pseudoStyles->firstLine, *target)) {
      return match;
    }
  }
  if (const auto* style = registry.try_get<components::ComputedStyleComponent>(resolveEntity);
      style && style->style) {
    if (const auto* stored = style->style->properties.fontFamily.getStoredValue();
        stored && std::ranges::equal(*stored, *target)) {
      return std::shared_ptr<const SmallVector<RcString, 1>>(style->style, stored);
    }
  }
  return nullptr;
}

components::StyleSystem::OccurrenceFontMetricsResolver MakeOccurrenceDecorationMetricsResolver(
    Registry& registry, Entity textRootEntity, SpanDecorationDrawCache& cache) {
  return [&registry, textRootEntity, &cache](Entity resolveEntity,
                                             const PropertyRegistry& effectiveProps,
                                             const Box2d& viewBox) -> FontMetrics {
    const auto sharedFamilies = ResolveOccurrenceMetricsSharedFamilies(
        registry, textRootEntity, resolveEntity, effectiveProps);
    const FontMetrics baseFm = FontMetrics::DefaultsWithFontSize(12.0);
    const DecorationCacheContext cacheCtx{&cache, textRootEntity, nullptr, false,
                                          false,  true,           {},      true};
    DecorationFontCache::ResolvedEntry* entry = FindDecorationCacheEntry(
        registry, resolveEntity, viewBox, &effectiveProps, baseFm, &cacheCtx, sharedFamilies);
    return ResolveDecorationMetrics(registry, resolveEntity, viewBox, &effectiveProps, entry,
                                    sharedFamilies);
  };
}

ResolvedPseudoDecoration ComputeOccurrencePseudoDecoration(
    Registry& registry, Entity textRootEntity, const OccurrenceDecorationTarget& target,
    const PropertyRegistry& occProps, bool isFirstLine,
    const components::ComputedTextComponent::TextSpan::PseudoPropertyMask& firstLineMask,
    const components::ComputedTextComponent::TextSpan::PseudoPropertyMask& firstLetterMask,
    SpanDecorationDrawCache& cache, SpanDecorationDrawCache::OccurrenceEntry& outEntry) {
  const auto metricsResolver =
      MakeOccurrenceDecorationMetricsResolver(registry, textRootEntity, cache);
  components::StyleSystem::OccurrencePseudoMetadata occMeta;
  outEntry.mergedStyle = components::StyleSystem::tryResolveOccurrencePseudoStyle(
      registry, textRootEntity, target.sourceEntity, target.styleEntity, occProps,
      target.applyFirstLine, !isFirstLine, firstLineMask, firstLetterMask, &occMeta,
      &metricsResolver);
  if (!outEntry.mergedStyle.has_value()) {
    outEntry.valid = false;
    return {};
  }
  const TextDecoration layerDec =
      isFirstLine ? occMeta.firstLineDecoration : occMeta.firstLetterDecoration;
  if (!hasDrawableDecoration(layerDec)) {
    outEntry.mergedStyle.reset();
    outEntry.valid = false;
    return {};
  }
  outEntry.mergedStyle->textDecoration.set(layerDec, css::Specificity::FromABC(0, 0, 0));
  outEntry.provider = target.provider;
  outEntry.overridesFill = occMeta.overridesFill;
  outEntry.overridesStroke = occMeta.overridesStroke;
  outEntry.valid = true;
  return ResolvedPseudoFromEntry(outEntry);
}

ResolvedPseudoDecoration ResolvePseudoDecorationForOrigin(
    Registry& registry, Entity textRootEntity, Entity styleEntity, Entity provider,
    const components::ComputedTextComponent::TextSpan& span,
    const components::ComputedTextComponent::TextSpan::PseudoDecorationStyle& decStyle,
    bool isFirstLine, SpanDecorationDrawCache& cache,
    std::optional<PropertyRegistry>& mergedStorage) {
  if (styleEntity == span.sourceEntity) {
    return ResolveLightTreePseudoDecoration(decStyle, provider);
  }
  const OccurrenceDecorationTarget target = ResolveOccurrenceDecorationTarget(
      registry, textRootEntity, styleEntity, provider, span, isFirstLine);
  const auto* occStyle = registry.try_get<components::ComputedStyleComponent>(target.styleEntity);
  if (!target.hasLayer || !occStyle || !occStyle->properties()) {
    return {};
  }
  const auto [firstLineMask, firstLetterMask] = PseudoDecorationMasks(span, decStyle, isFirstLine);
  const SpanDecorationDrawCache::OccurrenceKey key{
      target.styleEntity,    target.sourceEntity, target.provider, isFirstLine,
      target.applyFirstLine, firstLineMask,       firstLetterMask};
  if (const auto it = cache.occurrenceDecorations.find(key);
      it != cache.occurrenceDecorations.end()) {
    return ResolvedPseudoFromEntry(it->second);
  }
  if (cache.occurrenceDecorations.size() < DecorationFontCache::kMaxEntries) {
    auto& entry = cache.occurrenceDecorations[key];
    return ComputeOccurrencePseudoDecoration(registry, textRootEntity, target,
                                             *occStyle->properties(), isFirstLine, firstLineMask,
                                             firstLetterMask, cache, entry);
  }
  SpanDecorationDrawCache::OccurrenceEntry temp;
  const ResolvedPseudoDecoration resolved =
      ComputeOccurrencePseudoDecoration(registry, textRootEntity, target, *occStyle->properties(),
                                        isFirstLine, firstLineMask, firstLetterMask, cache, temp);
  if (!resolved.properties) {
    return {};
  }
  mergedStorage.emplace(std::move(*temp.mergedStyle));
  return {&*mergedStorage, resolved.provider, resolved.overridesFill, resolved.overridesStroke};
}

template <typename ResolvePaint>
void AppendPseudoDecorationOrigin(
    Registry& registry, Entity textRootEntity, Entity styleEntity, Entity provider,
    components::ComputedTextComponent::TextSpan& span,
    const components::ComputedTextComponent::TextSpan::PseudoDecorationStyle& decStyle,
    bool isFirstLine, const Box2d& viewBox, const FontMetrics& baseFm, double strokeScale,
    const std::unordered_map<std::uint64_t, std::uint64_t>& patternSlots,
    const ResolvePaint& resolveSpanPaint, SpanDecorationDrawCache& cache,
    std::array<components::TextDecorationOrigin, components::TextDecorationData::kMaximumOrigins>&
        origins,
    std::size_t& count) {
  std::optional<PropertyRegistry> mergedDecStyle;
  const ResolvedPseudoDecoration resolved =
      ResolvePseudoDecorationForOrigin(registry, textRootEntity, styleEntity, provider, span,
                                       decStyle, isFirstLine, cache, mergedDecStyle);
  if (!resolved.properties) {
    return;
  }
  if (count >= origins.size()) {
    span.lostDecorations = true;
    return;
  }
  const auto [firstLineMask, firstLetterMask] = PseudoDecorationMasks(span, decStyle, isFirstLine);
  const DecorationCacheContext cacheCtx{&cache,
                                        textRootEntity,
                                        &span,
                                        true,
                                        isFirstLine,
                                        styleEntity != span.sourceEntity,
                                        isFirstLine ? firstLineMask : firstLetterMask,
                                        mergedDecStyle.has_value()};
  if (const auto origin =
          BuildDecorationOrigin(registry, resolved.provider, *resolved.properties, viewBox, baseFm,
                                strokeScale, patternSlots, resolveSpanPaint, resolved.properties,
                                resolved.overridesFill, resolved.overridesStroke, &cacheCtx)) {
    origins[count++] = *origin;
  }
}

template <typename ResolvePaint>
void AppendPseudoSpanDecorations(
    Registry& registry, Entity textRootEntity, Entity styleEntity, Entity nearestTextStyleEntity,
    components::ComputedTextComponent::TextSpan& span, const Box2d& viewBox,
    const FontMetrics& baseFm, double strokeScale,
    const std::unordered_map<std::uint64_t, std::uint64_t>& patternSlots,
    const ResolvePaint& resolveSpanPaint, SpanDecorationDrawCache& cache,
    std::array<components::TextDecorationOrigin, components::TextDecorationData::kMaximumOrigins>&
        origins,
    std::size_t& count) {
  const bool hasAnyPseudo = span.hasFirstLinePseudoStyle || span.hasFirstLetterPseudoStyle;
  if (!span.firstLineDecorationStyle.style && !span.firstLetterDecorationStyle.style &&
      (!hasAnyPseudo || styleEntity == span.sourceEntity)) {
    return;
  }
  const Entity provider = DecorationProvider(registry, styleEntity, nearestTextStyleEntity);
  AppendPseudoDecorationOrigin(registry, textRootEntity, styleEntity, provider, span,
                               span.firstLineDecorationStyle, /*isFirstLine=*/true, viewBox, baseFm,
                               strokeScale, patternSlots, resolveSpanPaint, cache, origins, count);
  AppendPseudoDecorationOrigin(registry, textRootEntity, styleEntity, provider, span,
                               span.firstLetterDecorationStyle, /*isFirstLine=*/false, viewBox,
                               baseFm, strokeScale, patternSlots, resolveSpanPaint, cache, origins,
                               count);
}

template <typename ResolvePaint>
void ResolveSpanDecorations(Registry& registry, Entity textRootEntity, Entity styleEntity,
                            components::ComputedTextComponent::TextSpan& span, const Box2d& viewBox,
                            const FontMetrics& baseFm, double strokeScale,
                            const std::unordered_map<std::uint64_t, std::uint64_t>& patternSlots,
                            const ResolvePaint& resolveSpanPaint, SpanDecorationDrawCache& cache) {
  span.textDecoration = TextDecoration::None;
  span.decorations.reset();
  span.lostDecorations = false;
  std::array<components::TextDecorationOrigin, components::TextDecorationData::kMaximumOrigins>
      origins;
  std::size_t count = 0;
  Entity nearestTextStyleEntity =
      registry.all_of<components::TextComponent>(AuthoredTextEntity(registry, styleEntity))
          ? styleEntity
          : entt::null;
  const DecorationCacheContext entityCacheCtx{&cache, textRootEntity, &span, false,
                                              false,  false,          {}};
  for (Entity walkEntity = styleEntity; walkEntity != entt::null;) {
    if (registry.all_of<components::TextComponent>(AuthoredTextEntity(registry, walkEntity))) {
      nearestTextStyleEntity = walkEntity;
    }
    const auto* walkStyle = registry.try_get<components::ComputedStyleComponent>(walkEntity);
    if (walkStyle && walkStyle->properties() &&
        hasDrawableDecoration(walkStyle->properties()->textDecoration.get().value())) {
      if (count == origins.size()) {
        span.lostDecorations = true;
        return;
      }
      const Entity provider = DecorationProvider(registry, walkEntity, nearestTextStyleEntity);
      if (const auto origin = BuildDecorationOrigin(
              registry, provider, *walkStyle->properties(), viewBox, baseFm, strokeScale,
              patternSlots, resolveSpanPaint, nullptr, false, false, &entityCacheCtx)) {
        origins[count++] = *origin;
      }
    }
    const auto* tree = registry.try_get<donner::components::TreeComponent>(walkEntity);
    walkEntity = tree ? tree->parent() : entt::null;
  }
  std::reverse(origins.begin(), origins.begin() + count);
  AppendPseudoSpanDecorations(registry, textRootEntity, styleEntity, nearestTextStyleEntity, span,
                              viewBox, baseFm, strokeScale, patternSlots, resolveSpanPaint, cache,
                              origins, count);
  RetainSpanDecorations(registry, span, origins, count);
}

/// A text span's stroke width, dash lengths and dash offset in user units.
struct SpanStrokeLengths {
  double width = 0.0;                                    ///< `stroke-width`.
  std::shared_ptr<const std::vector<double>> dashArray;  ///< `stroke-dasharray`; null when solid.
  double dashOffset = 0.0;                               ///< `stroke-dashoffset`.
};

/// Resolves one stroke length to user units, lazily fetching font metrics from \p style (or from
/// \p fontMetricsOverride when resolving a pseudo-element's stroke lengths).
double ResolveSpanStrokeLength(const Lengthd& length, EntityHandle style,
                               const PropertyRegistry* fontMetricsOverride, const Box2d& viewBox,
                               double strokeScale, std::optional<FontMetrics>& metrics,
                               const DecorationCacheContext* cacheCtx = nullptr) {
  if (length.isAbsoluteSize() || (!length.hasMathExpr() && length.unit == Lengthd::Unit::Percent)) {
    return length.toPixels(viewBox, FontMetrics{}, Lengthd::Extent::Mixed) * strokeScale;
  }
  if (!metrics) {
    const FontMetrics baseFm = FontMetrics::DefaultsWithFontSize(12.0);
    const auto sharedFamilies =
        ResolveDecorationSharedFamilies(*style.registry(), style.entity(), cacheCtx);
    DecorationFontCache::ResolvedEntry* cacheEntry =
        FindDecorationCacheEntry(*style.registry(), style.entity(), viewBox, fontMetricsOverride,
                                 baseFm, cacheCtx, sharedFamilies);
    metrics = ResolveDecorationMetrics(*style.registry(), style.entity(), viewBox,
                                       fontMetricsOverride, cacheEntry, sharedFamilies);
  }
  return length.toPixels(viewBox, *metrics, Lengthd::Extent::Mixed) * strokeScale;
}

/// Resolves the stroke lengths of the spans styled by \p properties, as `toStrokeParams` resolves
/// the text root's (\ref StrokeLengthResolver), multiplied by \p strokeScale, the text's
/// `non-scaling-stroke` adjustment. The dash lengths are returned apart, for the caller to share.
std::pair<SpanStrokeLengths, std::vector<double>> ResolveSpanStrokeLengths(
    EntityHandle style, const PropertyRegistry& properties, const Box2d& viewBox,
    double strokeScale, const PropertyRegistry* fontMetricsOverride = nullptr,
    const DecorationCacheContext* cacheCtx = nullptr) {
  std::optional<FontMetrics> metrics;
  const auto toPixels = [&](const Lengthd& length) {
    return ResolveSpanStrokeLength(length, style, fontMetricsOverride, viewBox, strokeScale,
                                   metrics, cacheCtx);
  };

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
  /// Constructor. \p registry must outlive the cache.
  explicit SpanStrokeLengthCache(Registry& registry UTILS_LIFETIME_BOUND) : registry_(registry) {}

  /// The registry that the constructor received.
  Registry& registry() const UTILS_LIFETIME_BOUND { return registry_; }

  /// Number of styles whose stroke lengths were converted, with repeats.
  std::size_t resolutions() const { return resolutions_; }

  /// The stroke lengths of the spans styled by \p styleEntity, whose style is \p properties.
  const SpanStrokeLengths& lengthsFor(Entity styleEntity, const PropertyRegistry& properties,
                                      const Box2d& viewBox, double strokeScale) {
    auto [found, inserted] = byStyle_.try_emplace(styleEntity);
    if (inserted) {
      ++resolutions_;
      auto [lengths, dashes] = ResolveSpanStrokeLengths(EntityHandle(registry_, styleEntity),
                                                        properties, viewBox, strokeScale);
      lengths.dashArray = share(std::move(dashes));
      found->second = std::move(lengths);
    }
    return found->second;
  }

  /// The stroke lengths of a span styled by \p properties, a pseudo-element style merged for
  /// \p styleEntity. The cache identifies the style by its address, so it must stay in place while
  /// the cache exists.
  const SpanStrokeLengths& lengthsForPseudo(
      Entity styleEntity, const PropertyRegistry& properties, const Box2d& viewBox,
      double strokeScale, const DecorationCacheContext& cacheCtx) UTILS_LIFETIME_BOUND {
    auto [found, inserted] = byPseudoStyle_.try_emplace(PseudoKey{styleEntity, &properties});
    if (inserted) {
      ++resolutions_;
      auto [lengths, dashes] =
          ResolveSpanStrokeLengths(EntityHandle(registry_, styleEntity), properties, viewBox,
                                   strokeScale, &properties, &cacheCtx);
      lengths.dashArray = share(std::move(dashes));
      found->second = std::move(lengths);
    }
    return found->second;
  }

private:
  struct PseudoKey {
    Entity styleEntity = entt::null;
    const PropertyRegistry* properties = nullptr;
    bool operator==(const PseudoKey&) const = default;
  };

  struct PseudoKeyHash {
    std::size_t operator()(const PseudoKey& key) const {
      const std::size_t h1 = std::hash<Entity>()(key.styleEntity);
      const std::size_t h2 = std::hash<const PropertyRegistry*>()(key.properties);
      return h1 ^ (h2 + 0x9e3779b9u + (h1 << 6) + (h1 >> 2));
    }
  };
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
  std::size_t resolutions_ = 0;
  std::unordered_map<Entity, SpanStrokeLengths> byStyle_;
  std::unordered_map<PseudoKey, SpanStrokeLengths, PseudoKeyHash> byPseudoStyle_;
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
/// from \p strokeLengths. \p hasPseudoStyle says whether \p properties include pseudo-element
/// styles.
void ResolveSpanStroke(const PropertyRegistry& properties, bool hasPseudoStyle,
                       Entity textRootEntity, Entity styleEntity, const Box2d& viewBox,
                       double strokeScale, SpanStrokeLengthCache& strokeLengths,
                       SpanDecorationDrawCache& decorationCache,
                       components::ComputedTextComponent::TextSpan& span) {
  if (hasPseudoStyle) {
    const DecorationCacheContext cacheCtx{
        &decorationCache,
        textRootEntity,
        &span,
        true,
        !span.hasFirstLetterPseudoStyle,
        styleEntity != span.sourceEntity,
        span.hasFirstLetterPseudoStyle ? span.firstLetterOverrideMask : span.firstLineOverrideMask};
    const SpanStrokeLengths& lengths =
        strokeLengths.lengthsForPseudo(styleEntity, properties, viewBox, strokeScale, cacheCtx);
    span.strokeWidth = lengths.width;
    span.strokeDashArray = lengths.dashArray;
    span.strokeDashOffset = lengths.dashOffset;
  } else {
    const SpanStrokeLengths& lengths =
        strokeLengths.lengthsFor(styleEntity, properties, viewBox, strokeScale);
    span.strokeWidth = lengths.width;
    span.strokeDashArray = lengths.dashArray;
    span.strokeDashOffset = lengths.dashOffset;
  }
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
    components::ComputedTextComponent::TextSpan& span, bool externalFill, bool externalStroke,
    const PaintServer& fillPaint, const PaintServer& strokePaint,
    const std::unordered_map<std::uint64_t, std::uint64_t>& patternSlots) {
  span.fillPatternSlot = !externalFill
                             ? SpanPatternSlot(patternSlots, span.resolvedFill, /*forStroke=*/false,
                                               SpanPatternSourceForPaint(fillPaint))
                             : std::nullopt;
  span.strokePatternSlot =
      !externalStroke ? SpanPatternSlot(patternSlots, span.resolvedStroke, /*forStroke=*/true,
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

struct ResolvedSpanPaintContext {
  /// Style that paints the span, or null if there is none. It belongs to the element's computed
  /// style, to the span or to the \ref SpanDecorationDrawCache.
  const PropertyRegistry* properties = nullptr;
  bool externalFill = false;
  bool externalStroke = false;
  std::optional<double> pseudoOpacity;
};

/// Returns the cached paint-style override entry for one occurrence text span. The returned
/// reference aliases an entry stored in \p decorationCache and must not outlive \p decorationCache.
const SpanDecorationDrawCache::PaintStyleEntry& LookupOrResolveOccurrencePaintStyle(
    Registry& registry, Entity textRootEntity,
    const components::ComputedTextComponent::TextSpan& span, Entity styleEntity,
    const PropertyRegistry& occurrenceProperties,
    SpanDecorationDrawCache& decorationCache UTILS_LIFETIME_BOUND) {
  const SpanDecorationDrawCache::PaintStyleKey key{span.sourceEntity,
                                                   styleEntity,
                                                   span.hasFirstLinePseudoStyle,
                                                   span.hasFirstLetterPseudoStyle,
                                                   span.firstLineOverrideMask,
                                                   span.firstLetterOverrideMask};
  if (const auto found = decorationCache.occurrencePaintStyles.find(key);
      found != decorationCache.occurrencePaintStyles.end()) {
    return found->second;
  }
  const auto metricsResolver =
      MakeOccurrenceDecorationMetricsResolver(registry, textRootEntity, decorationCache);
  components::StyleSystem::OccurrencePseudoMetadata occMeta;
  std::optional<PropertyRegistry> merged = components::StyleSystem::tryResolveOccurrencePseudoStyle(
      registry, textRootEntity, span.sourceEntity, styleEntity, occurrenceProperties,
      span.hasFirstLinePseudoStyle, span.hasFirstLetterPseudoStyle, span.firstLineOverrideMask,
      span.firstLetterOverrideMask, &occMeta, &metricsResolver);
  SpanDecorationDrawCache::PaintStyleEntry entry;
  if (merged.has_value()) {
    entry.mergedStyle = std::move(merged);
    entry.pseudoOpacity = occMeta.pseudoOpacity;
    entry.overridesFill = occMeta.overridesFill;
    entry.overridesStroke = occMeta.overridesStroke;
  }
  auto [inserted, ok] = decorationCache.occurrencePaintStyles.emplace(key, std::move(entry));
  (void)ok;
  return inserted->second;
}

ResolvedSpanPaintContext ResolveSpanPaintContext(
    Registry& registry, Entity textRootEntity,
    const components::ComputedTextComponent::TextSpan& span, Entity styleEntity,
    const components::ComputedStyleComponent* style, SpanDecorationDrawCache& decorationCache) {
  ResolvedSpanPaintContext result;
  result.pseudoOpacity = span.pseudoOpacity;
  const PropertyRegistry* occurrenceProperties = style ? style->properties() : nullptr;
  bool overridesFill = span.pseudoOverridesFill;
  bool overridesStroke = span.pseudoOverridesStroke;
  if (!span.pseudoStyle) {
    result.properties = occurrenceProperties;
  } else if (styleEntity != span.sourceEntity && occurrenceProperties != nullptr) {
    const SpanDecorationDrawCache::PaintStyleEntry& entry = LookupOrResolveOccurrencePaintStyle(
        registry, textRootEntity, span, styleEntity, *occurrenceProperties, decorationCache);
    if (entry.mergedStyle.has_value()) {
      result.properties = &*entry.mergedStyle;
      result.pseudoOpacity = entry.pseudoOpacity;
      overridesFill = entry.overridesFill;
      overridesStroke = entry.overridesStroke;
    } else {
      result.properties = occurrenceProperties;
      result.pseudoOpacity.reset();
      overridesFill = false;
      overridesStroke = false;
    }
  } else {
    result.properties = span.pseudoStyle.get();
  }
  result.externalFill = !overridesFill && style && style->externalFill;
  result.externalStroke = !overridesStroke && style && style->externalStroke;
  return result;
}

void ResolveSpanTextShadows(const PropertyRegistry& properties, const Box2d& viewBox,
                            components::ComputedTextComponent::TextSpan& span) {
  const std::vector<TextShadow> declaredShadows = properties.textShadow.get().value();
  if (declaredShadows.empty()) {
    span.textShadows.reset();
    return;
  }
  const double usedFontSize = properties.fontSize.get().value().value;
  const FontMetrics shadowMetrics =
      span.fontMetrics ? *span.fontMetrics : FontMetrics::DefaultsWithFontSize(usedFontSize);
  auto resolvedShadows = std::make_shared<std::vector<components::ResolvedTextShadow>>();
  resolvedShadows->reserve(declaredShadows.size());
  for (const TextShadow& shadow : declaredShadows) {
    const double ox =
        ResolveDecorationLengthValue(shadow.offsetX, usedFontSize, viewBox, shadowMetrics);
    const double oy =
        ResolveDecorationLengthValue(shadow.offsetY, usedFontSize, viewBox, shadowMetrics);
    const double br =
        ResolveDecorationLengthValue(shadow.blurRadius, usedFontSize, viewBox, shadowMetrics);
    if (!std::isfinite(ox) || !std::isfinite(oy) || !std::isfinite(br)) {
      continue;
    }
    const css::RGBA color = shadow.color.value_or(css::Color(css::Color::CurrentColor{}))
                                .resolve(span.currentColor, 1.0f);
    resolvedShadows->push_back(components::ResolvedTextShadow{ox, oy, std::max(0.0, br), color});
  }
  span.textShadows = resolvedShadows->empty() ? nullptr : std::move(resolvedShadows);
}

void ResolveSpanEmphasis(const PropertyRegistry& properties,
                         components::ComputedTextComponent::TextSpan& span) {
  const TextEmphasisStyle emphasisStyle = properties.textEmphasisStyle.get().value();
  if (emphasisStyle.kind == TextEmphasisStyle::Kind::None) {
    span.emphasis.reset();
    return;
  }
  const css::RGBA emphasisColor = properties.textEmphasisColor.get()
                                      .value_or(css::Color(css::Color::CurrentColor{}))
                                      .resolve(span.currentColor, 1.0f);
  span.emphasis = components::ResolvedTextEmphasis{emphasisStyle, emphasisColor,
                                                   properties.textEmphasisPosition.get().value()};
}

/// Applies computed paint, stroke, and span pattern slots from \p style onto \p span.
template <typename ResolvePaintFn>
std::optional<double> ApplySpanComputedStyle(
    Registry& registry, Entity textRootEntity, components::ComputedTextComponent::TextSpan& span,
    Entity styleEntity, const components::ComputedStyleComponent* style, const Box2d& viewBox,
    double strokeScale, SpanStrokeLengthCache& strokeLengths,
    SpanDecorationDrawCache& decorationCache, bool updatePatternSlots,
    const std::unordered_map<std::uint64_t, std::uint64_t>& patternSlots,
    const ResolvePaintFn& resolveSpanPaint) {
  const ResolvedSpanPaintContext paintContext =
      ResolveSpanPaintContext(registry, textRootEntity, span, styleEntity, style, decorationCache);
  if (paintContext.properties == nullptr) {
    if (updatePatternSlots) {
      ClearSpanPatternSlotPair(span);
    }
    return paintContext.pseudoOpacity;
  }
  const PropertyRegistry& properties = *paintContext.properties;
  const PaintServer fillPaint = properties.fill.get().value();
  const PaintServer strokePaint = properties.stroke.get().value();
  span.currentColor = ResolvedCurrentColor(properties);
  span.resolvedFill = ResolveCurrentColorInPaint(
      resolveSpanPaint(fillPaint, paintContext.externalFill, false), span.currentColor);
  span.resolvedStroke = ResolveCurrentColorInPaint(
      resolveSpanPaint(strokePaint, paintContext.externalStroke, true), span.currentColor);
  span.hasComputedPaint = true;
  span.fillOpacity = properties.fillOpacity.get().value();
  span.strokeOpacity = properties.strokeOpacity.get().value();
  // INVARIANT: After a refusal by the style budget the span is painted with only the style of its
  // element. Its stroke lengths then must not use the fonts of the pseudo-element.
  const bool hasPseudoStyle = span.pseudoStyle && !(style && style->properties() == &properties);
  ResolveSpanStroke(properties, hasPseudoStyle, textRootEntity, styleEntity, viewBox, strokeScale,
                    strokeLengths, decorationCache, span);
  span.paintOrder = properties.paintOrder.get().value();
  ResolveSpanTextShadows(properties, viewBox, span);
  ResolveSpanEmphasis(properties, span);
  if (updatePatternSlots) {
    AssignSpanPatternSlotPair(span, paintContext.externalFill, paintContext.externalStroke,
                              fillPaint, strokePaint, patternSlots);
  }
  return paintContext.pseudoOpacity;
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
                          DecorationFontCache& decorationFontCache,
                          RendererDriver::TextPreparationStats& textPreparationStats,
                          const std::function<bool()>& shouldCancel = {},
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
  SpanDecorationDrawCache decorationCache(decorationFontCache);
  const std::size_t sweepsBefore = decorationFontCache.sweeps;
  const bool updatePatternSlots = !spanPatterns.empty() || text.spanPatternSlotsAssigned;
  const std::unordered_map<std::uint64_t, std::uint64_t> patternSlots =
      spanPatterns.empty() ? std::unordered_map<std::uint64_t, std::uint64_t>{}
                           : BuildSpanPatternSlots(spanPatterns, spanPatternSlotBase);

  for (auto& span : text.spans) {
    if (shouldCancel && shouldCancel()) {
      return;
    }
    if (span.sourceEntity == entt::null) {
      if (updatePatternSlots) {
        ClearSpanPatternSlotPair(span);
      }
      continue;
    }

    const FontMetrics baseFm = FontMetrics::DefaultsWithFontSize(12.0);
    const auto [styleEntity, style] = SpanStyleSource(registry, styleContext, span.sourceEntity);
    const std::optional<double> effectivePseudoOpacity = ApplySpanComputedStyle(
        registry, textRootHandle.entity(), span, styleEntity, style, viewBox, strokeScale,
        strokeLengths, decorationCache, updatePatternSlots, patternSlots, resolveSpanPaint);
    if (refreshLayoutAndOwnership) {
      const SpanLayerOwnership ownership = ResolveSpanLayerOwnership(
          registry, textRootHandle.entity(), span.sourceEntity, spansHaveOwnEffectInstances);
      span.effectOwner = ownership.effectOwner;
      span.opacity = ownership.opacity;
      if (effectivePseudoOpacity.has_value()) {
        span.opacity *= *effectivePseudoOpacity;
      }
    }
    ResolveSpanDecorations(registry, textRootHandle.entity(), styleEntity, span, viewBox, baseFm,
                           strokeScale, patternSlots, resolveSpanPaint, decorationCache);
  }
  textPreparationStats.strokeLengthResolutions += strokeLengths.resolutions();
  textPreparationStats.decorationCacheSweeps += decorationFontCache.sweeps - sweepsBefore;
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

/// Whether a text with \p style, or a decoration that starts there, can paint outside the glyphs
/// and their strokes, by a distance that the author sets. False without a style.
bool PaintsAwayFromGlyphs(const PropertyRegistry* style) {
  if (style == nullptr) {
    return false;
  }
  if (!style->textShadow.get().value().empty() ||
      style->textEmphasisStyle.get().value().kind != TextEmphasisStyle::Kind::None) {
    return true;
  }
  return hasDrawableDecoration(style->textDecoration.get().value()) &&
         (style->textUnderlineOffset.get().value().kind == TextUnderlineOffset::Kind::Length ||
          style->textUnderlinePosition.get().value() != TextUnderlinePosition::Auto ||
          style->textDecorationThickness.get().value().kind ==
              TextDecorationThickness::Kind::Length);
}

/// \ref PaintsAwayFromGlyphs for the computed style of \p element.
bool ElementPaintsAwayFromGlyphs(const Registry& registry, Entity element) {
  const auto* style = registry.try_get<components::ComputedStyleComponent>(element);
  return style != nullptr && style->properties() && PaintsAwayFromGlyphs(&*style->properties());
}

/// \ref PaintsAwayFromGlyphs for an ancestor of \p text. True if there are too many to look at.
bool AncestorPaintsAwayFromGlyphs(const Registry& registry, Entity text) {
  // SPEC: CSS Text Decoration 3, 2: a decoration of an ancestor is drawn on the text with the
  // values of the ancestor.
  constexpr int kMaximumAncestors = 64;
  Entity element = text;
  for (int i = 0; i < kMaximumAncestors; ++i) {
    const auto* tree = registry.try_get<donner::components::TreeComponent>(element);
    if (tree == nullptr || tree->parent() == entt::null) {
      return false;
    }
    element = tree->parent();
    if (ElementPaintsAwayFromGlyphs(registry, element)) {
      return true;
    }
  }
  return true;
}

/// Whether a part of the text that \p instance draws can paint outside its glyphs and their
/// strokes.
/// @param textRoot Entity with the spans of the text.
bool TextPaintsAwayFromGlyphs(Registry& registry,
                              const components::RenderingInstanceComponent& instance,
                              Entity textRoot) {
  const EntityHandle text = instance.styleHandle(registry);
  bool paintsAway = AncestorPaintsAwayFromGlyphs(registry, text.entity());
  donner::components::ForAllChildrenRecursive(text, [&](EntityHandle element) {
    paintsAway = paintsAway || ElementPaintsAwayFromGlyphs(registry, element.entity());
  });
  const auto* computed = registry.try_get<components::ComputedTextComponent>(textRoot);
  if (paintsAway || computed == nullptr) {
    return paintsAway;
  }
  return std::ranges::any_of(computed->spans, [](const auto& span) {
    return PaintsAwayFromGlyphs(span.pseudoStyle.get()) ||
           PaintsAwayFromGlyphs(span.firstLineDecorationStyle.style.get()) ||
           PaintsAwayFromGlyphs(span.firstLetterDecorationStyle.style.get());
  });
}

/// Surface bounds of the fill and stroke of a text with the object bounding box \p box, or nullopt
/// when its stroke has no finite reach.
std::optional<Box2d> TextFillAndStrokeBounds(Registry& registry,
                                             const components::RenderingInstanceComponent& instance,
                                             const Box2d& box, NonScalingStrokeMode strokeMode,
                                             const Transform2d& surfaceFromCanvas) {
  // INVARIANT: Glyphs can reach outside the object bounding box, so the box alone would cut their
  // paint.
  const double reach =
      std::min(box.width(), box.height()) + TextStrokeReach(registry, instance, strokeMode);
  if (!std::isfinite(reach)) {
    return std::nullopt;
  }
  return (instance.worldFromEntityTransform * surfaceFromCanvas)
      .transformBox(box.inflatedBy(reach));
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

  return TextFillAndStrokeBounds(
      registry, instance, RenderingObjectBoundingBox(registry, styleHandle).value_or(Box2d()),
      strokeMode, surfaceFromCanvas);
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

/// The object bounding box that the fill and stroke of \p instance refer to.
Box2d PaintObjectBoundingBox(Registry& registry,
                             const components::RenderingInstanceComponent& instance) {
  // SPEC: SVG 2, section 11.2: objectBoundingBox units are relative to the entire text element,
  // even for a paint that only a part of the text shows.
  const EntityHandle element = instance.textSpanRoot != entt::null
                                   ? EntityHandle(registry, instance.textSpanRoot)
                                   : instance.styleHandle(registry);
  return RenderingObjectBoundingBox(registry, element).value_or(Box2d());
}

/// Resolve pattern placement without changing renderer state or retaining component borrows.
/// @param[out] lost Set if the pattern has a place, but its transform is not finite.
/// @return The placement, or nullopt if the pattern paints nothing.
std::optional<PatternPlacement> ResolvePatternPlacement(
    Registry& registry, const components::RenderingInstanceComponent& instance,
    const components::PaintResolvedReference& ref, EntityHandle target,
    const components::ComputedPatternComponent& pattern, Box2d rect, bool& lost) {
  lost = false;
  if (components::ViewBoxDisablesRendering(pattern.viewBox)) {
    return std::nullopt;
  }

  const Box2d viewBox = components::LayoutSystem().getViewBox(instance.dataHandle(registry));
  // INVARIANT: Paint inherited through `context-fill` or `context-stroke` resolves
  // objectBoundingBox units against the context element, not against the shape that consumes it.
  const Box2d pathBounds = ref.contextRemap ? ref.contextRemap->contextBounds
                                            : PaintObjectBoundingBox(registry, instance);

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

  const auto* maybeTransformComponent =
      target.try_get<components::ComputedLocalTransformComponent>();
  Transform2d contextFromPattern;
  if (maybeTransformComponent) {
    const Vector2d origin = maybeTransformComponent->transformOrigin;
    // INVARIANT: Translate by `-origin` first, as LayoutSystem::getEntityFromParentTransform does
    // for shapes. The other order moves the tile away from its `transform-origin` (#621).
    const FontMetrics patternFontMetrics =
        components::LayoutSystem::resolveFontMetrics(*target.registry(), target.entity(), viewBox);
    const std::optional<Transform2d> maybeParentFromEntity =
        maybeTransformComponent->rawCssTransform.tryCompute(viewBox, patternFontMetrics);
    if (!maybeParentFromEntity.has_value()) {
      lost = true;
      return std::nullopt;
    }
    contextFromPattern =
        Transform2d::Translate(-origin) * *maybeParentFromEntity * Transform2d::Translate(origin);
    // INVARIANT: Test the pattern's own transform. A transform after it can magnify the rounding
    // error, and the product would then not count as singular.
    if (IsSingular(contextFromPattern)) {
      return std::nullopt;
    }
  }

  const Transform2d entityFromContextTransform =
      ref.contextRemap ? ref.contextRemap->entityFromContextTransform : Transform2d();
  const Transform2d targetFromPattern =
      Transform2d::Translate(rect.topLeft) * contextFromPattern * entityFromContextTransform;
  if (!std::all_of(std::begin(targetFromPattern.data), std::end(targetFromPattern.data),
                   [](double value) { return std::isfinite(value); })) {
    lost = !IsSingular(targetFromPattern);
    return std::nullopt;
  }

  return PatternPlacement{rect.toOrigin(), patternContentFromPatternTile, targetFromPattern};
}

/// \ref ResolvePatternPlacement for a pattern whose tile has an area, but can be too small to draw.
/// @param[out] lost Set if the pattern has something to paint, but its transform is not finite or
///   its tile is too small.
/// @return The placement, or nullopt if no tile can be drawn.
std::optional<PatternPlacement> ResolveDrawablePatternPlacement(
    Registry& registry, const components::RenderingInstanceComponent& instance,
    const components::PaintResolvedReference& ref, EntityHandle target,
    const components::ComputedPatternComponent& pattern, const Transform2d& surfaceFromEntity,
    bool& lost) {
  const Box2d& rect = pattern.tileRect;
  std::optional<PatternPlacement> placement =
      ResolvePatternPlacement(registry, instance, ref, target, pattern, rect, lost);
  if (placement && (NearZero(rect.width()) || NearZero(rect.height()))) {
    lost = PatternTileIsLost(rect, placement->targetFromPattern * surfaceFromEntity);
    return std::nullopt;
  }
  return placement;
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
  stroke.leftOutDashes = lengths.leftOutDashes;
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
    // INVARIANT: Only marker placement can fill in an unresolved remap. A caller that strokes a
    // path must pass its paint through `applyDrawTimeContextRemaps` first, or this stops the
    // process.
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
  paint.shapeRendering = properties.shapeRendering.get().value();
  paint.colorRendering = properties.colorRendering.get().value();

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
/// `<clipPath>`'s own transform and stay in the referencing space, as in
/// `BoundingBoxQuery::ownClipRegion()`.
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

/// Whether \p instance has a `<clipPath>` that is placed by the box of the element.
bool HasClipPathOnItsBox(const components::RenderingInstanceComponent& instance) {
  return instance.clipPath && instance.clipPath->units == ClipPathUnits::ObjectBoundingBox;
}

/// Replaces the shapes of \p clip with an empty one, so that it hides everything.
void HideEverything(ResolvedClip& clip) {
  clip.clipPaths.assign(1, ClipPathShape());
  clip.clipPathUnitsTransform = Transform2d();
  clip.sourceEntity = EntityHandle();
}

ResolvedClip toResolvedClip(const components::RenderingInstanceComponent& instance,
                            const components::ComputedStyleComponent& style, Registry& registry,
                            RendererTextMaterializationBudget& copyBudget,
                            RendererDriver::SecurityStats* securityStats) {
  ResolvedClip clip;
  clip.clipRect = instance.clipRect;

  if (const auto* clipPaths =
          instance.styleHandle(registry).try_get<components::ComputedClipPathsComponent>()) {
    clip.contentRefused = clipPaths->contentRefused();
    const OuterClipTransforms outerTransforms = ResolveOuterClipTransforms(
        *clipPaths, instance.clipPath,
        HasClipPathOnItsBox(instance)
            ? RenderingObjectBoundingBox(registry, instance.styleHandle(registry))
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
      // SPEC: CSS Masking 1, section 6.2: `clip-rule` applies to the graphics elements inside a
      // `<clipPath>`. The value on the referencing element does not change the clip.
      shape.fillRule = path.clipRule == ClipRule::EvenOdd ? FillRule::EvenOdd : FillRule::NonZero;
      shape.parentFromEntity = FoldOuterClipShapeTransform(path, outerTransforms);
      shape.layer = path.layer;
      shape.groupPathCount = path.groupPathCount;
      clip.clipPaths.push_back(std::move(shape));
    });
  }

  // INVARIANT: A clip path without geometry, such as an empty `<clipPath>`, hides everything. An
  // empty list would mean no clip, so add an empty path.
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

  // INVARIANT: Fill in the stroke parameters for gradient and pattern strokes too, or the renderer
  // does not stroke the text outlines.
  if (!std::holds_alternative<PaintServer::None>(instance.resolvedStroke)) {
    params.strokeParams =
        toStrokeParams(registry, instance, style, TextNonScalingStrokeMode(instance, style));
  }

  params.fontFamilies = properties.fontFamily.get().value();
  params.fontSize = properties.fontSize.get().value();
  params.fontSizeAdjust = properties.fontSizeAdjust.get().value();
  params.fontWeight = properties.fontWeight.get().value();
  params.fontStyle = properties.fontStyle.get().value();
  params.fontStretch = static_cast<FontStretch>(properties.fontStretch.get().value());
  params.viewBox = components::LayoutSystem().getViewBox(textRootHandle);
  params.fontMetrics = components::LayoutSystem::resolveFontMetrics(
      registry, instance.styleHandle(registry).entity(), params.viewBox);
  if (!properties.lineHeight.get().value().isNormal()) {
    params.lineHeightPx = params.fontMetrics.lhPx;
  }
  params.textAnchor = properties.textAnchor.get().value();
  params.direction =
      UsedDirection(properties.direction.get().value(), properties.writingMode.get().value(),
                    properties.textOrientation.get().value());
  params.bidiOverride = OverridesBidi(properties.unicodeBidi.get().value());
  params.bidiPlaintext = properties.unicodeBidi.get().value() == UnicodeBidi::Plaintext;
  params.textDecoration = properties.textDecoration.get().value();
  params.writingMode = properties.writingMode.get().value();

  params.letterSpacingPx = properties.letterSpacing.get().value().toPixels(
      params.viewBox, params.fontMetrics, Lengthd::Extent::X);
  params.wordSpacingPx = properties.wordSpacing.get().value().toPixels(
      params.viewBox, params.fontMetrics, Lengthd::Extent::X);

  if (const auto inlineSize = properties.inlineSize.get()) {
    params.inlineSizePx =
        inlineSize->toPixels(params.viewBox, params.fontMetrics, Lengthd::Extent::X);
  }

  if (textComp) {
    params.textLength = textComp->textLength;
    params.lengthAdjust = components::PresentedLengthAdjust(registry, textRootHandle.entity());
  }

  params.textIndentPx =
      ResolveTextIndentPx(registry, instance.styleHandle(registry).entity(), properties,
                          params.inlineSizePx, params.viewBox, params.fontMetrics);

  if (auto* resourceManager = registry.ctx().find<components::ResourceManagerContext>()) {
    params.fontFaces = resourceManager->fontFaces();
  }

  params.textRootEntity = textRootHandle.entity();
  params.spanEffectOwner = instance.textSpanRoot != entt::null ? instance.dataEntity : entt::null;
  params.textRendering = properties.textRendering.get().value();
  params.colorRendering = properties.colorRendering.get().value();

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

bool IsDrawCancelled(const std::function<bool()>& shouldCancel);

constexpr std::size_t kMaxFrameLocalTextCopyBytes = 32 * 1024 * 1024;

/// Checks cancellation and charges a local \ref components::ComputedTextComponent copy against
/// the per-frame budget before cloning its positions, paths and other owned storage.
bool ReserveLocalTextCopy(const components::ComputedTextComponent& text,
                          RendererDriverTextFrameCache& cache,
                          const std::function<bool()>& shouldCancel) {
  if (IsDrawCancelled(shouldCancel)) {
    return false;
  }
  const std::size_t copyBytes = components::EstimateComputedTextCopyBytes(text);
  if (copyBytes > kMaxFrameLocalTextCopyBytes - cache.localTextCopyBytes) {
    cache.lostText = true;
    return false;
  }
  cache.localTextCopyBytes += copyBytes;
  return true;
}

/// Takes the spans that an instance draws, and how it draws them.
using InstanceTextVisitor =
    std::function<void(const components::ComputedTextComponent& text, const TextParams& params)>;

#ifdef DONNER_TEXT_ENABLED
/// The laid-out runs for @p textRootHandle: its cached geometry when that is current for the fonts
/// lent now, otherwise a fresh layout. Sets @p refused to whether a limit removed the whole text.
std::vector<TextRun> TextRootRuns(Registry& registry, TextEngine& textEngine,
                                  EntityHandle textRootHandle,
                                  const components::ComputedTextComponent& text,
                                  const TextParams& params, bool& refused) {
  const auto* fonts = registry.ctx().find<FontManager>();
  const uint64_t hostFontKey = fonts ? fonts->hostFontKey() : 0;
  const auto* cached =
      registry.try_get<components::ComputedTextGeometryComponent>(textRootHandle.entity());
  if (cached == nullptr) {
    return textEngine.layout(text, ToTextLayoutParams(params), &refused);
  }
  // INVARIANT: Runs laid out under other lent fonts can name faces that this occurrence does not
  // see, so lay the text out again.
  if (cached->hostFontKey != hostFontKey || cached->retryAfterTextPathWorkRejection) {
    cached = &textEngine.ensureComputedTextGeometryComponent(textRootHandle);
    refused = cached->layoutRefused;
    return cached->runs;
  }
  if (cached->runs.empty()) {
    return textEngine.layout(text, ToTextLayoutParams(params), &refused);
  }
  refused = cached->layoutRefused;
  return cached->runs;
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
                     RendererDriverTextFrameCache& textFrameCache,
                     RendererDriverTextFrameCache::Root& preparedRoot,
                     RendererDriver::TextPreparationStats& stats) {
  ++stats.fullElementStylePasses;
  std::optional<components::ComputedTextComponent> localTextCopy;
  components::ComputedTextComponent* workingText = &text;
  if (text.needsWrappedFirstLineTrim) {
    if (!ReserveLocalTextCopy(text, textFrameCache, params.shouldCancel)) {
      preparedRoot.prepared = !IsDrawCancelled(params.shouldCancel);
      preparedRoot.lostText = textFrameCache.lostText;
      return;
    }
    localTextCopy.emplace(text);
    workingText = &*localTextCopy;
  }
  TextEngine& textEngine = registry.ctx().get<TextEngine>();
  textEngine.resolvePerSpanLayoutStyles(textRootHandle, *workingText);
  bool layoutRefused = false;
  std::vector<TextRun> runs =
      TextRootRuns(registry, textEngine, textRootHandle, *workingText, params, layoutRefused);
  if (layoutRefused) {
    // INVARIANT: Keep the spans of a refused text. Their paint tells the masks whether they lose
    // something.
    runs.resize(std::max(runs.size(), workingText->spans.size()));
  }
  preparedRoot.elementBounds = ComputeTextBounds(textEngine, runs);
  preparedRoot.svgGlyphs =
      SelectTextRootSvgGlyphs(registry, textEngine, *workingText, runs, params.shouldCancel);

  for (size_t runIndex = 0; runIndex < runs.size(); ++runIndex) {
    Entity owner = entt::null;
    if (runIndex < workingText->spans.size() &&
        workingText->spans[runIndex].sourceEntity != entt::null) {
      auto& span = workingText->spans[runIndex];
      const SpanLayerOwnership ownership =
          ResolveSpanLayerOwnership(registry, textRootHandle.entity(), span.sourceEntity,
                                    /*spansHaveOwnEffectInstances=*/true);
      span.effectOwner = ownership.effectOwner;
      span.opacity = ownership.opacity;
      if (span.pseudoOpacity.has_value()) {
        span.opacity *= *span.pseudoOpacity;
      }
      owner = span.effectOwner;
    }
    auto& group = preparedRoot.groups[owner];
    if (!group.prepared) {
      group.prepared = std::make_shared<PreparedTextDraw>();
      group.prepared->elementBounds = preparedRoot.elementBounds;
      group.prepared->layoutRefused = layoutRefused;
      group.text.spanPatternSlotsAssigned = workingText->spanPatternSlotsAssigned;
    }
    if (runIndex < workingText->spans.size()) {
      group.text.spans.push_back(workingText->spans[runIndex]);
    }
    group.prepared->runs.push_back(std::move(runs[runIndex]));
  }
  preparedRoot.prepared = true;
}

bool VisitPreparedInstanceText(const InstanceTextVisitor& visit, Registry& registry,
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
    PrepareTextRoot(registry, textRootHandle, text, textParams, textFrameCache, preparedRoot,
                    textPreparationStats);
  }
  textFrameCache.lostText = preparedRoot.lostText;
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
                         textFrameCache.spanPatternSlotBase(registry, instance),
                         textFrameCache.decorationFonts, textPreparationStats,
                         textParams.shouldCancel);
    if (textParams.shouldCancel && textParams.shouldCancel()) {
      return true;
    }
    group.stylesResolved = true;
  }
  textParams.preparedTextDraw = group.prepared;
  textParams.svgGlyphSelector = preparedRoot.svgGlyphs;
  visit(group.text, textParams);
  return true;
}
#endif

bool IsDrawCancelled(const std::function<bool()>& shouldCancel) {
  return shouldCancel && shouldCancel();
}

/// The computed style of the text root, or null if it has none or it has no properties. The result
/// is \p style or the component of \p textRootHandle, and must not outlive it.
const components::ComputedStyleComponent* ResolveTextRootStyle(
    EntityHandle textRootHandle, const components::RenderingInstanceComponent& instance,
    const components::ComputedStyleComponent& style UTILS_LIFETIME_BOUND) {
  const auto* textRootStyle = instance.textSpanRoot != entt::null
                                  ? textRootHandle.try_get<components::ComputedStyleComponent>()
                                  : &style;
  return (textRootStyle != nullptr && textRootStyle->properties()) ? textRootStyle : nullptr;
}

bool NeedsLocalTextCopy(const components::ComputedTextComponent& text,
                        const TextStyleContext* styleContext) {
  return text.needsWrappedFirstLineTrim ||
         (styleContext != nullptr && text.hasAuthoredPositionLists);
}

/**
 * @brief Prepares the spans of \p textRootEntity that \p instance is responsible for.
 *
 * @param visit Called with the spans, unless the instance draws no text.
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
void VisitInstanceText(const InstanceTextVisitor& visit, Registry& registry,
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

  // INVARIANT: Take the layout parameters from the text root. A span instance carries the span's
  // own style, which only its effects and paint resolve against.
  const auto* textRootStyle = ResolveTextRootStyle(textRootHandle, instance, style);
  if (textRootStyle == nullptr) {
    return;
  }

  const CapturePaintFontDependencies captureFontDependencies(registry, entity,
                                                             /*preparesReferences=*/false);
  const auto* textComp = textRootHandle.try_get<components::TextComponent>();
  TextParams textParams =
      toTextParams(registry, instance, *textRootStyle, textComp, textRootHandle);
  textParams.shouldCancel = shouldCancel;
  const double strokeLengthScale = TextStrokeLengthScale(instance, *textRootStyle);

  // INVARIANT: A `<use>` copy paints every span, without the span-level effects. The span instances
  // that carry `clip-path`, `mask` or `filter` exist only for the light tree, so leaving those
  // spans to them would drop the spans from the copy.
  const bool spansHaveOwnEffectInstances = !instance.isShadow(registry);
#ifdef DONNER_TEXT_ENABLED
  if (VisitPreparedInstanceText(visit, registry, instance, textRootEntity, textRootHandle, *text,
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
    // INVARIANT: Do not look up the original text's cached geometry; each copy can shape
    // differently.
    textParams.textRootEntity = entt::null;
#endif
  }
  std::optional<components::ComputedTextComponent> localTextCopy;
  components::ComputedTextComponent* workingText = text;
  if (NeedsLocalTextCopy(*text, styleContext)) {
    if (!ReserveLocalTextCopy(*text, textFrameCache, shouldCancel)) {
      return;
    }
    localTextCopy.emplace(*text);
    workingText = &*localTextCopy;
  }
  ++textPreparationStats.fullElementStylePasses;
  textPreparationStats.spanStyleVisits += workingText->spans.size();
  resolvePerSpanStyles(registry, *workingText, textRootHandle, paint.spanContextFill,
                       paint.spanContextStroke, strokeLengthScale, spansHaveOwnEffectInstances,
                       /*refreshLayoutAndOwnership=*/true, instance.spanPatternPaints,
                       textFrameCache.spanPatternSlotBase(registry, instance),
                       textFrameCache.decorationFonts, textPreparationStats, shouldCancel,
                       styleContext);
  if (IsDrawCancelled(shouldCancel)) {
    return;
  }
  visit(*workingText, textParams);
}

const components::ComputedSizedElementComponent* ResolveInstanceSizedElement(
    Registry& registry, Entity entity, const components::RenderingInstanceComponent& instance) {
  if (const auto* sized = registry.try_get<components::ComputedSizedElementComponent>(entity)) {
    return sized;
  }
  return instance.dataHandle(registry).try_get<components::ComputedSizedElementComponent>();
}

/// Whether \p length is a size of zero that the document gives.
bool IsZeroSize(const std::optional<Lengthd>& length) {
  return length.has_value() && !length->hasMathExpr() && length->value == 0.0;
}

/// Whether a limit refused \p image of the element \p data, and the element has a size to show it.
bool IsVisibleRefusedImage(const components::LoadedImageComponent& image, EntityHandle data) {
  if (!image.refusedByLimit) {
    return false;
  }
  const components::SizedElementProperties size =
      components::PresentedSizedElementProperties(*data.registry(), data.entity());
  return !IsZeroSize(size.width.get()) && !IsZeroSize(size.height.get());
}

/// Whether \p box leaves out content of the text \p textRoot, because a limit refused a part of the
/// text or because the text has characters but no box.
bool IsTextBoxIncomplete(const Registry& registry, Entity textRoot,
                         const std::optional<Box2d>& box) {
#ifdef DONNER_TEXT_ENABLED
  if (!box) {
    const auto* text = registry.try_get<components::ComputedTextComponent>(textRoot);
    return text != nullptr &&
           std::ranges::any_of(text->spans, [](const auto& span) { return span.end > span.start; });
  }
  const auto* geometry = registry.try_get<components::ComputedTextGeometryComponent>(textRoot);
  return geometry != nullptr &&
         (geometry->layoutRefused || std::ranges::any_of(geometry->runs, &TextRun::refused));
#else
  (void)registry;
  (void)textRoot;
  (void)box;
  return false;
#endif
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

/// Whether a limit refused the path of the shape \p instance.
bool IsRefusedShape(Registry& registry, const components::RenderingInstanceComponent& instance) {
  return components::ShapeSystem::geometryHandle(instance.styleHandle(registry))
      .all_of<components::RefusedComputedPathComponent>();
}

/// Whether a limit refused the path of the shape \p instance, and the fill, stroke or markers of
/// the shape would leave a mark. Each marker counts, because the vertices are not known.
bool IsVisibleRefusedShape(Registry& registry,
                           const components::RenderingInstanceComponent& instance,
                           const components::ComputedStyleComponent& style) {
  if (!IsRefusedShape(registry, instance)) {
    return false;
  }
  const PaintParams paint = toPaintParams(registry, instance, style);
  return HasMarkers(instance) || ShapeCanLeaveMark(paint, paint.strokeParams.strokeWidth);
}

/// Whether a limit refused the content of the `<use>` \p instance, or the path of a shape that
/// would be seen.
bool IsRefusedUseOrShape(Registry& registry, const components::RenderingInstanceComponent& instance,
                         const components::ComputedStyleComponent& style) {
  return components::IsRefusedUse(instance.styleHandle(registry), instance.dataHandle(registry)) ||
         IsVisibleRefusedShape(registry, instance, style);
}

/// Whether the place of \p paint depends on a box that lacks refused content. That is the box of an
/// ancestor if the paint comes from it, or else the own box of the element, which lacks content if
/// \p ownBoxLacksContent.
bool IsPaintPlacedByIncompleteBox(const components::ResolvedPaintServer& paint,
                                  bool ownBoxLacksContent = false) {
  const auto* ref = std::get_if<components::PaintResolvedReference>(&paint);
  if (ref == nullptr ||
      !(ref->contextRemap ? ref->contextRemap->lacksRefusedContent : ownBoxLacksContent)) {
    return false;
  }
  const EntityHandle server = ref->reference.handle;
  if (const auto* gradient = server.try_get<components::ComputedGradientComponent>()) {
    return gradient->gradientUnits == GradientUnits::ObjectBoundingBox;
  }
  const auto* pattern = server.try_get<components::ComputedPatternComponent>();
  return pattern != nullptr &&
         (pattern->patternUnits == PatternUnits::ObjectBoundingBox ||
          pattern->patternContentUnits == PatternContentUnits::ObjectBoundingBox);
}

/// Whether \p paint shows a fill or stroke that is placed by an incomplete box.
bool ShowsPaintOfIncompleteBox(const PaintParams& paint) {
  return (IsPaintPlacedByIncompleteBox(paint.fill) && FillCanLeaveMark(paint)) ||
         (IsPaintPlacedByIncompleteBox(paint.stroke) &&
          StrokeCanLeaveMark(paint, paint.strokeParams.strokeWidth));
}

/// Whether the transform of \p instance depends on the box of its own content.
bool TransformUsesOwnBox(Registry& registry, const components::RenderingInstanceComponent& instance,
                         const components::ComputedStyleComponent& style) {
  if (style.properties()->transformBox.get().value() == TransformBox::ViewBox ||
      style.properties()->display.get().value() == Display::Contents) {
    return false;
  }
  const auto* transform =
      instance.styleHandle(registry).try_get<components::ComputedLocalTransformComponent>();
  return transform != nullptr &&
         (transform->rawCssTransform.usesViewBox() || !transform->parentFromEntity.isTranslation());
}

/// Whether the box of its own content places the clip of \p instance.
bool ClipUsesOwnBox(const components::RenderingInstanceComponent& instance,
                    const components::ComputedStyleComponent& style) {
  if (instance.clipPath.has_value()) {
    return instance.clipPath->units == ClipPathUnits::ObjectBoundingBox;
  }
  const ClipPath* clip =
      instance.basicClipPath ? style.properties()->clipPath.getStoredValue() : nullptr;
  return clip != nullptr && clip->referenceBox() != RadialClipPath::Box::View;
}

/// Whether the clip or the transform of \p instance is placed by a box that lacks refused content.
/// Such a clip can be empty or elsewhere, and then no loss inside it counts. In a container,
/// content that would not be seen counts too, which can hide more than the document asks for. A
/// shape or image that would not be seen does not count for its own box.
bool IsPlacedByIncompleteBox(Registry& registry,
                             const components::RenderingInstanceComponent& instance,
                             const components::ComputedStyleComponent& style) {
  if (!instance.lacksRefusedContent ||
      (!ClipUsesOwnBox(instance, style) && !TransformUsesOwnBox(registry, instance, style))) {
    return false;
  }
  const EntityHandle data = instance.dataHandle(registry);
  if (const auto* image = data.try_get<components::LoadedImageComponent>()) {
    return instance.visible && IsVisibleRefusedImage(*image, data);
  }
  return !IsRefusedShape(registry, instance) ||
         (instance.visible && IsVisibleRefusedShape(registry, instance, style));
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
      scheduler_(scheduler ? scheduler : renderer.preparationScheduler()) {
  if (RendererCssMaskWorkBudget* shared = renderer_.cssMaskWorkBudget()) {
    cssMaskWorkBudget_ = shared;
  }
}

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

/// What a frame had used before it captured a snapshot. A document over a snapshot limit is
/// captured and then drawn directly in one frame, so the direct draw gets back what the capture
/// used.
class RendererDriver::UsageBeforeCapture {
public:
  explicit UsageBeforeCapture(RendererDriver& driver)
      : driver_(driver),
        filterBudget_(driver.activeFilterBudget()),
        filters_(filterBudget_ != nullptr ? filterBudget_->frameUsage()
                                          : RendererFilterPreparationBudget::FrameUsage{}),
        styles_(driver.externalUseStyleWork_->frameUsage()),
        maskWork_(*driver.cssMaskWorkBudget_),
        restoreRenderer_(driver.renderer_.frameUsageRestorer()) {}

  /// Gives back what was used since construction. Call it only when the captured snapshot is gone.
  void restore() const {
    if (filterBudget_ != nullptr) {
      filterBudget_->restoreFrameUsage(filters_);
    }
    driver_.externalUseStyleWork_->restoreFrameUsage(styles_);
    *driver_.cssMaskWorkBudget_ = maskWork_;
    restoreRenderer_();
  }

private:
  RendererDriver& driver_;
  RendererFilterPreparationBudget* filterBudget_;
  RendererFilterPreparationBudget::FrameUsage filters_;
  components::StyleResourceBudget::FrameUsage styles_;
  RendererCssMaskWorkBudget maskWork_;
  std::function<void()> restoreRenderer_;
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
  if (cssMaskWorkBudget_ == &ownedCssMaskWorkBudget_) {
    ownedCssMaskWorkBudget_.reset();
    if (securityStats_) {
      securityStats_->cssMaskWorkRejected = false;
      securityStats_->maskContentInstancesVisited = 0;
    }
  }
}

namespace {

/// Whether \p snapshot has no commands, or not all fonts or text decorations, because its document
/// is over a limit.
bool IsIncomplete(const RenderSnapshot& snapshot) {
  return snapshot.commandLimitExceeded() || snapshot.fontPayloadLimitExceeded() ||
         snapshot.decorationPayloadLimitExceeded();
}

}  // namespace

void RendererDriver::draw(SVGDocument& document) {
  const DeferredWarnings deferredWarnings(*this);
  const components::StyleResourceBudget::OwnerScope styleWorkScope(*externalUseStyleWork_);
  if (document.threadingMode() == ThreadingMode::ConcurrentDom) {
    const ScopedFrameResourceScope resourceScope(renderer_);
    const UsageBeforeCapture usageBeforeCapture(*this);
    RenderSnapshot snapshot = captureRenderSnapshot(document);
    if (IsIncomplete(snapshot)) {
      // INVARIANT: The limits of a snapshot bound its memory, not what a document shows. A document
      // over a limit draws directly under document access, with all that a frame may use.
      snapshot = RenderSnapshot();
      usageBeforeCapture.restore();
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
      if (ref.isExternal(registry)) {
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

RendererDriver::PendingExternalResources CollectReadyExternalBatch(
    Registry& registry, components::ResourceManagerContext& resourceManager,
    ParseWarningSink* warningSink, ParseWarningSink* fontWarnings) {
  components::StyleSystem::synchronizeDocumentFontFaces(registry);
  ParseWarningSink disabledSink = ParseWarningSink::Disabled();
  const bool fontsReady = resourceManager.loadResourcesForFontQuery(
      fontWarnings != nullptr ? *fontWarnings : disabledSink,
      TextEngine::fontSourceCheck(registry));

  const std::vector<std::string> useUrls = CollectPendingExternalUseUrls(registry);
  const std::vector<std::string_view> useUrlViews(useUrls.begin(), useUrls.end());
  RendererDriver::PendingExternalResources pending;
  pending.fetches = resourceManager.collectPendingExternalFetches(
      /*includeImages=*/true, /*includeStylesheetImports=*/false, /*includeFonts=*/!fontsReady,
      useUrlViews);
  if (pending.fetches.urls.empty()) {
    pending.svgFile = resourceManager.collectPendingSvgFile(
        useUrlViews, warningSink != nullptr ? *warningSink : disabledSink);
  }
  return pending;
}

/// Collect the next resources of \p document alone, without the SVG files that it uses.
RendererDriver::PendingExternalResources CollectOwnExternalResources(
    const SVGDocumentHandle& document, ParseWarningSink* warningSink,
    ParseWarningSink* fontWarnings) {
  Registry& registry = document->registry();
  auto* resourceManager = registry.ctx().find<components::ResourceManagerContext>();
  if (resourceManager == nullptr) {
    return {};
  }

  RendererDriver::PendingExternalResources pending;
  do {
    // INVARIANT: Install stylesheet imports before looking for font sources, or the `@font-face`
    // rules inside imported sheets are missed.
    pending.fetches = resourceManager->collectPendingExternalFetches(
        /*includeImages=*/false, /*includeStylesheetImports=*/true, /*includeFonts=*/false);
  } while (pending.fetches.urls.empty() &&
           ReloadCachedStylesheetImports(registry, *resourceManager, warningSink));
  if (pending.fetches.urls.empty()) {
    pending = CollectReadyExternalBatch(registry, *resourceManager, warningSink, fontWarnings);
  }
  pending.document = document;
  return pending;
}

/// The SVG files that \p document uses itself and whose resources the application can have to load.
std::vector<SVGDocumentHandle> FilesParsedByApplication(const SVGDocumentHandle& document) {
  const auto& context = document->registry().ctx();
  const auto* resourceManager = context.find<components::ResourceManagerContext>();
  const auto* cache = context.find<components::SubDocumentCache>();
  if (resourceManager == nullptr || cache == nullptr ||
      resourceManager->svgParseCallbackIsBuiltIn()) {
    return {};
  }
  std::vector<SVGDocumentHandle> files = cache->documents();
  std::erase_if(files, [](const SVGDocumentHandle& file) {
    return file->threadingMode() != ThreadingMode::ConcurrentDom;
  });
  return files;
}

void ParseAndCommitSvgFile(const SVGDocumentHandle& document,
                           components::ResourceManagerContext::PendingSvgFile file,
                           ParseWarningSink* warningSink) {
  components::ResourceManagerContext::parseSvgFile(file);
  const DocumentWriteAccess access = document->write();
  if (auto* resourceManager =
          document->registry().ctx().find<components::ResourceManagerContext>()) {
    ParseWarningSink disabledSink = ParseWarningSink::Disabled();
    resourceManager->commitSvgFile(std::move(file),
                                   warningSink != nullptr ? *warningSink : disabledSink);
  }
}

bool FetchAndCommitExternalBatch(
    const SVGDocumentHandle& document,
    const components::ResourceManagerContext::PendingExternalFetches& pending,
    const std::function<bool()>& shouldCancel) {
  size_t attemptedCount = 0;
  auto fetched = components::ResourceManagerContext::fetchPendingExternalResources(
      pending, shouldCancel, &attemptedCount);
  const bool cancelled = shouldCancel && shouldCancel();
  const DocumentWriteAccess access = document->write();
  if (auto* resourceManager =
          document->registry().ctx().find<components::ResourceManagerContext>()) {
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

bool RendererDriver::loadPendingExternalResources(PendingExternalResources pending,
                                                  const std::function<bool()>& shouldCancel,
                                                  ParseWarningSink* warningSink) {
  if (pending.svgFile) {
    ParseAndCommitSvgFile(pending.document, std::move(*pending.svgFile), warningSink);
    return true;
  }
  return FetchAndCommitExternalBatch(pending.document, pending.fetches, shouldCancel);
}

RendererDriver::PendingExternalResources RendererDriver::collectPendingExternalResources(
    SVGDocument& document, ParseWarningSink* warningSink, ParseWarningSink* fontWarnings) {
  PendingExternalResources pending =
      CollectOwnExternalResources(document.handle(), warningSink, fontWarnings);
  std::vector<SVGDocumentHandle> files = FilesParsedByApplication(document.handle());
  for (std::size_t i = 0; i < files.size() && pending.empty(); ++i) {
    // INVARIANT: Hold the access of one file at a time. Another walk can enter the same files in
    // the opposite order, and both would wait forever.
    const SVGDocumentHandle file = files[i];
    const DocumentWriteAccess access = file->write();
    pending = CollectOwnExternalResources(file, warningSink, fontWarnings);
    for (const SVGDocumentHandle& nested : FilesParsedByApplication(file)) {
      if (nested != document.handle() &&
          std::find(files.begin(), files.end(), nested) == files.end()) {
        files.push_back(nested);
      }
    }
  }
  return pending;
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
    auto pending = collectPendingExternalResources(document, warningSink, &pendingFontWarnings);
    if (pending.empty()) {
      if (warningSink != nullptr) {
        warningSink->merge(std::move(pendingFontWarnings));
      }
      return access;
    }
    access.reset();
    if (!loadPendingExternalResources(std::move(pending), shouldCancel, warningSink)) {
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
    const UsageBeforeCapture usageBeforeCapture(*this);
    RenderSnapshot snapshot;
    {
      const ScopedCaptureSurfaces captureSurfaces(renderer_);
      std::optional<DocumentWriteAccess> access =
          acquireWriteAccessWithPrefetchedResources(document, {}, warningSink_);
      if (!access) {
        return;
      }
      const components::StyleResourceBudget::ActiveRegistryScope activeRegistry(
          *externalUseStyleWork_, document.registry());

      prepareDocument(document);

      snapshot.setSourceRevision(document.handle()->revision());
      RenderSnapshotRecorder recorder(snapshot, renderer_,
                                      RenderSnapshot::kMaximumCapturedFontBytes,
                                      maximumSnapshotDecorationBytes_);
      recorder.setMaximumCommandCount(maximumSnapshotCommands_);
      RendererDriver snapshotDriver(recorder, verbose_, nullptr, externalUseStyleWork_,
                                    warningSink_);
      shareFilterObservations(snapshotDriver);
      snapshotDriver.drawPreparedDocument(document, viewport, surfaceFromCanvas);
    }
    if (IsIncomplete(snapshot)) {
      snapshot = RenderSnapshot();
      usageBeforeCapture.restore();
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
    // INVARIANT: Without entities the root itself is not rendered, so it has no canvas background
    // to paint.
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
  const ScopedCaptureSurfaces captureSurfaces(renderer_);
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

  RenderSnapshotRecorder recorder(snapshot, renderer_, RenderSnapshot::kMaximumCapturedFontBytes,
                                  maximumSnapshotDecorationBytes_);
  recorder.setMaximumCommandCount(maximumSnapshotCommands_);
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

  // INVARIANT: Prepare before the traversal. Preparation adds rendering instances and sorts their
  // storage, which would invalidate the references that the traversal holds.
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
  // INVARIANT: Atlas tiles never print. Without a host sink, discard their warnings even when
  // verbose.
  ParseWarningSink disabledSink = ParseWarningSink::Disabled();
  RendererUtils::prepareDocumentForRendering(
      document, verbose_, warningSink_ != nullptr ? *warningSink_ : disabledSink, scheduler_);

  const std::vector<Entity> mainEntities = CollectMainEntities(document.registry());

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
  // INVARIANT: Preparation can reorder the rendering instance storage, so get the instance again
  // after it.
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

/// Whether a limit refused geometry of the clip of \p instance before this frame was drawn.
bool PreparedClipGeometryWasRefused(const components::RenderingInstanceComponent& instance,
                                    Registry& registry) {
  const auto* clipPaths =
      instance.styleHandle(registry).try_get<components::ComputedClipPathsComponent>();
  return clipPaths != nullptr && clipPaths->geometryRefused;
}

}  // namespace

bool RendererDriver::pushViewportClip(Registry& registry,
                                      const components::RenderingInstanceComponent& instance) {
  if (isMaskedInstanceSuppressed(instance) || !instance.clipRect.has_value() ||
      IsDocumentRoot(registry, instance)) {
    return false;
  }
  ResolvedClip viewportClip;
  viewportClip.clipRect = instance.clipRect;
  renderer_.setTransform(instance.worldFromEntityTransform * surfaceFromCanvasTransform_);
  pushElementClip(viewportClip);
  return true;
}

namespace {

/// Whether a limit refused a value of \p instance, a reference of it, or a part of its text.
// INVARIANT: Do not ask whether the instance is visible, because its `visibility` can be one of the
// values that it lost.
bool LacksValuesOrText(Registry& registry, const components::RenderingInstanceComponent& instance) {
  if (instance.lacksReference || components::LacksRefusedValues(instance.styleHandle(registry),
                                                                instance.dataHandle(registry))) {
    return true;
  }
  const Entity textRoot = InstanceTextRootEntity(registry, instance);
  return textRoot != entt::null &&
         registry.get<components::ComputedTextComponent>(textRoot).lacksContent;
}

/// Whether \p instance counts as a loss in a mask, wherever its content is.
bool IsLossInMask(Registry& registry, const components::RenderingInstanceComponent& instance) {
  return instance.lacksAnimation || LacksValuesOrText(registry, instance);
}

}  // namespace

ResolvedClip RendererDriver::resolveElementClip(
    const components::RenderingInstanceComponent& instance,
    const components::ComputedStyleComponent& style, Registry& registry) {
  currentEntityMaskSuppressed_ = isMaskedInstanceSuppressed(instance);
  if (currentEntityMaskSuppressed_) {
    return {};
  }
  ResolvedClip clip =
      toResolvedClip(instance, style, registry, *clipGeometryCopyBudget_, securityStats_);
  // INVARIANT: Count both kinds of refusal. A clip that lost geometry hides too much, and in a mask
  // that would show what the hidden shape covers.
  if (instance.hasClipPath() &&
      (clipGeometryCopyBudget_->rejected() || PreparedClipGeometryWasRefused(instance, registry))) {
    recordLostContent();
  }
  applyExternalUseClipBounds(clip, registry, instance);
  // INVARIANT: Ask after the box is measured, because that updates the mark of an external `<use>`.
  recordRefusedContent(IsPlacedByIncompleteBox(registry, instance, style) ||
                       IsLossInMask(registry, instance));
  // INVARIANT: Hide an element that lacks refused content or values if its box places the clip,
  // also outside masks. The clip would lie elsewhere and show what it must hide. The loss is
  // counted above, where content that would not be seen can be left out.
  if (ClipUsesOwnBox(instance, style) && boxLacksContent(registry, instance)) {
    HideEverything(clip);
  }
  if (!IsDocumentRoot(registry, instance)) {
    clip.clipRect = std::nullopt;
  }
  return clip;
}

void RendererDriver::pushElementClip(const ResolvedClip& clip) {
  renderer_.pushClip(clip);
  ++openLossScopes_;
}

void RendererDriver::popElementClip() {
  renderer_.popClip();
  --openLossScopes_;
}

void RendererDriver::popEndedSubtrees(std::vector<DeferredPop>& markers, Entity entity) {
  while (!markers.empty() && markers.back().lastEntity == entity) {
    popElementLayers(markers.back());
    markers.pop_back();
  }
}

void RendererDriver::popElementLayers(const DeferredPop& deferred) {
  if (deferred.hasViewportClip) {
    popElementClip();
  }
  popFilterStages(deferred.filterLayerCount);
  if (deferred.refusalsBeforeHiddenFilterResult.has_value()) {
    renderer_.popIsolatedLayer();
    leaveInvisibleLayer(*deferred.refusalsBeforeHiddenFilterResult);
  }
  if (deferred.hasEntityClip) {
    popElementClip();
  }
  for (int mi = 0; mi < deferred.maskDepth; ++mi) {
    renderer_.popMask();
  }
  popElementIsolatedLayer(deferred);
}

bool RendererDriver::hasOpenFilterLayer(const std::vector<DeferredPop>& markers) const {
  return pushedFilterLayers_ != 0 || insideEnclosingFilterLayer_ ||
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
      !HasNeutralLeafCompositing(style) || hasOpenFilterLayer(markers) ||
      IsLossInMask(registry, instance)) {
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

/// The media settings of an SVG document that the `<image>` element of \p instance draws.
css::MediaSettings ImageDocumentMediaSettings(
    Registry& registry, const components::RenderingInstanceComponent& instance) {
  css::MediaSettings settings = components::DocumentMediaEnvironment(registry).settings;
  const auto* style = instance.styleHandle(registry).try_get<components::ComputedStyleComponent>();
  const SupportedColorSchemes* schemes =
      style && style->properties() ? style->properties()->colorScheme.getStoredValue() : nullptr;
  if (schemes) {
    // SPEC: CSS Color Adjustment 1 (editor's draft), section 2.1: an embedded document prefers the
    // color scheme of the element that embeds it.
    settings.colorScheme =
        schemes->supportedScheme(settings.colorScheme).value_or(settings.colorScheme);
  }
  return settings;
}

}  // namespace

namespace {

#ifdef DONNER_TEXT_ENABLED

struct ShadowGroup {
  const std::vector<components::ResolvedTextShadow>* shadows = nullptr;
  std::vector<std::size_t> spanIndices;
};

constexpr std::size_t kMaximumTextShadowGroups = 64;
constexpr std::size_t kMaximumTextShadowPasses = 64;
constexpr std::size_t kMaximumTextShadowRunCopies = 16384;

bool SpanHasActiveShadow(const components::ComputedTextComponent::TextSpan& span,
                         Entity spanEffectOwner) {
  if (span.effectOwner != spanEffectOwner || span.hidden ||
      span.visibility != Visibility::Visible || span.end <= span.start || !span.textShadows) {
    return false;
  }
  return std::ranges::any_of(*span.textShadows,
                             [](const components::ResolvedTextShadow& s) { return s.color.a > 0; });
}

struct ShadowPadding {
  double maxFontSize = 0.0;
  double maxStrokeWidth = 0.0;
  double maxDecorationReach = 0.0;
  double maxEmphasisPad = 0.0;
};

double DecorationOriginReach(const components::TextDecorationOrigin& origin, double spanFontSize) {
  const double originFontSize =
      origin.font ? std::max(0.0, static_cast<double>(origin.font->usedSizePx)) : spanFontSize;
  const double strokeExtra =
      std::max(0.0, std::isfinite(origin.strokeWidth) ? origin.strokeWidth : 0.0);
  const double thickness = origin.thickness.kind == TextDecorationThickness::Kind::Length &&
                                   std::isfinite(origin.thickness.value.value)
                               ? std::abs(origin.thickness.value.value)
                               : originFontSize * 0.2;
  const double offset = origin.underlineOffset.kind == TextUnderlineOffset::Kind::Length &&
                                std::isfinite(origin.underlineOffset.value.value)
                            ? std::abs(origin.underlineOffset.value.value)
                            : 0.0;
  const double underExtra =
      hasFlag(origin.underlinePosition, TextUnderlinePosition::Under) ? originFontSize * 0.3 : 0.0;
  const double styleExtra =
      origin.style == TextDecorationStyle::Double || origin.style == TextDecorationStyle::Wavy
          ? thickness * 3.0
          : thickness * 1.5;
  return originFontSize + offset + underExtra + styleExtra + strokeExtra;
}

void AccumulateDecorationReach(const components::ComputedTextComponent::TextSpan& span,
                               double spanFontSize, ShadowPadding& pad) {
  if (!span.decorations) {
    return;
  }
  for (const components::TextDecorationOrigin& origin : span.decorations->origins()) {
    pad.maxDecorationReach =
        std::max(pad.maxDecorationReach, DecorationOriginReach(origin, spanFontSize));
  }
}

const FontVariationSettings* ResolveRunVariationsForEmphasis(
    const TextRun& run, const components::ComputedTextComponent::TextSpan* span) {
  if (!run.fontVariationSettings.empty()) {
    return &run.fontVariationSettings;
  }
  return (span != nullptr && !span->fontVariationSettings.empty()) ? &span->fontVariationSettings
                                                                   : nullptr;
}

double SpanEmphasisPadding(Registry& registry,
                           const components::ComputedTextComponent::TextSpan& span,
                           std::size_t index, const TextParams& params, double spanFontSize,
                           const TextEngine::ShapedTextOutlineBudget& outlineBudget,
                           EmphasisPaddingCache& cache) {
  if (!span.emphasis.has_value()) {
    return 0.0;
  }
  const TextEngine* textEngine = registry.ctx().find<TextEngine>();
  const TextRun* run =
      (params.preparedTextDraw != nullptr && index < params.preparedTextDraw->runs.size())
          ? &params.preparedTextDraw->runs[index]
          : nullptr;
  if (textEngine == nullptr || run == nullptr || !run->font) {
    return spanFontSize * 1.4;
  }
  return MeasureTextEmphasisPadding(
      span.emphasis->style, spanFontSize, run->font, *textEngine, &span, params.fontFamilies,
      ResolveRunVariationsForEmphasis(*run, &span), outlineBudget, &cache);
}

void AccumulateSpanPadding(Registry& registry,
                           const components::ComputedTextComponent::TextSpan& span,
                           std::size_t index, const TextParams& params,
                           const TextEngine::ShapedTextOutlineBudget& outlineBudget,
                           EmphasisPaddingCache& cache, ShadowPadding& pad) {
  double spanFontSize = pad.maxFontSize;
  if (params.preparedTextDraw != nullptr && index < params.preparedTextDraw->runs.size()) {
    spanFontSize =
        std::max(0.0, static_cast<double>(params.preparedTextDraw->runs[index].usedFontSizePx));
  }
  pad.maxFontSize = std::max(pad.maxFontSize, spanFontSize);
  pad.maxStrokeWidth = std::max(pad.maxStrokeWidth, std::max(0.0, span.strokeWidth));
  pad.maxEmphasisPad = std::max(
      pad.maxEmphasisPad,
      SpanEmphasisPadding(registry, span, index, params, spanFontSize, outlineBudget, cache));
  AccumulateDecorationReach(span, spanFontSize, pad);
}

std::vector<ShadowGroup> GroupSpansByShadow(
    Registry& registry, const components::ComputedTextComponent& text, const TextParams& params,
    bool measurePadding, const TextEngine::ShapedTextOutlineBudget& outlineBudget,
    EmphasisPaddingCache& cache, ShadowPadding& pad, bool& lostShadows) {
  std::vector<ShadowGroup> groups;
  for (std::size_t i = 0; i < text.spans.size(); ++i) {
    const auto& span = text.spans[i];
    if (!SpanHasActiveShadow(span, params.spanEffectOwner)) {
      continue;
    }
    const auto found = std::find_if(groups.begin(), groups.end(), [&](const ShadowGroup& group) {
      return *group.shadows == *span.textShadows;
    });
    if (found != groups.end()) {
      if (measurePadding) {
        AccumulateSpanPadding(registry, span, i, params, outlineBudget, cache, pad);
      }
      found->spanIndices.push_back(i);
    } else if (groups.size() < kMaximumTextShadowGroups) {
      if (measurePadding) {
        AccumulateSpanPadding(registry, span, i, params, outlineBudget, cache, pad);
      }
      groups.push_back(ShadowGroup{span.textShadows.get(), {i}});
    } else {
      lostShadows = true;
    }
  }
  return groups;
}

components::FilterGraph BuildTextShadowFilterGraph(const components::ResolvedTextShadow& shadow) {
  const double stdDev = shadow.blurRadiusPx * 0.5;
  components::FilterGraph graph;
  graph.colorInterpolationFilters = ColorInterpolationFilters::SRGB;
  const RcString alphaName("shadow-alpha");
  components::FilterInput offsetInput(components::FilterStandardInput::SourceAlpha);
  if (stdDev > 0.0) {
    components::FilterNode blur;
    blur.primitive = components::filter_primitive::GaussianBlur{stdDev, stdDev};
    blur.inputs.push_back(offsetInput);
    graph.nodes.push_back(std::move(blur));
    offsetInput = components::FilterInput{};
  }
  components::FilterNode offset;
  offset.primitive = components::filter_primitive::Offset{shadow.offsetX, shadow.offsetY};
  offset.inputs.push_back(std::move(offsetInput));
  offset.result = alphaName;
  graph.nodes.push_back(std::move(offset));
  components::FilterNode flood;
  flood.primitive = components::filter_primitive::Flood{css::Color(shadow.color), 1.0};
  graph.nodes.push_back(std::move(flood));
  components::FilterNode composite;
  composite.primitive = components::filter_primitive::Composite{
      components::filter_primitive::Composite::Operator::In};
  composite.inputs.push_back(components::FilterInput{});
  composite.inputs.push_back(components::FilterInput(components::FilterInput::Named{alphaName}));
  graph.nodes.push_back(std::move(composite));
  return graph;
}

std::optional<Box2d> ShadowFilterRegion(const std::optional<Box2d>& baseBounds,
                                        const components::ResolvedTextShadow& shadow,
                                        double basePad) {
  if (!baseBounds.has_value()) {
    return std::nullopt;
  }
  const double stdDev = shadow.blurRadiusPx * 0.5;
  const double blurPad = 3.0 * stdDev + basePad;
  const double left = baseBounds->topLeft.x - (std::max(0.0, -shadow.offsetX) + blurPad);
  const double top = baseBounds->topLeft.y - (std::max(0.0, -shadow.offsetY) + blurPad);
  const double right = baseBounds->bottomRight.x + (std::max(0.0, shadow.offsetX) + blurPad);
  const double bottom = baseBounds->bottomRight.y + (std::max(0.0, shadow.offsetY) + blurPad);
  if (!std::isfinite(left) || !std::isfinite(top) || !std::isfinite(right) ||
      !std::isfinite(bottom)) {
    return std::nullopt;
  }
  return Box2d(Vector2d(left, top), Vector2d(right, bottom));
}

std::size_t ComputeShadowGroupCopyCost(const TextParams& params,
                                       std::span<const std::size_t> spanIndices) {
  if (params.preparedTextDraw == nullptr || params.preparedTextDraw->runs.empty()) {
    return std::max<std::size_t>(1, spanIndices.size());
  }
  const auto& runs = params.preparedTextDraw->runs;
  std::size_t copied = 0;
  std::size_t lastEnd = 0;
  for (const std::size_t index : spanIndices) {
    if (index >= runs.size() || index < lastEnd) {
      continue;
    }
    std::size_t start = index;
    while (start > lastEnd && runs[start].shapedWithPreviousRun) {
      --start;
    }
    std::size_t end = index + 1;
    while (end < runs.size() && runs[end].shapedWithPreviousRun) {
      ++end;
    }
    copied += (end - start);
    lastEnd = end;
  }
  return std::max<std::size_t>(1, copied);
}

void EmitShadowGroup(RendererInterface& renderer, Registry& registry,
                     const components::ComputedTextComponent& text, const TextParams& params,
                     const ShadowGroup& group, const std::optional<Box2d>& baseBounds,
                     double basePad, std::size_t& remainingPasses, std::size_t& remainingRunCopies,
                     bool& lostShadows) {
  std::vector<std::uint8_t> mask;
  TextParams shadowParams = params;
  // INVARIANT: Shadow passes must not claim or trim the foreground text root's persistent cache.
  shadowParams.textRootEntity = entt::null;
  shadowParams.retainStagedPatterns = true;
  shadowParams.drawAsShadowCoverage = true;
  if (group.spanIndices.size() != text.spans.size()) {
    mask.assign(text.spans.size(), 0);
    for (const std::size_t index : group.spanIndices) {
      mask[index] = 1;
    }
    shadowParams.spanDrawMask = mask;
  }
  const std::size_t passCost = ComputeShadowGroupCopyCost(params, group.spanIndices);
  const auto& shadows = *group.shadows;
  for (std::size_t s = shadows.size(); s > 0; --s) {
    const components::ResolvedTextShadow& shadow = shadows[s - 1];
    if (shadow.color.a == 0) {
      continue;
    }
    if (remainingPasses == 0 || passCost > remainingRunCopies) {
      lostShadows = true;
      return;
    }
    --remainingPasses;
    remainingRunCopies -= passCost;
    renderer.pushFilterLayer(BuildTextShadowFilterGraph(shadow),
                             ShadowFilterRegion(baseBounds, shadow, basePad));
    renderer.drawText(registry, text, shadowParams);
    renderer.popFilterLayer();
  }
}

std::optional<Box2d> PreparedTextBounds(const TextParams& params) {
  if (params.preparedTextDraw == nullptr) {
    return std::nullopt;
  }
  const Box2d& bounds = params.preparedTextDraw->elementBounds;
  return (bounds.width() > 0.0 && bounds.height() > 0.0) ? std::optional<Box2d>(bounds)
                                                         : std::nullopt;
}

void DrawTextWithShadows(RendererInterface& renderer, Registry& registry,
                         const components::ComputedTextComponent& text, const TextParams& params) {
  const double fontPx = params.fontSize.toPixels(params.viewBox, params.fontMetrics);
  ShadowPadding pad;
  pad.maxFontSize = std::max(0.0, std::isfinite(fontPx) ? fontPx : 0.0);
  pad.maxStrokeWidth = std::max(0.0, params.strokeParams.strokeWidth);
  const bool supportsFilters = renderer.supportsFilterLayers();
  RendererTextMaterializationBudget* textBudget =
      supportsFilters ? renderer.textMaterializationBudget() : nullptr;
  EmphasisPaddingCache emphasisCache;
  TextEngine::ShapedTextOutlineBudget outlineBudget;
  if (textBudget != nullptr) {
    emphasisCache.remainingWork =
        std::min(Path::kMaximumGeometryQueryWork, textBudget->remainingDecorationWork());
    outlineBudget = MakeTextOutlineBudget(*textBudget);
  }
  const std::size_t emphasisWorkBefore = emphasisCache.remainingWork;
  bool lostShadows = false;
  const std::vector<ShadowGroup> groups = GroupSpansByShadow(
      registry, text, params, supportsFilters, outlineBudget, emphasisCache, pad, lostShadows);
  if (textBudget != nullptr) {
    textBudget->consumeDecorationWork(emphasisWorkBefore - emphasisCache.remainingWork);
  }
  if (supportsFilters && !groups.empty()) {
    const double basePad =
        (pad.maxEmphasisPad > 0.0 ? pad.maxEmphasisPad : pad.maxFontSize * 0.75) +
        pad.maxStrokeWidth + pad.maxDecorationReach;
    const std::optional<Box2d> baseBounds = PreparedTextBounds(params);
    std::size_t remainingPasses = kMaximumTextShadowPasses;
    std::size_t remainingRunCopies = kMaximumTextShadowRunCopies;
    for (const ShadowGroup& group : groups) {
      if (remainingPasses == 0) {
        lostShadows = true;
        break;
      }
      EmitShadowGroup(renderer, registry, text, params, group, baseBounds, basePad, remainingPasses,
                      remainingRunCopies, lostShadows);
    }
  }
  if (lostShadows) {
    renderer.recordLostContent();
  }
  renderer.drawText(registry, text, params);
}

#else

void DrawTextWithShadows(RendererInterface& renderer, Registry& registry,
                         const components::ComputedTextComponent& text, const TextParams& params) {
  renderer.drawText(registry, text, params);
}

#endif  // DONNER_TEXT_ENABLED

}  // namespace

struct RendererDriver::TextEmphasisPaddingSession::Impl {
#ifdef DONNER_TEXT_ENABLED
  EmphasisPaddingCache cache;
#endif
};

RendererDriver::TextEmphasisPaddingSession::TextEmphasisPaddingSession()
    : impl(std::make_unique<Impl>()) {}

RendererDriver::TextEmphasisPaddingSession::~TextEmphasisPaddingSession() = default;

double RendererDriver::MeasureTextEmphasisPaddingForRun(
    Registry& registry, const components::ComputedTextGeometryComponent& geometry,
    const components::ComputedTextComponent* text, const PropertyRegistry& props,
    std::size_t runIndex, double safeFontPx, TextEmphasisPaddingSession& session) {
  const TextEmphasisStyle emphasisStyle = props.textEmphasisStyle.get().value();
  if (emphasisStyle.kind == TextEmphasisStyle::Kind::None) {
    return 0.0;
  }
#ifdef DONNER_TEXT_ENABLED
  const TextEngine* textEngine = registry.ctx().find<TextEngine>();
  const TextRun* run = runIndex < geometry.runs.size() ? &geometry.runs[runIndex] : nullptr;
  if (textEngine == nullptr || run == nullptr || !run->font) {
    return safeFontPx * 1.4;
  }
  const components::ComputedTextComponent::TextSpan* span =
      (text != nullptr && runIndex < text->spans.size()) ? &text->spans[runIndex] : nullptr;
  const auto* fontFamilies = props.fontFamily.getStoredValue();
  const std::span<const RcString> fallbackFamilies = fontFamilies != nullptr
                                                         ? std::span<const RcString>(*fontFamilies)
                                                         : std::span<const RcString>{};
  return MeasureTextEmphasisPadding(emphasisStyle, safeFontPx, run->font, *textEngine, span,
                                    fallbackFamilies, ResolveRunVariationsForEmphasis(*run, span),
                                    {}, &session.impl->cache);
#else
  (void)registry;
  (void)geometry;
  (void)text;
  (void)runIndex;
  (void)session;
  return safeFontPx * 1.4;
#endif
}

void RendererDriver::drawElementContent(RenderingInstanceView& view, Registry& registry,
                                        const components::RenderingInstanceComponent& instance,
                                        Entity entity,
                                        const components::ComputedStyleComponent& style,
                                        const PaintParams& paint,
                                        const std::optional<ShownTextPatterns>& textPatterns,
                                        const std::function<bool()>& shouldCancel) {
  if (isMaskedInstanceSuppressed(instance)) {
    return;
  }
  recordRefusedContent(ShowsPaintOfIncompleteBox(paint));
  const EntityHandle data = instance.dataHandle(registry);
  if (const auto* path = components::ShapeSystem::geometryHandle(instance.styleHandle(registry))
                             .try_get<components::ComputedPathComponent>()) {
    drawPathWithFineDashes(view, registry, instance, *path, style, paint);
  } else if (const Entity textRootEntity = InstanceTextRootEntity(registry, instance);
             textRootEntity != entt::null) {
    textFrameCache_->lostText = false;
    const auto draw = [&](const components::ComputedTextComponent& text, const TextParams& params) {
      recordLostTextContent(paint, text, params, textPatterns);
      DrawTextWithShadows(renderer_, registry, text, params);
    };
    VisitInstanceText(draw, registry, instance, entity, textRootEntity, style, paint,
                      *textFrameCache_, textPreparationStats_, shouldCancel);
    if (textFrameCache_->lostText) {
      recordLostContent();
    }
  } else if (IsRefusedUseOrShape(registry, instance, style)) {
    recordLostContent();
    skipInlineMarkerContent(view, registry, instance);
  } else {
    drawElementEmbeddedContent(registry, instance, entity, style, data);
  }
}

void RendererDriver::drawElementEmbeddedContent(
    Registry& registry, const components::RenderingInstanceComponent& instance, Entity entity,
    const components::ComputedStyleComponent& style, const EntityHandle& data) {
  if (const auto* svgImage = data.try_get<components::LoadedSVGImageComponent>()) {
    drawElementSvgImage(registry, instance, entity, *svgImage);
  } else if (const auto* externalUse = data.try_get<components::ExternalUseComponent>()) {
    if (externalUse->subDocument) {
      SVGDocument subDoc = SVGDocument::CreateFromHandle(externalUse->subDocument);
      drawExternalUse(subDoc, externalUse->fragment, instance, style, registry, entity);
    }
  } else if (const auto* lottieImage = data.try_get<components::LoadedLottieImageComponent>()) {
    drawElementLottieImage(registry, instance, entity, *lottieImage);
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
    drawSubDocument(subDoc, ImageDocumentMediaSettings(registry, instance), sizedElement->bounds,
                    ElementPreserveAspectRatio(data),
                    instance.worldFromEntityTransform * surfaceFromCanvasTransform_, registry,
                    entity);
  }
}

void RendererDriver::drawElementImage(Registry& registry,
                                      const components::RenderingInstanceComponent& instance,
                                      Entity entity,
                                      const components::ComputedStyleComponent& style,
                                      const components::LoadedImageComponent& image) {
  const EntityHandle data = instance.dataHandle(registry);
  const std::optional<ImageParams> imageParams =
      toImageParams(instance, entity, style, image, registry);
  if (!imageParams.has_value()) {
    recordRefusedContent(IsVisibleRefusedImage(image, data));
    return;
  }
  const auto* sizedElement = ResolveInstanceSizedElement(registry, entity, instance);
  if (sizedElement == nullptr) {
    renderer_.drawImage(*image.image, *imageParams);
    return;
  }
  ResolvedClip imageClip;
  imageClip.clipRect = sizedElement->bounds;
  renderer_.pushClip(imageClip);
  renderer_.pushTransform(ElementPreserveAspectRatio(data).elementContentFromViewBoxTransform(
      sizedElement->bounds, imageParams->targetRect));
  renderer_.drawImage(*image.image, *imageParams);
  renderer_.popTransform();
  renderer_.popClip();
}

void RendererDriver::drawElementLottieImage(
    Registry& registry, const components::RenderingInstanceComponent& instance, Entity entity,
    const components::LoadedLottieImageComponent& lottieImage) {
  if (!lottieImage.animation) {
    return;
  }
  const Vector2d size = lottieImage.animation->size();
  if (!std::isfinite(size.x) || !std::isfinite(size.y) || size.x <= 0.0 || size.y <= 0.0) {
    return;
  }
  const Box2d viewBox = Box2d::WithSize(size);
  const EntityHandle data = instance.dataHandle(registry);
  const auto* sizedElement = ResolveInstanceSizedElement(registry, entity, instance);
  if (sizedElement == nullptr) {
    if (!lottieImage.animation->render(renderer_, viewBox, lottieImage.targetTimeSeconds)) {
      recordLostContent();
    }
    return;
  }
  ResolvedClip imageClip;
  imageClip.clipRect = sizedElement->bounds;
  renderer_.pushClip(imageClip);
  renderer_.pushTransform(ElementPreserveAspectRatio(data).elementContentFromViewBoxTransform(
      sizedElement->bounds, viewBox));
  if (!lottieImage.animation->render(renderer_, viewBox, lottieImage.targetTimeSeconds)) {
    recordLostContent();
  }
  renderer_.popTransform();
  renderer_.popClip();
}

bool RendererDriver::pushRangeEntityIsolatedLayer(Entity entity,
                                                  const components::ComputedStyleComponent& style) {
  const double opacity = style.properties()->opacity.get().value();
  const MixBlendMode blendMode = style.properties()->mixBlendMode.get().value();
  const Isolation isolation = style.properties()->isolation.get().value();
  if (entity == deferredRootOpacityEntity_ && blendMode == MixBlendMode::Normal && opacity > 0.0 &&
      opacity < 1.0) {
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

  while (!view.done() && view.currentEntity() != firstEntity) {
    view.advance();
  }

  const int lastDrawOrder = DrawOrderOrLast(registry, lastEntity);
  bool reachedLast = false;
  bool& completed = cancellation.completedState();
  // INVARIANT: The callback can report a cancellation only once, even from a nested glyph of the
  // last entity. Keep its result, and let this iteration close its layers before the loop ends.
  std::function<bool()> cancelText = cancellation.nestedPredicate();
  const std::function<bool()>* const savedCancelPoll = activeCancelPoll_;
  activeCancelPoll_ = &cancelText;
  struct ScopedRestoreCancelPoll {
    const std::function<bool()>*& slot;
    const std::function<bool()>* previous;
    ~ScopedRestoreCancelPoll() { slot = previous; }
  } restoreCancelPoll{activeCancelPoll_, savedCancelPoll};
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
      skipCulledLeaf(view, registry, instance, entity);
      popEndedSubtrees(subtreeMarkers_, entity);
      continue;
    }

    // INVARIANT: `Transform2d::operator*` applies its left side first: entity to canvas, then
    // canvas to surface. The other order moves rotated shapes off a tight surface
    // (TightBoundsRotatedEllipseWithRotatingGradient).
    renderer_.setTransform(instance.worldFromEntityTransform * surfaceFromCanvasTransform_);

    const std::optional<std::size_t> filterStages = preparedFilterStageCount(entity);
    const bool filterHidesElement = instance.resolvedFilter.has_value() && !filterStages;
    DeferredPop deferred;
    deferred.filterLayerCount = filterStages.value_or(0);
    deferred.hasIsolatedLayer = pushRangeEntityIsolatedLayer(entity, style);

    if (instance.mask.has_value() && instance.mask->valid()) {
      deferred.maskDepth =
          renderRangeMask(view, registry, instance, style, entity, firstEntity, lastEntity);
    }

    const ResolvedClip entityClip = resolveElementClip(instance, style, registry);
    deferred.hasEntityClip = !entityClip.empty();
    // INVARIANT: Record clip refusal outside pushClip/popClip so an empty remaining clip does not
    // discard the refusal via popClip's PaintLossScope.
    recordRefusedContent(entityClip.contentRefused);
    if (deferred.hasEntityClip) {
      pushElementClip(entityClip);
    }
    pushFilterLoss(deferred, registry, entity, instance, filterHidesElement);

    const bool drawsElement = instance.visible && !filterHidesElement;
    const std::optional<ShownTextPatterns> textPatterns =
        renderPaintPatterns(view, registry, instance, drawsElement, cancelText);

    PaintParams paint = toPaintParams(registry, instance, style);
    applyDrawTimeContextRemaps(paint, instance);
    renderer_.setTransform(instance.worldFromEntityTransform * surfaceFromCanvasTransform_);
    renderer_.setPaint(paint);

    paintRootGroupBackground(registry, entity, instance, paint, filterHidesElement,
                             /*belowFilter=*/true);
    pushFilterStages(entity, instance.worldFromEntityTransform * surfaceFromCanvasTransform_,
                     static_cast<std::uint32_t>(deferred.hasIsolatedLayer) +
                         static_cast<std::uint32_t>(deferred.maskDepth));
    paintRootGroupBackground(registry, entity, instance, paint, filterHidesElement,
                             /*belowFilter=*/false);
    deferred.hasViewportClip = pushViewportClip(registry, instance);

    skipUndrawnMarkerContent(view, registry, instance, filterHidesElement, /*cullDraw=*/false);
    if (drawsElement) {
      drawElementContent(view, registry, instance, entity, style, paint, textPatterns, cancelText);
    } else {
      recordRefusedHiddenUse(registry, instance, filterHidesElement, /*cullDraw=*/false);
    }

    if (HasPendingSubtree(view, registry, instance)) {
      deferred.lastEntity = instance.subtreeInfo->lastRenderedEntity;
      subtreeMarkers_.push_back(deferred);
    } else {
      popElementLayers(deferred);
    }

    popEndedSubtrees(subtreeMarkers_, entity);
  }

  // INVARIANT: The range can end at a subtree root whose layers are still open. Close them, or the
  // layer stack of the renderer stays unbalanced.
  while (!subtreeMarkers_.empty()) {
    popElementLayers(subtreeMarkers_.back());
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

/// The instances from @p firstEntity through @p lastEntity that the main pass draws. Content drawn
/// for them is reached through them. feImage shadow instances are left out, even when interleaved
/// in this storage: they render offscreen and must not expand the bounds.
std::vector<Entity> CollectMainPaintRange(Registry& registry, Entity firstEntity,
                                          Entity lastEntity) {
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
  // INVARIANT: Markers can reach past the path and are not bounded here, so the bounds are unknown.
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
  if (data.try_get<components::LoadedLottieImageComponent>()) {
    return "lottie image";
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
  // INVARIANT: Everything else draws nothing in `drawElementContent`. A new kind of content there
  // must be bounded here as well, or the bounds are too small.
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
  /// @param registry Registry with the prepared render tree. @param entities Instances to draw.
  /// @param securityStats Optional diagnostics destination.
  /// @param filterObjectBounds Object bounding boxes for filter regions. With it, the scan also
  /// bounds filters that have a region, text and images.
  ScaleInvariantBoundsScanner(Registry& registry, std::span<const Entity> entities,
                              RendererDriver::SecurityStats* securityStats,
                              renderer_detail::FilterObjectBoundsSource filterObjectBounds = {})
      : registry_(registry),
        entities_(entities),
        budget_(securityStats),
        filterObjectBounds_(std::move(filterObjectBounds)) {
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

  /// Bound what \p entity passes to its own filter, in the space of the entity.
  ScannedRangeBounds scanFilterInput(Entity entity) {
    const auto found = indexByEntity_.find(entity);
    if (found == indexByEntity_.end() || !budget_.reserveInstance()) {
      return {.bounds = std::nullopt, .unknown = true};
    }
    const auto& instance = registry_.get<components::RenderingInstanceComponent>(entity);
    const auto& style = instance.styleHandle(registry_).get<components::ComputedStyleComponent>();
    const Transform2d entityFromCanvas = instance.worldFromEntityTransform.inverse();
    ScannedRangeBounds result =
        boundOwnVisibleContent(entity, instance, style, entityFromCanvas, Transform2d());
    if (const Entity last = SubtreeLastOrSelf(entity, instance);
        !result.unknown && last != entity) {
      std::size_t cursor = found->second + 1;
      skipOwnOffscreenContent(cursor, instance);
      const ScannedRangeBounds children =
          scanSubtreeRange(cursor, last, entityFromCanvas, /*depth=*/1);
      MergeOptionalRangeBound(result.bounds, children.bounds);
      result.unknown = children.unknown;
    }
    if (result.unknown || budget_.rejected()) {
      return {.bounds = std::nullopt, .unknown = true};
    }
    if (instance.clipRect.has_value()) {
      result.bounds = IntersectRangeBoxes(result.bounds, instance.clipRect);
    }
    result.bounds = WithRootBackgroundBounds(registry_, entity, entityFromCanvas, result.bounds,
                                             /*unknown=*/false);
    return result;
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

  static bool IsSingleMaskElement(const components::ResolvedMask& mask) {
    const auto layers = mask.layers();
    return (layers.empty() && mask.reference.valid()) ||
           (layers.size() == 1 && layers[0].isMaskElement());
  }

  ScannedRangeBounds evaluateSingleMaskElementBounds(
      const components::RenderingInstanceComponent& instance,
      const components::MaskComponent& maskComponent, const Transform2d& surfaceFromEntity,
      std::size_t maskFirstIndex, int depth) {
    std::optional<Box2d> measuredBox;
    Transform2d surfaceFromMaskContent = surfaceFromEntity;
    if (maskComponent.maskContentUnits == MaskContentUnits::ObjectBoundingBox) {
      measuredBox = objectBounds(instance).value_or(Box2d());
      const Transform2d entityFromMaskContent =
          Transform2d::Scale(measuredBox->size()) * Transform2d::Translate(measuredBox->topLeft);
      surfaceFromMaskContent = entityFromMaskContent * surfaceFromEntity;
    }
    std::size_t maskCursor = maskFirstIndex;
    const ScannedRangeBounds maskContent =
        scanSubtreeRange(maskCursor, instance.mask->subtreeInfo->lastRenderedEntity,
                         surfaceFromMaskContent, depth + 1);
    if (maskContent.unknown) {
      return {.bounds = std::nullopt, .unknown = true};
    }
    const Box2d shapeLocalBounds =
        measuredBox ? *measuredBox : objectBounds(instance).value_or(Box2d());
    if (measuredBox && measuredBox->isEmpty()) {
      return {};
    }
    const std::optional<Box2d> localMaskRegion =
        MaskRegionBounds(instance.mask->reference.handle, maskComponent, shapeLocalBounds);
    const std::optional<Box2d> surfaceMaskRegion =
        localMaskRegion ? TransformPositiveBox(surfaceFromEntity, *localMaskRegion) : std::nullopt;
    return {.bounds = IntersectRangeBoxes(surfaceMaskRegion, maskContent.bounds), .unknown = false};
  }

  ScannedRangeBounds evaluateMaskBounds(const components::RenderingInstanceComponent& instance,
                                        const Transform2d& surfaceFromEntity, int depth) {
    if (!IsSingleMaskElement(*instance.mask)) {
      if (instance.mask->isRejected()) {
        return {};
      }
      return {.bounds = std::nullopt, .unknown = true};
    }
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
    return evaluateSingleMaskElementBounds(instance, *maskComponent, surfaceFromEntity,
                                           maskFirst->second, depth);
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
    if (filterObjectBounds_) {
      if (const std::optional<ScannedRangeBounds> bound = boundTextOrImage(
              entity, instance, style, data, surfaceFromCanvas, surfaceFromEntity)) {
        return *bound;
      }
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

  /// Bound text by its box and glyph reach, and an image by the viewport that clips it. Returns
  /// nothing for other content.
  std::optional<ScannedRangeBounds> boundTextOrImage(
      Entity entity, const components::RenderingInstanceComponent& instance,
      const components::ComputedStyleComponent& style, const EntityHandle& data,
      const Transform2d& surfaceFromCanvas, const Transform2d& surfaceFromEntity) const {
    if (const Entity textRoot = InstanceTextRootEntity(registry_, instance);
        textRoot != entt::null) {
      const std::optional<Box2d> box =
          boundText(entity, instance, style, textRoot, surfaceFromCanvas);
      return ScannedRangeBounds{.bounds = box, .unknown = !box.has_value()};
    }
    if (data.any_of<components::LoadedSVGImageComponent, components::LoadedImageComponent>()) {
      const RangeBoundContribution image = BoundRenderTarget(entity, data, surfaceFromEntity);
      return ScannedRangeBounds{.bounds = image.bounds, .unknown = image.unknown};
    }
    return std::nullopt;
  }

  /// Bound a text or a part of it. Returns nothing if the bounds are not known.
  std::optional<Box2d> boundText(Entity entity,
                                 const components::RenderingInstanceComponent& instance,
                                 const components::ComputedStyleComponent& style, Entity textRoot,
                                 const Transform2d& surfaceFromCanvas) const {
    const NonScalingStrokeMode strokeMode = ShapeNonScalingStrokeMode(instance, style);
    if (strokeMode != NonScalingStrokeMode::Scaling) {
      return std::nullopt;
    }
    // INVARIANT: Do not use the box of a refused text. The filter could move the refused part into
    // view, and a clip outside the filter raster drops the loss. A refused copy has no box.
    const std::optional<Box2d> box =
        RenderingObjectBoundingBox(registry_, instance.styleHandle(registry_));
    if (IsTextBoxIncomplete(registry_, textRoot, box)) {
      TraceBoundReason(entity, "text without a complete box");
      return std::nullopt;
    }
    if (TextPaintsAwayFromGlyphs(registry_, instance, textRoot)) {
      TraceBoundReason(entity, "text that paints away from its glyphs");
      return std::nullopt;
    }
    return TextFillAndStrokeBounds(registry_, instance, box.value_or(Box2d()), strokeMode,
                                   surfaceFromCanvas);
  }

  /// Bound a filtered instance by its filter region. The result is unknown without one, or without
  /// a source of object bounding boxes.
  ScannedRangeBounds boundFilterOutput(Entity entity,
                                       const components::RenderingInstanceComponent& instance,
                                       const Transform2d& surfaceFromEntity) const {
    if (!filterObjectBounds_) {
      TraceBoundReason(entity, "filter (no object bounds source)");
      return {.bounds = std::nullopt, .unknown = true};
    }
    const renderer_detail::FilterOutputBounds output =
        renderer_detail::BoundFilterOutput(registry_, entity, instance, filterObjectBounds_);
    if (output.unknownReason != nullptr) {
      TraceBoundReason(entity, output.unknownReason);
      return {.bounds = std::nullopt, .unknown = true};
    }
    if (!output.region.has_value()) {
      TraceBoundReason(entity, "refused filter");
      return {.bounds = std::nullopt, .unknown = true};
    }
    return {.bounds = surfaceFromEntity.transformBox(*output.region), .unknown = false};
  }

  /// Whether a limit refused something in \p instance, and the scan bounds what a filter reads.
  // INVARIANT: Refused content is not empty. If the filter could move it into view, the filter
  // raster must reach as far, or a clip outside the raster drops the loss. A hidden `<use>` can
  // have a visible target.
  bool isRefusedFilterInput(const components::RenderingInstanceComponent& instance) const {
    return filterObjectBounds_ &&
           (instance.lacksRefusedContent || instance.lacksReference || instance.lacksAnimation);
  }

  /// Whether the scan ignores the clip path of \p instance, because a limit refused a part of it.
  // INVARIANT: The loss counts wherever the content without the clip path or mask would be seen.
  bool ignoresClipPath(const components::RenderingInstanceComponent& instance) const {
    const auto* clipPaths =
        instance.styleHandle(registry_).try_get<components::ComputedClipPathsComponent>();
    return filterObjectBounds_ && clipPaths != nullptr &&
           (clipPaths->geometryRefused || clipPaths->contentRefused());
  }

  ScannedRangeBounds applyInstanceClipsAndMask(
      const components::RenderingInstanceComponent& instance, const Transform2d& surfaceFromEntity,
      std::optional<Box2d> subtreeBounds, int depth) {
    if (instance.clipRect.has_value()) {
      subtreeBounds = IntersectRangeBoxes(
          subtreeBounds, TransformPositiveBox(surfaceFromEntity, *instance.clipRect));
    }
    if (instance.hasClipPath() && !ignoresClipPath(instance)) {
      const ScannedRangeBounds clipBounds = evaluateClipPathBounds(instance, surfaceFromEntity);
      if (clipBounds.unknown) {
        return {.bounds = std::nullopt, .unknown = true};
      }
      subtreeBounds = IntersectRangeBoxes(subtreeBounds, clipBounds.bounds);
    }
    if (instance.mask.has_value() && instance.mask->valid() &&
        !(filterObjectBounds_ && instance.mask->isRejected())) {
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
    if (isRefusedFilterInput(instance)) {
      TraceBoundReason(entity, "refused content");
      return {.bounds = std::nullopt, .unknown = true};
    }
    const Entity descendantLast = resolveDescendantScanEnd(entity, instance, lastMainEntity,
                                                           maxMainDrawOrder, reachedRangeEnd);
    const auto& style = instance.styleHandle(registry_).get<components::ComputedStyleComponent>();
    if (IsDisplayNone(style)) {
      if (descendantLast != entt::null) {
        skipSubtreeThroughEntity(cursor, descendantLast);
      }
      return {};
    }
    const Transform2d surfaceFromEntity = instance.worldFromEntityTransform * surfaceFromCanvas;
    if (instance.resolvedFilter) {
      const ScannedRangeBounds output = boundFilterOutput(entity, instance, surfaceFromEntity);
      if (!output.unknown && descendantLast != entt::null) {
        skipSubtreeThroughEntity(cursor, descendantLast);
      }
      return output;
    }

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
  renderer_detail::FilterObjectBoundsSource filterObjectBounds_;
  std::unordered_map<Entity, std::size_t> indexByEntity_;
};

}  // namespace

std::vector<Box2d> renderer_detail::MeasureFilterInputs(
    Registry& registry, std::span<const Entity> entities, std::span<const Entity> filtered,
    const FilterObjectBoundsSource& objectBounds) {
  constexpr double kInfinity = std::numeric_limits<double>::infinity();
  const Box2d everywhere(Vector2d(-kInfinity, -kInfinity), Vector2d(kInfinity, kInfinity));
  std::vector<Box2d> result;
  if (filtered.empty()) {
    return result;
  }
  ScaleInvariantBoundsScanner scanner(registry, entities, /*securityStats=*/nullptr, objectBounds);
  result.reserve(filtered.size());
  for (const Entity entity : filtered) {
    const ScannedRangeBounds input = scanner.scanFilterInput(entity);
    result.push_back(input.unknown ? everywhere : input.bounds.value_or(Box2d()));
  }
  return result;
}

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

  std::vector<Entity> entities = CollectMainPaintRange(registry, firstEntity, lastEntity);
  RenderingInstanceView view(registry, entities);
  if (view.done() || view.currentEntity() != firstEntity) {
    return std::nullopt;
  }
  if (TraceRangeBounds()) {
    std::fprintf(stderr, "[bounds] --- computeEntityRangeBounds(first=%u, last=%u) ---\n",
                 static_cast<unsigned>(firstEntity), static_cast<unsigned>(lastEntity));
  }
  // INVARIANT: These bounds describe the document as it is now, not as the last frame drew it, so
  // gather the fonts of the hosts again.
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

Box2d RendererDriver::targetSurfaceBounds() const {
  return filterCaptureBounds_.empty() ? fullSurfaceBounds() : filterCaptureBounds_.back();
}

namespace {

bool IsMaskElementInstance(Registry& registry,
                           const components::RenderingInstanceComponent& instance) {
  return instance.dataHandle(registry).get<components::ElementTypeComponent>().type() ==
         ElementType::Mask;
}

}  // namespace

/// Whether \p mask is one `<mask>` element whose coverage comes from its own `mask-type`.
bool IsSingleDefaultMaskLayer(const components::ResolvedMask& mask) {
  const auto layers = mask.layers();
  if (layers.size() > 1) {
    return false;
  }
  return layers.empty() || (!layers[0].isCssImage() && layers[0].mode == MaskMode::MatchSource);
}

bool RendererDriver::shouldStopTraversal() const {
  return (activeCancelPoll_ != nullptr && *activeCancelPoll_ && (*activeCancelPoll_)()) ||
         (maskReplayDepth_ > 0 && openLossScopes_ == 0 && lostMaskCoverage());
}

bool RendererDriver::lostMaskCoverage() const {
  return cssMaskWorkBudget_->refusals != maskRefusalsBefore_;
}

void RendererDriver::recordRefusedMaskWork() {
  recordLostContent();
  if (securityStats_ != nullptr) {
    securityStats_->cssMaskWorkRejected = true;
  }
}

void RendererDriver::clearMaskCoverage() {
  renderer_.pushMaskCompositeLayer(MaskComposite::Intersect);
  renderer_.popMaskCompositeLayer();
}

bool RendererDriver::ShouldStopTraversalThunk(const void* driver) {
  return static_cast<const RendererDriver*>(driver)->shouldStopTraversal();
}

void RendererDriver::popRemainingSubtrees(std::vector<DeferredPop>& stack) {
  while (!stack.empty()) {
    popEndedSubtrees(stack, stack.back().lastEntity);
  }
}

void RendererDriver::traverse(RenderingInstanceView& view, Registry& registry) {
  while (!view.done()) {
    const components::RenderingInstanceComponent& instance = view.get();
    const Entity entity = view.currentEntity();
    view.advance();

    const auto& style = instance.styleHandle(registry).get<components::ComputedStyleComponent>();
    if (!style.properties()) {
      continue;
    }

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
    DeferredPop deferred = pushElementLayers(view, registry, entity, instance, style,
                                             filterHidesElement, filterLayerCount);

    // INVARIANT: Do not cull inside a filter layer. A blur or displacement can move pixels from
    // outside the surface into view.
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

    const bool drawsElement = instance.visible && !filterHidesElement && !cullDraw;
    const std::optional<ShownTextPatterns> textPatterns =
        renderPaintPatterns(view, registry, instance, drawsElement);

    PaintParams paint = toPaintParams(registry, instance, style);
    applyDrawTimeContextRemaps(paint, instance);
    renderer_.setTransform(instance.worldFromEntityTransform * surfaceFromCanvasTransform_);
    renderer_.setPaint(paint);

    paintRootGroupBackground(registry, entity, instance, paint, filterHidesElement,
                             /*belowFilter=*/true);
    pushFilterStages(entity, instance.worldFromEntityTransform * surfaceFromCanvasTransform_,
                     static_cast<std::uint32_t>(deferred.hasIsolatedLayer) +
                         static_cast<std::uint32_t>(deferred.maskDepth));
    paintRootGroupBackground(registry, entity, instance, paint, filterHidesElement,
                             /*belowFilter=*/false);
    deferred.hasViewportClip = pushViewportClip(registry, instance);

    components::ScopedFontResourceRender::recordDraw(registry, entity, cullDraw);
    skipUndrawnMarkerContent(view, registry, instance, filterHidesElement, cullDraw);
    if (drawsElement) {
      drawElementContent(view, registry, instance, entity, style, paint, textPatterns);
    } else {
      recordRefusedHiddenUse(registry, instance, filterHidesElement, cullDraw);
    }

    if (!HasPendingSubtree(view, registry, instance)) {
      deferred.lastEntity = entity;
    }
    subtreeMarkers_.push_back(deferred);
    popEndedSubtrees(subtreeMarkers_, entity);
  }
}

void RendererDriver::traverseRange(RenderingInstanceView& view, Registry& registry,
                                   Entity startEntity, Entity endEntity) {
  while (!view.done() && view.currentEntity() != startEntity) {
    view.advance();
  }

  std::vector<DeferredPop> localDeferred;

  bool foundEnd = false;
  while (!view.done() && !foundEnd && !shouldStopTraversal()) {
    foundEnd = view.currentEntity() == endEntity;
    traverseRangeEntity(view, registry, localDeferred);
  }
  popRemainingSubtrees(localDeferred);
}

bool RendererDriver::shouldCullRangeDraw(Registry& registry,
                                         const components::RenderingInstanceComponent& instance,
                                         const components::ComputedStyleComponent& style,
                                         bool filterHidesElement, bool insideFilterLayer) const {
  if (!instance.visible || filterHidesElement || insideFilterLayer) {
    return false;
  }
  const auto deviceBounds = CullableDeviceBounds(
      registry, instance, components::ShapeSystem::geometryHandle(instance.styleHandle(registry)),
      style, ShapeNonScalingStrokeMode(instance, style), instance.worldFromEntityTransform,
      surfaceFromCanvasTransform_);
  return deviceBounds.has_value() && cullsSurfaceBox(*deviceBounds);
}

RendererDriver::DeferredPop RendererDriver::pushElementLayers(
    RenderingInstanceView& view, Registry& registry, Entity entity,
    const components::RenderingInstanceComponent& instance,
    const components::ComputedStyleComponent& style, bool filterHidesElement,
    std::size_t filterLayerCount) {
  DeferredPop deferred;
  deferred.lastEntity = instance.subtreeInfo ? instance.subtreeInfo->lastRenderedEntity : entity;
  deferred.filterLayerCount = filterLayerCount;
  // INVARIANT: Push the layers in reverse of the SVG effect order: isolated layer, mask, clip
  // path, then filter. The pops then apply filter, clip-path, mask and opacity in that order.
  const bool isMaskElement = IsMaskElementInstance(registry, instance);
  pushElementIsolatedLayer(deferred, style,
                           isMaskElement ? 1.0 : style.properties()->opacity.get().value());

  if (instance.mask.has_value() && instance.mask->valid()) {
    deferred.maskDepth = renderMask(view, registry, instance, *instance.mask);
  }

  const ResolvedClip entityClip = resolveElementClip(instance, style, registry);
  deferred.hasEntityClip = !entityClip.empty();
  // INVARIANT: Record clip refusal outside pushClip/popClip so an empty remaining clip does not
  // discard the refusal via popClip's PaintLossScope.
  recordRefusedContent(entityClip.contentRefused);
  if (deferred.hasEntityClip) {
    pushElementClip(entityClip);
  }
  pushFilterLoss(deferred, registry, entity, instance, filterHidesElement && !isMaskElement);
  return deferred;
}

bool RendererDriver::preparedFilterReadsPaintOfIncompleteBox(
    Registry& registry, Entity entity,
    const components::RenderingInstanceComponent& instance) const {
  const components::FilterStandardInputUsage inputs = preparedFilterInputs(entity);
  if (!inputs.fillPaint && !inputs.strokePaint) {
    return false;
  }
  const auto& style = instance.styleHandle(registry).get<components::ComputedStyleComponent>();
  PaintParams paint = toPaintParams(registry, instance, style);
  applyDrawTimeContextRemaps(paint, instance);
  return (inputs.fillPaint && IsPaintPlacedByIncompleteBox(paint.fill) &&
          CanLeaveMark(paint.fill, paint.currentColor, paint.fillOpacity)) ||
         (inputs.strokePaint && IsPaintPlacedByIncompleteBox(paint.stroke) &&
          CanLeaveMark(paint.stroke, paint.currentColor, paint.strokeOpacity));
}

void RendererDriver::pushFilterLoss(DeferredPop& deferred, Registry& registry, Entity entity,
                                    const components::RenderingInstanceComponent& instance,
                                    bool filterHidesElement) {
  if (preparedFilterLostContent(registry, entity, instance) ||
      preparedFilterReadsPaintOfIncompleteBox(registry, entity, instance)) {
    recordLostContent();
  }
  if (filterHidesElement) {
    // INVARIANT: This layer drops what is refused inside it, so count the loss of the filter first.
    renderer_.pushIsolatedLayer(0.0, MixBlendMode::Normal);
    deferred.refusalsBeforeHiddenFilterResult = enterInvisibleLayer();
  }
}

std::uint64_t RendererDriver::enterInvisibleLayer() {
  ++openLossScopes_;
  return cssMaskWorkBudget_->refusals;
}

void RendererDriver::leaveInvisibleLayer(std::uint64_t refusalsBefore) {
  // INVARIANT: A renderer also does this, and drops the refusal of the layer itself if that hides
  // the content. A snapshot recorder does not.
  cssMaskWorkBudget_->refusals = std::min(cssMaskWorkBudget_->refusals, refusalsBefore);
  --openLossScopes_;
}

void RendererDriver::pushElementIsolatedLayer(DeferredPop& deferred,
                                              const components::ComputedStyleComponent& style,
                                              double opacity) {
  const MixBlendMode blendMode = style.properties()->mixBlendMode.get().value();
  const Isolation isolation = style.properties()->isolation.get().value();
  deferred.hasIsolatedLayer =
      opacity < 1.0 || blendMode != MixBlendMode::Normal || isolation == Isolation::Isolate;
  if (!deferred.hasIsolatedLayer) {
    return;
  }
  renderer_.pushIsolatedLayer(opacity, blendMode);
  if (opacity <= 0.0) {
    deferred.refusalsBeforeInvisibleLayer = enterInvisibleLayer();
  }
}

void RendererDriver::popElementIsolatedLayer(const DeferredPop& deferred) {
  if (!deferred.hasIsolatedLayer) {
    return;
  }
  renderer_.popIsolatedLayer();
  if (deferred.refusalsBeforeInvisibleLayer.has_value()) {
    leaveInvisibleLayer(*deferred.refusalsBeforeInvisibleLayer);
  }
}

void RendererDriver::traverseRangeEntity(RenderingInstanceView& view, Registry& registry,
                                         std::vector<DeferredPop>& localDeferred) {
  const components::RenderingInstanceComponent& instance = view.get();
  const Entity entity = view.currentEntity();
  view.advance();

  const auto& style = instance.styleHandle(registry).get<components::ComputedStyleComponent>();
  if (!style.properties()) {
    popEndedSubtrees(localDeferred, entity);
    return;
  }

  if (shouldCullEarlyLeaf(registry, instance, style, localDeferred)) {
    skipCulledLeaf(view, registry, instance, entity);
    popEndedSubtrees(localDeferred, entity);
    return;
  }

  const Transform2d surfaceFromEntity =
      instance.worldFromEntityTransform * surfaceFromCanvasTransform_;
  if (verbose_) {
    std::cout << "[traverseRange] entity=" << entt::to_integral(entity)
              << " visible=" << instance.visible
              << "\n  surfaceFromCanvas=" << surfaceFromCanvasTransform_
              << "\n  worldFromEntity=" << instance.worldFromEntityTransform
              << "\n  combined=" << surfaceFromEntity << "\n";
  }
  renderer_.setTransform(surfaceFromEntity);

  const std::optional<std::size_t> filterStages = preparedFilterStageCount(entity);
  const std::size_t filterLayerCount = filterStages.value_or(0);
  const bool filterHidesElement = instance.resolvedFilter.has_value() && !filterStages;
  DeferredPop deferred = pushElementLayers(view, registry, entity, instance, style,
                                           filterHidesElement, filterLayerCount);

  const bool insideFilterLayer = filterLayerCount != 0 || hasOpenFilterLayer(localDeferred);
  const bool cullDraw =
      shouldCullRangeDraw(registry, instance, style, filterHidesElement, insideFilterLayer);

  const bool drawsElement = instance.visible && !filterHidesElement && !cullDraw;
  const std::optional<ShownTextPatterns> textPatterns =
      renderPaintPatterns(view, registry, instance, drawsElement);

  PaintParams paint = toPaintParams(registry, instance, style);
  applyDrawTimeContextRemaps(paint, instance);
  renderer_.setTransform(surfaceFromEntity);
  renderer_.setPaint(paint);

  pushFilterStages(entity, surfaceFromEntity,
                   static_cast<std::uint32_t>(deferred.hasIsolatedLayer) +
                       static_cast<std::uint32_t>(deferred.maskDepth));
  deferred.hasViewportClip = pushViewportClip(registry, instance);

  components::ScopedFontResourceRender::recordDraw(registry, entity, cullDraw);
  skipUndrawnMarkerContent(view, registry, instance, filterHidesElement, cullDraw);
  if (drawsElement) {
    drawElementContent(view, registry, instance, entity, style, paint, textPatterns);
  } else {
    recordRefusedHiddenUse(registry, instance, filterHidesElement, cullDraw);
  }

  localDeferred.push_back(deferred);
  popEndedSubtrees(localDeferred, entity);
}

void RendererDriver::paintRootGroupBackground(
    Registry& registry, Entity entity, const components::RenderingInstanceComponent& instance,
    const PaintParams& paint, bool filterHidesElement, bool belowFilter) {
  if (isMaskedInstanceSuppressed(instance) ||
      entity != registry.ctx().get<components::SVGDocumentContext>().rootEntity ||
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
    return Transform2d();
  }

  const MarkerPaintContext& markerContext = markerPaintContexts_.back();
  const Transform2d& surfaceFromContext = remap.seededFromStroke
                                              ? markerContext.surfaceFromStrokeContextTransform
                                              : markerContext.surfaceFromFillContextTransform;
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

  // INVARIANT: With objectBoundingBox units, a unitless value is a fraction of the target bounds.
  // Every position, percentages and absolute lengths included, is relative to their origin.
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
    // INVARIANT: The line through the segment can separate it from the rectangle even when their
    // boxes overlap. Without the guard of 1e-6, rounding could accept a line that touches the
    // rectangle.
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
  // INVARIANT: Split at most once, to bound the work. An inconclusive hull must fail the proof, so
  // that the mask is drawn normally.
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

/// Whether \p node has no paint server, and no limit refused a reference or an animation of it.
bool HasOnlyKnownColors(const components::RenderingInstanceComponent& node) {
  return !node.lacksReference && !node.lacksAnimation &&
         !std::holds_alternative<components::PaintResolvedReference>(node.resolvedFill) &&
         !std::holds_alternative<components::PaintResolvedReference>(node.resolvedStroke);
}

bool MaskProofNodeIsNeutral(const components::RenderingInstanceComponent& node,
                            const components::ComputedStyleComponent* style) {
  return style && style->properties() && HasOnlyKnownColors(node) &&
         HasNeutralLeafCompositing(*style) && !node.hasClipPath() && !node.clipRect && !node.mask &&
         !node.resolvedFilter && !HasMarkers(node) && node.textSpanRoot == entt::null;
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

/// Type of the element with the attributes \p data and the copies \p style, or null if it is a
/// `<use>` whose content the proof cannot see, because it is in another file or was refused, or an
/// element that lost values.
const components::ElementTypeComponent* KnownMaskProofType(const EntityHandle& style,
                                                           const EntityHandle& data) {
  return data.all_of<components::ExternalUseComponent>() || components::IsRefusedUse(style, data) ||
                 components::LacksRefusedValues(style, data)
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
    const auto* type = KnownMaskProofType(styleHandle, data);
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
  // INVARIANT: Skip the mask only for an owner that is first on a cleared target. Its blending then
  // sees the same transparent backdrop as the mask content texture.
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
  if (!IsSingleDefaultMaskLayer(mask) || !mask.subtreeInfo || view.done() ||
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

namespace {

/// Counts a mask, marker or pattern as open while its content is drawn.
class OffscreenReferenceScope {
public:
  explicit OffscreenReferenceScope(std::size_t& count) : count_(count) { ++count_; }
  ~OffscreenReferenceScope() { --count_; }

  OffscreenReferenceScope(const OffscreenReferenceScope&) = delete;
  OffscreenReferenceScope& operator=(const OffscreenReferenceScope&) = delete;

private:
  std::size_t& count_;
};

}  // namespace

bool RendererDriver::isAtOffscreenReferenceLimit() const {
  return openOffscreenReferences_ >= components::RenderingContext::kMaximumOffscreenReferenceDepth;
}

void RendererDriver::renderMaskContents(RenderingInstanceView& view, Registry& registry,
                                        const components::RenderingInstanceComponent& instance,
                                        const components::ResolvedMask& mask, bool drawsContent) {
  const bool subtreeAhead =
      registry.get<components::RenderingInstanceComponent>(mask.subtreeInfo->firstRenderedEntity)
          .drawOrder > instance.drawOrder;
  const bool isTooDeep = drawsContent && isAtOffscreenReferenceLimit();
  // INVARIANT: A mask whose content is not drawn must hide the element, and so must a mask around
  // it.
  recordRefusedContent(isTooDeep);
  if (drawsContent && !isTooDeep) {
    const OffscreenReferenceScope openReference(openOffscreenReferences_);
    const int savedSuppressedUntil = std::exchange(maskSuppressedUntilDrawOrder_, -1);
    const bool savedCurrentSuppressed = std::exchange(currentEntityMaskSuppressed_, false);
    RendererDriverTextFrameCache::ScopedRegistryOccurrence textOccurrence(*textFrameCache_,
                                                                          registry);
    if (subtreeAhead) {
      traverseRange(view, registry, mask.subtreeInfo->firstRenderedEntity,
                    mask.subtreeInfo->lastRenderedEntity);
    } else {
      // INVARIANT: Shared mask content is behind the cursor of the caller, which only moves
      // forward.
      RenderingInstanceView& replayView = view.fullSnapshot(registry, maskContentWorkCounter());
      const RenderingInstanceView::SavedState savedPosition = replayView.save();
      if (replayView.seek(mask.subtreeInfo->firstRenderedEntity)) {
        traverseRange(replayView, registry, mask.subtreeInfo->firstRenderedEntity,
                      mask.subtreeInfo->lastRenderedEntity);
      } else {
        // INVARIANT: A mask without its content must hide the element. Inside another mask, content
        // that is only left out could reveal something.
        recordRefusedMaskWork();
      }
      replayView.restore(savedPosition);
    }
    maskSuppressedUntilDrawOrder_ = savedSuppressedUntil;
    currentEntityMaskSuppressed_ = savedCurrentSuppressed;
  } else if (subtreeAhead) {
    skipDrawnContent(view, registry, *mask.subtreeInfo);
  }
}

namespace {

/// Resolves the positioning area of a mask layer from `mask-origin`.
Box2d ResolveMaskOriginBox(MaskGeometryBox box, const Box2d& fillBox, const Box2d& strokeBox,
                           const Box2d& viewBox) {
  // SPEC: CSS Masking 1, section 7.6: for an SVG element without a CSS layout box, `content-box`,
  // `padding-box` and `border-box` are the fill box and `margin-box` is the stroke box.
  switch (box) {
    case MaskGeometryBox::FillBox:
    case MaskGeometryBox::PaddingBox:
    case MaskGeometryBox::ContentBox:
    case MaskGeometryBox::BorderBox: return fillBox;
    case MaskGeometryBox::StrokeBox:
    case MaskGeometryBox::MarginBox:
    case MaskGeometryBox::NoClip: return strokeBox.isEmpty() ? fillBox : strokeBox;
    case MaskGeometryBox::ViewBox: return viewBox;
  }
  return fillBox;
}

/// Resolves the painting area of a mask layer from `mask-clip`.
Box2d ResolveMaskClipBox(MaskGeometryBox box, const Box2d& fillBox, const Box2d& strokeBox,
                         const Box2d& viewBox) {
  // SPEC: CSS Masking 1, section 7.5: unlike for `mask-origin`, `border-box` is the stroke box.
  return ResolveMaskOriginBox(box == MaskGeometryBox::BorderBox ? MaskGeometryBox::StrokeBox : box,
                              fillBox, strokeBox, viewBox);
}

void ExpandOptionalBox(std::optional<Box2d>& target, const Box2d& box) {
  if (box.isEmpty()) {
    return;
  }
  if (target) {
    target->addBox(box);
  } else {
    target = box;
  }
}

bool IsFiniteNonEmptyBox(const Box2d& box) {
  return !box.isEmpty() && std::isfinite(box.topLeft.x) && std::isfinite(box.topLeft.y) &&
         std::isfinite(box.bottomRight.x) && std::isfinite(box.bottomRight.y);
}

std::optional<Box2d> ComputeLocalSurfaceBounds(const Box2d& surfaceBounds,
                                               const Transform2d& surfaceFromEntity) {
  if (!IsFiniteNonEmptyBox(surfaceBounds)) {
    return std::nullopt;
  }
  const double det = surfaceFromEntity.determinant();
  if (!std::isfinite(det) || std::abs(det) <= 1e-12) {
    return std::nullopt;
  }
  const Transform2d entityFromSurface = surfaceFromEntity.inverse();
  const Box2d localBounds = entityFromSurface.transformBox(surfaceBounds);
  return IsFiniteNonEmptyBox(localBounds) ? std::optional<Box2d>(localBounds) : std::nullopt;
}

bool IsCancelRequested(const std::function<bool()>* shouldCancel) {
  return shouldCancel != nullptr && *shouldCancel && (*shouldCancel)();
}

css::RGBA MaskElementCurrentColor(Registry& registry,
                                  const components::RenderingInstanceComponent& instance) {
  const auto* style = instance.styleHandle(registry).try_get<components::ComputedStyleComponent>();
  return (style && style->properties()) ? ResolvedCurrentColor(*style->properties())
                                        : css::RGBA::RGB(0, 0, 0);
}

MaskType ApplyMaskModeOverride(MaskType baseType, MaskMode mode) {
  if (mode == MaskMode::Alpha) {
    return MaskType::Alpha;
  }
  if (mode == MaskMode::Luminance) {
    return MaskType::Luminance;
  }
  return baseType;
}

/// The box that a layer may paint where nothing clips it, in user space.
Box2d MaskCoverBox(const Box2d& viewBox, const Box2d& strokeBox,
                   const std::optional<Box2d>& localSurfaceBounds) {
  std::optional<Box2d> coverBox;
  ExpandOptionalBox(coverBox, viewBox);
  ExpandOptionalBox(coverBox, strokeBox);
  if (localSurfaceBounds.has_value()) {
    ExpandOptionalBox(coverBox, *localSurfaceBounds);
  }
  return coverBox.value_or(Box2d());
}

/// Whether \p layer leaves the accumulated coverage unchanged when \p op combines them.
bool IsIdentityNoneMaskLayer(const components::ResolvedMaskLayer& layer, MaskComposite op) {
  return layer.isNone && (op == MaskComposite::Add || op == MaskComposite::Exclude);
}

/// Whether \p layer is a gradient that the fill box or the stroke box of the element places or
/// cuts. Without a clip it covers the stroke box too.
bool IsPlacedByObjectBox(const components::ResolvedMaskLayer& layer) {
  return layer.isCssImage() &&
         (layer.origin != MaskGeometryBox::ViewBox || layer.clip != MaskGeometryBox::ViewBox);
}

}  // namespace

struct RendererDriver::MaskLayerContext {
  Box2d fillBox;                  ///< Object bounding box of the masked element.
  Box2d strokeBox;                ///< Stroke bounding box of the masked element.
  Box2d viewBox;                  ///< The `view-box` reference box of the masked element.
  Box2d coverBox;                 ///< Covers all that can be drawn into the current target.
  Transform2d surfaceFromEntity;  ///< Placement of the masked element.
};

struct RendererDriver::MaskElementPlacement {
  Box2d objectBounds;                     ///< Object bounding box of the masked element.
  std::optional<Box2d> region;            ///< Mask region in user space.
  MaskType type = MaskType::Luminance;    ///< Source of the coverage.
  ColorInterpolation colorInterpolation;  ///< Color space of luminance.
  MaskContentUnits contentUnits;          ///< Units of the mask content.
  /// Whether a used box lacks refused content, or the mask an animation.
  bool placeIsLost = false;

  /// Whether the content can cover anything. A stroked line has an object bounding box without an
  /// area, which only matters to a region or content that is measured in units of that box.
  [[nodiscard]] bool drawsContent() const {
    return !placeIsLost && !(region && region->isEmpty()) &&
           !(contentUnits == MaskContentUnits::ObjectBoundingBox && objectBounds.isEmpty());
  }
};

std::optional<RendererDriver::MaskElementPlacement> RendererDriver::resolveMaskElement(
    Registry& registry, const components::RenderingInstanceComponent& instance,
    EntityHandle maskHandle, MaskMode mode) {
  const auto maskComponent =
      components::PresentedMaskComponent(*maskHandle.registry(), maskHandle.entity());
  if (!maskComponent) {
    return std::nullopt;
  }
  const bool needsObjectBounds =
      maskComponent->maskUnits == MaskUnits::ObjectBoundingBox ||
      maskComponent->maskContentUnits == MaskContentUnits::ObjectBoundingBox;
  const Box2d objectBounds = maskObjectBounds(registry, instance, *maskComponent);
  const auto [maskType, colorInterpolation] = MaskPaintOptions(maskHandle);
  return MaskElementPlacement{
      .objectBounds = objectBounds,
      .region = MaskRegionBounds(maskHandle, *maskComponent, objectBounds),
      .type = ApplyMaskModeOverride(maskType, mode),
      .colorInterpolation = colorInterpolation,
      .contentUnits = maskComponent->maskContentUnits,
      // INVARIANT: Ask after the box is measured, because that finds what other files lack.
      // The lost animation can be what gives the mask an area.
      .placeIsLost = (needsObjectBounds && boxLacksContent(registry, instance)) ||
                     components::HasLostAnimation(*maskHandle.registry(), maskHandle.entity()),
  };
}

Transform2d RendererDriver::pushMaskElement(const MaskElementPlacement& placement,
                                            const Transform2d& surfaceFromEntity) {
  PushMaskWithColorSpace(renderer_, placement.region, placement.type, placement.colorInterpolation);
  if (placement.contentUnits != MaskContentUnits::ObjectBoundingBox) {
    return std::exchange(surfaceFromCanvasTransform_, surfaceFromEntity);
  }
  const Transform2d entityFromMaskContent = Transform2d::Scale(placement.objectBounds.size()) *
                                            Transform2d::Translate(placement.objectBounds.topLeft);
  return std::exchange(surfaceFromCanvasTransform_, entityFromMaskContent * surfaceFromEntity);
}

int RendererDriver::renderSingleMaskElement(RenderingInstanceView& view, Registry& registry,
                                            const components::RenderingInstanceComponent& instance,
                                            const components::ResolvedMask& mask) {
  const auto layers = mask.layers();
  const EntityHandle maskHandle =
      layers.empty() ? mask.reference.handle : layers[0].reference.handle;
  const auto placement = resolveMaskElement(
      registry, instance, maskHandle, layers.empty() ? MaskMode::MatchSource : layers[0].mode);
  if (!placement) {
    return 0;
  }

  if (verbose_) {
    LogVerboseMaskStep(1, placement->region, surfaceFromCanvasTransform_,
                       instance.worldFromEntityTransform, placement->contentUnits);
  }
  const Transform2d surfaceFromEntity =
      instance.worldFromEntityTransform * surfaceFromCanvasTransform_;
  const std::uint64_t savedRefusals =
      std::exchange(maskRefusalsBefore_, cssMaskWorkBudget_->refusals);
  const Transform2d savedSurfaceFromCanvas = pushMaskElement(*placement, surfaceFromEntity);
  recordRefusedContent(placement->placeIsLost);
  if (mask.subtreeInfo.has_value()) {
    renderMaskContents(view, registry, instance, mask, placement->drawsContent());
  }

  surfaceFromCanvasTransform_ = savedSurfaceFromCanvas;
  if (lostMaskCoverage()) {
    clearMaskCoverage();
  }
  maskRefusalsBefore_ = savedRefusals;
  renderer_.transitionMaskToContent();
  renderer_.setTransform(surfaceFromEntity);
  return 1;
}

bool RendererDriver::isMaskedInstanceSuppressed(
    const components::RenderingInstanceComponent& instance) const {
  return instance.drawOrder <= maskSuppressedUntilDrawOrder_;
}

void RendererDriver::suppressMaskedInstance(
    Registry& registry, const components::RenderingInstanceComponent& instance) {
  maskSuppressedUntilDrawOrder_ =
      std::max(maskSuppressedUntilDrawOrder_, ContentLastDrawOrder(registry, instance));
}

bool RendererDriver::replayMaskSubtree(RenderingInstanceView& replayView, Registry& registry,
                                       const components::SubtreeInfo& subtree) {
  if (isAtOffscreenReferenceLimit()) {
    return false;
  }
  const OffscreenReferenceScope openReference(openOffscreenReferences_);
  ++maskReplayDepth_;
  const int savedLossScopes = std::exchange(openLossScopes_, 0);
  const int savedSuppressedUntil = std::exchange(maskSuppressedUntilDrawOrder_, -1);
  const bool savedCurrentSuppressed = std::exchange(currentEntityMaskSuppressed_, false);
  bool found = false;
  {
    RendererDriverTextFrameCache::ScopedRegistryOccurrence textOccurrence(*textFrameCache_,
                                                                          registry);
    const RenderingInstanceView::SavedState savedPosition = replayView.save();
    found = replayView.seek(subtree.firstRenderedEntity);
    if (found) {
      traverseRange(replayView, registry, subtree.firstRenderedEntity, subtree.lastRenderedEntity);
    }
    replayView.restore(savedPosition);
  }
  currentEntityMaskSuppressed_ = savedCurrentSuppressed;
  maskSuppressedUntilDrawOrder_ = savedSuppressedUntil;
  openLossScopes_ = savedLossScopes;
  --maskReplayDepth_;
  return found;
}

bool RendererDriver::drawMaskElementLayer(RenderingInstanceView& replayView, Registry& registry,
                                          const components::RenderingInstanceComponent& instance,
                                          const components::ResolvedMaskLayer& layer,
                                          const MaskLayerContext& context) {
  const auto placement = resolveMaskElement(registry, instance, layer.reference.handle, layer.mode);
  if (!placement) {
    return true;
  }

  renderer_.setTransform(context.surfaceFromEntity);
  const Transform2d savedSurfaceFromCanvas = pushMaskElement(*placement, context.surfaceFromEntity);
  recordRefusedContent(placement->placeIsLost);
  bool replayed = true;
  if (layer.subtreeInfo.has_value() && placement->drawsContent()) {
    replayed = replayMaskSubtree(replayView, registry, *layer.subtreeInfo);
  }
  surfaceFromCanvasTransform_ = savedSurfaceFromCanvas;

  replayed = replayed && !IsCancelRequested(activeCancelPoll_) && !lostMaskCoverage();
  renderer_.transitionMaskToContent();
  if (replayed) {
    PaintParams whitePaint;
    whitePaint.fill = PaintServer::Solid(css::Color(css::RGBA(255, 255, 255, 255)));
    renderer_.setTransform(context.surfaceFromEntity);
    renderer_.setPaint(whitePaint);
    renderer_.drawRect(context.coverBox, StrokeParams{});
  }
  renderer_.popMask();
  return replayed;
}

bool RendererDriver::drawCssImageLayer(Registry& registry,
                                       const components::RenderingInstanceComponent& instance,
                                       const components::ResolvedMaskLayer& layer,
                                       const MaskLayerContext& context) {
  const bool filtered = pushedFilterLayers_ > 0 || insideEnclosingFilterLayer_;
  const Box2d surfaceBounds = fullSurfaceBounds();
  const Vector2d rasterSize = surfaceBounds.size() * rasterFromSurfaceScale_;
  const CssMaskLayerPlacement placement{
      .originBox =
          ResolveMaskOriginBox(layer.origin, context.fillBox, context.strokeBox, context.viewBox),
      .paintBox =
          layer.clip == MaskGeometryBox::NoClip
              ? context.coverBox
              : ResolveMaskClipBox(layer.clip, context.fillBox, context.strokeBox, context.viewBox),
      .surfaceFromEntity = context.surfaceFromEntity,
      .rasterFromSurfaceScale = rasterFromSurfaceScale_,
      .visibleSurfaceBounds = filtered ? std::nullopt : std::optional(surfaceBounds),
      .maxWindowRasterSize =
          filtered ? FilteredPatternRasterLimit(rasterSize) : kMaxPatternTileRasterDimension,
      .fontMetrics = components::LayoutSystem::resolveFontMetrics(
          registry, instance.styleHandle(registry).entity(), context.viewBox),
      .currentColor = MaskElementCurrentColor(registry, instance),
  };
  return DrawCssMaskLayer(renderer_, cssMaskGradients_, layer, placement);
}

void RendererDriver::skipAheadMaskSubtrees(RenderingInstanceView& view, Registry& registry,
                                           const components::RenderingInstanceComponent& instance,
                                           const components::ResolvedMask& mask) {
  std::vector<components::SubtreeInfo> aheadSubtrees;
  const auto drawOrder = [&](const components::SubtreeInfo& subtree) {
    return registry.get<components::RenderingInstanceComponent>(subtree.firstRenderedEntity)
        .drawOrder;
  };
  for (const auto& layer : mask.layers()) {
    if (layer.subtreeInfo.has_value() && drawOrder(*layer.subtreeInfo) > instance.drawOrder) {
      aheadSubtrees.push_back(*layer.subtreeInfo);
    }
  }
  std::sort(aheadSubtrees.begin(), aheadSubtrees.end(),
            [&](const components::SubtreeInfo& a, const components::SubtreeInfo& b) {
              return drawOrder(a) < drawOrder(b);
            });
  for (const auto& subtree : aheadSubtrees) {
    if (!view.done() && view.currentEntity() == subtree.firstRenderedEntity) {
      skipDrawnContent(view, registry, subtree);
    }
  }
}

namespace {

std::uint64_t MaskSubtreeInstanceCount(const Registry& registry,
                                       const components::SubtreeInfo& subtree) {
  const auto& first =
      registry.get<components::RenderingInstanceComponent>(subtree.firstRenderedEntity);
  const auto& last =
      registry.get<components::RenderingInstanceComponent>(subtree.lastRenderedEntity);
  return last.drawOrder >= first.drawOrder
             ? static_cast<std::uint64_t>(last.drawOrder - first.drawOrder) + 1u
             : 1u;
}

std::uint64_t TextInstanceReplayWorkUnits(const Registry& registry, Entity textRootEntity) {
  std::uint64_t units = 0;
  if (const auto* text = registry.try_get<components::ComputedTextComponent>(textRootEntity)) {
    units += static_cast<std::uint64_t>(text->spans.size());
    for (const auto& span : text->spans) {
      if (span.end > span.start) {
        units += static_cast<std::uint64_t>(span.end - span.start);
      }
    }
  }
  if (const auto* geom =
          registry.try_get<components::ComputedTextGeometryComponent>(textRootEntity)) {
    std::uint64_t glyphCount = 0;
    for (const TextRun& run : geom->runs) {
      glyphCount += static_cast<std::uint64_t>(run.glyphs.size());
    }
    units = std::max(units, glyphCount);
  }
  return units;
}

/// Returns the replay work of the filters of one instance.
using FilterReplayWork = std::function<std::uint64_t(Entity)>;

/// Replay work of the text and filters in \p subtree, besides one unit for each instance.
std::uint64_t MaskSubtreeExtraWorkUnits(RenderingInstanceView& replayView, Registry& registry,
                                        const FilterReplayWork& filterReplayWork,
                                        const components::SubtreeInfo& subtree) {
  const RenderingInstanceView::SavedState savedPosition = replayView.save();
  std::uint64_t extraUnits = 0;
  bool inSubtree = replayView.seek(subtree.firstRenderedEntity);
  while (inSubtree && !replayView.done()) {
    const Entity current = replayView.currentEntity();
    if (const Entity textRootEntity = InstanceTextRootEntity(registry, replayView.get());
        textRootEntity != entt::null) {
      extraUnits += TextInstanceReplayWorkUnits(registry, textRootEntity);
    }
    extraUnits += filterReplayWork(current);
    inSubtree = current != subtree.lastRenderedEntity;
    replayView.advance();
  }
  replayView.restore(savedPosition);
  return extraUnits;
}

/// Charges the gradients of \p layers to the frame, before any of them opens a surface.
bool ReserveMaskGradientStops(std::span<const components::ResolvedMaskLayer> layers,
                              RendererCssMaskWorkBudget& workBudget) {
  std::uint64_t stopCount = 0;
  for (const components::ResolvedMaskLayer& layer : layers) {
    stopCount += layer.isCssImage() ? CssMaskLayerStopCost(layer) : 0;
  }
  return stopCount == 0 || workBudget.reserveGradientStops(stopCount);
}

/// Charges the replay of the `<mask>` content of \p layer to the frame.
bool ReserveMaskReplayWork(RenderingInstanceView& replayView, Registry& registry,
                           const FilterReplayWork& filterReplayWork,
                           const components::ResolvedMaskLayer& layer,
                           RendererCssMaskWorkBudget& workBudget) {
  if (!layer.subtreeInfo.has_value()) {
    return workBudget.reserveMaskReplay(1);
  }
  return workBudget.reserveMaskReplay(MaskSubtreeInstanceCount(registry, *layer.subtreeInfo)) &&
         workBudget.reserveMaskReplay(
             MaskSubtreeExtraWorkUnits(replayView, registry, filterReplayWork, *layer.subtreeInfo));
}

}  // namespace

bool RendererDriver::drawMaskLayer(RenderingInstanceView& replayView, Registry& registry,
                                   const components::RenderingInstanceComponent& instance,
                                   const components::ResolvedMaskLayer& layer, MaskComposite op,
                                   const MaskLayerContext& context) {
  if (layer.isCssImage() && op == MaskComposite::Add) {
    // SPEC: CSS Masking 1, section 7.8: `add` is Porter-Duff source over, which is how the gradient
    // draws, so it needs no separate surface.
    return drawCssImageLayer(registry, instance, layer, context);
  }
  const auto filterReplayWork = [this](Entity entity) { return preparedFilterReplayWork(entity); };
  if (layer.isMaskElement() &&
      !ReserveMaskReplayWork(replayView, registry, filterReplayWork, layer, *cssMaskWorkBudget_)) {
    return false;
  }
  if (!cssMaskWorkBudget_->reserveMaskCompositePass()) {
    return false;
  }

  bool drawn = true;
  renderer_.pushMaskCompositeLayer(op);
  if (layer.isCssImage()) {
    drawn = drawCssImageLayer(registry, instance, layer, context);
  } else if (layer.isMaskElement()) {
    drawn = drawMaskElementLayer(replayView, registry, instance, layer, context);
  }
  renderer_.popMaskCompositeLayer();
  return drawn;
}

std::optional<RendererDriver::MaskLayerContext> RendererDriver::resolveMaskLayerContext(
    Registry& registry, const components::RenderingInstanceComponent& instance,
    std::span<const components::ResolvedMaskLayer> layers) {
  const EntityHandle styleHandle = instance.styleHandle(registry);
  MaskLayerContext context;
  if (std::any_of(layers.begin(), layers.end(),
                  [](const components::ResolvedMaskLayer& layer) { return layer.isCssImage(); })) {
    const bool usesObjectBox = std::ranges::any_of(layers, IsPlacedByObjectBox);
    // INVARIANT: Measure the stroke first. That also measures the fill of the external content, for
    // the object bounding box.
    const ObjectStrokeBounds& stroke = objectStrokeBounds(registry, styleHandle.entity());
    if (usesObjectBox && stroke.isIncomplete) {
      return std::nullopt;
    }
    const std::optional<Box2d> fill = objectBoundingBox(registry, styleHandle.entity());
    // INVARIANT: Ask after the boxes are measured, because that finds what other files lack.
    if (usesObjectBox && boxLacksContent(registry, instance)) {
      return std::nullopt;
    }
    context.fillBox = fill.value_or(Box2d());
    context.strokeBox = stroke.bounds.value_or(context.fillBox);
    if (fill) {
      // INVARIANT: The stroke box contains the fill box, also if the stroke of a part has no box
      // because its outline is over a limit.
      context.strokeBox = Box2d::Union(context.strokeBox, *fill);
    }
  } else {
    context.fillBox = RenderingObjectBoundingBox(registry, styleHandle).value_or(Box2d());
    context.strokeBox =
        components::ShapeSystem().getStrokeBounds(styleHandle).value_or(context.fillBox);
  }
  context.viewBox = components::LayoutSystem().getViewBoxReferenceBox(styleHandle);
  context.surfaceFromEntity = instance.worldFromEntityTransform * surfaceFromCanvasTransform_;
  context.coverBox =
      MaskCoverBox(context.viewBox, context.strokeBox,
                   ComputeLocalSurfaceBounds(targetSurfaceBounds(), context.surfaceFromEntity));
  return context;
}

int RendererDriver::renderMaskLayers(RenderingInstanceView& view, Registry& registry,
                                     const components::RenderingInstanceComponent& instance,
                                     const components::ResolvedMask& mask) {
  const auto layers = mask.layers();
  const bool paintsNothing =
      std::all_of(layers.begin(), layers.end(),
                  [](const components::ResolvedMaskLayer& layer) { return layer.isNone; });
  // INVARIANT: Once the frame has used up its mask work, later elements with mask layers are hidden
  // without a surface or a pass. An attempt for each of them would be work without a limit.
  std::optional<MaskLayerContext> context;
  if (!paintsNothing && !mask.isRejected() && !cssMaskWorkBudget_->anyRejected() &&
      ReserveMaskGradientStops(layers, *cssMaskWorkBudget_)) {
    context = resolveMaskLayerContext(registry, instance, layers);
  }
  if (!context) {
    if (!paintsNothing || mask.isRejected()) {
      recordRefusedMaskWork();
    }
    skipAheadMaskSubtrees(view, registry, instance, mask);
    suppressMaskedInstance(registry, instance);
    return 0;
  }

  // INVARIANT: Layers replay from a view of every instance. Mask content that an earlier element
  // shares is not in the view of a range, and the layer would lose its coverage.
  const bool hasMaskElement =
      std::any_of(layers.begin(), layers.end(),
                  [](const components::ResolvedMaskLayer& layer) { return layer.isMaskElement(); });
  RenderingInstanceView& replayView =
      hasMaskElement ? view.fullSnapshot(registry, maskContentWorkCounter()) : view;

  const std::uint64_t savedRefusals =
      std::exchange(maskRefusalsBefore_, cssMaskWorkBudget_->refusals);
  PushMaskWithColorSpace(renderer_, std::nullopt, MaskType::Alpha, ColorInterpolation::SRGB);
  drawMaskLayers(replayView, registry, instance, layers, *context);
  maskRefusalsBefore_ = savedRefusals;
  renderer_.transitionMaskToContent();
  skipAheadMaskSubtrees(view, registry, instance, mask);
  renderer_.setTransform(context->surfaceFromEntity);
  return 1;
}

void RendererDriver::drawMaskLayers(RenderingInstanceView& replayView, Registry& registry,
                                    const components::RenderingInstanceComponent& instance,
                                    std::span<const components::ResolvedMaskLayer> layers,
                                    const MaskLayerContext& context) {
  bool triedAnyLayer = false;
  // SPEC: CSS Masking 1, section 7.8: layers combine from the last to the first, and the operator
  // of the last layer has nothing below it to combine with.
  for (std::size_t idx = layers.size(); idx-- > 0;) {
    const auto& layer = layers[idx];
    const MaskComposite op = idx + 1 == layers.size() ? MaskComposite::Add : layer.composite;
    if (IsIdentityNoneMaskLayer(layer, op)) {
      continue;
    }
    const bool cancelled = IsCancelRequested(activeCancelPoll_);
    const bool drawn =
        !cancelled && drawMaskLayer(replayView, registry, instance, layer, op, context);
    triedAnyLayer = triedAnyLayer || !cancelled;
    if (!drawn || lostMaskCoverage()) {
      if (!cancelled) {
        recordRefusedMaskWork();
      }
      // INVARIANT: An incomplete stack leaves no coverage, or it reveals content that a missing
      // layer would hide. A layer that failed can have drawn a part of itself. Intersecting with an
      // empty layer clears what is there.
      if (triedAnyLayer) {
        clearMaskCoverage();
      }
      return;
    }
  }
}

int RendererDriver::renderMask(RenderingInstanceView& view, Registry& registry,
                               const components::RenderingInstanceComponent& instance,
                               const components::ResolvedMask& mask) {
  if (isMaskedInstanceSuppressed(instance)) {
    skipAheadMaskSubtrees(view, registry, instance, mask);
    return 0;
  }
  const auto layers = mask.layers();
  const bool isSingleMaskElement = (layers.empty() && mask.reference.valid()) ||
                                   (layers.size() == 1 && layers[0].isMaskElement());
  if (isSingleMaskElement) {
    return renderSingleMaskElement(view, registry, instance, mask);
  }
  return layers.empty() ? 0 : renderMaskLayers(view, registry, instance, mask);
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
  const OffscreenReferenceScope openReference(openOffscreenReferences_);
  // INVARIANT: A filter around the pattern sees only the finished tile, so it cannot move content
  // from outside the tile into view.
  const std::size_t savedPushedFilterLayers = std::exchange(pushedFilterLayers_, 0);

  // INVARIANT: A tile has its own coordinate system. The raster window of a fragment or the damage
  // rectangle of the frame must not cull its content.
  const Transform2d savedSurfaceFromCanvas =
      std::exchange(surfaceFromCanvasTransform_, surface.surfaceFromCanvas);
  const Vector2d savedRasterFromSurfaceScale =
      std::exchange(rasterFromSurfaceScale_, surface.rasterFromSurfaceScale);
  const std::optional<Vector2i> savedDrawSurfaceSize =
      std::exchange(drawSurfaceSize_, std::nullopt);
  const int savedSuppressedUntil = std::exchange(maskSuppressedUntilDrawOrder_, -1);
  const bool savedCurrentSuppressed = std::exchange(currentEntityMaskSuppressed_, false);
  const std::optional<Box2d> savedCullingBounds =
      std::exchange(cullingBounds_, surface.visibleBounds);
  const std::optional<Box2d> savedFullSurfaceBounds =
      std::exchange(fullSurfaceBounds_, surface.visibleBounds);
  std::vector<Box2d> savedFilterCaptureBounds = std::exchange(filterCaptureBounds_, {});

  RendererDriverTextFrameCache::ScopedRegistryOccurrence textOccurrence(*textFrameCache_, registry);
  if (subtreeAhead) {
    traverseRange(view, registry, subtree.firstRenderedEntity, subtree.lastRenderedEntity);
  } else {
    // INVARIANT: The cursor has already passed a shared subtree, so rewind to find it and then
    // restore the position of the caller.
    const RenderingInstanceView::SavedState savedPosition = view.save();
    view.restore(RenderingInstanceView::SavedState{0});
    traverseRange(view, registry, subtree.firstRenderedEntity, subtree.lastRenderedEntity);
    view.restore(savedPosition);
  }

  pushedFilterLayers_ = savedPushedFilterLayers;
  surfaceFromCanvasTransform_ = savedSurfaceFromCanvas;
  rasterFromSurfaceScale_ = savedRasterFromSurfaceScale;
  maskSuppressedUntilDrawOrder_ = savedSuppressedUntil;
  currentEntityMaskSuppressed_ = savedCurrentSuppressed;
  drawSurfaceSize_ = savedDrawSurfaceSize;
  cullingBounds_ = savedCullingBounds;
  fullSurfaceBounds_ = savedFullSurfaceBounds;
  filterCaptureBounds_ = std::move(savedFilterCaptureBounds);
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

bool RendererDriver::admitPatternTile(const components::ComputedPatternComponent& pattern) {
  const bool isEmpty = pattern.tileRect.width() <= 0.0 || pattern.tileRect.height() <= 0.0;
  if (isEmpty && pattern.isTileSizeLost) {
    recordLostContent();
  }
  return !isEmpty;
}

void RendererDriver::recordRefusedContent(bool refused) {
  if (refused) {
    recordLostContent();
  }
}

void RendererDriver::recordRefusedPattern(Registry& registry,
                                          const components::RenderingInstanceComponent& instance,
                                          const components::PaintResolvedReference& ref) {
  // INVARIANT: The referenced document of an external use draws the paint, not the use itself.
  if (!ref.contentRefused ||
      instance.dataHandle(registry).all_of<components::ExternalUseComponent>()) {
    return;
  }
  const auto* pattern = ref.reference.handle.try_get<components::ComputedPatternComponent>();
  recordRefusedContent(pattern != nullptr && admitPatternTile(*pattern));
}

void RendererDriver::recordRefusedHiddenUse(Registry& registry,
                                            const components::RenderingInstanceComponent& instance,
                                            bool filterHidesElement, bool cullDraw) {
  if (instance.visible || filterHidesElement || cullDraw) {
    return;
  }
  const EntityHandle data = instance.dataHandle(registry);
  const auto* trees =
      instance.styleHandle(registry).try_get<components::ComputedShadowTreeComponent>();
  // INVARIANT: A target that lost its id is not known, so it can be visible.
  recordRefusedContent(data.all_of<components::RefusedUseContentComponent>() ||
                       (trees && trees->isRefused(components::ShadowBranchType::Main) &&
                        components::ShadowTreeSystem::refusedUseHasVisibleTarget(registry, data)));
}

void RendererDriver::recordLostContent() {
  renderer_.recordLostContent();
  if (cssMaskWorkBudget_ != renderer_.cssMaskWorkBudget()) {
    cssMaskWorkBudget_->recordRefusal();
  }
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
    recordLostContent();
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

bool RendererDriver::canDrawPatternTile(Registry& registry,
                                        const components::RenderingInstanceComponent& instance,
                                        EntityHandle pattern,
                                        const components::ComputedPatternComponent& computed) {
  // INVARIANT: A pending host pattern would override the fallback paint of the referenced document.
  if (instance.dataHandle(registry).all_of<components::ExternalUseComponent>()) {
    return false;
  }

  if (!admitPatternTile(computed)) {
    return false;
  }

  // INVARIANT: A pattern that is already being drawn closes a cycle. Stop here, or it recurses
  // without end.
  if (isActivePatternTile(registry, pattern.entity())) {
    return false;
  }

  // INVARIANT: Limit this here too. Content that was instantiated for an element outside all masks,
  // markers and patterns can also be drawn deep inside of them.
  if (isAtOffscreenReferenceLimit()) {
    recordLostContent();
    return false;
  }
  return true;
}

void RendererDriver::renderPattern(RenderingInstanceView& view, Registry& registry,
                                   const components::RenderingInstanceComponent& instance,
                                   const components::PaintResolvedReference& refIn, bool forStroke,
                                   std::optional<std::uint64_t> spanSlot) {
  if (!refIn.subtreeInfo) {
    recordRefusedPattern(registry, instance, refIn);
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

  const Transform2d surfaceFromEntity =
      instance.worldFromEntityTransform * surfaceFromCanvasTransform_;
  const components::ResolvedPaintServer resolvedPaint =
      resolvePaintContextRemap(components::ResolvedPaintServer(refIn), surfaceFromEntity);
  const components::PaintResolvedReference& ref =
      std::get<components::PaintResolvedReference>(resolvedPaint);

  // INVARIANT: A context paint shares the pattern subtree of the context element, which the view
  // has already passed. Skip only a subtree that is still ahead, or the content after it is lost.
  const bool subtreeAhead =
      registry.get<components::RenderingInstanceComponent>(ref.subtreeInfo->firstRenderedEntity)
          .drawOrder > instance.drawOrder;
  const auto skipSubtree = [&]() {
    if (subtreeAhead) {
      skipDrawnContent(view, registry, *ref.subtreeInfo);
    }
  };

  if (!canDrawPatternTile(registry, instance, target, *computedPattern)) {
    skipSubtree();
    return;
  }

  bool lost = false;
  const std::optional<PatternPlacement> placement = ResolveDrawablePatternPlacement(
      registry, instance, ref, target, *computedPattern, surfaceFromEntity, lost);
  if (lost) {
    recordLostContent();
  }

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

namespace {

/// The reference in \p paint if it names a pattern, or null.
const components::PaintResolvedReference* PatternReference(
    const components::ResolvedPaintServer& paint UTILS_LIFETIME_BOUND) {
  const auto* ref = std::get_if<components::PaintResolvedReference>(&paint);
  return ref != nullptr && ref->reference.handle &&
                 ref->reference.handle.all_of<components::ComputedPatternComponent>()
             ? ref
             : nullptr;
}

/// Calls \p show for each paint that the glyphs and decorations of span \p index of \p text show,
/// with whether it is a stroke, and with its span pattern slot. The element has the paint \p paint.
template <typename Show>
void ForEachPaintShownBySpan(const PaintParams& paint,
                             const components::ComputedTextComponent& text, std::size_t index,
                             const Show& show) {
  const components::ComputedTextComponent::TextSpan& span = text.spans[index];
  const auto showIfVisible = [&](const components::ResolvedPaintServer& server, bool forStroke,
                                 const std::optional<std::uint64_t>& slot, bool canLeaveMark) {
    if (canLeaveMark) {
      show(server, forStroke, slot);
    }
  };
  showIfVisible(span.ownsFill() ? span.resolvedFill : paint.fill, /*forStroke=*/false,
                span.fillPatternSlot, TextRunFillCanLeaveMark(paint, text, index));
  showIfVisible(span.resolvedStroke, /*forStroke=*/true, span.strokePatternSlot,
                span.strokeWidth > 0.0 && TextRunStrokeCanLeaveMark(paint, text, index));
  if (span.decorations == nullptr) {
    return;
  }
  for (const components::TextDecorationOrigin& decoration : span.decorations->origins()) {
    showIfVisible(
        decoration.fill, /*forStroke=*/false, decoration.fillPatternSlot,
        CanLeaveMark(decoration.fill, paint.currentColor, decoration.fillOpacity * span.opacity));
    showIfVisible(
        decoration.stroke, /*forStroke=*/true, decoration.strokePatternSlot,
        decoration.strokeWidth > 0.0 && CanLeaveMark(decoration.stroke, paint.currentColor,
                                                     decoration.strokeOpacity * span.opacity));
  }
}

/// Calls \p show for each pattern that the glyphs and decorations of span \p index of \p text show,
/// with whether it is a stroke, with its span pattern slot, and with whether it is the pattern of
/// the element, which has the paint \p paint and needs no slot.
template <typename Show>
void ForEachPatternShownBySpan(const PaintParams& paint,
                               const components::ComputedTextComponent& text, std::size_t index,
                               const Show& show) {
  ForEachPaintShownBySpan(
      paint, text, index,
      [&](const components::ResolvedPaintServer& server, bool forStroke,
          const std::optional<std::uint64_t>& slot) {
        if (const auto* pattern = PatternReference(server)) {
          const auto* own = PatternReference(forStroke ? paint.stroke : paint.fill);
          show(forStroke, slot,
               own != nullptr && own->reference.handle == pattern->reference.handle);
        }
      });
}

/// Whether a draw of a text with \p params draws something of its span \p span.
bool DrawsSpan(const components::ComputedTextComponent::TextSpan& span, const TextParams& params) {
  return span.end > span.start && !span.hidden && span.visibility == Visibility::Visible &&
         span.effectOwner == params.spanEffectOwner;
}

/// \ref ForEachPatternShownBySpan for each span of \p text that \p params draws something of.
template <typename Show>
void ForEachPatternShownByText(const PaintParams& paint,
                               const components::ComputedTextComponent& text,
                               const TextParams& params, const Show& show) {
  for (std::size_t i = 0; i < text.spans.size(); ++i) {
    if (DrawsSpan(text.spans[i], params)) {
      ForEachPatternShownBySpan(paint, text, i, show);
    }
  }
}

/// Whether \p instance or a span of its text names a pattern.
bool HasPattern(const components::RenderingInstanceComponent& instance) {
  return PatternReference(instance.resolvedFill) != nullptr ||
         PatternReference(instance.resolvedStroke) != nullptr ||
         !instance.spanPatternPaints.empty();
}

/// Whether something can show the pattern in the fill or stroke of \p instance, which draws no
/// text. A pattern that no one sees is not rendered, so a mask loses nothing if its tile cannot be
/// drawn. Besides shapes, only a `<use>` whose content has tiles of its own is known to show none:
/// the content of another `<use>` can show the tile of the `<use>`.
bool CanShowPattern(Registry& registry, const components::RenderingInstanceComponent& instance,
                    bool drawsElement, bool forStroke) {
  if (instance.contentStagesPaint) {
    return false;
  }
  const EntityHandle styleHandle = instance.styleHandle(registry);
  if (!components::ShapeSystem::geometryHandle(styleHandle)
           .any_of<components::ComputedPathComponent, components::RefusedComputedPathComponent>()) {
    return true;
  }
  // INVARIANT: The filter inputs `FillPaint` and `StrokePaint` show the paint of an element that is
  // not drawn or has no stroke width, too.
  const bool feedsFilter = instance.resolvedFilter.has_value();
  if (!drawsElement && !feedsFilter) {
    return false;
  }
  const PropertyRegistry& properties =
      *styleHandle.get<components::ComputedStyleComponent>().properties();
  if ((forStroke ? properties.strokeOpacity : properties.fillOpacity).get().value() <= 0.0) {
    return false;
  }
  return !forStroke || feedsFilter || ResolvedStrokeWidth(registry, instance, properties) > 0.0;
}

/// The reference of \p paint to a `<pattern>` with content to draw, or with content that a limit
/// refused, or null.
const components::PaintResolvedReference* DrawnPattern(
    const components::ResolvedPaintServer& paint UTILS_LIFETIME_BOUND) {
  const auto* ref = PatternReference(paint);
  return ref != nullptr && (ref->subtreeInfo || ref->contentRefused) ? ref : nullptr;
}

#ifdef DONNER_TEXT_ENABLED
/// Whether the glyphs of \p span would cast a shadow. A transparent fill or stroke casts one too,
/// but `none` does not.
bool SpanCastsShadow(const PaintParams& paint,
                     const components::ComputedTextComponent::TextSpan& span) {
  const bool hasShadow = SpanHasActiveShadow(span, span.effectOwner);
  const auto isNone = [](const components::ResolvedPaintServer& server) {
    return std::holds_alternative<PaintServer::None>(server);
  };
  return hasShadow && (!isNone(span.ownsFill() ? span.resolvedFill : paint.fill) ||
                       (span.strokeWidth > 0.0 && !isNone(span.resolvedStroke)));
}

/// Whether span \p index of \p text would leave a mark if it had its glyphs.
bool SpanGlyphsCanLeaveMark(const PaintParams& paint, const components::ComputedTextComponent& text,
                            std::size_t index) {
  const components::ComputedTextComponent::TextSpan& span = text.spans[index];
  const bool hasEmphasis = span.emphasis.has_value() && span.emphasis->color.a > 0;
  return hasEmphasis || span.decorations != nullptr || SpanCastsShadow(paint, span) ||
         TextRunFillCanLeaveMark(paint, text, index) ||
         TextRunStrokeCanLeaveMark(paint, text, index);
}

/// Whether span \p index of \p text shows a paint that is placed by an incomplete box. The box of
/// the text is incomplete if \p textLacksPath.
bool SpanShowsPaintOfIncompleteBox(const PaintParams& paint,
                                   const components::ComputedTextComponent& text, std::size_t index,
                                   bool textLacksPath) {
  bool result = false;
  ForEachPaintShownBySpan(paint, text, index,
                          [&](const components::ResolvedPaintServer& server, bool /*forStroke*/,
                              const std::optional<std::uint64_t>& /*slot*/) {
                            result = result || IsPaintPlacedByIncompleteBox(server, textLacksPath);
                          });
  return result;
}

/// Whether a draw of \p text with \p params lacks something of its span \p index, or shows it in
/// the wrong place, because of a limit. \p textLacksPath tells whether a span of the text lacks the
/// path that it is on.
bool LosesSpan(const PaintParams& paint, const components::ComputedTextComponent& text,
               const TextParams& params, std::size_t index, bool textLacksPath) {
  const components::ComputedTextComponent::TextSpan& span = text.spans[index];
  if (span.opacity <= 0.0 || !DrawsSpan(span, params)) {
    return false;
  }
  return span.lostDecorations || SpanShowsPaintOfIncompleteBox(paint, text, index, textLacksPath) ||
         (span.textPathRefused && SpanGlyphsCanLeaveMark(paint, text, index));
}
#endif

}  // namespace

std::optional<RendererDriver::ShownTextPatterns> RendererDriver::shownTextPatterns(
    Registry& registry, const components::RenderingInstanceComponent& instance, bool drawsElement,
    const std::function<bool()>& shouldCancel) {
  const Entity textRoot = InstanceTextRootEntity(registry, instance);
  if (textRoot == entt::null || !HasPattern(instance)) {
    return std::nullopt;
  }
  const EntityHandle styleHandle = instance.styleHandle(registry);
  const auto& style = styleHandle.get<components::ComputedStyleComponent>();
  PaintParams paint = toPaintParams(registry, instance, style);
  applyDrawTimeContextRemaps(paint, instance);

  // INVARIANT: The filter inputs `FillPaint` and `StrokePaint` show the paint of a text that is not
  // drawn, too.
  const bool feedsFilter = instance.resolvedFilter.has_value();
  ShownTextPatterns patterns{.slotBase = textFrameCache_->spanPatternSlotBase(registry, instance),
                             .shown = std::vector<bool>(ShownTextPatterns::kFirstSpan +
                                                        instance.spanPatternPaints.size())};
  patterns.shown[0] = feedsFilter && paint.fillOpacity > 0.0;
  patterns.shown[1] = feedsFilter && paint.strokeOpacity > 0.0;
  if (!drawsElement) {
    return patterns;
  }
  const auto show = [&](bool forStroke, const std::optional<std::uint64_t>& slot, bool isOwn) {
    if (const std::optional<std::size_t> index = patterns.indexOf(forStroke, slot, isOwn)) {
      patterns.shown[*index] = true;
    }
  };
  const auto visit = [&](const components::ComputedTextComponent& text, const TextParams& params) {
    ForEachPatternShownByText(paint, text, params, show);
  };
  const components::StyleResourceBudget::FrameUsage styleWork = externalUseStyleWork_->frameUsage();
  const std::size_t copyBytes = textFrameCache_->localTextCopyBytes;
  VisitInstanceText(visit, registry, instance, styleHandle.entity(), textRoot, style, paint,
                    *textFrameCache_, textPreparationStats_, shouldCancel);
  if (instance.isShadow(registry)) {
    // INVARIANT: Only the text of a `<use>` is prepared again when it is drawn. Its styles and its
    // copy are charged once, or the frame could refuse a text because of its pattern. The layout of
    // a wrapped `::first-line` is charged twice.
    externalUseStyleWork_->restoreFrameUsage(styleWork);
    textFrameCache_->localTextCopyBytes = copyBytes;
  }
  return patterns;
}

std::optional<std::size_t> RendererDriver::ShownTextPatterns::indexOf(
    bool forStroke, const std::optional<std::uint64_t>& slot, bool isOwn) const {
  if (!slot.has_value()) {
    return isOwn ? std::optional(static_cast<std::size_t>(forStroke)) : std::nullopt;
  }
  const std::uint64_t span = *slot - slotBase;
  return span < shown.size() - kFirstSpan
             ? std::optional(kFirstSpan + static_cast<std::size_t>(span))
             : std::nullopt;
}

void RendererDriver::recordLostTextContent(const PaintParams& paint,
                                           const components::ComputedTextComponent& text,
                                           const TextParams& params,
                                           const std::optional<ShownTextPatterns>& rendered) {
#ifdef DONNER_TEXT_ENABLED
  const bool textLacksPath = std::ranges::any_of(
      text.spans, &components::ComputedTextComponent::TextSpan::textPathRefused);
  bool lost = false;
  for (std::size_t i = 0; i < text.spans.size(); ++i) {
    lost = lost || LosesSpan(paint, text, params, i, textLacksPath);
  }
  ForEachPatternShownByText(
      paint, text, params,
      [&](bool forStroke, const std::optional<std::uint64_t>& slot, bool isOwn) {
        const std::optional<std::size_t> index =
            rendered ? rendered->indexOf(forStroke, slot, isOwn) : std::nullopt;
        lost = lost || !index || !rendered->shown[*index];
      });
  if (lost) {
    recordLostContent();
  }
#else
  (void)paint;
  (void)text;
  (void)params;
  (void)rendered;
#endif
}

std::optional<RendererDriver::ShownTextPatterns> RendererDriver::renderPaintPatterns(
    RenderingInstanceView& view, Registry& registry,
    const components::RenderingInstanceComponent& instance, bool drawsElement,
    const std::function<bool()>& shouldCancel) {
  const bool suppressed = isMaskedInstanceSuppressed(instance);
  std::optional<ShownTextPatterns> shownByText =
      shownTextPatterns(registry, instance, drawsElement && !suppressed, shouldCancel);
  for (const bool forStroke : {false, true}) {
    const auto* ref = DrawnPattern(forStroke ? instance.resolvedStroke : instance.resolvedFill);
    if (ref == nullptr) {
      continue;
    }
    if (!suppressed &&
        (shownByText ? shownByText->shown[static_cast<std::size_t>(forStroke)]
                     : CanShowPattern(registry, instance, drawsElement, forStroke))) {
      renderPattern(view, registry, instance, *ref, forStroke, std::nullopt);
    } else {
      skipPatternContent(view, registry, instance, *ref);
    }
  }
  const std::uint64_t slotBase = textFrameCache_->spanPatternSlotBase(registry, instance);
  for (std::size_t slot = 0; slot < instance.spanPatternPaints.size(); ++slot) {
    const components::SpanPatternPaint& span = instance.spanPatternPaints[slot];
    if (shownByText && shownByText->shown[ShownTextPatterns::kFirstSpan + slot]) {
      renderPattern(view, registry, instance, span.reference, span.forStroke,
                    slotBase | static_cast<std::uint64_t>(slot));
    } else {
      skipPatternContent(view, registry, instance, span.reference);
    }
  }
  return shownByText;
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

void RendererDriver::skipCulledLeaf(RenderingInstanceView& view, Registry& registry,
                                    const components::RenderingInstanceComponent& instance,
                                    Entity entity) {
  components::ScopedFontResourceRender::recordDraw(registry, entity, /*culled=*/true);
  // INVARIANT: The content of a pattern follows the shape in draw order. Without this, the
  // traversal would draw it as a part of the document.
  for (const components::ResolvedPaintServer* paint :
       {&instance.resolvedFill, &instance.resolvedStroke}) {
    if (const components::PaintResolvedReference* pattern = DrawnPattern(*paint)) {
      skipPatternContent(view, registry, instance, *pattern);
    }
  }
}

void RendererDriver::drawPathWithFineDashes(RenderingInstanceView& view, Registry& registry,
                                            const components::RenderingInstanceComponent& instance,
                                            const components::ComputedPathComponent& path,
                                            const components::ComputedStyleComponent& style,
                                            const PaintParams& paint) {
  const Transform2d deviceFromLocal =
      instance.worldFromEntityTransform * surfaceFromCanvasTransform_;
  const bool inHostSpace = UseHostSpaceStroke(instance, style, paint);
  const Transform2d surfaceFromStroke = inHostSpace ? surfaceFromCanvasTransform_ : deviceFromLocal;
  const StrokeParams& stroke = paint.strokeParams;
  const DrawnDashes dashes = ReplaceFineDashes(
      stroke.dashArray, stroke.strokeWidth, stroke.lineCap, {stroke.lineJoin, stroke.miterLimit},
      surfaceFromStroke * Transform2d::Scale(rasterFromSurfaceScale_));
  // INVARIANT: The path is measured in the space of the dashes, which already contain the author
  // path length.
  const auto isShorterThanPattern = [&] {
    const double length = inHostSpace
                              ? path.hostSpaceSpline(instance.worldFromEntityTransform).pathLength()
                              : path.localPathLength();
    return length < DashPatternLength(stroke.dashArray);
  };
  // SPEC: SVG 2 section 13.5.7 (Computing the shape of an element's stroke): only dashes have caps,
  // so a path that lies in a gap is not drawn. A solid stroke always has caps, so a path that is
  // shorter than one pattern, or has no length, keeps its dashes.
  if (dashes.lengths.size() == stroke.dashArray.size() || isShorterThanPattern()) {
    drawPathWithPaintOrder(view, registry, instance, path, style, paint, deviceFromLocal);
    return;
  }
  PaintParams solidPaint = paint;
  solidPaint.strokeParams.dashArray.clear();
  solidPaint.strokeParams.lineJoin = dashes.corners.join;
  solidPaint.strokeParams.miterLimit = dashes.corners.miterLimit;
  solidPaint.strokeOpacity *= dashes.coverage;
  renderer_.setPaint(solidPaint);
  drawPathWithPaintOrder(view, registry, instance, path, style, solidPaint, deviceFromLocal);
  renderer_.setPaint(paint);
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

  const bool hostSpaceStroke = UseHostSpaceStroke(instance, style, paint);

  if (paintOrder.order == PaintOrder().order && !hostSpaceStroke) {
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
        // INVARIANT: Drawing markers leaves the transform of the last marker child set. Restore the
        // transform of the shape, or a fill or stroke that follows draws in the wrong space.
        drawMarkers(view, registry, instance, path, style);
        renderer_.setTransform(deviceFromLocalForShape);
        break;
    }
  }

  // INVARIANT: Restore the combined paint. Later draws of this instance must not see the paint of a
  // single pass.
  renderer_.setPaint(paint);
}

void RendererDriver::drawHostSpaceStroke(const components::RenderingInstanceComponent& instance,
                                         const components::ComputedPathComponent& path,
                                         const PathShape& pathShape,
                                         const PaintParams& strokePaint) {
  const Transform2d hostFromLocal = instance.worldFromEntityTransform;
  const PathShape hostShape{&path.hostSpaceSpline(hostFromLocal), pathShape.fillRule,
                            pathShape.sourceEntity, hostFromLocal, pathShape.allowDeferredGeometry};

  PaintParams remappedPaint = strokePaint;
  if (auto* hostRef = std::get_if<components::PaintResolvedReference>(&remappedPaint.stroke)) {
    hostRef->contextRemap =
        ComposeStrokeHostRemap(hostRef->contextRemap, hostFromLocal, path.localBounds());
  }

  // INVARIANT: This must equal the transform that `traverse` and `traverseRange` set for the
  // instance. With `paint-order: stroke fill`, the fill that follows draws with it.
  const Transform2d deviceFromLocalForShape = hostFromLocal * surfaceFromCanvasTransform_;

  // INVARIANT: The host-space path already includes the transform of the element, so set only the
  // canvas-to-surface transform.
  renderer_.setTransform(surfaceFromCanvasTransform_);
  renderer_.setPaint(remappedPaint);
  renderer_.drawPath(hostShape, remappedPaint.strokeParams);
  renderer_.setTransform(deviceFromLocalForShape);
}

void RendererDriver::skipUndrawnMarkerContent(
    RenderingInstanceView& view, Registry& registry,
    const components::RenderingInstanceComponent& instance, bool filterHidesElement,
    bool cullDraw) {
  if (instance.visible && !filterHidesElement && !cullDraw &&
      !isMaskedInstanceSuppressed(instance)) {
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
  int skipToDrawOrder = instance.drawOrder;
  const auto considerMarkerSubtree = [&](const std::optional<components::ResolvedMarker>& marker) {
    if (!marker.has_value() || !marker->subtreeInfo) {
      return;
    }

    if (registry
            .get<components::RenderingInstanceComponent>(marker->subtreeInfo->firstRenderedEntity)
            .drawOrder <= instance.drawOrder) {
      return;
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

  // INVARIANT: The range of a marker leaves out nested marker content, so extend it for every
  // marker that an instance in the range uses. Walk the view and not the registry, which also holds
  // offscreen filter instances.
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
      // INVARIANT: Pattern and mask content of marker content follows the last entity of the marker
      // and is drawn only through that content, so skip it too, or it is drawn on its own.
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

  const Transform2d surfaceFromShape =
      instance.worldFromEntityTransform * surfaceFromCanvasTransform_;
  const auto surfaceFromPaintContext =
      [&](const components::ResolvedPaintServer& paint) -> Transform2d {
    if (const auto* ref = std::get_if<components::PaintResolvedReference>(&paint);
        ref && ref->contextRemap) {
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

void RendererDriver::drawMarkerContent(RenderingInstanceView& view, Registry& registry,
                                       const components::ResolvedMarker& marker) {
  if (!marker.subtreeInfo || isAtOffscreenReferenceLimit()) {
    recordRefusedContent(marker.subtreeInfo || marker.contentRefused);
    return;
  }

  const OffscreenReferenceScope openReference(openOffscreenReferences_);
  const int savedSuppressedUntil = std::exchange(maskSuppressedUntilDrawOrder_, -1);
  const bool savedCurrentSuppressed = std::exchange(currentEntityMaskSuppressed_, false);
  RendererDriverTextFrameCache::ScopedRegistryOccurrence textOccurrence(*textFrameCache_, registry);
  // INVARIANT: A shared marker subtree can lie behind the cursor of the caller. Rewind to find
  // it, then restore the position, because `drawMarkers` skips inline subtrees itself.
  const RenderingInstanceView::SavedState savedPosition = view.save();
  view.restore(RenderingInstanceView::SavedState{0});
  traverseRange(view, registry, marker.subtreeInfo->firstRenderedEntity,
                marker.subtreeInfo->lastRenderedEntity);
  view.restore(savedPosition);
  maskSuppressedUntilDrawOrder_ = savedSuppressedUntil;
  currentEntityMaskSuppressed_ = savedCurrentSuppressed;
}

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
  // INVARIANT: Count this before the size is known, because the animation can be what gives the
  // marker a size.
  recordRefusedContent(
      components::HasLostAnimation(*markerHandle.registry(), markerHandle.entity()));

  components::LayoutSystem layoutSystem;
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

  // SPEC: SVG 2, section 13.7.1: percentages of refX and refY resolve against the viewBox of the
  // marker. The specification does not cover a marker without one. Donner then uses the viewport
  // around the marker, as for markerWidth and markerHeight, which resvg expects as well.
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
    markerScale = MarkerStrokeWidthScale(strokeWidth,
                                         style.properties()->vectorEffect.getOr(VectorEffect::None),
                                         instance.worldFromEntityTransform);
    if (!(markerScale > 0.0)) {
      return;
    }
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

  const Transform2d savedSurfaceFromCanvas = surfaceFromCanvasTransform_;
  surfaceFromCanvasTransform_ = markerUserSpaceFromWorld;

  const bool needsClip = MarkerNeedsOverflowClip(markerHandle);

  if (needsClip) {
    renderer_.setTransform(markerUserSpaceFromWorld);
    ResolvedClip markerClip;
    // SPEC: SVG 2, section 13.7.4: the clip is the viewport of the marker, not its viewBox. They
    // differ when preserveAspectRatio letterboxes or crops the content.
    markerClip.clipRect = markerUnitsFromViewBox.inverse().transformBox(markerSize);
    markerClip.boundsFallbackWhenStacked = true;
    renderer_.pushClip(markerClip);
  }

  drawMarkerContent(view, registry, marker);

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
  // INVARIANT: Drop the text prepared for this registry, because several external uses with
  // different context paints can traverse it.
  textFrameCache_->roots.erase(&registry);
  textFrameCache_->shadowStyles.erase(&registry);
  textFrameCache_->decorationFonts.eraseRegistry(&registry);
  details::DropStaleSubDocumentWarnings(registry);
  const auto* state = registry.ctx().find<components::RenderTreeState>();
  if (!state || !state->hasBeenBuilt || document.hasPendingRenderInvalidation()) {
    components::InvalidateFontResourcePreparation(registry);
  }
  // INVARIANT: The host sink gets each warning about the referenced subtree once, however often it
  // is traversed. A warning dropped by a resource limit, here or in the collecting sink, marks the
  // host sink truncated, so that it does not look complete. Without a collecting host sink, hold
  // the warnings for a later draw that has one, and do not print them even when verbose, because
  // every traversal would repeat them.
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
    if (!style.style || child.ctx().contains<components::ExternalUseStyleContext>()) {
      return;
    }
    if (!ReserveExternalWork(*work, charge, treeSize)) {
      isRefused_ = true;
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

  /// Whether the frame has no work left for the content. It is not installed then.
  bool isRefused() const { return isRefused_; }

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
  bool isRefused_ = false;
};

/**
 * Makes the element an external `<use>` references the root of an instance in its own document for
 * one occurrence: layout places it relative to the use rather than its ancestors, and a referenced
 * `<symbol>` or `<svg>` gets the viewport the use establishes.
 */
class ExternalUseInstanceScope {
public:
  ExternalUseInstanceScope(Registry& child, Entity root, EntityHandle use) : root_(child, root) {
    // INVARIANT: Absolute transforms cached below the root depend on the `<use>` that places it.
    // Drop them on entry and on exit, or another instance or the document's own layout reuses them.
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
  // INVARIANT: Text reads lent fonts, and a `<use>` can pass them on to a document that it
  // references, so a document with either one needs the overlay. Lengths in font metric units, such
  // as ex and ch, read fonts too, but in a document with neither they use only its own fonts.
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

  // INVARIANT: Keep the frame alive for the whole draw. A host that binds a newer frame replaces
  // the component.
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
    drawn = renderer_.drawTextureSnapshot(
        *frame->texture, sizedElement->bounds, /*opacity=*/1.0,
        ImageSamplingKernelFor(imageRendering) == ImageSamplingKernel::Nearest);
  }
  if (clips) {
    renderer_.popClip();
  }
  if (!drawn) {
    // INVARIANT: `emplace` returns the counters that setRenderTarget created and does not reset
    // them.
    ++registry.ctx().emplace<components::RenderTargetCounters>().skippedTextureDraws;
  }
}

namespace {

/// Evaluate the media queries of a document that another one draws against \p settings and
/// \p viewport. For an SVG embedded through `<image>` or `<feImage>`, \p viewport is the image's
/// positioning box in user units before `preserveAspectRatio` applies (matching CSS Images 3
/// concrete object size, Media Queries 4, and Chromium, and avoiding a cycle when `@media` rules
/// change the root `<svg>` dimensions). Prepared state is kept unless this changes which
/// stylesheet rules apply.
void SetSubDocumentMedia(SVGDocument& subDocument, const css::MediaSettings& settings,
                         const Vector2d& viewport) {
  Registry& registry = subDocument.registry();
  DocumentMutationBatch mutation(*subDocument.handle(), true);
  if (!components::RenderingContext(registry).setMedia(settings, viewport)) {
    mutation.cancel();
    return;
  }
  // INVARIANT: The size of the root element can depend on the rules that apply, so drop its cached
  // boxes.
  registry.clear<components::ComputedViewBoxComponent>();
  registry.clear<components::ComputedSizedElementComponent>();
}

/// The element of \p document that a `<use>` with \p fragment shows, or `entt::null`. Without a
/// fragment, that is the root of the document.
Entity ExternalUseRoot(Registry& document, std::string_view fragment) {
  return fragment.empty() ? document.ctx().get<components::SVGDocumentContext>().rootEntity
                          : components::FindAttachedEntityByFragment(document, RcString(fragment));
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
  const css::MediaEnvironment media = components::DocumentMediaEnvironment(hostRegistry);
  SetSubDocumentMedia(subDocument, media.settings, media.viewportSize);
  const Entity root = ExternalUseRoot(child, fragment);
  if (root == entt::null || !style.properties()) {
    recordRefusedContent(components::IsIdLost(child, components::DecodeFragmentId(fragment)));
    return;
  }
  ExternalUseStyleScope scope(child, root, hostRegistry, style, instance.resolvedFill,
                              instance.resolvedStroke, externalUseStyleWork_, warningSink_,
                              verbose_, [&] { return hostFontOverlay(hostRegistry, child); });
  if (!scope.installed()) {
    recordRefusedContent(scope.isRefused());
    return;
  }
  textFrameCache_->roots.erase(&child);
  textFrameCache_->shadowStyles.erase(&child);
  textFrameCache_->decorationFonts.eraseRegistry(&child);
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
  textFrameCache_->decorationFonts.eraseRegistry(&child);
}

void RendererDriver::drawSubDocument(SVGDocument& subDocument,
                                     const css::MediaSettings& mediaSettings,
                                     const Box2d& viewportBounds,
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
  SetSubDocumentMedia(subDocument, mediaSettings, viewportBounds.size());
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

std::optional<Box2d> PositiveSizeBox(const Vector2d& size) {
  if (!std::isfinite(size.x) || !std::isfinite(size.y) || size.x <= 0.0 || size.y <= 0.0) {
    return std::nullopt;
  }
  return Box2d::WithSize(size);
}

std::optional<Box2d> ResolveImageIntrinsicRect(
    Registry& registry, const components::RenderingInstanceComponent& instance,
    const EntityHandle& data, const Box2d& viewport) {
  if (const auto* svgImage = data.try_get<components::LoadedSVGImageComponent>()) {
    if (!svgImage->subDocument) {
      return std::nullopt;
    }
    SVGDocument subDocument = SVGDocument::CreateFromHandle(svgImage->subDocument);
    const auto access = subDocument.writeAccess();
    SetSubDocumentMedia(subDocument, ImageDocumentMediaSettings(registry, instance),
                        viewport.size());
    EnsureSubDocumentOccurrenceViewport(subDocument, viewport);
    const Vector2i imageSize = subDocument.canvasSize();
    return PositiveSizeBox(Vector2d(imageSize.x, imageSize.y));
  }
  if (const auto* lottieImage = data.try_get<components::LoadedLottieImageComponent>();
      lottieImage != nullptr && lottieImage->animation != nullptr) {
    return PositiveSizeBox(lottieImage->animation->size());
  }
  if (const auto* image = data.try_get<components::LoadedImageComponent>();
      image != nullptr && image->image.has_value()) {
    return PositiveSizeBox(Vector2d(image->image->width, image->image->height));
  }
  return std::nullopt;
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
  const std::optional<Box2d> imageRect =
      ResolveImageIntrinsicRect(registry, instance, data, viewport);
  if (!imageRect.has_value()) {
    return std::nullopt;
  }
  const Box2d placed = ElementPreserveAspectRatio(data)
                           .elementContentFromViewBoxTransform(viewport, *imageRect)
                           .transformBox(*imageRect);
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
  if (shouldStopTraversal() || !std::isfinite(viewportBounds.width()) ||
      !std::isfinite(viewportBounds.height()) || viewportBounds.width() <= 0.0 ||
      viewportBounds.height() <= 0.0) {
    return;
  }
  EnsureSubDocumentOccurrenceViewport(subDocument, viewportBounds);
  prepareSubDocument(subDocument);
  components::ScopedFontResourceRender fontRenderScope(
      subDocument.registry(),
      subDocument.registry().ctx().get<components::SVGDocumentContext>().rootEntity);

  const Vector2i subDocSize = subDocument.canvasSize();
  const Box2d subDocRect = Box2d::WithSize(Vector2d(subDocSize.x, subDocSize.y));

  ResolvedClip imageClip;
  imageClip.clipRect = viewportBounds;
  renderer_.pushClip(imageClip);

  const Transform2d hostEntityFromSubCanvas =
      aspectRatio.elementContentFromViewBoxTransform(viewportBounds, subDocRect);
  const Transform2d surfaceFromSubCanvas = hostEntityFromSubCanvas * parentAbsoluteTransform;

  const Transform2d savedSurfaceFromCanvas = surfaceFromCanvasTransform_;
  surfaceFromCanvasTransform_ = surfaceFromSubCanvas;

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
  if (shouldStopTraversal()) {
    return;
  }
  hostRegistry.get_or_emplace<components::FontPaintDependenciesComponent>(hostEntity).prepared =
      true;
  prepareSubDocument(subDocument);
  components::ScopedFontResourceRender fontRenderScope(subDocument.registry());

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

  // INVARIANT: Layout already places the instance relative to the `<use>` element, so its
  // transforms need only the parent transform.
  const Transform2d savedSurfaceFromCanvas = surfaceFromCanvasTransform_;
  surfaceFromCanvasTransform_ = parentAbsoluteTransform;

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
  for (const Entity use : externalUsesInSubtree(registry, instance)) {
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
  for (const Entity use : externalUsesInSubtree(registry, instance)) {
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

std::vector<Entity> RendererDriver::externalUsesInSubtree(
    Registry& registry, const components::RenderingInstanceComponent& instance) {
  const std::vector<ExternalUseInstance>& uses = externalUseInstances(registry);
  const int lastDrawOrder = SubtreeLastDrawOrder(registry, instance);
  std::vector<Entity> result;
  for (auto use =
           std::ranges::lower_bound(uses, instance.drawOrder, {}, &ExternalUseInstance::drawOrder);
       use != uses.end() && use->drawOrder <= lastDrawOrder; ++use) {
    // INVARIANT: Leave out what a mask, marker or pattern of the subtree draws. Its content begins
    // after the instance. Content that contains the instance itself begins before it.
    if (use->contentStart <= instance.drawOrder) {
      result.push_back(use->entity);
    }
  }
  return result;
}

bool RendererDriver::externalUseLacksContent(
    Registry& registry, const components::RenderingInstanceComponent& instance) {
  return std::ranges::any_of(externalUsesInSubtree(registry, instance), [&](Entity use) {
    return registry.get<components::RenderingInstanceComponent>(use).lacksRefusedContent;
  });
}

bool RendererDriver::boxLacksContent(Registry& registry,
                                     const components::RenderingInstanceComponent& instance) {
  return instance.lacksRefusedContent || externalUseLacksContent(registry, instance);
}

void RendererDriver::setContentStarts(Registry& registry, std::vector<ExternalUseInstance>& uses) {
  std::vector<std::pair<int, int>> contents;
  for (const auto& [entity, instance] :
       std::as_const(registry).view<const components::RenderingInstanceComponent>().each()) {
    ForEachDrawnContent(instance, [&](const components::SubtreeInfo& content) {
      const auto* first =
          registry.try_get<components::RenderingInstanceComponent>(content.firstRenderedEntity);
      if (first != nullptr) {
        contents.emplace_back(first->drawOrder, SubtreeLastDrawOrder(registry, *first));
      }
    });
  }
  std::ranges::sort(contents);
  std::vector<std::pair<int, int>> open;
  auto next = contents.begin();
  for (ExternalUseInstance& use : uses) {
    for (; next != contents.end() && next->first <= use.drawOrder; ++next) {
      open.push_back(*next);
    }
    while (!open.empty() && open.back().second < use.drawOrder) {
      open.pop_back();
    }
    use.contentStart = open.empty() ? -1 : open.back().first;
  }
}

const std::vector<RendererDriver::ExternalUseInstance>& RendererDriver::externalUseInstances(
    Registry& registry) {
  const auto [entry, inserted] = externalUseInstances_.try_emplace(&registry);
  const auto externalUses = std::as_const(registry).view<const components::ExternalUseComponent>();
  if (!inserted || externalUses.begin() == externalUses.end()) {
    return entry->second;
  }
  // INVARIANT: The draw orders of an feImage fragment follow all others, so an element of the main
  // tree or of another fragment does not find the uses of this one.
  for (auto view = std::as_const(registry).view<const components::RenderingInstanceComponent>();
       const Entity entity : view) {
    const auto& instance = view.get<const components::RenderingInstanceComponent>(entity);
    if (instance.dataHandle(registry).all_of<components::ExternalUseComponent>()) {
      entry->second.push_back({.drawOrder = instance.drawOrder, .entity = entity});
    }
  }
  std::ranges::sort(entry->second, {}, &ExternalUseInstance::drawOrder);
  if (!entry->second.empty()) {
    setContentStarts(registry, entry->second);
  }
  return entry->second;
}

void RendererDriver::forgetEffectBounds(const Registry& registry) {
  objectBoundsCache_.erase(&registry);
  objectStrokeBoundsCache_.erase(&registry);
  externalUseGeometryCache_.erase(&registry);
  externalUseInstances_.erase(&registry);
}

void RendererDriver::forgetAllEffectBounds() {
  objectBoundsCache_.clear();
  objectStrokeBoundsCache_.clear();
  externalUseGeometryCache_.clear();
  externalUseGeometryPaths_.clear();
  externalUseInstances_.clear();
}

void RendererDriver::resetFrameEffectState() {
  // INVARIANT: Forget which draw orders a mask hides. The next draw into this frame can be of
  // another document or of an earlier range, whose draw orders are lower.
  maskSuppressedUntilDrawOrder_ = -1;
  currentEntityMaskSuppressed_ = false;
  pushedFilterStageLive_.clear();
  clearPreparedFilters();
  cssMaskGradients_.clear();
  forgetAllEffectBounds();
  pushedFilterLayers_ = 0;
  filterCaptureBounds_.clear();
  openLossScopes_ = 0;
  externalUseBasicClipBudget_ = {};
}

namespace {

/// The basic shape that clips \p instance, or null if it has none or the shape is placed by the
/// `view-box`, which does not depend on the content.
const ClipPath* BasicClipOnContentBox(Registry& registry,
                                      const components::RenderingInstanceComponent& instance) {
  const auto* style = instance.styleHandle(registry).try_get<components::ComputedStyleComponent>();
  const ClipPath* clip = instance.basicClipPath && style != nullptr
                             ? style->properties()->clipPath.getStoredValue()
                             : nullptr;
  const std::optional<RadialClipPath::Box> box =
      clip != nullptr ? clip->referenceBox() : std::nullopt;
  return box.has_value() && *box != RadialClipPath::Box::View ? clip : nullptr;
}

}  // namespace

void RendererDriver::applyExternalUseBasicClip(
    ResolvedClip& clip, Registry& registry,
    const components::RenderingInstanceComponent& instance) {
  const ClipPath* shape = BasicClipOnContentBox(registry, instance);
  if (shape == nullptr || clip.clipPaths.size() != 1 || clipGeometryCopyBudget_->rejected() ||
      PreparedClipGeometryWasRefused(instance, registry) ||
      externalUsesInSubtree(registry, instance).empty()) {
    return;
  }
  const EntityHandle styleHandle = instance.styleHandle(registry);
  std::optional<Box2d> box;
  if (shape->referenceBox() == RadialClipPath::Box::Stroke) {
    // INVARIANT: Measure the stroke first. That also measures the fill of the external content.
    const ObjectStrokeBounds& stroke = objectStrokeBounds(registry, styleHandle.entity());
    recordRefusedContent(stroke.isIncomplete);
    box = stroke.bounds;
  }
  if (const std::optional<Box2d> fill = objectBoundingBox(registry, styleHandle.entity())) {
    box = Box2d::Union(box.value_or(*fill), *fill);
  }
  // INVARIANT: Ask after the box is measured, because that finds what the external uses lack.
  recordRefusedContent(externalUseLacksContent(registry, instance));
  if (!box) {
    return;
  }
  clip.clipPaths.front().path = components::ShapeSystem().basicShapeClipPath(
      styleHandle, *shape, externalUseBasicClipBudget_, box);
  recordRefusedContent(externalUseBasicClipBudget_.rejected);
}

void RendererDriver::applyExternalUseClipBounds(
    ResolvedClip& clip, Registry& registry,
    const components::RenderingInstanceComponent& instance) {
  const auto externalUses = std::as_const(registry).view<const components::ExternalUseComponent>();
  if (externalUses.begin() == externalUses.end()) {
    return;
  }
  applyExternalUseBasicClip(clip, registry, instance);
  if (!HasClipPathOnItsBox(instance)) {
    return;
  }
  const auto bounds = objectBoundingBox(registry, instance.styleHandle(registry).entity());
  // INVARIANT: Ask after the box is measured, because that finds what the external uses lack.
  recordRefusedContent(externalUseLacksContent(registry, instance));
  if (bounds) {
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
    Registry& hostRegistry, Entity hostEntity, const ExternalStrokeTarget* stroke) {
  if (const auto cached = externalUseGeometryCache_[&hostRegistry].find(hostEntity);
      stroke == nullptr && cached != externalUseGeometryCache_[&hostRegistry].end()) {
    return cached->second;
  }
  std::vector<components::BoundsGeometryPiece> geometry =
      measureExternalUseGeometry(hostRegistry, hostEntity, stroke);
  // INVARIANT: Measuring can add entries for other registries, so do not reuse an earlier lookup.
  // Keep geometry from an earlier measurement, because this one can be over the allowance.
  return externalUseGeometryCache_[&hostRegistry]
      .try_emplace(hostEntity, std::move(geometry))
      .first->second;
}

const RendererDriver::ObjectStrokeBounds& RendererDriver::objectStrokeBounds(Registry& registry,
                                                                             Entity entity) {
  if (const auto cached = objectStrokeBoundsCache_[&registry].find(entity);
      cached != objectStrokeBoundsCache_[&registry].end()) {
    return cached->second;
  }
  ObjectStrokeBounds result;
  addObjectStrokeBounds(registry, entity, Transform2d(), result);
  return objectStrokeBoundsCache_[&registry][entity] = result;
}

void RendererDriver::addObjectStrokeBounds(Registry& registry, Entity entity,
                                           const Transform2d& targetFromEntity,
                                           ObjectStrokeBounds& result) {
  const auto& instance = registry.get<components::RenderingInstanceComponent>(entity);
  result.add(
      components::ShapeSystem().getStrokeBounds(instance.styleHandle(registry), targetFromEntity));
  const Transform2d targetFromWorld =
      instance.worldFromEntityTransform.inverse() * targetFromEntity;
  for (const Entity use : externalUsesInSubtree(registry, instance)) {
    if (result.isIncomplete) {
      return;
    }
    const auto& useInstance = registry.get<components::RenderingInstanceComponent>(use);
    const ExternalStrokeTarget stroke{useInstance.worldFromEntityTransform * targetFromWorld,
                                      result};
    (void)externalUseGeometry(registry, use, &stroke);
  }
}

std::vector<components::BoundsGeometryPiece> RendererDriver::measureExternalUseGeometry(
    Registry& hostRegistry, Entity hostEntity, const ExternalStrokeTarget* stroke) {
  auto& instance = hostRegistry.get<components::RenderingInstanceComponent>(hostEntity);
  const auto* externalUse =
      instance.dataHandle(hostRegistry).try_get<components::ExternalUseComponent>();
  if (externalUse == nullptr || !externalUse->subDocument) {
    return {};
  }
  // INVARIANT: Set this in each frame that measures the content, also if nothing is missing. A
  // change of the host can build the instance of the `<use>` again, without the mark, or keep it
  // while the content changes.
  instance.lacksRefusedContent = LacksValuesOrText(hostRegistry, instance);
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
  const css::MediaEnvironment media = components::DocumentMediaEnvironment(hostRegistry);
  SetSubDocumentMedia(subDocument, media.settings, media.viewportSize);
  const Entity root = ExternalUseRoot(child, externalUse->fragment);
  if (root == entt::null || !style.properties()) {
    instance.lacksRefusedContent |=
        components::IsIdLost(child, components::DecodeFragmentId(externalUse->fragment));
    return {};
  }
  // INVARIANT: Measuring has its own frame allowance. It recurses into the external uses of the
  // occurrence and forgets the results, so this allowance is what bounds a family of documents that
  // each use the next one several times.
  ExternalUseStyleScope scope(
      child, root, hostRegistry, style, instance.resolvedFill, instance.resolvedStroke,
      externalUseStyleWork_, warningSink_, verbose_,
      [&] { return hostFontOverlay(hostRegistry, child); }, ExternalWorkCharge::Measure);
  if (!scope.installed()) {
    instance.lacksRefusedContent |= scope.isRefused();
    if (stroke != nullptr) {
      stroke->result.isIncomplete = true;
    }
    return {};
  }
  // INVARIANT: A document that is used as a whole keeps its own size, as it does when it is drawn.
  std::optional<ExternalUseInstanceScope> instanceScope;
  if (!externalUse->fragment.empty()) {
    instanceScope.emplace(child, root, EntityHandle(hostRegistry, hostEntity));
  }
  // INVARIANT: The render tree can hold the instance of another occurrence, so prepare it for this
  // one.
  components::ExternalUseStyleRetention::PrepareInstance(child);
  prepareSubDocument(subDocument);
  // INVARIANT: Bounds measured in this registry belong to the layout of one occurrence, so forget
  // them before and after.
  forgetEffectBounds(child);
  std::vector<components::BoundsGeometryPiece> geometry =
      measurePreparedExternalUse(child, root, instance, stroke);
  forgetEffectBounds(child);
  return geometry;
}

std::vector<components::BoundsGeometryPiece> RendererDriver::measurePreparedExternalUse(
    Registry& child, Entity root, components::RenderingInstanceComponent& use,
    const ExternalStrokeTarget* stroke) {
  const EntityHandle target(child, root);
  std::vector<components::BoundsGeometryPiece> geometry;
  if (const auto* rootInstance = child.try_get<components::RenderingInstanceComponent>(root)) {
    // INVARIANT: Use the instance transform, which includes the viewBox transform of a document
    // root. The layout helper leaves that out.
    const Transform2d useFromRoot = rootInstance->worldFromEntityTransform;
    // INVARIANT: Measure the stroke first. That also measures the geometry of nested external uses,
    // which the geometry of the root then takes from the cache.
    if (stroke != nullptr) {
      addObjectStrokeBounds(child, root, useFromRoot * stroke->targetFromUse, stroke->result);
    }
    collectObjectGeometry(child, root, useFromRoot, geometry);
    use.lacksRefusedContent |=
        rootInstance->lacksRefusedContent || externalUseLacksContent(child, *rootInstance);
  } else {
    const Transform2d useFromRoot = components::LayoutSystem().getEntityFromWorldTransform(target);
    if (stroke != nullptr) {
      stroke->result.add(
          components::ShapeSystem().getStrokeBounds(target, useFromRoot * stroke->targetFromUse));
    }
    (void)components::ShapeSystem().collectShapeGeometry(target, useFromRoot,
                                                         geometryCollector(geometry));
  }
  return geometry;
}

void RendererDriver::traverseSubDocument(Registry& registry) {
  if (shouldStopTraversal()) {
    return;
  }
  // INVARIANT: Copy the entities before preparing filters, which can reorder instance storage.
  const std::vector<Entity> entities = CollectMainEntities(registry);
  if (maskReplayDepth_ > 0) {
    const std::uint64_t subEntities =
        std::max<std::uint64_t>(1u, static_cast<std::uint64_t>(entities.size()));
    if (!cssMaskWorkBudget_->reserveMaskReplay(subEntities)) {
      recordRefusedMaskWork();
      return;
    }
  }
  // INVARIANT: Cached bounds of this registry can belong to the layout of another occurrence, so
  // forget them.
  forgetEffectBounds(registry);
  std::shared_ptr<void> hostFilters = suspendFilters();
  std::vector<DeferredPop> hostSubtreeMarkers = std::exchange(subtreeMarkers_, {});
  // INVARIANT: A filter layer that the host has open can move off-surface content into view, so the
  // sub-document must not cull against the surface while it is open.
  const bool hostInsideFilterLayer =
      std::exchange(insideEnclosingFilterLayer_, pushedFilterLayers_ != 0);
  const int savedSuppressedUntil = std::exchange(maskSuppressedUntilDrawOrder_, -1);
  const bool savedCurrentSuppressed = std::exchange(currentEntityMaskSuppressed_, false);
  prepareFilterGraphs(registry, entities);
  RenderingInstanceView view(registry, entities);
  view.setStopPredicate(&ShouldStopTraversalThunk, this);
  traverse(view, registry);
  // INVARIANT: A subtree whose last entity was not visited leaves its layers open. Close them, or
  // the layer stack of the host becomes unbalanced.
  while (!subtreeMarkers_.empty()) {
    popEndedSubtrees(subtreeMarkers_, subtreeMarkers_.back().lastEntity);
  }
  forgetEffectBounds(registry);
  maskSuppressedUntilDrawOrder_ = savedSuppressedUntil;
  currentEntityMaskSuppressed_ = savedCurrentSuppressed;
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
