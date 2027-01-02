#pragma once
/// @file

#include <algorithm>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "donner/base/Box.h"
#include "donner/base/EcsRegistry.h"
#include "donner/base/ParseDiagnostic.h"
#include "donner/base/ParseWarningSink.h"
#include "donner/base/Path.h"
#include "donner/base/PathOps.h"
#include "donner/base/Transform.h"
#include "donner/base/Vector2.h"
#include "donner/css/MediaEnvironment.h"
#include "donner/svg/components/ComputedClipPathsComponent.h"
#include "donner/svg/components/ConditionalProcessingComponent.h"
#include "donner/svg/components/RenderingInstanceComponent.h"
#include "donner/svg/components/style/StylePassScheduler.h"
#include "donner/svg/core/HitTestMode.h"
#include "donner/svg/renderer/AnimationPresentation.h"

namespace donner::svg::components {

struct RenderTreeState;

class ShadowTreeComponent;

/// Registry context marker: the document's missing packaged fallback font was already reported.
struct MissingFallbackFontReported {};

/// How the geometry of an element has to lie relative to a rectangle to match it.
enum class RectMatch {
  /// It meets the rectangle, except that a filled area surrounding the whole rectangle does not
  /// match. An editor marquee uses this so that it does not select backgrounds.
  Marquee,
  Intersects,  ///< At least part of it is inside the rectangle.
  Encloses,    ///< All of it is inside the rectangle.
};

/**
 * Let the next render-tree preparation of the document report a missing packaged fallback font
 * again, by removing its \ref MissingFallbackFontReported marker, for a caller that discarded the
 * earlier report. The report is otherwise made once per document.
 *
 * @param registry Document registry.
 */
void ForgetMissingFallbackFontReport(Registry& registry);

/**
 * Add the warnings of a repeated preparation to a sink, without those that an earlier one gave.
 *
 * @param warnings Warnings of the preparation. Create this sink with \ref
 *   ParseWarningSink::remainingAllowance for \p reported.
 * @param reported Warnings of the earlier preparations. Receives the new ones.
 * @param destination Receives the new warnings.
 */
void MergeNewWarnings(const ParseWarningSink& warnings, std::vector<ParseDiagnostic>& reported,
                      ParseWarningSink& destination);

/**
 * Let the next render-tree preparation of the document report an exceeded transform reference box
 * visit limit again, for a caller that discarded an earlier report. The report is otherwise made
 * once per document.
 *
 * @param registry Document registry.
 */
void ForgetTransformReferenceBoxLimitReport(Registry& registry);

/**
 * Whether \p entity is a same-document `<use>` left unexpanded because it sits in a `<defs>`
 * reached only through `<g>` ancestors. Inside an external use's instance, the walk stops at the
 * installed instance root, so a definition use is expanded while that instance presents it.
 *
 * @param registry Document registry.
 * @param entity Element to test.
 * @param shadowTree The element's shadow tree component.
 */
bool IsDormantDefinitionUse(Registry& registry, Entity entity,
                            const ShadowTreeComponent& shadowTree);

/// Whether a limit refused the content of a `<use>` with the data \p data, a copy or another file.
/// @param style Entity with the copies of this occurrence of the element.
/// @param data Entity with the attributes of the element.
bool IsRefusedUse(EntityHandle style, EntityHandle data);

/// Whether a limit refused the attributes or the computed style of an element. The lost values can
/// decide what the element shows, or whether it shows anything.
/// @param style Entity with the computed style of this occurrence of the element.
/// @param data Entity with the attributes of the element.
bool LacksRefusedValues(EntityHandle style, EntityHandle data);

/// Limits the work that one hit test or rectangle query does to build stroke outlines. A stroke
/// whose path has more commands than there is budget left is tested by its distance to the path,
/// which ignores caps and joins, or in a rectangle query by the bounds of its path segments.
class StrokeHitBudget {
public:
  /// Path commands that one hit test may look at to build outlines, plus the points of those
  /// outlines. The stroke that crosses the limit is completed, with a second outline if the hit
  /// test has a tolerance. Tests by distance are not charged.
  static constexpr std::size_t kMaximumPoints = 256 * 1024;

  /// The higher limit for one rectangle query, which can match many strokes.
  static constexpr std::size_t kMaximumRectQueryPoints = Path::kMaximumStrokeOutputPoints;

  /// Constructor.
  /// @param maximumPoints Lowerable budget, capped at \ref kMaximumPoints.
  explicit StrokeHitBudget(std::size_t maximumPoints = kMaximumPoints)
      : remaining_(std::min(maximumPoints, kMaximumPoints)) {}

  /// The budget of one rectangle query, for all elements that it tests.
  static StrokeHitBudget ForRectQuery() {
    StrokeHitBudget budget;
    budget.remaining_ = kMaximumRectQueryPoints;
    return budget;
  }

  /// Charges the commands of a path before they are looked at, or the points of one outline.
  void spend(std::size_t points) { remaining_ -= std::min(points, remaining_); }

  /// Charges every outline that was built for a stroke.
  /// @param points Points of the finished outline.
  /// @param usedCoarserOutline Whether a finer outline was built before it, see
  ///   \ref Path::strokeToFill.
  void spendOutline(std::size_t points, bool usedCoarserOutline) {
    spend(points);
    if (usedCoarserOutline) {
      spend(Path::kMaximumStrokeOutputPoints);
    }
  }

  /// Whether an outline may be built for a path with this many commands.
  [[nodiscard]] bool allowsOutlineOf(std::size_t commands) const { return commands <= remaining_; }

  /// Whether no more outlines may be built.
  [[nodiscard]] bool spent() const { return remaining_ == 0; }

  /// Counts the path commands that a stroke test looks at. This does not charge them.
  void countVisitedCommands(std::size_t commands) { visitedCommands_ += commands; }

  /// Path commands that the stroke tests looked at so far.
  [[nodiscard]] std::size_t visitedCommands() const { return visitedCommands_; }

private:
  std::size_t remaining_;
  std::size_t visitedCommands_ = 0;
};

/// The work that is left for one rectangle query, for all elements that it tests.
struct RectQueryBudget {
  StrokeHitBudget strokes = StrokeHitBudget::ForRectQuery();  ///< To build stroke outlines.
  PathWorkBudget paths = PathWorkBudget();  ///< To compare fills and outlines with the rectangle.
};

/**
 * Rendering controller, which instantiates and and manages the rendering tree.
 *
 * Used during the rendering phase in combination with the rendering backend.
 */
class RenderingContext {
public:
  /// Immutable clip constraint from one element (self or ancestor), safe to retain across
  /// captured snapshots that outlive the registry.
  struct HitClip {
    /// Viewport overflow clip in the clip owner's local coordinate space, if set.
    std::optional<Box2d> clipRect;
    /// Maps document-space points into the clip owner's local coordinate space.
    Transform2d ownerFromDocument;
    /// Maps normalized `objectBoundingBox` clip coordinates into the clip owner's local space.
    Transform2d userFromObjectBox;
    /// The referenced `<clipPath>` element's own transform in user space.
    Transform2d userFromClipPath;
    /// Direct CSS basic-shape clip on the clip owner, when set.
    std::optional<ComputedClipPathsComponent::ClipPath> basicShape;
    /// Shared `<clipPath>` DAG when `clip-path: url(#...)` resolves to a valid `<clipPath>`.
    std::shared_ptr<const ComputedClipPathsComponent::ClipPathList> clipPathList;
    /// True when this clip hides all content (for example an empty `<clipPath>` or empty
    /// `objectBoundingBox` units box).
    bool emptyClip = false;
  };
  /// Immutable node in a shared ancestor clip chain, safe to retain across captured snapshots.
  struct HitClipNode {
    HitClip clip;
    /// Enclosing ancestor clip node, or null at the top of the chain.
    std::shared_ptr<const HitClipNode> parent;
  };
  /// Evaluated pointer-event geometry shared by live queries and immutable frame captures.
  struct HitGeometry {
    /// Bounds in document space. Those of a shape are inflated by the stroke width.
    Box2d documentBounds;
    /// Entity-space hit box for text roots, images and `foreignObject`. The box of a text is its
    /// ink box; \ref RenderingContext::findIntersecting tests its character cells instead.
    std::optional<Box2d> textBounds;
    std::optional<Box2d> pathBounds;  ///< Entity-space bounds of the path without its stroke. If
                                      ///< not set, every stroke test looks at the whole path.
    Transform2d entityFromDocumentTransform;  ///< Maps document-space points to entity space.
    FillRule fillRule = FillRule::NonZero;    ///< Computed fill rule for the fill test.
    StrokeStyle stroke{.width = 0.0};  ///< Entity-space stroke without its dash pattern. The width
                                       ///< is zero when the stroke area is not hit-testable.
    bool testFill = false;             ///< Whether the fill area is hit-testable.
    bool testStroke = false;           ///< Whether the stroke area is hit-testable.
    bool boundsOnly = false;  ///< Whether `pointer-events: bounding-box` hits the whole bounds.
    /// Shared chain of clips from the element itself up through its ancestors, evaluated as an
    /// intersection.
    std::shared_ptr<const HitClipNode> clipChain;

    /// Test a point using an optional prepared path borrowed for the duration of this call.
    /// @param point Document-space point. @param path Prepared shape path, or null for bounds.
    /// @param strokeTolerance Document-space distance outside the stroke that still hits it. Must
    /// be finite and non-negative; any other value counts as zero. It also hits a fill that is at
    /// most this far away, but no further than a tenth of a unit of the path.
    /// @param budget Outline work left for the hit test this call belongs to.
    bool contains(const Vector2d& point, const Path* path, double strokeTolerance,
                  StrokeHitBudget& budget) const;
  };
  /// Owned geometry and internal target identity in front-to-back paint order.
  struct HitRecord {
    Entity entity = entt::null;
    HitGeometry geometry;
    Path path;
  };
  /// Capture bounded hit geometry; nullopt rejects the whole snapshot on budget exhaustion.
  /// @param maximumRecords Lowerable instance budget, capped at 65536.
  /// @param maximumPathBytes Lowerable path-storage budget, capped at 32 MiB.
  std::optional<std::vector<HitRecord>> captureHitGeometry(
      std::size_t maximumRecords = 65536, std::size_t maximumPathBytes = 32 * 1024 * 1024);

  /// Constructor.
  explicit RenderingContext(Registry& registry);

  /**
   * Create the render tree for the document, optionally returning parse warnings found when parsing
   * deferred parts of the tree.
   *
   * @param verbose If true, enable verbose logging.
   * @param warningSink Sink to collect warnings.
   */
  void instantiateRenderTree(bool verbose, ParseWarningSink& warningSink,
                             StylePassScheduler scheduler = {});

  /**
   * Create the render tree for the document while polling @p shouldCancel between preparation
   * phases and tree traversal nodes.
   *
   * When @p shouldCancel returns true, preparation stops early and leaves the render tree marked
   * for rebuild so any subsequent preparation starts cleanly.
   *
   * @param verbose If true, enable verbose logging.
   * @param warningSink Sink to collect warnings.
   * @param shouldCancel Optional cancellation callback polled between preparation stages.
   * @param scheduler Optional scheduler borrowed during document preparation.
   * @return True when preparation completed, false when cancellation stopped work early.
   */
  [[nodiscard]] bool instantiateRenderTreeInterruptibly(bool verbose, ParseWarningSink& warningSink,
                                                        const std::function<bool()>& shouldCancel,
                                                        StylePassScheduler scheduler = {});

  /**
   * Drop every \ref DirtyFlagsComponent::ContentFrame mark. Called by the drawing preparation,
   * \ref RendererUtils::prepareDocumentForRendering, once the render tree is ready to draw:
   * drawing reads the bound frames, so the marks are consumed. Other preparations keep them.
   */
  void consumeContentFrameMarks();

  /**
   * Mark prepared render-tree changes as consumed by a drawing preparation. Called by
   * \ref RendererUtils::prepareDocumentForRendering so query preparations (such as hit testing)
   * keep \ref SVGDocument::hasPendingRenderInvalidation true until a draw consumes the edit.
   */
  void consumePendingRenderInvalidation();

  /**
   * Create all computed components needed for text/layout/style queries without instantiating
   * render instances.
   *
   * @param warningSink Sink to collect warnings.
   */
  void ensureComputedComponents(ParseWarningSink& warningSink, StylePassScheduler scheduler = {});

  /**
   * Find the first entity that intersects the given point, using spatial acceleration
   * when the document has enough elements. Offscreen content is never hit; a hit on `<use>`
   * content returns its shadow entity, see \ref EventTargetEntity.
   *
   * With \ref HitTestMode::SvgPointerEvents, a `<text>` is hit where one of its character cells is,
   * if the element that owns the character receives pointer events. The spacing after a character
   * belongs to its cell. \ref HitTestMode::EditorSelection hits a visible text in its whole ink
   * box.
   *
   * @param point Point to find the intersecting entity for
   * @param mode Hit eligibility policy.
   * @param strokeTolerance Document-space distance outside a stroke that still hits it. Must be
   *   finite and non-negative; any other value counts as zero.
   */
  Entity findIntersecting(const Vector2d& point, HitTestMode mode = HitTestMode::SvgPointerEvents,
                          double strokeTolerance = 0.0);

  /**
   * Find all entities that intersect the given point, ordered front-to-back.
   *
   * @param point Point to find intersecting entities for
   * @param mode Hit eligibility policy.
   * @param strokeTolerance Document-space distance outside a stroke that still hits it. Must be
   *   finite and non-negative; any other value counts as zero.
   */
  std::vector<Entity> findAllIntersecting(const Vector2d& point,
                                          HitTestMode mode = HitTestMode::SvgPointerEvents,
                                          double strokeTolerance = 0.0);

  /**
   * Find the text content element whose own text is under a point inside a hit `<text>`.
   *
   * \ref findIntersecting returns the `<text>`. This narrows such a hit to the topmost character
   * cell at the point whose element receives pointer events and is not clipped away there.
   *
   * @param hit Rendered entity returned by \ref findIntersecting for \p point.
   * @param point Point that was hit-tested, in document coordinates.
   * @return The `<text>`, `<tspan>`, `<textPath>` or `<a>` that owns the character, in the same
   *   light or shadow tree as \p hit. Returns \p hit itself if it is not text, or if no such
   *   character is at the point.
   */
  Entity textContentAt(Entity hit, const Vector2d& point);

  /**
   * Map a rendered entity to the document-tree element that receives its pointer events.
   *
   * Content instantiated by `<use>` lives in a shadow tree that is rebuilt with the render tree.
   * As in SVG 2, events on those instances target the `<use>` element, the outermost one for
   * nested instances. Offscreen content (patterns, masks, markers and `feImage` fragments) is
   * painted as part of the element that references it and receives no events.
   *
   * @param registry Registry holding \p entity.
   * @param entity Rendered entity, such as a hit returned by \ref findIntersecting.
   * @return The document-tree entity, or `entt::null` for offscreen content.
   */
  static Entity EventTargetEntity(const Registry& registry, Entity entity);

  /**
   * Find all entities whose world-space bounds intersect the given rectangle,
   * ordered front-to-back. Uses the spatial grid for acceleration when available.
   *
   * @param rect Rectangle in world coordinates to test intersection against
   */
  std::vector<Entity> findIntersectingRect(const Box2d& rect);

  /**
   * Get the world-space bounding box of an entity (fill bounds only, not including stroke).
   *
   * @param entity Entity to get bounds for
   * @return The world-space AABB, or std::nullopt if the entity has no shape
   */
  std::optional<Box2d> getWorldBounds(Entity entity);

  /// The reference source and the mapping from source document space to this instance.
  std::optional<std::pair<Entity, Transform2d>> useReference(Entity use);

  /// Document-space bounds of an instantiated use's shadow content, with or without its stroke.
  std::optional<Box2d> useWorldBounds(Entity use, bool includeStroke = true);

  /// Bounds of other rendered occurrences of the same use definition.
  std::vector<Box2d> sharedUseWorldBounds(Entity use);
  std::vector<Transform2d> sharedUseTransforms(Entity use);

  /// World bounds of authored elements as instantiated inside one `<use>` occurrence, with or
  /// without their stroke.
  std::vector<std::optional<Box2d>> useContentWorldBounds(Entity use,
                                                          std::span<const Entity> lightEntities,
                                                          bool includeStroke = true);
  /// Union requested light-DOM content separately in the active use and every shared occurrence,
  /// with or without its stroke.
  std::vector<std::optional<Box2d>> sharedUseContentWorldBounds(
      Entity use, std::span<const Entity> lightEntities, bool includeStroke = true);

  /// Find painted leaves of an instantiated use intersecting a document-space marquee.
  std::vector<Entity> findUseIntersections(Entity use, const Box2d& rect,
                                           std::size_t maximumHits = 65536);

  /**
   * Whether the hit-testable geometry of a rendered element matches a rectangle. For a `use`, any
   * matching part of its instance is enough. The render tree must be up to date.
   *
   * @param entity Element to test. An element that is not rendered, or that only groups others,
   *   does not match.
   * @param rect Rectangle in the space that \p rectFromDocument maps to.
   * @param rectFromDocument Transform from document space to the space of \p rect.
   * @param match How the geometry has to lie relative to the rectangle.
   * @param budget Work left for the query this call belongs to. When it is used up, elements are
   *   judged by the bounds of their path segments. An element near the rectangle can then count as
   *   intersecting it, and one that it encloses as not enclosed, but not the other way round.
   */
  bool matchesRect(Entity entity, const Box2d& rect, const Transform2d& rectFromDocument,
                   RectMatch match, RectQueryBudget& budget);

  /// Light DOM counterparts of the hit's shadow ancestors, in event order.
  static std::vector<Entity> ShadowEventPath(const Registry& registry, Entity hit);

  /**
   * Invalidate the rendering tree, forcing it to be recreated on the next render.
   */
  void invalidateRenderTree();

  /**
   * Set what the document's CSS media queries are evaluated against, and invalidate the rendering
   * tree if that changes which stylesheet rules apply or the used color scheme of an element, here
   * or in a document whose gradients this one paints with.
   *
   * @param settings Host settings.
   * @param viewport Viewport of a document drawn inside another one, or std::nullopt to use the
   *   canvas size.
   * @return True if the rendering tree was invalidated.
   */
  bool setMedia(const css::MediaSettings& settings, std::optional<Vector2d> viewport);

  /// Result from createFeImageShadowTree.
  struct FeImageSubtreeResult {
    Entity firstEntity;  //!< First entity in the shadow subtree.
    Entity lastEntity;   //!< Last entity in the shadow subtree.
  };

  /**
   * Create a shadow tree for an feImage fragment reference, allowing elements inside `<defs>`
   * to be rendered offscreen.
   *
   * @param hostEntity Element with the filter.
   * @param targetEntity Element that the `<feImage>` refers to.
   * @param verbose If true, enable verbose logging.
   * @param reserveRebuild Called before the copy is built, with the number of entities of the copy
   *   that was destroyed for it, patterns inside it included, or zero. If it returns false, nothing
   *   is built.
   */
  std::optional<FeImageSubtreeResult> createFeImageShadowTree(
      Entity hostEntity, Entity targetEntity, bool verbose,
      const std::function<bool(std::size_t)>& reserveRebuild = {});

  /// How many masks, markers and patterns can contain each other.
  static constexpr std::size_t kMaximumOffscreenReferenceDepth = 64;

  /**
   * Set initial context-fill and context-stroke values for sub-document rendering.
   * When a `<use>` element references an external SVG, the `<use>` element's resolved fill
   * and stroke become the initial context-fill/context-stroke in the sub-document. Rebuilds the
   * rendering instances on the next instantiation unless both paints are provably unchanged.
   *
   * @param fill Initial context-fill value.
   * @param stroke Initial context-stroke value.
   */
  void setInitialContextPaint(const ResolvedPaintServer& fill, const ResolvedPaintServer& stroke);

  /**
   * Clear previously set context-fill and context-stroke values, so a sub-document drawn without
   * an external `<use>` does not inherit stale context paint.
   */
  void clearInitialContextPaint();

  /**
   * Restrict main-tree render instantiation to \p target, its descendants, and the ancestor chain
   * from the document root down to \p target.
   *
   * Computed styles, layout, and paint or shadow definitions still resolve across the full
   * document so CSS selectors, inherited properties, object bounding boxes, and same-document
   * references behave identically to the full document while sibling branches outside \p target
   * and its ancestors emit no main-tree rendering instances.
   *
   * @param target Attached element entity to isolate, or `entt::null` to render the whole tree.
   */
  void setIsolatedTarget(Entity target);

  /**
   * Clear any previously configured isolated target entity so subsequent render-tree rebuilds
   * instantiate the complete document.
   */
  void clearIsolatedTarget();

private:
  /**
   * Bring the render tree up to date once, without the files of paint that the resource loader has
   * to load first. The parameters and the result are those of
   * \ref instantiateRenderTreeInterruptibly.
   */
  [[nodiscard]] bool updateRenderTree(bool verbose, ParseWarningSink& warningSink,
                                      const std::function<bool()>& shouldCancel,
                                      const StylePassScheduler& scheduler);

  /**
   * Bring the computed components up to date without the full rebuild when the frame's dirty set
   * only moves content, changes its compositing, or retargets external `<use>` elements; see
   * \ref RetainedUpdatePlan.
   *
   * @param warningSink Sink to collect warnings.
   * @return True if the update was applied, false if the frame needs the full rebuild.
   */
  bool tryRetainedUpdate(ParseWarningSink& warningSink, StylePassScheduler scheduler = {});

  enum class ComputedComponentsResult {
    Completed,
    NeedsFullStyleRecompute,
    Cancelled,
  };

  /**
   * Create all computed components needed for rendering while polling @p shouldCancel between
   * preparation phases.
   *
   * @return True when computed components are up to date, false when cancellation stopped work.
   */
  [[nodiscard]] bool ensureComputedComponentsInterruptibly(
      ParseWarningSink& warningSink, StylePassScheduler scheduler,
      const std::function<bool()>& shouldCancel);

  /**
   * Create all computed parts of the tree, evaluating styles and creating shadow trees.
   *
   * @param warningSink Sink to collect warnings.
   * @return Completion status, distinguishing a full-restyle retry from cancellation.
   */
  ComputedComponentsResult createComputedComponents(RenderTreeState& state,
                                                    ParseWarningSink& warningSink,
                                                    StylePassScheduler scheduler,
                                                    const std::function<bool()>& shouldCancel);
  ComputedComponentsResult computeFrameStylesForRebuild(RenderTreeState& state,
                                                        ParseWarningSink& warningSink,
                                                        StylePassScheduler scheduler,
                                                        const std::function<bool()>& shouldCancel);
  bool prepareFontAndTextContext(ParseWarningSink& warningSink, StylePassScheduler scheduler,
                                 const std::function<bool()>& shouldCancel);
  bool instantiateComputedSubsystems(ParseWarningSink& warningSink,
                                     const std::function<bool()>& shouldCancel);

  /// Discard the previous frame's derived tree, then create the new one.
  ComputedComponentsResult rebuildComputedComponents(RenderTreeState& state,
                                                     ParseWarningSink& warningSink,
                                                     StylePassScheduler scheduler,
                                                     const std::function<bool()>& shouldCancel);

  /**
   * Creates all rendering instances for the document, the final step before it can be rendered.
   *
   * @param verbose If true, enable verbose logging.
   * @param warningSink Receives warnings about paint servers in other documents.
   * @param shouldCancel Optional cancellation callback polled during tree traversal.
   * @return True when traversal completed, false when cancellation stopped it early.
   */
  [[nodiscard]] bool instantiateRenderTreeWithPrecomputedTree(
      bool verbose, ParseWarningSink& warningSink, const std::function<bool()>& shouldCancel = {});

private:
  /// Reference to the registry containing the render tree.
  Registry& registry_;  // NOLINT(cppcoreguidelines-avoid-const-or-ref-data-members)

  /// Initial context-fill value for sub-document rendering.
  std::optional<ResolvedPaintServer> initialContextFill_;
  /// Initial context-stroke value for sub-document rendering.
  std::optional<ResolvedPaintServer> initialContextStroke_;
  /// Optional target entity restricting main-tree instantiation to its ancestor chain and subtree.
  Entity isolatedTarget_ = entt::null;
};

}  // namespace donner::svg::components
