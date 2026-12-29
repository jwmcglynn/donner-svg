#include "donner/svg/renderer/RendererDriver.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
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
#include "donner/svg/components/animation/AnimationResourceBudget.h"
#include "donner/svg/components/animation/AnimationValueSampler.h"
#include "donner/svg/components/filter/ComputedFilterResourceBudget.h"
#include "donner/svg/components/filter/FilterComponent.h"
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
#include "donner/svg/graph/Reference.h"
#include "donner/svg/properties/PaintServer.h"
#include "donner/svg/renderer/CssMaskImage.h"
#include "donner/svg/renderer/ExternalUseStyleRetention.h"
#include "donner/svg/renderer/FilterRegionContext.h"
#include "donner/svg/renderer/ImageSampling.h"
#include "donner/svg/renderer/PaintLoss.h"
#include "donner/svg/renderer/PatternTile.h"
#ifdef DONNER_TEXT_ENABLED
#include "donner/svg/renderer/PlacedTextGeometry.h"
#include "donner/svg/text/OpenTypeSvgGlyph.h"
#endif
#include "donner/svg/renderer/RendererUtils.h"
#include "donner/svg/renderer/RenderingContext.h"
#include "donner/svg/renderer/SubDocumentWarnings.h"
#include "donner/svg/renderer/common/RenderingInstanceView.h"
#include "donner/svg/text/TextEngine.h"

namespace donner::svg {

using renderer_detail::RendererFilterImageCacheKey;
using renderer_detail::RendererFilterImageDocumentRevision;
using renderer_detail::RendererFilterPreparedImage;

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

/**
 * Deliver one render warning to the host's sink, or print it to stderr only in verbose mode.
 *
 * @param warningSink Host destination, or null when the host did not provide one.
 * @param verbose Whether warnings without a host destination are printed.
 * @param warning The warning to deliver.
 */
void ReportRenderWarning(ParseWarningSink* warningSink, bool verbose, ParseDiagnostic&& warning) {
  if (warningSink != nullptr) {
    warningSink->add(std::move(warning));
  } else if (verbose) {
    std::cerr << warning << '\n';
  }
}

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

/// Record which font state @p paint's dependencies were captured under.
void StampFontIdentity(const FontManager* manager,
                       components::FontPaintDependenciesComponent& paint) {
  paint.fontResourceRevision = manager ? manager->fontResourceRevision() : 0;
  paint.hostFontKey = manager ? manager->hostFontKey() : 0;
}

class CapturePaintFontDependencies {
public:
  CapturePaintFontDependencies(Registry& registry, Entity host, bool preparesReferences)
      : registry_(registry),
        host_(host),
        manager_(registry.ctx().find<FontManager>()),
        preparesReferences_(preparesReferences) {
    if (manager_) {
      capture_.emplace(*manager_, dependencies_);
    }
  }

  ~CapturePaintFontDependencies() {
    capture_.reset();
    if (!registry_.valid(host_)) {
      return;
    }
    auto& paint = registry_.get_or_emplace<components::FontPaintDependenciesComponent>(host_);
    const bool preparationChanged = preparesReferences_ && !paint.prepared;
    if (preparationChanged || !dependencies_.empty()) {
      StampFontIdentity(manager_, paint);
    }
    const auto before = paint.fontDependencies;
    paint.prepared |= preparesReferences_;
    for (const auto& dependency : dependencies_) {
      const auto existing = std::find_if(
          paint.fontDependencies.begin(), paint.fontDependencies.end(), [&](const auto& face) {
            return face.family == dependency.family && face.request == dependency.request;
          });
      if (existing == paint.fontDependencies.end()) {
        paint.fontDependencies.push_back(dependency);
      } else {
        *existing = dependency;
      }
    }
    if (preparationChanged || before != paint.fontDependencies) {
      components::InvalidateFontResourcePreparation(registry_);
    }
  }

private:
  Registry& registry_;
  Entity host_;
  FontManager* manager_;
  bool preparesReferences_;
  std::vector<FontFaceDependency> dependencies_;
  std::optional<FontManager::DependencyCapture> capture_;
};

static_assert(components::kMaximumFontChildDocuments ==
              components::SubDocumentCache::Limits{}.maximumDocuments);

template <typename T>
bool VectorContains(const std::vector<T>& values, const std::type_identity_t<T>& target) {
  return std::find(values.begin(), values.end(), target) != values.end();
}

template <typename T>
bool VectorInsertUnique(std::vector<T>& values, const std::type_identity_t<T>& target) {
  if (VectorContains(values, target)) {
    return false;
  }
  values.push_back(target);
  return true;
}

template <typename T>
void VectorEraseValue(std::vector<T>& values, const std::type_identity_t<T>& target) {
  const auto it = std::find(values.begin(), values.end(), target);
  if (it != values.end()) {
    values.erase(it);
  }
}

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

/// Maximum nesting depth for chained `<feImage>` fragment references
/// (filter1→rect3→filter2→rect4→...). The visited-set guard already stops a true
/// *cycle*, but an arbitrarily long *acyclic* chain would otherwise recurse once
/// per link - each level standing up a GPU offscreen instance - and can exhaust
/// the native stack (issue #552, segfault on macOS/Metal). Past this depth the
/// over-deep fragment is rendered as empty/transparent instead of recursing
/// further. Real documents nest at most a couple of levels (resvg's
/// `chained-feImage` is depth 2); 32 is far above any legitimate use while still
/// safely bounding stack growth.
inline constexpr int kMaxFeImageFragmentDepth = 32;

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

/// Return the SVG object bounding box used by objectBoundingBox effects.
///
/// ShapeSystem covers path-backed elements and their path-backed descendants, but text geometry
/// is produced by TextEngine instead of ComputedPathComponent. Falling back to an empty shape box
/// for text collapses objectBoundingBox filter regions to zero and clips the entire filter output.
/// @p shapeBudget, when given, bounds the work of measuring shape geometry.
std::optional<Box2d> RenderingObjectBoundingBox(
    Registry& registry, EntityHandle handle,
    components::CircleClipGeometryBudget* shapeBudget = nullptr) {
#ifdef DONNER_TEXT_ENABLED
  if (const TextEngine* textEngine = ObjectBoxTextEngine(registry, handle)) {
    return textEngine->computedObjectBoundingBox(handle);
  }
#else
  (void)registry;
#endif

  return components::ShapeSystem().getShapeBounds(handle, shapeBudget);
}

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

bool IsNonDrawingContainer(const EntityHandle& dataHandle) {
  const auto* type = dataHandle.try_get<components::ElementTypeComponent>();
  if (type == nullptr) {
    return false;
  }

  // A mask/clipPath or <use> root contributes through its shadow children, not a direct path on
  // the root instance. Walking those children gives a conservative bound (including extra mask
  // geometry is safe because a mask can only remove source coverage).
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

  // INVARIANT: A box is too small only if both axes are below the threshold. A line has no extent
  // on one axis, and its stroke must still be drawn.
  const double extentX = maxX - minX;
  const double extentY = maxY - minY;
  if (extentX < kMinCullableExtentDevicePx && extentY < kMinCullableExtentDevicePx) {
    return true;
  }

  return false;
}

}  // namespace

namespace {

css::RGBA ResolvedCurrentColor(const PropertyRegistry& properties);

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

void ResolveDecorationThicknessLength(components::TextDecorationOrigin& origin,
                                      const PropertyRegistry& props, const Box2d& viewBox,
                                      const FontMetrics& decMetrics) {
  if (origin.thickness.kind != TextDecorationThickness::Kind::Length) {
    return;
  }
  const double usedSize =
      origin.font ? origin.font->usedSizePx : props.fontSize.get().value().value;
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
    ResolveDecorationThicknessLength(origin, props, viewBox, decMetrics);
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
  if (!decStyle.style || decStyle.style->textDecoration.get().value() == TextDecoration::None) {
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
  if (layerDec == TextDecoration::None) {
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
    const components::ComputedTextComponent::TextSpan& span,
    const components::ComputedTextComponent::TextSpan::PseudoDecorationStyle& decStyle,
    bool isFirstLine, const Box2d& viewBox, const FontMetrics& baseFm, double strokeScale,
    const std::unordered_map<std::uint64_t, std::uint64_t>& patternSlots,
    const ResolvePaint& resolveSpanPaint, SpanDecorationDrawCache& cache,
    std::array<components::TextDecorationOrigin, components::TextDecorationData::kMaximumOrigins>&
        origins,
    std::size_t& count) {
  if (count >= origins.size()) {
    return;
  }
  std::optional<PropertyRegistry> mergedDecStyle;
  const ResolvedPseudoDecoration resolved =
      ResolvePseudoDecorationForOrigin(registry, textRootEntity, styleEntity, provider, span,
                                       decStyle, isFirstLine, cache, mergedDecStyle);
  if (!resolved.properties) {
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
    const components::ComputedTextComponent::TextSpan& span, const Box2d& viewBox,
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
        walkStyle->properties()->textDecoration.get().value() != TextDecoration::None) {
      if (count == origins.size()) {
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

/// Extend \p bounds by the regions that \p stages can fill with the element's paint.
void AddFilterRegions(std::span<const components::FilterGraph> stages,
                      const Transform2d& surfaceFromEntity, Box2d& bounds) {
  for (const components::FilterGraph& stage : stages) {
    if (stage.filterRegion) {
      bounds.addBox(surfaceFromEntity.transformBox(*stage.filterRegion));
    }
  }
}

/// The part of the surface that can be drawn into a filter layer: what the filter reads for the
/// pixels of the target, inside its region.
///
/// @param target The part of the surface that can be drawn into what is below the filter layer.
/// @param stage The filter.
/// @param surfaceFromFilter Transform from the user space of the filter to the surface.
/// @param rasterFromSurfaceScale Raster pixels per surface unit.
Box2d FilterCaptureBounds(const Box2d& target, const components::FilterGraph& stage,
                          const Transform2d& surfaceFromFilter,
                          const Vector2d& rasterFromSurfaceScale) {
  if (!stage.filterRegion) {
    return target;
  }
  const Transform2d rasterFromSurface = Transform2d::Scale(rasterFromSurfaceScale);
  const Transform2d rasterFromFilter = surfaceFromFilter * rasterFromSurface;
  const Box2d targetRaster = rasterFromSurface.transformBox(target);
  // INVARIANT: The bounds are finite for a filter region of any size. A filter raster that holds a
  // mask is upright and overlaps the target, so it cannot reach farther than its longest side.
  const Box2d reachable =
      targetRaster.inflatedBy(static_cast<double>(components::kMaximumFilterSurfaceDimension));
  const Box2d region = rasterFromFilter.transformBox(*stage.filterRegion);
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
  // INVARIANT: The renderers keep every pixel that the filter region touches.
  const Box2d wholePixels(
      Vector2d(std::floor(captured->topLeft.x), std::floor(captured->topLeft.y)),
      Vector2d(std::ceil(captured->bottomRight.x), std::ceil(captured->bottomRight.y)));
  return Box2d::Union(target, rasterFromSurface.inverse().transformBox(wholePixels));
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
  // SPEC: SVG 2 section 13.2 (Specifying paint): a paint server used through `context-fill` or
  // `context-stroke` has the coordinate space and the bounding box of the context element.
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

  const auto* maybeTransformComponent =
      target.try_get<components::ComputedLocalTransformComponent>();
  Transform2d contextFromPattern;
  if (maybeTransformComponent) {
    const Vector2d origin = maybeTransformComponent->transformOrigin;
    // INVARIANT: The order of the pivot is that of shapes. The reversed order moves the tile away
    // from its `transform-origin` (#621).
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

/// Convert a Lengthd to pixel value, resolving relative units (em, ex, rem, etc.) via font
/// metrics.
double lengthToPixels(const Lengthd& length, const Box2d& viewBox, const FontMetrics& fontMetrics) {
  return length.toPixels(viewBox, fontMetrics);
}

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
std::vector<Entity> collectOffscreenFeImageShadowEntities(Registry& registry) {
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

/// \ref CollectRenderingSlice of the main pass, which leaves out offscreen feImage shadow instances
/// (see \ref collectOffscreenFeImageShadowEntities).
std::vector<Entity> CollectMainEntities(
    Registry& registry, std::optional<std::pair<Entity, Entity>> range = std::nullopt) {
  return CollectRenderingSlice(registry, range, collectOffscreenFeImageShadowEntities(registry));
}

/// Draw order of the last rendered instance in @p instance's subtree, itself when it has none.
int SubtreeLastDrawOrder(Registry& registry,
                         const components::RenderingInstanceComponent& instance) {
  const auto* last =
      registry.try_get<components::RenderingInstanceComponent>(instance.subtreeLastEntity);
  return last != nullptr ? std::max(last->drawOrder, instance.drawOrder) : instance.drawOrder;
}

/// Calls @p visit with the mask, marker and pattern content drawn for @p instance. That content is
/// instantiated once, under the first element that draws it, and shared by every later element
/// that draws the same marker, mask or pattern.
template <typename Visit>
void ForEachDrawnContent(const components::RenderingInstanceComponent& instance, Visit&& visit) {
  instance.forEachDrawnContent(std::forward<Visit>(visit));
}

/// Draw order through which @p instance's output depends on rendered instances: its subtree and
/// the mask, marker and pattern content drawn for it. That content can come after the subtree.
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
      // Content drawn for hidden content is hidden too, and can end after the hidden subtree,
      // unless a visible element also draws it.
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
  // Shared content that a visible element draws can make more content visible, including content
  // it draws in turn, so repeat until the shared content drawn by visible elements stops growing.
  // The hidden ranges are the same on every pass and the shown set only grows, so this ends.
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

// A viewBox-less source can be drawn at several occurrence sizes in one frame. The renderer
// changes its canvas for layout, which advances the document revision without editing the
// artwork. Only coalesce adjacent renderer-owned viewport changes. A different revision, even
// one produced by an explicit setCanvasSize from the caller, starts a new content generation.
struct FilterImageOccurrenceViewport {
  std::uint64_t contentRevision;
  std::uint64_t viewportRevision;
};

std::uint64_t FilterImageContentRevision(const Registry& registry, std::uint64_t current) {
  const auto* occurrence = registry.ctx().find<FilterImageOccurrenceViewport>();
  return occurrence && occurrence->viewportRevision == current ? occurrence->contentRevision
                                                               : current;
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

std::optional<std::size_t> BoundedShadowTreeEntityCount(Registry& registry, Entity root,
                                                        std::size_t maximumCount) {
  struct WorkItem {
    Entity entity = entt::null;
    bool leaving = false;
  };

  std::vector<WorkItem> stack = {{root, false}};
  std::vector<Entity> activeReferences;
  std::size_t scheduledEntities = 1;
  std::size_t count = 0;
  while (!stack.empty()) {
    const WorkItem work = stack.back();
    stack.pop_back();
    if (work.entity == entt::null) {
      continue;
    }
    if (work.leaving) {
      VectorEraseValue(activeReferences, work.entity);
      continue;
    }
    if (!VectorInsertUnique(activeReferences, work.entity)) {
      continue;
    }
    if (count >= maximumCount) {
      return std::nullopt;
    }
    ++count;
    stack.push_back({work.entity, true});

    if (const auto* shadow = registry.try_get<components::ShadowTreeComponent>(work.entity)) {
      if (const std::optional<ResolvedReference> target = shadow->mainTargetEntity(registry)) {
        if (scheduledEntities >= maximumCount) {
          return std::nullopt;
        }
        ++scheduledEntities;
        stack.push_back({target->handle, false});
      }
      continue;
    }

    const auto* tree = registry.try_get<donner::components::TreeComponent>(work.entity);
    if (!tree) {
      continue;
    }
    for (Entity child = tree->lastChild(); child != entt::null;
         child = registry.get<donner::components::TreeComponent>(child).previousSibling()) {
      if (scheduledEntities >= maximumCount) {
        return std::nullopt;
      }
      ++scheduledEntities;
      stack.push_back({child, false});
    }
  }
  return count;
}

std::optional<components::FilterGraph> resolveFilterGraph(
    Registry& registry, const components::ResolvedFilterEffect& filter, css::RGBA currentColor,
    const Box2d& viewBox, const FontMetrics& fontMetrics) {
  if (const auto* effects = std::get_if<std::vector<FilterEffect>>(&filter)) {
    // Convert CSS filter functions to a FilterGraph.
    // CSS Filter Effects Level 1 §6: shorthand filter functions use sRGB color space for
    // interpolation, unlike SVG filter elements which default to linearRGB.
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
              // No-op.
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
              // grayscale(n) = saturate(1 - n)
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
              // Sepia matrix per CSS Filter Effects Level 1 spec.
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
              // Resolve currentColor to the element's computed color property value.
              const css::RGBA resolvedRGBA = e.color.resolve(currentColor, 1.0f);
              components::FilterNode node;
              node.primitive = components::filter_primitive::DropShadow{
                  .dx = lengthToPixels(e.offsetX, viewBox, fontMetrics),
                  .dy = lengthToPixels(e.offsetY, viewBox, fontMetrics),
                  .stdDeviationX = lengthToPixels(e.stdDeviation, viewBox, fontMetrics),
                  .stdDeviationY = lengthToPixels(e.stdDeviation, viewBox, fontMetrics),
                  .floodColor = css::Color(resolvedRGBA),
                  // The color already carries its alpha; flood-opacity is an independent factor.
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

  // Determine the bounds reference for resolving percentages.
  const Box2d shapeBounds =
      objectBounds
          ? *objectBounds
          : RenderingObjectBoundingBox(registry, instance.styleHandle(registry)).value_or(Box2d());

  const Box2d viewBox = components::LayoutSystem().getViewBox(instance.dataHandle(registry));
  const FontMetrics filterMetrics = components::LayoutSystem::resolveFontMetrics(
      *reference->handle.registry(), reference->handle.entity(), viewBox);

  if (computed->filterUnits == FilterUnits::ObjectBoundingBox) {
    // In objectBoundingBox mode, x/y/width/height are fractions/percentages of the bbox.
    // Unitless values are fractions (e.g., 0.1 = 10% of bbox dimension).
    // Percent values use toPixels which handles the /100 division.
    auto resolveOBB = [&](const Lengthd& len, double bboxDim) -> double {
      if (len.unit == Lengthd::Unit::None) {
        return len.value * bboxDim;
      }
      // Percent and other units: toPixels resolves relative to shapeBounds.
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
      if (!reference) {
        // One invalid URL invalidates the entire CSS filter chain.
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

  params.letterSpacingPx = properties.letterSpacing.get().value().toPixels(
      params.viewBox, params.fontMetrics, Lengthd::Extent::X);
  params.wordSpacingPx = properties.wordSpacing.get().value().toPixels(
      params.viewBox, params.fontMetrics, Lengthd::Extent::X);

  params.inlineSizePx = properties.inlineSize.get().value().toPixels(
      params.viewBox, params.fontMetrics, Lengthd::Extent::X);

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
  const std::vector<TextRun> runs =
      TextRootRuns(registry, textEngine, textRootHandle, *workingText, params);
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
      group.text.spanPatternSlotsAssigned = workingText->spanPatternSlotsAssigned;
    }
    if (runIndex < workingText->spans.size()) {
      group.text.spans.push_back(workingText->spans[runIndex]);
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
  renderer.drawText(registry, group.text, textParams);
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
  renderer.drawText(registry, *workingText, textParams);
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
  const std::vector<Entity> feImageShadowEntities = collectOffscreenFeImageShadowEntities(registry);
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

void RendererDriver::syncFilterPreparationStats() {
  if (!securityStats_) {
    return;
  }
  securityStats_->filterPreparationAttempts = filterPreparationBudget_->attempts();
  securityStats_->preparedFilterGraphs = filterPreparationBudget_->graphs();
  securityStats_->preparedFilterNodes = filterPreparationBudget_->nodes();
  securityStats_->preparedFilterImageBytes = filterPreparationBudget_->imageBytes();
  securityStats_->preparedFilterMaterializationBytes =
      filterPreparationBudget_->materializationBytes();
  securityStats_->preparedFilterPayloadBytes = filterPreparationBudget_->payloadBytes();
  securityStats_->preparedFilterShadowEntities = filterPreparationBudget_->shadowEntities();
  securityStats_->filterPreparationRejected = filterPreparationBudget_->rejected();
}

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
      securityStats_(securityStats),
      warningSink_(warningSink),
      scheduler_(scheduler ? scheduler : renderer.preparationScheduler()) {
  if (RendererFilterPreparationBudget* shared = renderer_.filterPreparationBudget()) {
    filterPreparationBudget_ = shared;
  }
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
        filters_(driver.filterPreparationBudget_->frameUsage()),
        styles_(driver.externalUseStyleWork_->frameUsage()),
        maskWork_(*driver.cssMaskWorkBudget_),
        restoreRenderer_(driver.renderer_.frameUsageRestorer()) {}

  /// Gives back what was used since construction. Call it only when the captured snapshot is gone.
  void restore() const {
    driver_.filterPreparationBudget_->restoreFrameUsage(filters_);
    driver_.externalUseStyleWork_->restoreFrameUsage(styles_);
    *driver_.cssMaskWorkBudget_ = maskWork_;
    restoreRenderer_();
  }

private:
  RendererDriver& driver_;
  RendererFilterPreparationBudget::FrameUsage filters_;
  components::StyleResourceBudget::FrameUsage styles_;
  RendererCssMaskWorkBudget maskWork_;
  std::function<void()> restoreRenderer_;
};

void RendererDriver::resetOwnedSecurityBudgets() {
  if (filterPreparationBudget_ == &ownedFilterPreparationBudget_) {
    ownedFilterPreparationBudget_ = {};
    if (securityStats_) {
      *securityStats_ = {};
    }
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

/// Whether \p snapshot has no commands, or not all fonts, because its document is over a limit.
bool IsIncomplete(const RenderSnapshot& snapshot) {
  return snapshot.commandLimitExceeded() || snapshot.fontPayloadLimitExceeded();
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
      RenderSnapshotRecorder recorder(snapshot, renderer_);
      recorder.setMaximumCommandCount(maximumSnapshotCommands_);
      RendererDriver snapshotDriver(recorder, verbose_, nullptr, externalUseStyleWork_,
                                    warningSink_);
      snapshotDriver.preparedFilterImageDependencyObservations_ =
          preparedFilterImageDependencyObservations_;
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

  RenderSnapshotRecorder recorder(snapshot, renderer_);
  recorder.setMaximumCommandCount(maximumSnapshotCommands_);
  RendererDriver snapshotDriver(recorder, verbose_, nullptr, externalUseStyleWork_, warningSink_);
  snapshotDriver.preparedFilterImageDependencyObservations_ =
      preparedFilterImageDependencyObservations_;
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

  // Snapshot the entities we intend to traverse BEFORE the filter-graph pre-pass, so that shadow
  // entities created by feImage pre-rendering don't get picked up by the main traversal view.
  // `beginFrame` must come first - some callers (notably the RendererDriver unit tests) populate
  // the render tree inside a `beginFrame` hook.
  //
  // Filter out OffscreenFeImage shadow instances: a prior render's feImage pre-pass leaves them in
  // the global RenderingInstanceComponent pool (the render-tree fast path skips a rebuild when
  // nothing is dirty), so without this filter the 2nd+ render of a document containing an feImage
  // fragment reference would draw the referenced fragment as if it were main content. See
  // `collectOffscreenFeImageShadowEntities`.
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
    cssMaskWorkBudget_->recordRefusal();
  }
  applyExternalUseClipBounds(clip, registry, instance);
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
    const DeferredPop& deferred = markers.back();
    if (deferred.hasViewportClip) {
      popElementClip();
    }
    popFilterStages(deferred.filterLayerCount);
    if (deferred.hasEntityClip) {
      popElementClip();
    }
    for (int mi = 0; mi < deferred.maskDepth; ++mi) {
      renderer_.popMask();
    }
    popElementIsolatedLayer(deferred);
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
  if (isMaskedInstanceSuppressed(instance)) {
    return;
  }
  const EntityHandle data = instance.dataHandle(registry);
  if (const auto* path = components::ShapeSystem::geometryHandle(instance.styleHandle(registry))
                             .try_get<components::ComputedPathComponent>()) {
    drawPathWithPaintOrder(view, registry, instance, *path, style, paint,
                           instance.worldFromEntityTransform * surfaceFromCanvasTransform_);
  } else if (const Entity textRootEntity = InstanceTextRootEntity(registry, instance);
             textRootEntity != entt::null) {
    textFrameCache_->lostText = false;
    DrawInstanceText(renderer_, registry, instance, entity, textRootEntity, style, paint,
                     *textFrameCache_, textPreparationStats_, shouldCancel);
    if (textFrameCache_->lostText) {
      recordLostContent();
    }
  } else if (const auto* svgImage = data.try_get<components::LoadedSVGImageComponent>()) {
    drawElementSvgImage(registry, instance, entity, *svgImage);
  } else if (const auto* externalUse = data.try_get<components::ExternalUseComponent>()) {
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
  // INVARIANT: Take the entities before the filters are prepared, because `feImage` preparation
  // adds and sorts instances, which breaks an open view. Offscreen content of an earlier `feImage`
  // is left out, or an update of one part would draw it as main content.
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
  // INVARIANT: A glyph can see a cancellation that is reported only once. Latch it, and let this
  // entity close its layers before the traversal ends.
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
      components::ScopedFontResourceRender::recordDraw(registry, entity, /*culled=*/true);
      popEndedSubtrees(subtreeMarkers_, entity);
      continue;
    }

    // INVARIANT: `Transform2d::operator*` applies its left operand first. The entity is mapped to
    // the canvas and then to the surface. TightBoundsRotatedEllipseWithRotatingGradient fails if
    // they are swapped.
    renderer_.setTransform(instance.worldFromEntityTransform * surfaceFromCanvasTransform_);

    const auto* filterStages = filterStagesToDraw(entity);
    const std::size_t filterLayerCount = filterStages ? filterStages->size() : 0;
    const bool filterHidesElement = instance.resolvedFilter.has_value() && !filterStages;
    const bool hasIsolatedLayer = pushRangeEntityIsolatedLayer(entity, style, filterHidesElement);

    int maskDepth = 0;

    if (instance.mask.has_value() && instance.mask->valid()) {
      maskDepth = renderRangeMask(view, registry, instance, style, entity, firstEntity, lastEntity);
    }

    const ResolvedClip entityClip = resolveElementClip(instance, style, registry);
    const bool hasEntityClip = !entityClip.empty();
    if (hasEntityClip) {
      pushElementClip(entityClip);
    }

    const bool drawsElement = instance.visible && !filterHidesElement;
    renderPaintPatterns(view, registry, instance, drawsElement);

    PaintParams paint = toPaintParams(registry, instance, style);
    applyDrawTimeContextRemaps(paint, instance);
    renderer_.setTransform(instance.worldFromEntityTransform * surfaceFromCanvasTransform_);
    renderer_.setPaint(paint);

    paintRootGroupBackground(registry, entity, instance, paint, filterHidesElement,
                             /*belowFilter=*/true);
    pushFilterStages(
        entity, instance.worldFromEntityTransform * surfaceFromCanvasTransform_,
        static_cast<std::uint32_t>(hasIsolatedLayer) + static_cast<std::uint32_t>(maskDepth));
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
        popElementClip();
      }
      popFilterStages(filterLayerCount);
      if (hasEntityClip) {
        popElementClip();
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

  // INVARIANT: Close the layers that are still open. The last entity can be the root of a subtree
  // whose end was not reached.
  while (!subtreeMarkers_.empty()) {
    const DeferredPop& deferred = subtreeMarkers_.back();
    if (deferred.hasViewportClip) {
      popElementClip();
    }
    popFilterStages(deferred.filterLayerCount);
    if (deferred.hasEntityClip) {
      popElementClip();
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
  const std::vector<Entity> shadows = collectOffscreenFeImageShadowEntities(registry);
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
  std::function<std::optional<Box2d>(Entity, const components::RenderingInstanceComponent&)>
      filterObjectBounds;
  /// Whether the bounds must stay valid when the whole range is later drawn at another scale. A
  /// stroke whose width does not scale with its geometry then cannot be bounded.
  bool scaleInvariant = false;
};

RangeBoundContribution BoundFilteredEntity(Registry& registry, Entity entity,
                                           const components::RenderingInstanceComponent& instance,
                                           const Transform2d& finalTransform,
                                           const RangeBoundsContext& context) {
  if (const auto* reference = std::get_if<ResolvedReference>(&*instance.resolvedFilter);
      reference != nullptr && !registry.all_of<components::ComputedFilterComponent>(*reference)) {
    if (registry.all_of<components::FilterPrimitiveLimitExceededComponent>(*reference)) {
      TraceBoundReason(entity, "filter (primitive limit exceeded)");
      return {.unknown = true};
    }
    RangeBoundContribution hidden;
    if (instance.subtreeInfo && entity != instance.subtreeInfo->lastRenderedEntity) {
      hidden.consumedSubtreeEnd = instance.subtreeInfo->lastRenderedEntity;
    }
    return hidden;
  }
  if (!context.filterObjectBounds) {
    TraceBoundReason(entity, "filter (no object bounds source)");
    return {.unknown = true};
  }
  const std::optional<Box2d> local = computeFilterRegion(
      registry, *instance.resolvedFilter, instance, context.filterObjectBounds(entity, instance));
  if (!local) {
    TraceBoundReason(entity, "filter (no region)");
    return {.unknown = true};
  }
  const Box2d canvas = finalTransform.transformBox(*local);
  TraceBoundBox(entity, "filter", canvas);
  RangeBoundContribution result{.bounds = canvas};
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

const std::vector<components::FilterGraph>* RendererDriver::preparedFilterStagesFor(
    Entity entity) const {
  if (const auto it = preparedFilterGraphs_.find(entity); it != preparedFilterGraphs_.end()) {
    return &it->second;
  }
  return nullptr;
}

const std::vector<components::FilterGraph>* RendererDriver::filterStagesToDraw(Entity entity) {
  if (filtersWithLostContent_.contains(entity)) {
    cssMaskWorkBudget_->recordRefusal();
  }
  return preparedFilterStagesFor(entity);
}

Box2d RendererDriver::targetSurfaceBounds() const {
  return filterCaptureBounds_.empty() ? fullSurfaceBounds() : filterCaptureBounds_.back();
}

void RendererDriver::pushFilterStages(Entity entity, const Transform2d& surfaceFromEntity,
                                      std::uint32_t elementLayers) {
  const auto prepared = preparedFilterGraphs_.find(entity);
  if (prepared == preparedFilterGraphs_.end()) {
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
          filterPreparationBudget_->reservePayloadBytes(kMaximumPreparedFilterPayloadBytes + 1);
      syncFilterPreparationStats();
      return accepted;
    }
    payloadBytes += nodeBytes;
  }
  if (!filterPreparationBudget_->reservePayloadBytes(payloadBytes)) {
    syncFilterPreparationStats();
    return false;
  }
  const std::optional<std::uint64_t> decodedImageBytes = ExistingFilterImageBytes(filterGraph);
  if (!decodedImageBytes.has_value() ||
      !filterPreparationBudget_->reserveImageBytes(*decodedImageBytes)) {
    syncFilterPreparationStats();
    return false;
  }
  const bool accepted = filterPreparationBudget_->reserveNodes(filterGraph.nodes.size());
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
  const bool accepted = filterPreparationBudget_->reserveMaterializationBytes(materializationBytes);
  syncFilterPreparationStats();
  return accepted;
}

std::optional<std::uint64_t> RendererDriver::reservePreparedFilterImage(Vector2i size) {
  const std::optional<std::uint64_t> bytes = BoundedRgbaBytes(size);
  if (!bytes.has_value() || !filterPreparationBudget_->reserveImageBytes(*bytes)) {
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
  const bool accepted = filterPreparationBudget_->reserveShadowEntities(*entityCount);
  syncFilterPreparationStats();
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

  // The consumer samples the offscreen target where it was rendered; a failed capture is not read
  // back instead.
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
  // Members are destroyed in reverse order, so the texture is released before its charge, as the
  // byte path frees its pixels before their reservation.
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
  if (preparedFilterImageCacheWrites_ != nullptr) {
    const auto pending =
        std::ranges::find_if(*preparedFilterImageCacheWrites_,
                             [&](const auto& entry) { return entry.key.matches(key); });
    if (pending != preparedFilterImageCacheWrites_->end()) {
      return pending->image;
    }
  }
  return filterPreparationBudget_->findCachedImage(key);
}

void RendererDriver::stagePreparedFilterImage(RendererFilterImageCacheKey key,
                                              RendererFilterPreparedImage image,
                                              std::uint64_t bytes) {
  if (preparedFilterImageCacheWrites_ == nullptr) {
    filterPreparationBudget_->storeCachedImage(std::move(key), std::move(image), bytes);
    return;
  }
  if (auto existing =
          std::ranges::find_if(*preparedFilterImageCacheWrites_,
                               [&](const auto& entry) { return entry.key.matches(key); });
      existing != preparedFilterImageCacheWrites_->end()) {
    *existing = PreparedFilterImageCacheWrite{std::move(key), std::move(image), bytes};
  } else {
    preparedFilterImageCacheWrites_->push_back(
        PreparedFilterImageCacheWrite{std::move(key), std::move(image), bytes});
  }
}

bool RendererDriver::beginPreparedFilterImageCacheWrites() {
  if (preparedFilterImageCacheWrites_ != nullptr) {
    return false;
  }
  ownedPreparedFilterImageCacheWrites_.clear();
  preparedFilterImageCacheWrites_ = &ownedPreparedFilterImageCacheWrites_;
  return true;
}

void RendererDriver::finishPreparedFilterImageCacheWrites(bool commit, bool ownsCacheWrites) {
  if (!ownsCacheWrites) {
    return;
  }
  UTILS_RELEASE_ASSERT(preparedFilterImageCacheWrites_ == &ownedPreparedFilterImageCacheWrites_);
  if (commit) {
    for (PreparedFilterImageCacheWrite& entry : ownedPreparedFilterImageCacheWrites_) {
      filterPreparationBudget_->storeCachedImage(std::move(entry.key), std::move(entry.image),
                                                 entry.bytes);
    }
  }
  ownedPreparedFilterImageCacheWrites_.clear();
  preparedFilterImageCacheWrites_ = nullptr;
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
  const bool ownsObservations = preparedFilterImageDependencyObservations_ == nullptr;
  if (ownsObservations) {
    ownedPreparedFilterImageDependencyObservations_.clear();
    preparedFilterImageDependencyObservations_ = &ownedPreparedFilterImageDependencyObservations_;
  }
  preparedFilterImageDependencyObservations_->push_back(&observation);
  observation.refusalsBefore = cssMaskWorkBudget_->refusals;
  return ownsObservations;
}

void RendererDriver::finishPreparedFilterImageDependencyObservation(
    PreparedFilterImageDependencyObservation& observation, bool ownsObservations) {
  UTILS_RELEASE_ASSERT(preparedFilterImageDependencyObservations_ != nullptr);
  UTILS_RELEASE_ASSERT(!preparedFilterImageDependencyObservations_->empty());
  UTILS_RELEASE_ASSERT(preparedFilterImageDependencyObservations_->back() == &observation);
  preparedFilterImageDependencyObservations_->pop_back();
  if (ownsObservations) {
    UTILS_RELEASE_ASSERT(preparedFilterImageDependencyObservations_->empty());
    ownedPreparedFilterImageDependencyObservations_.clear();
    preparedFilterImageDependencyObservations_ = nullptr;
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
  if (preparedFilterImageDependencyObservations_ == nullptr) {
    return;
  }
  for (PreparedFilterImageDependencyObservation* observation :
       *preparedFilterImageDependencyObservations_) {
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
  // All configuration was copied before feImage preparation can mutate instance storage.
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
  // RenderingContext sorts this entire storage, including replayed content, by draw order.
  // This pass only reads the storage. It must also see descendants outside any draw slice.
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

void RendererDriver::prepareFilterGraphs(Registry& registry, std::span<const Entity> entities) {
  // INVARIANT: The caller passes a copy of the entities, because `feImage` preparation adds and
  // sorts instances. Read each instance again after that.
  for (const Entity entity : VisibleFilteredEntities(registry, entities)) {
    const std::uint64_t refusalsBefore = cssMaskWorkBudget_->refusals;
    const bool prepared = prepareFilterGraph(registry, entity);
    if (!prepared || cssMaskWorkBudget_->refusals != refusalsBefore) {
      filtersWithLostContent_.insert(entity);
    } else {
      filtersWithLostContent_.erase(entity);
    }
  }
  MarkViewportAlignedFilterCaptures(registry, preparedFilterGraphs_);
  MarkFilterSpaceVectorCaptures(registry, surfaceFromCanvasTransform_, preparedFilterGraphs_);
}

bool RendererDriver::prepareFilterGraph(Registry& registry, Entity entity) {
  const auto* instance = registry.try_get<components::RenderingInstanceComponent>(entity);
  if (!instance || !instance->resolvedFilter.has_value()) {
    return true;
  }
  const bool admitted = filterPreparationBudget_->beginGraph();
  syncFilterPreparationStats();
  if (!admitted) {
    return false;
  }
  const auto& style = instance->styleHandle(registry).get<components::ComputedStyleComponent>();
  if (!style.properties()) {
    return true;
  }
  // INVARIANT: Keep the dependencies on fonts of a filter without usable content too, until the
  // render tree or the prepared pixels are discarded.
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
    preparedFilterGraphs_[entity] = {};
    return false;
  }
  if (result.status != FilterStageStatus::Resolved ||
      !configureFilterStages(result.stages, filterViewBox, elementBounds) ||
      !materializeFilterStages(result.stages, registry, entity)) {
    return false;
  }
  preparedFilterGraphs_[entity] = std::move(result.stages);
  return true;
}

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
  cssMaskWorkBudget_->recordRefusal();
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

    // INVARIANT: `Transform2d::operator*` applies its left operand first. The entity is mapped to
    // the canvas and then to the surface.
    if (verbose_) {
      const Transform2d combined = instance.worldFromEntityTransform * surfaceFromCanvasTransform_;
      std::cout << "[traverse] entity=" << entt::to_integral(entity)
                << " visible=" << instance.visible << " maskDepth=" << instance.mask.has_value()
                << " hasSubtree=" << instance.subtreeInfo.has_value() << " transform=" << combined
                << "\n";
    }
    renderer_.setTransform(instance.worldFromEntityTransform * surfaceFromCanvasTransform_);

    const auto* filterStages = filterStagesToDraw(entity);
    const std::size_t filterLayerCount = filterStages ? filterStages->size() : 0;
    const bool hasFilterLayer = filterLayerCount != 0;
    const bool filterHidesElement = instance.resolvedFilter.has_value() && !filterStages;
    DeferredPop deferred = pushElementLayers(view, registry, entity, instance, style,
                                             filterHidesElement, filterLayerCount);

    // INVARIANT: Cull a draw only outside of a filter layer. A filter can move content from outside
    // the surface into view.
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
      drawElementContent(view, registry, instance, entity, style, paint);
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
  pushElementIsolatedLayer(deferred, style,
                           EffectiveEntityOpacity(registry, instance, style, filterHidesElement));

  if (instance.mask.has_value() && instance.mask->valid()) {
    deferred.maskDepth = renderMask(view, registry, instance, *instance.mask);
  }

  const ResolvedClip entityClip = resolveElementClip(instance, style, registry);
  deferred.hasEntityClip = !entityClip.empty();
  if (deferred.hasEntityClip) {
    pushElementClip(entityClip);
  }
  return deferred;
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
    // INVARIANT: Counted after the push, because the layer itself can be refused.
    deferred.refusalsBeforeInvisibleLayer = cssMaskWorkBudget_->refusals;
    ++openLossScopes_;
  }
}

void RendererDriver::popElementIsolatedLayer(const DeferredPop& deferred) {
  if (!deferred.hasIsolatedLayer) {
    return;
  }
  renderer_.popIsolatedLayer();
  if (deferred.refusalsBeforeInvisibleLayer.has_value()) {
    // INVARIANT: A renderer also does this, and drops the refusal of the layer itself if that hides
    // the content. A snapshot recorder does not.
    cssMaskWorkBudget_->refusals =
        std::min(cssMaskWorkBudget_->refusals, *deferred.refusalsBeforeInvisibleLayer);
    --openLossScopes_;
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
    components::ScopedFontResourceRender::recordDraw(registry, entity, /*culled=*/true);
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

  const auto* filterStages = filterStagesToDraw(entity);
  const std::size_t filterLayerCount = filterStages ? filterStages->size() : 0;
  const bool filterHidesElement = instance.resolvedFilter.has_value() && !filterStages;
  DeferredPop deferred = pushElementLayers(view, registry, entity, instance, style,
                                           filterHidesElement, filterLayerCount);

  const bool insideFilterLayer = filterLayerCount != 0 || hasOpenFilterLayer(localDeferred);
  const bool cullDraw =
      shouldCullRangeDraw(registry, instance, style, filterHidesElement, insideFilterLayer);

  const bool drawsElement = instance.visible && !filterHidesElement && !cullDraw;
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
    drawElementContent(view, registry, instance, entity, style, paint);
  }

  localDeferred.push_back(deferred);
  popEndedSubtrees(localDeferred, entity);
}

void RendererDriver::paintRootGroupBackground(
    Registry& registry, Entity entity, const components::RenderingInstanceComponent& instance,
    const PaintParams& paint, bool filterHidesElement, bool belowFilter) {
  // INVARIANT: A root that its filter hides has no background, and neither has a glyph document or
  // the target of an external `<use>`, which have no canvas. Each traversal calls this below the
  // filter layers and again inside them. Only one of the two calls may paint.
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

void RendererDriver::renderMaskContents(RenderingInstanceView& view, Registry& registry,
                                        const components::RenderingInstanceComponent& instance,
                                        const components::ResolvedMask& mask, bool drawsContent) {
  const bool subtreeAhead =
      registry.get<components::RenderingInstanceComponent>(mask.subtreeInfo->firstRenderedEntity)
          .drawOrder > instance.drawOrder;
  if (drawsContent) {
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

  /// Whether the content can cover anything. A stroked line has an object bounding box without an
  /// area, which only matters to a region or content that is measured in units of that box.
  [[nodiscard]] bool drawsContent() const {
    return !(region && region->isEmpty()) &&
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
  const Box2d objectBounds = maskObjectBounds(registry, instance, *maskComponent);
  const auto [maskType, colorInterpolation] = MaskPaintOptions(maskHandle);
  return MaskElementPlacement{
      .objectBounds = objectBounds,
      .region = MaskRegionBounds(maskHandle, *maskComponent, objectBounds),
      .type = ApplyMaskModeOverride(maskType, mode),
      .colorInterpolation = colorInterpolation,
      .contentUnits = maskComponent->maskContentUnits,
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

using PreparedFilterGraphMap = std::unordered_map<Entity, std::vector<components::FilterGraph>>;

std::uint64_t FilterStagesReplayWorkUnits(const PreparedFilterGraphMap& preparedFilterGraphs,
                                          Entity entity) {
  const auto it = preparedFilterGraphs.find(entity);
  if (it == preparedFilterGraphs.end()) {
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

/// Replay work of the text and filters in \p subtree, besides one unit for each instance.
std::uint64_t MaskSubtreeExtraWorkUnits(RenderingInstanceView& replayView, Registry& registry,
                                        const PreparedFilterGraphMap& preparedFilterGraphs,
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
    extraUnits += FilterStagesReplayWorkUnits(preparedFilterGraphs, current);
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
                           const PreparedFilterGraphMap& preparedFilterGraphs,
                           const components::ResolvedMaskLayer& layer,
                           RendererCssMaskWorkBudget& workBudget) {
  if (!layer.subtreeInfo.has_value()) {
    return workBudget.reserveMaskReplay(1);
  }
  return workBudget.reserveMaskReplay(MaskSubtreeInstanceCount(registry, *layer.subtreeInfo)) &&
         workBudget.reserveMaskReplay(MaskSubtreeExtraWorkUnits(
             replayView, registry, preparedFilterGraphs, *layer.subtreeInfo));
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
  if (layer.isMaskElement() && !ReserveMaskReplayWork(replayView, registry, preparedFilterGraphs_,
                                                      layer, *cssMaskWorkBudget_)) {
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

RendererDriver::MaskLayerContext RendererDriver::resolveMaskLayerContext(
    Registry& registry, const components::RenderingInstanceComponent& instance) const {
  const EntityHandle styleHandle = instance.styleHandle(registry);
  MaskLayerContext context;
  context.fillBox = RenderingObjectBoundingBox(registry, styleHandle).value_or(Box2d());
  context.strokeBox =
      components::ShapeSystem().getStrokeBounds(styleHandle).value_or(context.fillBox);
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
  const bool overLimit =
      mask.isRejected() ||
      (!paintsNothing && (cssMaskWorkBudget_->anyRejected() ||
                          !ReserveMaskGradientStops(layers, *cssMaskWorkBudget_)));
  if (overLimit) {
    recordRefusedMaskWork();
  }
  if (paintsNothing || overLimit) {
    skipAheadMaskSubtrees(view, registry, instance, mask);
    suppressMaskedInstance(registry, instance);
    return 0;
  }

  const MaskLayerContext context = resolveMaskLayerContext(registry, instance);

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
  drawMaskLayers(replayView, registry, instance, layers, context);
  maskRefusalsBefore_ = savedRefusals;
  renderer_.transitionMaskToContent();
  skipAheadMaskSubtrees(view, registry, instance, mask);
  renderer_.setTransform(context.surfaceFromEntity);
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

  // INVARIANT: A tile has its own coordinate system. Neither the raster window of a fragment nor
  // the damage rectangle of the frame says what is visible in it.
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
    // INVARIANT: The shared content can be behind the cursor of the caller. Search from the start,
    // and put the cursor back afterwards.
    const RenderingInstanceView::SavedState savedPosition = view.save();
    view.restore(RenderingInstanceView::SavedState{0});
    traverseRange(view, registry, subtree.firstRenderedEntity, subtree.lastRenderedEntity);
    view.restore(savedPosition);
  }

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

  const auto* filterStages = preparedFilterStagesFor(styleHandle.entity());
  const bool hasOwnFilter = filterStages != nullptr && !filterStages->empty();
  if (!hasOwnFilter && pushedFilterLayers_ == 0 && !insideEnclosingFilterLayer_) {
    const bool isShape = components::ShapeSystem::geometryHandle(styleHandle)
                             .all_of<components::ComputedPathComponent>();
    return PaintBounds{isShape ? ClampedIntersection(full, surface) : surface, false};
  }

  if (hasOwnFilter) {
    AddFilterRegions(*filterStages, instance.worldFromEntityTransform * surfaceFromCanvasTransform_,
                     full);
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

void RendererDriver::recordLostContent() {
  cssMaskWorkBudget_->recordRefusal();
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

  const Transform2d surfaceFromEntity =
      instance.worldFromEntityTransform * surfaceFromCanvasTransform_;
  const components::ResolvedPaintServer resolvedPaint =
      resolvePaintContextRemap(components::ResolvedPaintServer(refIn), surfaceFromEntity);
  const components::PaintResolvedReference& ref =
      std::get<components::PaintResolvedReference>(resolvedPaint);

  // INVARIANT: A context paint shares the pattern content of the context element, which comes
  // before this consumer in draw order and was consumed there. Only content ahead of the cursor is
  // consumed here.
  const bool subtreeAhead =
      registry.get<components::RenderingInstanceComponent>(ref.subtreeInfo->firstRenderedEntity)
          .drawOrder > instance.drawOrder;
  const auto skipSubtree = [&]() {
    if (subtreeAhead) {
      skipDrawnContent(view, registry, *ref.subtreeInfo);
    }
  };

  // INVARIANT: A pending pattern of the host would override the fallback paint of the child.
  if (instance.dataHandle(registry).all_of<components::ExternalUseComponent>()) {
    skipSubtree();
    return;
  }

  if (!admitPatternTile(*computedPattern)) {
    skipSubtree();
    return;
  }

  // INVARIANT: A pattern that is already being rendered closes a cycle, so this layer paints
  // nothing.
  if (isActivePatternTile(registry, target.entity())) {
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

/// Whether something can show the pattern in the fill or stroke of \p instance. A pattern that no
/// one sees is not rendered, so a mask loses nothing if its tile cannot be drawn. Only shapes are
/// checked: a decoration in a text, or the content of a `<use>`, can show the tile of an instance
/// that does not show it itself.
bool CanShowPattern(Registry& registry, const components::RenderingInstanceComponent& instance,
                    bool drawsElement, bool forStroke) {
  const EntityHandle styleHandle = instance.styleHandle(registry);
  if (!components::ShapeSystem::geometryHandle(styleHandle)
           .all_of<components::ComputedPathComponent>()) {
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

/// The reference of \p paint to a `<pattern>` with content to draw, or null.
const components::PaintResolvedReference* DrawnPattern(
    const components::ResolvedPaintServer& paint) {
  const auto* ref = std::get_if<components::PaintResolvedReference>(&paint);
  return ref != nullptr && ref->subtreeInfo &&
                 ref->reference.handle.try_get<components::ComputedPatternComponent>()
             ? ref
             : nullptr;
}

}  // namespace

void RendererDriver::renderPaintPatterns(RenderingInstanceView& view, Registry& registry,
                                         const components::RenderingInstanceComponent& instance,
                                         bool drawsElement) {
  const bool suppressed = isMaskedInstanceSuppressed(instance);
  for (const bool forStroke : {false, true}) {
    const auto* ref = DrawnPattern(forStroke ? instance.resolvedStroke : instance.resolvedFill);
    if (ref == nullptr) {
      continue;
    }
    if (!suppressed && CanShowPattern(registry, instance, drawsElement, forStroke)) {
      renderPattern(view, registry, instance, *ref, forStroke, std::nullopt);
    } else {
      skipPatternContent(view, registry, instance, *ref);
    }
  }
  if (instance.spanPatternPaints.empty()) {
    return;
  }
  const std::uint64_t slotBase = textFrameCache_->spanPatternSlotBase(registry, instance);
  for (std::size_t slot = 0; slot < instance.spanPatternPaints.size(); ++slot) {
    const components::SpanPatternPaint& span = instance.spanPatternPaints[slot];
    if (drawsElement && !suppressed) {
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
  // INVARIANT: drawMarkers skips the marker content of a path that is drawn.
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
  // INVARIANT: The percentages of a marker refer to the viewport around its definition.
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

  // SPEC: SVG 2 section 13.7.1 (The marker element): percentages of refX and refY refer to the
  // viewBox. A marker without one uses the viewport, as markerWidth and markerHeight do.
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

  const Transform2d savedSurfaceFromCanvas = surfaceFromCanvasTransform_;
  surfaceFromCanvasTransform_ = markerUserSpaceFromWorld;

  const bool needsClip = MarkerNeedsOverflowClip(markerHandle);

  if (needsClip) {
    renderer_.setTransform(markerUserSpaceFromWorld);
    ResolvedClip markerClip;
    // SPEC: SVG 2 section 13.7.4 (Rendering markers): the clip is the viewport of the marker, not
    // its viewBox. preserveAspectRatio can make them different.
    markerClip.clipRect = markerUnitsFromViewBox.inverse().transformBox(markerSize);
    // INVARIANT: A renderer that cannot intersect two turned clips may keep the outer one and use
    // the bounds of this one on the surface.
    markerClip.boundsFallbackWhenStacked = true;
    renderer_.pushClip(markerClip);
  }

  if (marker.subtreeInfo) {
    const int savedSuppressedUntil = std::exchange(maskSuppressedUntilDrawOrder_, -1);
    const bool savedCurrentSuppressed = std::exchange(currentEntityMaskSuppressed_, false);
    RendererDriverTextFrameCache::ScopedRegistryOccurrence textOccurrence(*textFrameCache_,
                                                                          registry);
    // INVARIANT: The shared content can be behind the cursor of the caller. Search from the start,
    // and put the cursor back afterwards.
    const RenderingInstanceView::SavedState savedPosition = view.save();
    view.restore(RenderingInstanceView::SavedState{0});
    traverseRange(view, registry, marker.subtreeInfo->firstRenderedEntity,
                  marker.subtreeInfo->lastRenderedEntity);
    view.restore(savedPosition);
    maskSuppressedUntilDrawOrder_ = savedSuppressedUntil;
    currentEntityMaskSuppressed_ = savedCurrentSuppressed;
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

  // INVARIANT: The instances of the inner document are already mapped to its canvas, so only the
  // canvas is mapped to the surface here.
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

  // INVARIANT: The layout places the instance relative to the `<use>` element, so its transforms
  // map into the space of that element.
  const Transform2d savedSurfaceFromCanvas = surfaceFromCanvasTransform_;
  surfaceFromCanvasTransform_ = parentAbsoluteTransform;

  // INVARIANT: The render tree holds only the instance, so a full traversal draws it with the
  // layers and the viewport clip that it would have in the same document. That clip is in the space
  // of the `<use>` element.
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

std::optional<Box2d> RendererDriver::filterObjectBounds(
    Registry& registry, Entity entity, const components::RenderingInstanceComponent& instance) {
  return FilterResolvesAgainstObjectBounds(registry, *instance.resolvedFilter)
             ? objectBoundingBox(registry, entity)
             : std::nullopt;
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
  const std::vector<Entity> feImageShadowEntities = collectOffscreenFeImageShadowEntities(registry);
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
  // INVARIANT: Forget which draw orders a mask hides. The next draw into this frame can be of
  // another document or of an earlier range, whose draw orders are lower.
  maskSuppressedUntilDrawOrder_ = -1;
  currentEntityMaskSuppressed_ = false;
  pushedFilterStageLive_.clear();
  preparedFilterGraphs_.clear();
  filtersWithLostContent_.clear();
  cssMaskGradients_.clear();
  forgetAllEffectBounds();
  pushedFilterLayers_ = 0;
  filterCaptureBounds_.clear();
  openLossScopes_ = 0;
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
  if (shouldStopTraversal()) {
    return;
  }
  // INVARIANT: Take the entities before the filters are prepared, because `feImage` preparation can
  // reorder the instances.
  const std::vector<Entity> entities = CollectMainEntities(registry);
  if (maskReplayDepth_ > 0) {
    const std::uint64_t subEntities =
        std::max<std::uint64_t>(1u, static_cast<std::uint64_t>(entities.size()));
    if (!cssMaskWorkBudget_->reserveMaskReplay(subEntities)) {
      recordRefusedMaskWork();
      return;
    }
  }
  // INVARIANT: Drop the bounds, which belong to the layout of another occurrence of this document.
  forgetEffectBounds(registry);
  auto hostFilterGraphs = std::exchange(preparedFilterGraphs_, {});
  auto hostFiltersWithLostContent = std::exchange(filtersWithLostContent_, {});
  std::vector<DeferredPop> hostSubtreeMarkers = std::exchange(subtreeMarkers_, {});
  // INVARIANT: Do not cull in the inner document while a filter layer of the host is open. The
  // filter can move content from outside the surface into view.
  const bool hostInsideFilterLayer =
      std::exchange(insideEnclosingFilterLayer_, pushedFilterLayers_ != 0);
  const int savedSuppressedUntil = std::exchange(maskSuppressedUntilDrawOrder_, -1);
  const bool savedCurrentSuppressed = std::exchange(currentEntityMaskSuppressed_, false);
  // INVARIANT: The guard holds entities of the registry that is being prepared, so the inner
  // document needs its own.
  std::vector<entt::id_type>* hostFeImageGuard = std::exchange(feImageFragmentGuard_, nullptr);
  prepareFilterGraphs(registry, entities);
  RenderingInstanceView view(registry, entities);
  view.setStopPredicate(&ShouldStopTraversalThunk, this);
  traverse(view, registry);
  // INVARIANT: Close the layers of subtrees whose last entity was not visited, or the layers of the
  // host would not be balanced.
  while (!subtreeMarkers_.empty()) {
    popEndedSubtrees(subtreeMarkers_, subtreeMarkers_.back().lastEntity);
  }
  forgetEffectBounds(registry);
  maskSuppressedUntilDrawOrder_ = savedSuppressedUntil;
  currentEntityMaskSuppressed_ = savedCurrentSuppressed;
  feImageFragmentGuard_ = hostFeImageGuard;
  insideEnclosingFilterLayer_ = hostInsideFilterLayer;
  subtreeMarkers_ = std::move(hostSubtreeMarkers);
  preparedFilterGraphs_ = std::move(hostFilterGraphs);
  filtersWithLostContent_ = std::move(hostFiltersWithLostContent);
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

void RendererDriver::materializeSvgFeImage(SVGDocument& subDocument,
                                           components::filter_primitive::Image& image,
                                           RendererFilterImageCacheKey cacheKey,
                                           Vector2i targetSize, std::uint64_t imageBytes,
                                           Registry& hostRegistry, Entity hostEntity) {
  {
    // INVARIANT: The lookup and the use of a cached image must see the same revision. End the
    // access before the backend allocates, because an editor can run then.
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
  subDriver.filterPreparationBudget_ = filterPreparationBudget_;
  subDriver.preparedFilterImageCacheWrites_ = preparedFilterImageCacheWrites_;
  subDriver.preparedFilterImageDependencyObservations_ = preparedFilterImageDependencyObservations_;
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
    // INVARIANT: An editor can run while the backend allocates, so read the revision that is drawn
    // under the access that draws it. A document that changes during the draw is not reused.
    const auto access = subDocument.writeAccess();
    SetFilterImageSourceRevision(cacheKey, subDocument.registry());
    // INVARIANT: Draw in user units, as for an `<image>`, so that layout and media queries do not
    // depend on the size of the raster.
    const Vector2d userSize = cacheKey.media.viewportSize;
    const Transform2d rasterFromUser =
        Transform2d::Scale(Vector2d(targetSize.x, targetSize.y) / userSize);
    offscreen->setTransform(rasterFromUser);
    subDriver.drawSubDocument(subDocument, Box2d::WithSize(userSize), image.preserveAspectRatio,
                              rasterFromUser, hostRegistry, hostEntity);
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
    const std::uint64_t affordableBytes =
        AffordableFeImageBytes(filterGraph, *filterPreparationBudget_);
    const std::optional<Vector2i> fittedSize =
        FitFilterImageSizeToBudget(*desiredSize, affordableBytes);
    std::optional<std::uint64_t> imageBytes;
    if (fittedSize.has_value()) {
      imageBytes = reservePreparedFilterImage(*fittedSize);
    } else {
      (void)filterPreparationBudget_->reserveImageBytes(kMaximumPreparedFilterImageBytes + 1u);
      syncFilterPreparationStats();
    }
    if (!imageBytes.has_value()) {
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
    };
    materializeSvgFeImage(subDoc, *imageNode, std::move(cacheKey), targetSize, *imageBytes,
                          registry, hostEntity);
    if (imageNode->hasPreparedImage()) {
      // The raster covers the whole subregion and has the aspect ratio applied already.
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

/// Whether a visible `<feImage>` target can be drawn directly, because it was laid out in the
/// viewport of the filtered element. Otherwise it needs an offscreen copy in the place of the host,
/// so that its percentages refer to the viewport of the filtered element.
bool CanReuseVisibleFeImageTarget(Registry& registry, Entity hostEntity, Entity targetEntity) {
  if (!registry.all_of<components::RenderingInstanceComponent>(targetEntity)) {
    return false;
  }
  components::LayoutSystem layout;
  return layout.getViewBoxAround(EntityHandle(registry, targetEntity)) ==
         layout.getViewBoxAround(EntityHandle(registry, hostEntity));
}
// A cached raster replaces drawing, not the construction of the fragment's style and
// instance tree. A full rebuild can discard the offscreen branch without changing the
// document revision. Let the ordinary preparation path rebuild it on the next draw.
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
    const std::function<bool(Registry&, Entity)>& reserveShadowTree) {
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
  if (auto shadowResult = renderCtx.createFeImageShadowTree(hostEntity, targetEntity, verbose)) {
    return std::make_pair(shadowResult->firstEntity, shadowResult->lastEntity);
  }
  return std::nullopt;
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
                            AffordableFeImageBytes(filterGraph, *filterPreparationBudget_)});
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
  activeFragments.reserve(feImageFragmentGuard_->size());
  for (entt::id_type entity : *feImageFragmentGuard_) {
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
  };
  // INVARIANT: An external `<use>` lends its paints to this document without a new revision, so the
  // next occurrence can draw the same target in another color.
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
  VectorInsertUnique(*feImageFragmentGuard_, entityId);

  const auto sliceRange = ResolveFeImageSliceRange(
      registry, hostEntity, targetEntity, verbose_, [this](Registry& reg, Entity target) {
        return reservePreparedFilterShadowTree(reg, target);
      });
  if (!sliceRange.has_value()) {
    VectorEraseValue(*feImageFragmentGuard_, entityId);
    imageNode.fragmentId = RcString();
    return;
  }

  // INVARIANT: Store the image under the root that was found, not under the missing one of the
  // first lookup.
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
  subDriver.feImageFragmentGuard_ = feImageFragmentGuard_;
  subDriver.feImageFragmentDepth_ = feImageFragmentDepth_ + 1;
  subDriver.filterPreparationBudget_ = filterPreparationBudget_;
  subDriver.preparedFilterImageCacheWrites_ = preparedFilterImageCacheWrites_;
  subDriver.preparedFilterImageDependencyObservations_ = preparedFilterImageDependencyObservations_;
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
  VectorEraseValue(*feImageFragmentGuard_, entityId);
  imageNode.fragmentId = RcString();
}

void RendererDriver::preRenderFeImageFragments(components::FilterGraph& filterGraph,
                                               Registry& registry, Entity hostEntity,
                                               const std::optional<Box2d>& filterRegion) {
  std::vector<entt::id_type> localGuard;
  const bool ownsGuard = (feImageFragmentGuard_ == nullptr);
  if (ownsGuard) {
    feImageFragmentGuard_ = &localGuard;
  }
  struct OwnedGuardReset {
    std::vector<entt::id_type>*& slot;
    bool owns;
    ~OwnedGuardReset() {
      if (owns) {
        slot = nullptr;
      }
    }
  } ownedGuardReset{feImageFragmentGuard_, ownsGuard};

  const ScopedFeImageHostGuard hostGuard(feImageFragmentGuard_, registry, hostEntity);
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
        VectorContains(*feImageFragmentGuard_, entt::to_integral(targetEntity))) {
      imageNode->fragmentId = RcString();
      continue;
    }
    if (feImageFragmentDepth_ >= kMaxFeImageFragmentDepth) {
      cssMaskWorkBudget_->recordRefusal();
      imageNode->fragmentId = RcString();
      continue;
    }
    renderFeImageFragmentNode(filterGraph, node, *imageNode, registry, hostEntity, targetEntity,
                              hostVisible.visible, hostVisible.widened, filterRegion);
  }
}

}  // namespace donner::svg
