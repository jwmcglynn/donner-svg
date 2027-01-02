#include "donner/svg/renderer/RenderingContext.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

#include "donner/base/PathOps.h"
#include "donner/base/RcString.h"
#include "donner/base/SmallFlatSet.h"
#include "donner/base/SmallVector.h"
#include "donner/base/Utf8.h"
#include "donner/base/Utils.h"
#include "donner/base/parser/LengthParser.h"
#include "donner/base/xml/components/TreeComponent.h"
#include "donner/svg/components/AttributePayload.h"
#include "donner/svg/components/ComputedClipPathsComponent.h"
#include "donner/svg/components/ConditionalProcessingComponent.h"
#include "donner/svg/components/CurrentView.h"
#include "donner/svg/components/DirtyFlagsComponent.h"
#include "donner/svg/components/DocumentMedia.h"
#include "donner/svg/components/DocumentResourceFamilyBudget.h"
#include "donner/svg/components/ElementTypeComponent.h"
#include "donner/svg/components/FontMetricDependenciesComponent.h"
#include "donner/svg/components/FontPaintDependenciesComponent.h"
#include "donner/svg/components/NodeLifetimeCollector.h"
#include "donner/svg/components/ReferenceInvalidation.h"
#include "donner/svg/components/RenderingBehaviorComponent.h"
#include "donner/svg/components/RenderingInstanceComponent.h"
#include "donner/svg/components/SVGDocumentContext.h"
#include "donner/svg/components/animation/AnimatedValuesComponent.h"
#include "donner/svg/components/animation/AnimationBaseValue.h"
#include "donner/svg/components/animation/AnimationSystem.h"
#include "donner/svg/components/animation/AnimationValueMath.h"
#include "donner/svg/components/filter/FilterComponent.h"
#include "donner/svg/components/filter/FilterGraph.h"
#include "donner/svg/components/filter/FilterPrimitiveComponent.h"
#include "donner/svg/components/filter/FilterSupport.h"
#include "donner/svg/components/layout/LayoutSystem.h"
#include "donner/svg/components/layout/SizedElementComponent.h"
#include "donner/svg/components/layout/SymbolComponent.h"
#include "donner/svg/components/layout/TransformComponent.h"
#include "donner/svg/components/layout/ViewBoxComponent.h"
#include "donner/svg/components/paint/ClipPathComponent.h"
#include "donner/svg/components/paint/GradientComponent.h"
#include "donner/svg/components/paint/MarkerComponent.h"
#include "donner/svg/components/paint/MaskComponent.h"
#include "donner/svg/components/paint/PaintSystem.h"
#include "donner/svg/components/paint/PatternComponent.h"
#include "donner/svg/components/resources/GifPlayback.h"
#include "donner/svg/components/resources/ImageComponent.h"
#include "donner/svg/components/resources/ResourceManagerContext.h"
#include "donner/svg/components/shadow/ComputedShadowTreeComponent.h"
#include "donner/svg/components/shape/CircleComponent.h"
#include "donner/svg/components/shape/ComputedPathComponent.h"
#include "donner/svg/components/shape/EllipseComponent.h"
#include "donner/svg/components/shape/LineComponent.h"
#include "donner/svg/components/shape/PathComponent.h"
#include "donner/svg/components/shape/RectComponent.h"
#include "donner/svg/core/FontMetricsProvider.h"
#include "donner/svg/graph/Reference.h"
#ifdef DONNER_TEXT_ENABLED
#include "donner/svg/resources/FontManager.h"
#endif
#include "donner/svg/components/shadow/OffscreenShadowTreeComponent.h"
#include "donner/svg/components/shadow/ShadowBranch.h"
#include "donner/svg/components/shadow/ShadowEntityComponent.h"
#include "donner/svg/components/shadow/ShadowTreeComponent.h"
#include "donner/svg/components/shadow/ShadowTreeSystem.h"
#include "donner/svg/components/shape/ComputedPathComponent.h"
#include "donner/svg/components/shape/ShapeSystem.h"
#include "donner/svg/components/shape/StrokeGeometry.h"
#include "donner/svg/components/style/ComputedStyleComponent.h"
#include "donner/svg/components/style/ExternalUseStyleContext.h"
#include "donner/svg/components/style/OwnerMeasuredViewportContext.h"
#include "donner/svg/components/style/StyleComponent.h"
#include "donner/svg/components/style/StyleSystem.h"
#include "donner/svg/components/text/ComputedTextComponent.h"
#include "donner/svg/components/text/ComputedTextGeometryComponent.h"
#include "donner/svg/components/text/TextComponent.h"
#include "donner/svg/components/text/TextContentProjection.h"
#include "donner/svg/components/text/TextInvalidation.h"
#include "donner/svg/components/text/TextPathComponent.h"
#include "donner/svg/components/text/TextRootComponent.h"
#include "donner/svg/components/text/TextSystem.h"
#include "donner/svg/core/CssTransform.h"
#include "donner/svg/core/NonScalingStroke.h"
#include "donner/svg/core/SupportedColorSchemes.h"
#include "donner/svg/core/TextDecoration.h"
#include "donner/svg/core/TransformReferenceBoxProvider.h"
#include "donner/svg/graph/RecursionGuard.h"
#include "donner/svg/graph/Reference.h"
#include "donner/svg/parser/TransformParser.h"
#include "donner/svg/renderer/ExternalUseStyleRetention.h"
#include "donner/svg/renderer/ImportedGradients.h"
#include "donner/svg/renderer/RenderedElements.h"
#include "donner/svg/renderer/RetainedRenderTreeUpdate.h"
#include "donner/svg/text/BitmapGlyphSilhouette.h"
#include "donner/svg/text/GraphemeBreak.h"
#include "donner/svg/text/TextEngine.h"

namespace donner::svg::components {

namespace {

/// Get or create the RenderTreeState in the registry context.
RenderTreeState& getRenderTreeState(Registry& registry) {
  if (!registry.ctx().contains<RenderTreeState>()) {
    registry.ctx().emplace<RenderTreeState>();
  }
  return registry.ctx().get<RenderTreeState>();
}

/// Which paints of an element use a paint server that a limit refused, or a part of one other than
/// the content of a pattern.
struct LostPaints {
  bool fill = false;    ///< Whether the fill does.
  bool stroke = false;  ///< Whether the stroke does.
};

/**
 * The current value of the context-fill and context-stroke paint servers, based on the rules
 * described here: https://www.w3.org/TR/SVG2/painting.html#SpecifyingPaint
 */
struct ContextPaintServers {
  /// The context element's resolved fill, substituted for `context-fill`.
  ResolvedPaintServer contextFill = PaintServer::None();
  /// The context element's resolved stroke, substituted for `context-stroke`.
  ResolvedPaintServer contextStroke = PaintServer::None();
  /// Maps the context element's local space to the world space of the tree it was instantiated in.
  Transform2d worldFromContextTransform;
  /// Bounding box of the context element in its own user space, for resolving `objectBoundingBox`
  /// paint units of inherited gradients/patterns. Empty when unknown or zero-size.
  Box2d contextBounds;
  /// Whether \ref contextBounds lacks content that a limit refused.
  bool lacksRefusedContent = false;
  /// What a limit refused of \ref contextFill and \ref contextStroke.
  LostPaints lost;
  /// True when this context was established by marker instantiation: consuming instances live in
  /// the marker's offscreen coordinate space, which is placed per path vertex at draw time, so
  /// paint remaps must be resolved by the renderer driver at draw time.
  bool resolveAtDrawTime = false;
};

/// Whether \p entity is a `<use>` instance's copy whose shadow-only children render: a shadow
/// entity of a same-document use, or a `<symbol>` an external use is instantiating. An external use
/// of another shadow-only container (mask, pattern, marker) renders nothing, per SVG 2.
bool IsInstanceRoot(const Registry& registry, Entity entity) {
  if (registry.all_of<ShadowTreeRootComponent>(entity)) {
    return true;
  }
  const auto* type = registry.try_get<ElementTypeComponent>(entity);
  return entity == ExternalUseInstanceRoot(registry) && type && type->type() == ElementType::Symbol;
}

/// Whether \p entity is the root of the content that a `<use>` shows, which inherits from the
/// `<use>`. The roots of other copies inherit from the place of their element in the document.
bool IsRootOfUseContent(const Registry& registry, Entity entity) {
  return registry.all_of<ShadowTreeRootComponent>(entity) &&
         !registry.all_of<OffscreenBranchPlaceComponent>(entity) &&
         ReferencedPatternOrMarkerRoot(registry, entity) == entt::null;
}

/// Whether a limit refused the whole style of an element.
bool HasOnlyInitialStyle(const ComputedStyleComponent& style) {
  return style.style && style.style->hasOnlyInitialValues;
}

/// Whether a sized element has a zero size, or a `viewBox` with one, which disables its rendering.
bool IsSizedElementEmpty(const Registry& registry, Entity treeEntity, EntityHandle dataHandle) {
  if (HasDisplayContents(registry, treeEntity)) {
    return false;
  }

  // INVARIANT: Leave out patterns. A pattern can take its viewBox from a template, so the resolved
  // value decides when it is drawn.
  if (const auto* type = dataHandle.try_get<ElementTypeComponent>();
      (!type || type->type() != ElementType::Pattern) &&
      ViewBoxDisablesRendering(PresentedViewBox(*dataHandle.registry(), dataHandle.entity()))) {
    return true;
  }
  if (const auto* shadowSizedElement =
          registry.try_get<ComputedShadowSizedElementComponent>(treeEntity)) {
    return shadowSizedElement->bounds.isEmpty();
  }
  if (const auto* sizedElement = registry.try_get<ComputedSizedElementComponent>(treeEntity)) {
    return sizedElement->bounds.isEmpty();
  }
  if (const auto* shadowSizedElement = dataHandle.try_get<ComputedShadowSizedElementComponent>()) {
    return shadowSizedElement->bounds.isEmpty();
  }
  if (const auto* sizedElement = dataHandle.try_get<ComputedSizedElementComponent>()) {
    return sizedElement->bounds.isEmpty();
  }
  return false;
}

/**
 * Creates a ShadowTreeSystem with a handler for shadow sized element components.
 * This allows LayoutSystem to process shadow sized elements without creating a circular dependency.
 */
ShadowTreeSystem createShadowTreeSystem() {
  return ShadowTreeSystem([](Registry& registry, Entity shadowEntity, EntityHandle useEntity,
                             Entity symbolEntity, ShadowBranchType branchType,
                             ParseWarningSink& warningSink) -> bool {
    if (branchType != ShadowBranchType::Main) {
      return false;
    }

    return LayoutSystem().createShadowSizedElementComponent(registry, shadowEntity, useEntity,
                                                            symbolEntity, branchType, warningSink);
  });
}

bool IsValidPaintServer(EntityHandle handle) {
  return handle.any_of<ComputedGradientComponent, ComputedPatternComponent>();
}

bool IsValidClipPath(EntityHandle handle) {
  return handle.all_of<ClipPathComponent>();
}

bool IsValidMask(EntityHandle handle) {
  return handle.all_of<MaskComponent>();
}

bool IsValidMarker(EntityHandle handle) {
  return handle.all_of<MarkerComponent>();
}

bool HasRenderableType(EntityHandle handle) {
  const auto* type = handle.try_get<ElementTypeComponent>();
  return type && type->type() != ElementType::Unknown;
}

/// Bounds of the path of \p shape in its own space. They are empty if a limit refused the path.
Box2d PreparedPathBounds(EntityHandle shape) {
  const auto* path = shape.try_get<ComputedPathComponent>();
  return path != nullptr ? path->localBounds() : Box2d();
}

struct ClipGeometry {
  EntityHandle dataEntity;
  EntityHandle textEntity;
  const ComputedPathComponent* path;
  const ComputedStyleComponent* style;
  bool isText;
};

std::optional<ClipGeometry> PrepareClipGeometry(EntityHandle entity, bool enforceVisibility) {
  const auto* shadowEntity = entity.try_get<ShadowEntityComponent>();
  const EntityHandle dataEntity =
      shadowEntity ? EntityHandle(*entity.registry(), shadowEntity->lightEntity) : entity;
  if (!HasRenderableType(dataEntity)) {
    return std::nullopt;
  }
  const auto* path = ShapeSystem::geometryHandle(entity).try_get<ComputedPathComponent>();
  const auto* style = entity.try_get<ComputedStyleComponent>();
#ifdef DONNER_TEXT_ENABLED
  const EntityHandle textEntity =
      entity.all_of<TextRootComponent, ComputedTextComponent>() ? entity : dataEntity;
  const bool isText = textEntity.all_of<TextRootComponent, ComputedTextComponent>();
#else
  const EntityHandle textEntity = dataEntity;
  const bool isText = false;
#endif
  if ((!path && !isText) || !style || HasOnlyInitialStyle(*style)) {
    return std::nullopt;
  }
  const auto& properties = *style->properties();
  if (enforceVisibility && (properties.visibility.get().value() != Visibility::Visible ||
                            properties.display.get().value() == Display::None)) {
    return std::nullopt;
  }
  return ClipGeometry{ShapeSystem::geometryHandle(entity), textEntity, path, style, isText};
}

/// Removes every computed clip path together with the clip geometry, record lists and bitmap
/// silhouette limits shared between them.
void ClearComputedClipPaths(Registry& registry) {
#ifdef DONNER_TEXT_ENABLED
  registry.ctx().erase<BitmapSilhouetteBudget>();
#endif
  registry.clear<ComputedClipPathsComponent>();
  registry.clear<SharedClipGeometryComponent>();
  registry.clear<SharedClipPathsComponent>();
}

bool PaintMayReferencePattern(const Property<PaintServer, PropertyCascade::PaintInherit>& prop) {
  if (!prop.isSpecified()) {
    return false;
  }
  if (prop.state == PropertyState::Inherit || prop.state == PropertyState::ExplicitUnset ||
      prop.state == PropertyState::PendingSubstitution) {
    return true;
  }
  const auto paint = prop.get();
  return paint &&
         (paint->is<PaintServer::ElementReference>() || paint->is<PaintServer::ContextFill>() ||
          paint->is<PaintServer::ContextStroke>());
}

bool HasPotentialPseudoPatternPaint(const PropertyRegistry& raw) {
  return PaintMayReferencePattern(raw.fill) || PaintMayReferencePattern(raw.stroke) ||
         raw.unparsedProperties.contains("fill") || raw.unparsedProperties.contains("stroke");
}

/// Mask of the `fill` and `stroke` properties. It is never destroyed.
const ComputedTextComponent::TextSpan::PseudoPropertyMask& PseudoPaintOnlyMask() {
  static const ComputedTextComponent::TextSpan::PseudoPropertyMask kMask = []() {
    ComputedTextComponent::TextSpan::PseudoPropertyMask mask;
    PropertyRegistry proto;
    const auto tuple = proto.allProperties();
    PropertyRegistry::forEachProperty<0, PropertyRegistry::numProperties()>([&](auto index) {
      const void* ptr = static_cast<const void*>(&std::get<index.value>(tuple));
      if (ptr == static_cast<const void*>(&proto.fill) ||
          ptr == static_cast<const void*>(&proto.stroke)) {
        mask.set(index.value);
      }
    });
    return mask;
  }();
  return kMask;
}

class RenderingContextImpl {
public:
  explicit RenderingContextImpl(Registry& registry, bool verbose, ParseWarningSink& warningSink,
                                const ContextPaintServers& initialContext = {},
                                bool ignoreNonrenderable = false,
                                const std::function<bool()>* shouldCancel = nullptr,
                                std::span<const Entity> isolatedSpine = {})
      : registry_(registry),
        verbose_(verbose),
        warningSink_(warningSink),
        ignoreNonrenderable_(ignoreNonrenderable),
        contextPaintServers_(initialContext),
        shouldCancel_(shouldCancel),
        isolatedSpine_(isolatedSpine),
        onIsolatedSpine_(!isolatedSpine.empty()) {
    LayoutSystem* layoutSystem = nullptr;
    if (registry_.ctx().contains<LayoutSystem*>()) {
      layoutSystem = registry_.ctx().get<LayoutSystem*>();
    }

    clipViewportFromDocumentWorld_ = layoutSystem
                                         ? layoutSystem->getRootViewBoxTransform(registry)
                                         : LayoutSystem().getRootViewBoxTransform(registry);
    const std::optional<Transform2d> maybeCanvasFromDocument =
        layoutSystem ? layoutSystem->tryGetCanvasFromDocumentTransform(registry)
                     : LayoutSystem().tryGetCanvasFromDocumentTransform(registry);
    canvasTransformValid_ = maybeCanvasFromDocument.has_value();
    canvasFromDocumentWorldTransform_ =
        maybeCanvasFromDocument.value_or(Transform2d::Scale(0.0, 0.0));

    if (registry_.ctx().contains<SVGDocumentContext>()) {
      const auto& documentContext = registry_.ctx().get<SVGDocumentContext>();
      userLanguages_ = documentContext.userLanguages;
      supportedExtensions_ = documentContext.supportedExtensions;

      // INVARIANT: Zoom and pan move the root's content, but not the viewport that clips it. They
      // apply after the root's own transform, which moves both, so take that one out again.
      if (documentContext.hasZoomOrPan()) {
        const EntityHandle root(registry_, documentContext.rootEntity);
        Transform2d canvasFromClipViewport;
        if (const std::optional<Transform2d> viewUnzoomedCanvasFromRoot =
                UnzoomedCanvasFromRootOverridingRoot(registry_, documentContext.rootEntity)) {
          canvasFromClipViewport = *viewUnzoomedCanvasFromRoot;
        } else if (root.all_of<TransformComponent>()) {
          canvasFromClipViewport = LayoutSystem().getEntityFromParentTransform(root);
        }
        const Transform2d clipViewportFromCanvas = canvasFromClipViewport.inverse();
        const Transform2d clipViewportFromDocumentWorld =
            canvasFromDocumentWorldTransform_ * clipViewportFromCanvas;
        // INVARIANT: Keep the previous value if the root's transform has no usable inverse. The
        // result is not finite then.
        if (isFiniteClipTransform(clipViewportFromDocumentWorld)) {
          clipViewportFromDocumentWorld_ = clipViewportFromDocumentWorld;
        }
      }
    }

    if (verbose_) {
      std::cout << "Canvas from document-world transform: " << canvasFromDocumentWorldTransform_
                << "\n";
    }
  }
  /// Instantiate an feImage fragment: draw orders continue after every existing instance, so the
  /// fragment's instances never interleave with the main tree's, and each new instance is marked
  /// as fragment content.
  void beginFeImageFragment() {
    feImageFragment_ = true;
    for (auto view = registry_.view<RenderingInstanceComponent>(); const Entity entity : view) {
      drawOrder_ = std::max(drawOrder_, view.get<RenderingInstanceComponent>(entity).drawOrder + 1);
    }
  }

  /**
   * @brief Whether this instance paints a group of text spans rather than one element.
   *
   * Two do: the instance of a `<text>` element, which renders as a unit because its descendants
   * carry \ref RenderingBehavior::NoTraverseChildren, and the instance of a span that declared
   * `clip-path`, `mask` or `filter`, which paints every span in its own subtree.
   *
   * A shadow entity never carries \ref TextRootComponent, so the test is on the data handle: a
   * `<use>` copy of a text element keeps its data on the light entity. `TextRootComponent` and
   * `ComputedTextComponent` mark the same entities, since the text system emplaces the computed
   * component only on a text root, and the draw side selects on the computed one.
   *
   * @param textSpanRoot Text root whose spans this instance paints, or `entt::null` when the
   *   instance is not a span instance.
   * @param dataHandle Handle supplying the instance's data components.
   * @return True when the instance's draw filters what it paints per span.
   */
  bool instancePaintsTextSpans(Entity textSpanRoot, EntityHandle dataHandle) const {
#ifdef DONNER_TEXT_ENABLED
    return textSpanRoot != entt::null || dataHandle.all_of<TextRootComponent>();
#else
    (void)textSpanRoot;
    (void)dataHandle;
    return false;
#endif
  }

  /**
   * @brief Whether an instance whose own style is not `visible` still has spans to paint.
   *
   * `visibility` is inherited but a descendant may set it back to `visible`, and an instance that
   * paints a group of spans would take such a descendant's glyphs with it when suppressed. Those
   * instances survive instead, and their draw drops the hidden spans per span through
   * \ref ClearUnpaintedSpanGlyphs. An instance that paints one element is simply hidden.
   *
   * The subtree scan is a superset of that per-span filter: it answers "some element below this one
   * is visible", not "some visible span below this one has glyphs", so a visible descendant that
   * contributes no glyph keeps the instance alive and its draw then paints nothing. Keeping an
   * empty layer is the safe direction; the exact span set is not resolved until draw time.
   *
   * An entity with no computed style of its own inherits its nearest styled ancestor's visibility,
   * which the walk already covers, so it needs no entry of its own. The walk reads the styles of
   * the copy being instantiated, which for a `<use>` copy are the shadow tree's, while the per-span
   * filter reads the light tree's spans; the two differ only when a selector matches one and not
   * the other.
   *
   * `visible` also gates hit-testing and the bounds of an instance range, so a text root kept alive
   * for a visible span is hit-testable and contributes bounds over the element's laid-out ink, the
   * same coarseness a visible element containing a hidden span already has.
   *
   * @param textSpanRoot Text root whose spans this instance paints, or `entt::null` when the
   *   instance is not a span instance.
   * @param styleEntity Entity supplying the instance's style, and the root of the span subtree.
   * @param dataHandle Handle supplying the instance's data components.
   * @return True when the instance must still be drawn.
   */
  bool hiddenInstancePaintsVisibleSpans(Entity textSpanRoot, Entity styleEntity,
                                        EntityHandle dataHandle) const {
    if (!instancePaintsTextSpans(textSpanRoot, dataHandle)) {
      return false;
    }

    bool anyVisible = false;
    donner::components::ForAllChildrenRecursivePruned(
        EntityHandle(registry_, styleEntity), [&anyVisible](EntityHandle handle) {
          const auto* style = handle.try_get<ComputedStyleComponent>();
          if (style != nullptr && style->properties() &&
              style->properties()->visibility.get().value() == Visibility::Visible) {
            anyVisible = true;
            return false;
          }

          return true;
        });
    return anyVisible;
  }

  struct PreparedTraversalNode {
    Entity styleEntity = entt::null;
    bool traverseChildren = false;
    bool selectSwitchChild = false;
    int layerDepth = 0;
    std::size_t refusedContentsBefore = 0;  ///< Value of \ref refusedContents_ before this node.
    std::size_t lostAnimationsBefore = 0;   ///< Value of \ref lostAnimations_ before this node.
    std::optional<ContextPaintServers> savedContextPaintServers;
  };

  /// Whether \p instance is a part of a text that has content on a refused path.
  bool isInTextWithoutPath(const RenderingInstanceComponent& instance) const {
    const auto* text = instance.textSpanRoot != entt::null
                           ? registry_.try_get<RenderingInstanceComponent>(instance.textSpanRoot)
                           : nullptr;
    return text != nullptr && text->lacksRefusedContent;
  }

  /// Whether \p data is a text that has content on a refused path, or lacks some.
  static bool lacksTextContent(EntityHandle data) {
    const auto* text = data.try_get<ComputedTextComponent>();
    return text != nullptr &&
           (text->lacksContent ||
            std::ranges::any_of(text->spans, &ComputedTextComponent::TextSpan::textPathRefused));
  }

  /// Whether a limit refused the image of \p data, and the size of its box is that of the image.
  bool lacksImageSize(EntityHandle data) const {
    const auto* image = data.try_get<LoadedImageComponent>();
    if (image == nullptr || !image->refusedByLimit) {
      return false;
    }
    const SizedElementProperties size = PresentedSizedElementProperties(registry_, data.entity());
    return !size.width.get() || !size.height.get();
  }

  /// Whether a limit refused content of an element, not of its descendants.
  /// @param style Entity with the computed style of this occurrence of the element.
  /// @param data Entity with the attributes of the element.
  bool isContentRefused(EntityHandle style, EntityHandle data) const {
    return ShapeSystem::geometryHandle(style).all_of<RefusedComputedPathComponent>() ||
           lacksTextContent(data) || lacksImageSize(data) || LacksRefusedValues(style, data) ||
           IsRefusedUse(style, data);
  }

  /// Counts \p instance if a limit refused its content. Its descendants count on their own.
  /// @return The count before that.
  std::size_t countRefusedContent(RenderingInstanceComponent& instance) {
    const bool isRefused =
        documentLostStylesheet_ || isInTextWithoutPath(instance) ||
        isContentRefused(instance.styleHandle(registry_), instance.dataHandle(registry_));
    // INVARIANT: Set this before the spans of a text are entered, because they read it. The value
    // for the descendants is added in `finishTraversalNode`.
    instance.lacksRefusedContent = isRefused;
    instance.lacksReference = documentLostStylesheet_;
    return std::exchange(refusedContents_, refusedContents_ + static_cast<std::size_t>(isRefused));
  }

  /// Whether a limit refused an animation of \p text, of an element in it, or of a path that its
  /// characters are on. Values that they inherit from around the text count if \p withInherited.
  bool lacksTextAnimation(EntityHandle text, bool withInherited) const {
    bool isLost = false;
    donner::components::ForAllChildrenRecursive(text, [&](EntityHandle element) {
      const auto* path = element.try_get<TextPathLaidOutTargetComponent>();
      isLost = isLost || HasLostAnimation(registry_, element.entity(), withInherited) ||
               (path && path->target != entt::null &&
                HasLostAnimation(registry_, path->target, /*withInherited=*/false));
    });
    return isLost;
  }

  /// Whether \p element can lack a value that the element in the document inherits. The content
  /// that a `<use>` shows inherits from the `<use>`, which counts on its own.
  bool canLackInheritedAnimation(EntityHandle element) const {
    if (registry_.view<const LostInheritedAnimationTag>().empty()) {
      return false;
    }
    Entity entity = element.entity();
    while (entity != entt::null && !IsRootOfUseContent(registry_, entity)) {
      entity = registry_.get<donner::components::TreeComponent>(entity).parent();
    }
    return entity == entt::null;
  }

  /// Whether a limit refused an animation of \p element, which can be an instance of the element.
  bool lacksAnimation(EntityHandle element) const {
    if (!HasAnyLostAnimation(registry_)) {
      return false;
    }
    const auto* shadow = element.try_get<ShadowEntityComponent>();
    const EntityHandle data = shadow ? EntityHandle(registry_, shadow->lightEntity) : element;
    const bool withInherited = canLackInheritedAnimation(element);
    return data.all_of<TextRootComponent>()
               ? lacksTextAnimation(data, withInherited)
               : HasLostAnimation(registry_, data.entity(), withInherited);
  }

  /// Counts \p element if it lacks an animation and \p isDrawn. An animation can change whether the
  /// element has an instance, so this does not need one.
  /// @return The count before that.
  std::size_t countLostAnimation(EntityHandle element, bool isDrawn) {
    const bool isLost = isDrawn && lacksAnimation(element);
    return std::exchange(lostAnimations_, lostAnimations_ + static_cast<std::size_t>(isLost));
  }

  Box2d localViewportClip(Entity treeEntity, const Box2d& bounds) const {
    // INVARIANT: Layout reports viewport bounds before the viewBox mapping. Store them in the
    // viewport's own user space, so that each renderer can use its actual surface transform.
    const Transform2d viewportFromContent =
        treeEntity == registry_.ctx().get<SVGDocumentContext>().rootEntity
            ? clipViewportFromDocumentWorld_
            : LayoutSystem().getEntityContentFromEntityTransform(
                  EntityHandle(registry_, treeEntity));
    return viewportFromContent.determinant() != 0.0
               ? viewportFromContent.inverse().transformBox(bounds)
               : Box2d::FromXYWH(0, 0, 0, 0);
  }

  std::optional<Transform2d> tryResolveWorldFromEntityTransform(Entity treeEntity) const {
    const auto& absoluteTransformComponent =
        LayoutSystem().getAbsoluteTransformComponent(EntityHandle(registry_, treeEntity));
    if (!absoluteTransformComponent.valid ||
        (absoluteTransformComponent.worldIsCanvas && !canvasTransformValid_)) {
      return std::nullopt;
    }
    const Transform2d worldFromEntityTransform =
        absoluteTransformComponent.worldFromEntity * (absoluteTransformComponent.worldIsCanvas
                                                          ? canvasFromDocumentWorldTransform_
                                                          : Transform2d());
    if (!isFiniteClipTransform(worldFromEntityTransform)) {
      return std::nullopt;
    }
    return worldFromEntityTransform;
  }

  /// Returns true if \p treeEntity is the instance of a pattern or marker whose content another
  /// element uses. A `<feImage>` that names one draws the element itself, so \ref offscreenRoot_ is
  /// not set then.
  bool isReferencedPatternOrMarker(Entity treeEntity) const {
    return offscreenRoot_ != entt::null &&
           ReferencedPatternOrMarkerRoot(registry_, treeEntity) == offscreenRoot_;
  }

  /// Returns true if `display: none` keeps \p treeEntity and its content from being rendered. It
  /// does not for the content of a referenced pattern, marker, or `<mask>` instance root.
  bool isHiddenByDisplay(EntityHandle dataHandle, Entity treeEntity,
                         const PropertyRegistry& properties) const {
    if (properties.display.get().value() != Display::None) {
      return false;
    }
    const bool isMaskRoot = dataHandle.get<ElementTypeComponent>().type() == ElementType::Mask &&
                            IsInstanceRoot(registry_, treeEntity);
    return !isMaskRoot && !isReferencedPatternOrMarker(treeEntity);
  }

  /// Returns true if \p treeEntity is the instance of a resource element whose content another
  /// element uses. SVG 2 gives conditional processing attributes no effect on these.
  bool isReferencedResource(Entity treeEntity) const {
    if (treeEntity != offscreenRoot_) {
      return isReferencedPatternOrMarker(treeEntity);
    }
    const auto* shadow = registry_.try_get<ShadowEntityComponent>(treeEntity);
    const auto* type =
        registry_.try_get<ElementTypeComponent>(shadow ? shadow->lightEntity : treeEntity);
    return (type && type->type() == ElementType::Mask) || isReferencedPatternOrMarker(treeEntity);
  }

  /// Returns true if the `systemLanguage` and `requiredExtensions` tests of the element that
  /// \p treeEntity is, or is an instance of, pass.
  bool passesConditionalProcessing(Entity treeEntity) const {
    const auto* shadow = registry_.try_get<ShadowEntityComponent>(treeEntity);
    const auto* conditional = registry_.try_get<ConditionalProcessingComponent>(
        shadow ? shadow->lightEntity : treeEntity);
    return !conditional || EvaluateConditionalProcessing(*conditional, conditionalContext());
  }

  std::optional<ResolvedFilterEffect> resolveElementFilter(
      EntityHandle dataHandle, bool hasFilterEffect,
      const std::vector<FilterEffect>& filterEffects) {
    if (!hasFilterEffect || dataHandle.get<ElementTypeComponent>().type() == ElementType::Mask) {
      return std::nullopt;
    }
    return ResolveFilterEffects(dataHandle, filterEffects);
  }

  /// Instantiate one tree entity and retain only the state needed while its
  /// children are traversed. Keeping this large operation out of the recursive
  /// DFS bounds native/WASM call-frame usage on browsers with small stacks.
  std::optional<PreparedTraversalNode> prepareTraversalNode(Entity treeEntity) {
    // INVARIANT: Take the value out, so that it applies to this entity alone. Mask, pattern and
    // marker content is instantiated from inside this function, and it is not a text span of the
    // element that uses it.
    const Entity textSpanRoot = std::exchange(currentTextSpanRoot_, entt::null);

    const auto* shadowEntityComponent = registry_.try_get<ShadowEntityComponent>(treeEntity);
    const Entity styleEntity = treeEntity;
    const EntityHandle dataHandle(
        registry_, shadowEntityComponent ? shadowEntityComponent->lightEntity : treeEntity);
    bool traverseChildren = true;
    std::optional<Box2d> clipRect;
    int layerDepth = 0;
    std::optional<ContextPaintServers> savedContextPaintServers;
    const EntityHandle geometryHandle =
        ShapeSystem::geometryHandle(EntityHandle(registry_, styleEntity));
    // INVARIANT: Resolve the paints and markers of a shape without its refused path too. The
    // renderer needs them to tell whether the shape would be seen.
    const bool isShape =
        geometryHandle.any_of<ComputedPathComponent, RefusedComputedPathComponent>();

    if (!HasRenderableType(dataHandle)) {
      return std::nullopt;
    }

    // SPEC: SVG 2 section 5.6.1 (Conditional processing overview): an element is treated as
    // `display: none` if one of its tests is false. This has no effect on elements that are never
    // rendered but referenced, such as gradients, patterns, markers, masks and clip paths.
    if (!passesConditionalProcessing(treeEntity) && !isReferencedResource(treeEntity)) {
      return std::nullopt;
    }

    // INVARIANT: Elements such as `<mask>` and `<pattern>` draw their content only in shadow trees.
    // Do not resolve a mask or clip path on them in the light tree, or its content is built for an
    // element that draws nothing.
    bool isShadowOnlyInLightTree = false;

    if (const auto* behavior = dataHandle.try_get<RenderingBehaviorComponent>()) {
      if (behavior->behavior == RenderingBehavior::Nonrenderable && !ignoreNonrenderable_) {
        return std::nullopt;
      } else if (behavior->behavior == RenderingBehavior::NoTraverseChildren) {
        traverseChildren = false;
      } else if (behavior->behavior == RenderingBehavior::ShadowOnlyChildren) {
        if (!IsInstanceRoot(registry_, treeEntity)) {
          traverseChildren = false;
          isShadowOnlyInLightTree = true;
        }
      }
    }

    const std::size_t lostAnimationsBefore =
        countLostAnimation(EntityHandle(registry_, treeEntity), !isShadowOnlyInLightTree);

    const auto& styleComponent = registry_.get<ComputedStyleComponent>(styleEntity);
    const auto& properties = *styleComponent.properties();

    if (isHiddenByDisplay(dataHandle, treeEntity, properties)) {
      return std::nullopt;
    }

    if (IsSizedElementEmpty(registry_, treeEntity, dataHandle)) {
      return std::nullopt;
    }

    const std::optional<Transform2d> maybeWorldFromEntityTransform =
        tryResolveWorldFromEntityTransform(treeEntity);
    if (!maybeWorldFromEntityTransform.has_value()) {
      return std::nullopt;
    }
    const Transform2d& worldFromEntityTransform = *maybeWorldFromEntityTransform;

    if (auto maybeClipRect = LayoutSystem().clipRect(EntityHandle(registry_, treeEntity))) {
      const Overflow overflow = styleComponent.properties()->overflow.get().value();

      if (overflow != Overflow::Visible && overflow != Overflow::Auto) {
        ++layerDepth;
        clipRect = localViewportClip(treeEntity, *maybeClipRect);
      }
    }

    auto& instance = registry_.emplace<RenderingInstanceComponent>(styleEntity);
    instance.drawOrder = drawOrder_++;
    instance.feImageFragment = feImageFragment_;
    instance.worldFromEntityTransform = worldFromEntityTransform;

    instance.clipRect = clipRect;
    instance.dataEntity = dataHandle.entity();
    instance.textSpanRoot = textSpanRoot;
    const std::size_t refusedContentsBefore = countRefusedContent(instance);
    // INVARIANT: An element that lost its whole style keeps an instance, which draws nothing, so
    // that the renderer counts the loss.
    instance.visible = !HasOnlyInitialStyle(styleComponent);
    traverseChildren &= instance.visible;

    if (verbose_) {
      std::cout << "Instantiating " << dataHandle.get<ElementTypeComponent>().type() << " ";

      if (const auto* idComponent = dataHandle.try_get<IdComponent>()) {
        std::cout << "id=" << idComponent->id() << " ";
      }

      std::cout << dataHandle.entity();
      if (instance.isShadow(registry_)) {
        std::cout << " (shadow " << styleEntity << ")";
      }

      std::cout << "\n";
    }

    static const std::vector<FilterEffect> kNoFilterEffects;
    const std::vector<FilterEffect>* storedFilter = properties.filter.getStoredValue();
    const std::vector<FilterEffect>& filterEffects =
        storedFilter != nullptr ? *storedFilter : kNoFilterEffects;
    const bool hasFilterEffect = !filterEffects.empty();

    if (properties.visibility.get().value() != Visibility::Visible) {
      instance.visible = hiddenInstancePaintsVisibleSpans(textSpanRoot, styleEntity, dataHandle);
    }

    instance.resolvedFilter = resolveElementFilter(dataHandle, hasFilterEffect, filterEffects);

    if (!isShadowOnlyInLightTree) {
      if (const ClipPath* clip = properties.clipPath.getStoredValue()) {
        instantiateClipPath(dataHandle, styleEntity, instance, *clip);
      }

      instantiateMask(styleEntity, instance, properties);
    }

    // INVARIANT: Resolve fill and stroke before the markers, whose content can inherit them through
    // `context-fill` and `context-stroke`.
    const ShadowTreeComponent* shadowTree = dataHandle.try_get<ShadowTreeComponent>();
    const bool setsContextColors = shadowTree && shadowTree->setsContextColors;

    LostPaints lostPaints;
    if (setsContextColors ||
        (instance.visible && (isShape || dataHandle.all_of<ComputedTextComponent>() ||
                              instance.textSpanRoot != entt::null))) {
      const EntityHandle styleHandle(registry_, styleEntity);
      if (auto fill = properties.fill.get()) {
        instance.resolvedFill =
            resolvePaint(ShadowBranchType::OffscreenFill, styleHandle, fill.value(),
                         instance.worldFromEntityTransform, styleComponent.externalFill);
      }

      if (auto stroke = properties.stroke.get()) {
        instance.resolvedStroke =
            resolvePaint(ShadowBranchType::OffscreenStroke, styleHandle, stroke.value(),
                         instance.worldFromEntityTransform, styleComponent.externalStroke);
      }

      resolveSpanContextPaints(dataHandle, instance);
      lostPaints = findLostPaints(properties, setsContextColors, instance);

      if (setsContextColors) {
        instance.contentStagesPaint = !hasFilterEffect;
        savedContextPaintServers = contextPaintServers_;
        contextPaintServers_.contextFill = instance.resolvedFill;
        contextPaintServers_.contextStroke = instance.resolvedStroke;
        contextPaintServers_.lost = lostPaints;
        contextPaintServers_.worldFromContextTransform = instance.worldFromEntityTransform;
        contextPaintServers_.lacksRefusedContent = false;
        contextPaintServers_.contextBounds =
            computeSubtreeContextBounds(treeEntity, contextPaintServers_.lacksRefusedContent);
        if (verbose_) {
          std::cout << "Context bounds for " << treeEntity << ": "
                    << contextPaintServers_.contextBounds << "\n";
        }
        contextPaintServers_.resolveAtDrawTime = false;
      }
    }

    if (isShape) {
      // SPEC: SVG 2 section 13.2 (Specifying paint): the shape that references a marker is the
      // context element of the marker's content.
      const ContextPaintServers savedForMarkers = contextPaintServers_;
      contextPaintServers_.contextFill = instance.resolvedFill;
      contextPaintServers_.contextStroke = instance.resolvedStroke;
      contextPaintServers_.lost = lostPaints;
      contextPaintServers_.worldFromContextTransform = instance.worldFromEntityTransform;
      contextPaintServers_.contextBounds = PreparedPathBounds(geometryHandle);
      contextPaintServers_.lacksRefusedContent = false;
      contextPaintServers_.resolveAtDrawTime = true;

      const bool ownsMarkerResolutionSession = activeMarkerStack_.empty();
      if (ownsMarkerResolutionSession) {
        cyclicMarkerReferences_.clear();
      }

      if (properties.markerStart.get()) {
        if (auto resolved = resolveMarker(dataHandle, EntityHandle(registry_, styleEntity),
                                          properties.markerStart.get().value(),
                                          ShadowBranchType::OffscreenMarkerStart);
            resolved.valid()) {
          instance.markerStart = resolved;
        }
      }

      if (properties.markerMid.get()) {
        if (auto resolved = resolveMarker(dataHandle, EntityHandle(registry_, styleEntity),
                                          properties.markerMid.get().value(),
                                          ShadowBranchType::OffscreenMarkerMid);
            resolved.valid()) {
          instance.markerMid = resolved;
        }
      }

      if (properties.markerEnd.get()) {
        if (auto resolved = resolveMarker(dataHandle, EntityHandle(registry_, styleEntity),
                                          properties.markerEnd.get().value(),
                                          ShadowBranchType::OffscreenMarkerEnd);
            resolved.valid()) {
          instance.markerEnd = resolved;
        }
      }

      if (ownsMarkerResolutionSession) {
        cyclicMarkerReferences_.clear();
      }
      findLostMarkers(properties, instance);

      contextPaintServers_ = savedForMarkers;
    }

    if (properties.opacity.get().value() < 1.0) {
      instance.isolatedLayer = true;
      ++layerDepth;
    }

    if (instance.resolvedFilter) {
      instance.isolatedLayer = true;
      ++layerDepth;
    }

    if (instance.hasClipPath()) {
      instance.isolatedLayer = true;
      ++layerDepth;
    }

    if (instance.mask) {
      instance.isolatedLayer = true;
      layerDepth += 2;
    }

    if (properties.mixBlendMode.get().value() != MixBlendMode::Normal ||
        properties.isolation.get().value() == Isolation::Isolate) {
      instance.isolatedLayer = true;
      ++layerDepth;
    }

    lastRenderedEntity_ = styleEntity;

    return PreparedTraversalNode{
        .styleEntity = styleEntity,
        .traverseChildren = traverseChildren,
        .selectSwitchChild = dataHandle.get<ElementTypeComponent>().type() == ElementType::Switch,
        .layerDepth = layerDepth,
        .refusedContentsBefore = refusedContentsBefore,
        .lostAnimationsBefore = lostAnimationsBefore,
        .savedContextPaintServers = std::move(savedContextPaintServers),
    };
  }

  /// Resolves the reference of a `fill` or `stroke` to an element of this document, or to the copy
  /// of a gradient in another document.
  std::optional<ResolvedReference> resolvePaintServerReference(const Reference& reference) {
    if (auto resolved = reference.resolve(registry_)) {
      return resolved;
    }
    return ImportedGradients::Acquire(registry_, reference, warningSink_);
  }

  /// Whether the element that \p styleEntity shows has a `mask` attribute that found no room, and
  /// no other mask in its computed style \p properties.
  bool lacksMaskAttribute(Entity styleEntity, const PropertyRegistry& properties) const {
    const auto* shadow = registry_.try_get<ShadowEntityComponent>(styleEntity);
    const auto* local =
        registry_.try_get<StyleComponent>(shadow != nullptr ? shadow->lightEntity : styleEntity);
    return local != nullptr && local->lacksMask(properties);
  }

#ifdef DONNER_TEXT_ENABLED
  /// True when this text content element declares an effect that needs its own rendering layer.
  bool textSpanDeclaresEffect(Entity entity) const {
    const auto* style = registry_.try_get<ComputedStyleComponent>(entity);
    if (!style || !style->properties()) {
      return false;
    }

    const auto& properties = *style->properties();
    const std::vector<FilterEffect>* filterEffects = properties.filter.getStoredValue();
    return properties.clipPath.getStoredValue() != nullptr || properties.hasMaskLayers() ||
           lacksMaskAttribute(entity, properties) ||
           (filterEffects != nullptr && !filterEffects->empty());
  }

  /// True when two optional context remaps describe the exact same coordinate mapping.
  static bool SameContextRemap(const std::optional<PaintContextRemap>& lhs,
                               const std::optional<PaintContextRemap>& rhs) {
    if (!lhs.has_value() || !rhs.has_value()) {
      return !lhs.has_value() && !rhs.has_value();
    }
    return lhs->resolveAtDrawTime == rhs->resolveAtDrawTime &&
           lhs->seededFromStroke == rhs->seededFromStroke &&
           lhs->contextBounds == rhs->contextBounds &&
           lhs->entityFromContextTransform == rhs->entityFromContextTransform;
  }

  /// True when \p ownPaint and \p candidate stage the exact same pattern tile on this instance.
  static bool SameResolvedPattern(const ResolvedPaintServer& ownPaint,
                                  const PaintResolvedReference& candidate) {
    const auto* ownRef = std::get_if<PaintResolvedReference>(&ownPaint);
    if (ownRef == nullptr ||
        ownRef->reference.handle.entity() != candidate.reference.handle.entity() ||
        ownRef->subtreeInfo.has_value() != candidate.subtreeInfo.has_value()) {
      return false;
    }
    return SameContextRemap(ownRef->contextRemap, candidate.contextRemap);
  }

  /// True when \p ownPaint stages \p pattern directly (without a context remap).
  static bool OwnDirectPatternMatches(const ResolvedPaintServer& ownPaint, Entity pattern) {
    const auto* ownRef = std::get_if<PaintResolvedReference>(&ownPaint);
    return ownRef != nullptr && !ownRef->contextRemap.has_value() &&
           ownRef->reference.handle.entity() == pattern &&
           ownRef->reference.handle.all_of<ComputedPatternComponent>();
  }

  /// One walk over the text content a text-painting instance draws.
  struct TextSpanWalk {
    bool claimsEffectSpans = false;  ///< Give outermost effect spans their own instances.
    bool collectsPatterns = false;   ///< Record the patterns of the spans' own paint.
    ResolvedPaintServer ownFill = PaintServer::None();
    ResolvedPaintServer ownStroke = PaintServer::None();
    ResolvedPaintServer spanContextFill = PaintServer::None();
    ResolvedPaintServer spanContextStroke = PaintServer::None();
    std::vector<SpanPatternPaint> patterns;
    /// Sorted (pattern, source, kind) keys already in \ref patterns, so the walk stays bounded.
    std::vector<std::uint64_t> recorded;
    std::vector<Entity> effectSpans;
    bool lacksReference = false;  ///< Whether a limit refused the paint of a span.
  };

  static bool InsertRecordedKey(std::vector<std::uint64_t>& recorded, std::uint64_t key) {
    const auto it = std::lower_bound(recorded.begin(), recorded.end(), key);
    if (it != recorded.end() && *it == key) {
      return false;
    }
    recorded.insert(it, key);
    return true;
  }

  /// Instantiates a span pattern's offscreen subtree from \p styleEntity first (for occurrence-only
  /// `<use>` styles), falling back to \p dataEntity when distinct (for marker shadow subtrees).
  std::optional<SubtreeInfo> instantiateSpanPatternSubtree(Entity styleEntity, Entity dataEntity,
                                                           ShadowBranchType branch) {
    if (auto subtree = instantiateOffscreenSubtree(EntityHandle(registry_, styleEntity), branch)) {
      return subtree;
    }
    if (styleEntity != dataEntity) {
      return instantiateOffscreenSubtree(EntityHandle(registry_, dataEntity), branch);
    }
    return std::nullopt;
  }

  /// Resolves the pattern \p resolvedRef of a text span and instantiates its content. An active
  /// pattern closes a cycle and has no content here. Past the nesting limit, the content is
  /// refused.
  PaintResolvedReference resolveSpanPattern(Entity styleEntity, Entity dataEntity,
                                            ShadowBranchType branch,
                                            const PaintServer::ElementReference& ref,
                                            const ResolvedReference& resolvedRef) {
    const Entity pattern = resolvedRef.handle.entity();
    const bool isCycle = activePatternElements_.contains(pattern);
    if (isCycle || isAtOffscreenReferenceLimit()) {
      return PaintResolvedReference{resolvedRef, ref.fallback, std::nullopt, std::nullopt,
                                    /*contentRefused=*/!isCycle};
    }
    activePatternElements_.insert(pattern);
    auto subtree = instantiateSpanPatternSubtree(styleEntity, dataEntity, branch);
    activePatternElements_.erase(pattern);
    const bool refused =
        !subtree && (isOffscreenTreeRefused(EntityHandle(registry_, styleEntity), branch) ||
                     isOffscreenTreeRefused(EntityHandle(registry_, dataEntity), branch));
    return PaintResolvedReference{resolvedRef, ref.fallback, std::move(subtree), std::nullopt,
                                  refused};
  }

  /// Records a direct `url(#...)` pattern reference on a text span. A gradient in another document
  /// is imported here, because spans resolve their paint again while they are drawn.
  void collectDirectSpanPattern(Entity styleEntity, Entity dataEntity, bool forStroke,
                                ShadowBranchType branch,
                                const PaintServer::ElementReference& elementRef,
                                TextSpanWalk& walk) {
    const auto resolved = resolvePaintServerReference(elementRef.reference);
    if (!resolved || !IsValidPaintServer(resolved->handle) ||
        !resolved->handle.all_of<ComputedPatternComponent>()) {
      return;
    }
    const ResolvedPaintServer& ownPaint = forStroke ? walk.ownStroke : walk.ownFill;
    const Entity pattern = resolved->handle.entity();
    if (OwnDirectPatternMatches(ownPaint, pattern) ||
        walk.patterns.size() >= kMaxSpanPatternPaints ||
        !InsertRecordedKey(walk.recorded,
                           SpanPatternKey(pattern, forStroke, SpanPatternSource::OwnReference))) {
      return;
    }
    walk.patterns.push_back(
        SpanPatternPaint{resolveSpanPattern(styleEntity, dataEntity, branch, elementRef, *resolved),
                         forStroke, SpanPatternSource::OwnReference});
  }

  /// Records a `context-fill` or `context-stroke` pattern reference on a text span.
  void collectContextSpanPattern(bool forStroke, SpanPatternSource source,
                                 const ResolvedPaintServer& contextPaint, TextSpanWalk& walk) {
    const auto* contextRef = std::get_if<PaintResolvedReference>(&contextPaint);
    if (contextRef == nullptr || contextRef->reference.handle.registry() != &registry_ ||
        !contextRef->reference.handle.all_of<ComputedPatternComponent>()) {
      return;
    }
    const ResolvedPaintServer& ownPaint = forStroke ? walk.ownStroke : walk.ownFill;
    const Entity pattern = contextRef->reference.handle.entity();
    if (SameResolvedPattern(ownPaint, *contextRef) ||
        walk.patterns.size() >= kMaxSpanPatternPaints ||
        !InsertRecordedKey(walk.recorded, SpanPatternKey(pattern, forStroke, source))) {
      return;
    }
    walk.patterns.push_back(SpanPatternPaint{*contextRef, forStroke, source});
  }

  /// Whether a limit refused the paint server of \p paint, which a text span uses, or a part of it
  /// other than the content of a pattern.
  bool isSpanPaintLost(const PaintServer& paint, const TextSpanWalk& walk) {
    if (paint.is<PaintServer::ContextFill>()) {
      return isPaintLost(paint, walk.spanContextFill);
    }
    if (paint.is<PaintServer::ContextStroke>()) {
      return isPaintLost(paint, walk.spanContextStroke);
    }
    if (!paint.is<PaintServer::ElementReference>()) {
      return false;
    }
    const Reference& reference = paint.get<PaintServer::ElementReference>().reference;
    const std::optional<ResolvedReference> resolved = resolvePaintServerReference(reference);
    return resolved ? LacksPaintServerValues(resolved->handle)
                    : IsReferenceLost(registry_, reference);
  }

  void collectSpanPaintPattern(Entity styleEntity, Entity dataEntity, bool forStroke,
                               ShadowBranchType branch, const PaintServer& paint,
                               TextSpanWalk& walk) {
    walk.lacksReference = walk.lacksReference || isSpanPaintLost(paint, walk);
    if (paint.is<PaintServer::ElementReference>()) {
      collectDirectSpanPattern(styleEntity, dataEntity, forStroke, branch,
                               paint.get<PaintServer::ElementReference>(), walk);
      return;
    }
    if (paint.is<PaintServer::ContextFill>()) {
      collectContextSpanPattern(forStroke, SpanPatternSource::ContextFill, walk.spanContextFill,
                                walk);
      return;
    }
    if (paint.is<PaintServer::ContextStroke>()) {
      collectContextSpanPattern(forStroke, SpanPatternSource::ContextStroke, walk.spanContextStroke,
                                walk);
    }
  }

  void collectPseudoPaintPair(Entity styleRootEntity, Entity textRootDataEntity,
                              const PropertyRegistry& props, bool checkFill, bool checkStroke,
                              ShadowBranchType fillBranch, ShadowBranchType strokeBranch,
                              TextSpanWalk& walk) {
    if (checkFill) {
      if (const auto fill = props.fill.get()) {
        collectSpanPaintPattern(styleRootEntity, textRootDataEntity, /*forStroke=*/false,
                                fillBranch, *fill, walk);
      }
    }
    if (checkStroke) {
      if (const auto stroke = props.stroke.get()) {
        collectSpanPaintPattern(styleRootEntity, textRootDataEntity, /*forStroke=*/true,
                                strokeBranch, *stroke, walk);
      }
    }
  }

  /// Returns the cached set of participating `::first-letter` source entities for
  /// \p textRootDataEntity, or null if no `ComputedTextComponent` exists yet. The returned pointer
  /// aliases `firstLetterSourceCache_` and must not outlive this instantiator.
  const std::unordered_set<Entity>* firstLetterSourcesForRoot(Entity textRootDataEntity)
      UTILS_LIFETIME_BOUND {
    const auto* computed = registry_.try_get<ComputedTextComponent>(textRootDataEntity);
    if (computed == nullptr) {
      return nullptr;
    }
    auto [it, inserted] = firstLetterSourceCache_.try_emplace(textRootDataEntity);
    if (inserted) {
      for (const auto& span : computed->spans) {
        if (span.hasFirstLetterPseudoStyle) {
          it->second.insert(span.sourceEntity);
        }
      }
    }
    return &it->second;
  }

  void collectOccurrenceDescendantFirstLetterPatterns(
      Entity parent, Entity styleRootEntity, Entity textRootDataEntity,
      const ComputedTextPseudoStylesComponent& pseudo,
      const ComputedTextComponent::TextSpan::PseudoPropertyMask& allMask,
      const std::unordered_set<Entity>* participatingSources, TextSpanWalk& walk) {
    if (walk.patterns.size() >= kMaxSpanPatternPaints) {
      return;
    }
    for (Entity cur = registry_.get<donner::components::TreeComponent>(parent).firstChild();
         cur != entt::null;
         cur = registry_.get<donner::components::TreeComponent>(cur).nextSibling()) {
      const auto* shadow = registry_.try_get<ShadowEntityComponent>(cur);
      const Entity dataCur = shadow != nullptr ? shadow->lightEntity : cur;
      const auto* occStyle = registry_.try_get<ComputedStyleComponent>(cur);
      if (occStyle != nullptr && occStyle->properties() &&
          occStyle->properties()->display.get().value() != Display::None &&
          (participatingSources == nullptr || participatingSources->contains(dataCur))) {
        StyleSystem::OccurrencePseudoMetadata letterMeta;
        const std::optional<PropertyRegistry> occFirstLetter =
            StyleSystem::tryResolveOccurrencePseudoStyle(
                registry_, textRootDataEntity, dataCur, cur, *occStyle->properties(),
                /*hasFirstLine=*/pseudo.firstLineRaw != nullptr, /*hasFirstLetter=*/true, allMask,
                allMask, &letterMeta);
        if (occFirstLetter.has_value()) {
          collectPseudoPaintPair(cur, dataCur, *occFirstLetter, letterMeta.overridesFill,
                                 letterMeta.overridesStroke,
                                 ShadowBranchType::OffscreenFirstLetterFill,
                                 ShadowBranchType::OffscreenFirstLetterStroke, walk);
        }
      }
      collectOccurrenceDescendantFirstLetterPatterns(cur, styleRootEntity, textRootDataEntity,
                                                     pseudo, allMask, participatingSources, walk);
    }
  }

  void collectOccurrenceFirstLetterPatterns(
      Entity styleRootEntity, Entity textRootDataEntity, const PropertyRegistry& occProperties,
      const ComputedTextPseudoStylesComponent& pseudo,
      const ComputedTextComponent::TextSpan::PseudoPropertyMask& allMask, TextSpanWalk& walk) {
    const std::unordered_set<Entity>* participatingSources =
        firstLetterSourcesForRoot(textRootDataEntity);
    if (participatingSources == nullptr || participatingSources->contains(textRootDataEntity)) {
      StyleSystem::OccurrencePseudoMetadata letterMeta;
      const std::optional<PropertyRegistry> occFirstLetter =
          StyleSystem::tryResolveOccurrencePseudoStyle(
              registry_, textRootDataEntity, textRootDataEntity, styleRootEntity, occProperties,
              /*hasFirstLine=*/pseudo.firstLineRaw != nullptr, /*hasFirstLetter=*/true, allMask,
              allMask, &letterMeta);
      if (occFirstLetter.has_value()) {
        collectPseudoPaintPair(styleRootEntity, textRootDataEntity, *occFirstLetter,
                               letterMeta.overridesFill, letterMeta.overridesStroke,
                               ShadowBranchType::OffscreenFirstLetterFill,
                               ShadowBranchType::OffscreenFirstLetterStroke, walk);
      }
    }
    if (participatingSources == nullptr || !participatingSources->empty()) {
      collectOccurrenceDescendantFirstLetterPatterns(styleRootEntity, styleRootEntity,
                                                     textRootDataEntity, pseudo, allMask,
                                                     participatingSources, walk);
    }
  }

  void collectOccurrencePseudoPatterns(Entity styleRootEntity, Entity textRootDataEntity,
                                       const ComputedTextPseudoStylesComponent& pseudo,
                                       TextSpanWalk& walk) {
    const auto* occStyle = registry_.try_get<ComputedStyleComponent>(styleRootEntity);
    if (occStyle == nullptr || !occStyle->properties()) {
      return;
    }
    const ComputedTextComponent::TextSpan::PseudoPropertyMask& paintMask = PseudoPaintOnlyMask();
    const ComputedTextComponent::TextSpan::PseudoPropertyMask emptyMask;
    const bool lineMayUsePattern =
        pseudo.firstLineRaw && HasPotentialPseudoPatternPaint(*pseudo.firstLineRaw);
    if (lineMayUsePattern) {
      StyleSystem::OccurrencePseudoMetadata lineMeta;
      const std::optional<PropertyRegistry> occFirstLine =
          StyleSystem::tryResolveOccurrencePseudoStyle(
              registry_, textRootDataEntity, textRootDataEntity, styleRootEntity,
              *occStyle->properties(), /*hasFirstLine=*/true, /*hasFirstLetter=*/false, paintMask,
              emptyMask, &lineMeta);
      if (occFirstLine.has_value()) {
        collectPseudoPaintPair(styleRootEntity, textRootDataEntity, *occFirstLine,
                               lineMeta.overridesFill, lineMeta.overridesStroke,
                               ShadowBranchType::OffscreenFirstLineFill,
                               ShadowBranchType::OffscreenFirstLineStroke, walk);
      }
    }
    if (pseudo.firstLetterRaw &&
        (lineMayUsePattern || HasPotentialPseudoPatternPaint(*pseudo.firstLetterRaw))) {
      collectOccurrenceFirstLetterPatterns(styleRootEntity, textRootDataEntity,
                                           *occStyle->properties(), pseudo, paintMask, walk);
    }
  }

  /// Records any pattern referenced by `::first-line` or `::first-letter` pseudo-element paints
  /// for the text root owning \p walkRoot so its tile is staged before drawing.
  void collectPseudoSpanPatterns(Entity walkRoot, Entity textSpanRoot, TextSpanWalk& walk) {
    const Entity textRootStyle = textSpanRoot != entt::null ? textSpanRoot : walkRoot;
    const auto* rootShadow = registry_.try_get<ShadowEntityComponent>(textRootStyle);
    const Entity textRootData = rootShadow != nullptr ? rootShadow->lightEntity : textRootStyle;
    const auto* pseudo = registry_.try_get<ComputedTextPseudoStylesComponent>(textRootData);
    if (pseudo == nullptr) {
      return;
    }
    if (rootShadow != nullptr) {
      collectOccurrencePseudoPatterns(textRootStyle, textRootData, *pseudo, walk);
      return;
    }
    if (pseudo->firstLine) {
      collectPseudoPaintPair(
          textRootData, textRootData, *pseudo->firstLine, pseudo->firstLine->fill.isSpecified(),
          pseudo->firstLine->stroke.isSpecified(), ShadowBranchType::OffscreenFirstLineFill,
          ShadowBranchType::OffscreenFirstLineStroke, walk);
    }
    if (pseudo->firstLetter) {
      collectPseudoPaintPair(
          textRootData, textRootData, *pseudo->firstLetter, pseudo->firstLetter->fill.isSpecified(),
          pseudo->firstLetter->stroke.isSpecified(), ShadowBranchType::OffscreenFirstLetterFill,
          ShadowBranchType::OffscreenFirstLetterStroke, walk);
    }
  }

  /// Records the pattern that \p styleEntity's own fill or stroke references (directly or via
  /// `context-fill` / `context-stroke`) in \p walk, and instantiates its tile content if needed,
  /// unless the instance's own paint or an earlier span of the walk already stages that exact
  /// pattern for the same kind of paint.
  void collectSpanPattern(Entity styleEntity, Entity dataEntity, bool forStroke,
                          TextSpanWalk& walk) {
    const auto* style = registry_.try_get<ComputedStyleComponent>(styleEntity);
    if (style == nullptr || !style->properties()) {
      return;
    }
    const std::optional<PaintServer> paint =
        StyleSystem::localPaintForInstantiation(*style, forStroke);
    if (!paint.has_value()) {
      return;
    }
    const ShadowBranchType branch =
        forStroke ? ShadowBranchType::OffscreenStroke : ShadowBranchType::OffscreenFill;
    collectSpanPaintPattern(styleEntity, dataEntity, forStroke, branch, *paint, walk);
  }

  /// The elements whose paint is the paint of the lines at \p span, from \p span outwards: each
  /// element with a decoration, or the text element for one above it. Empty if there are more than
  /// a span can show, because the span then shows none of them.
  std::vector<Entity> decorationPaintElements(Entity span) const {
    std::vector<Entity> elements;
    Entity nearestText = span;
    for (Entity cur = span; cur != entt::null;
         cur = registry_.get<donner::components::TreeComponent>(cur).parent()) {
      if (registry_.all_of<TextComponent>(cur)) {
        nearestText = cur;
      }
      const auto* style = registry_.try_get<ComputedStyleComponent>(cur);
      if (style == nullptr || !style->properties() ||
          !hasDrawableDecoration(style->properties()->textDecoration.get().value())) {
        continue;
      }
      if (elements.size() == TextDecorationData::kMaximumOrigins) {
        return {};
      }
      elements.push_back(nearestText);
    }
    return elements;
  }

  /// The box of the text \p textRoot, or an empty box if it has none. The box of a text is measured
  /// once per render tree, because the spans of one text follow each other.
  const Box2d& decoratedTextBox(Entity textRoot) UTILS_LIFETIME_BOUND {
    if (!decoratedTextBox_ || decoratedTextBox_->first != textRoot) {
      decoratedTextBox_.emplace(
          textRoot, textObjectBoundsInLocalSpace(textRoot, EntityHandle(registry_, textRoot))
                        .value_or(Box2d()));
    }
    return decoratedTextBox_->second;
  }

  /// Makes the box of the text \p textRoot the object bounding box of the pattern in \p paint, in
  /// place of the box of the span that the instance draws.
  void resolvePatternInTextBox(SpanPatternPaint& paint, Entity textRoot) {
    PaintResolvedReference& reference = paint.reference;
    const auto& pattern = reference.reference.handle.get<ComputedPatternComponent>();
    if (reference.contextRemap.has_value() ||
        (pattern.patternUnits != PatternUnits::ObjectBoundingBox &&
         pattern.patternContentUnits != PatternContentUnits::ObjectBoundingBox)) {
      return;
    }
    // SPEC: SVG 2, section 11.2: objectBoundingBox units are relative to the entire text element,
    // even for a paint that only a part of the text shows.
    reference.contextRemap = PaintContextRemap{decoratedTextBox(textRoot), Transform2d()};
  }

  /// Records in \p walk the patterns of the lines at \p span, a span of the text \p textRoot. It
  /// has an instance of its own and so cannot use the tiles of the elements around it. Does nothing
  /// if \p textRoot is null, because \p span is then a whole text.
  void collectDecorationPatterns(Entity span, Entity textRoot, TextSpanWalk& walk) {
    if (textRoot == entt::null) {
      return;
    }
    for (const Entity element : decorationPaintElements(span)) {
      for (const bool forStroke : {false, true}) {
        if (decorationPatternCount_ >= kMaxDecorationPatternPaints) {
          return;
        }
        const std::size_t before = walk.patterns.size();
        collectSpanPattern(element, element, forStroke, walk);
        if (walk.patterns.size() > before) {
          ++decorationPatternCount_;
          resolvePatternInTextBox(walk.patterns.back(), textRoot);
        }
      }
    }
  }

  bool isSpanOccurrenceHidden(Entity cur, Entity dataCur, bool parentHidden) const {
    if (cur != dataCur) {
      if (const auto* style = registry_.try_get<ComputedStyleComponent>(cur);
          style != nullptr && style->properties() &&
          style->properties()->display.get().value() == Display::None) {
        return true;
      }
    }
    return IsTextHidden(EntityHandle(registry_, dataCur), parentHidden, conditionalContext());
  }

  /// Visit the text content below \p root for \p walk. Content that the text system hides, by
  /// its own state or an ancestor's (\p rootHidden), paints no glyphs, so its paint records no
  /// pattern.
  void walkTextSpans(Entity root, TextSpanWalk& walk, bool rootHidden = false) {
    struct WalkFrame {
      Entity entity = entt::null;
      bool parentHidden = false;
    };
    std::vector<WalkFrame> stack;
    const auto pushChildren = [&](Entity parent, bool parentHidden) {
      const auto& tree = registry_.get<donner::components::TreeComponent>(parent);
      for (Entity child = tree.lastChild(); child != entt::null;
           child = registry_.get<donner::components::TreeComponent>(child).previousSibling()) {
        stack.push_back({child, parentHidden});
      }
    };

    pushChildren(root, rootHidden);
    while (!stack.empty()) {
      const WalkFrame frame = stack.back();
      stack.pop_back();
      const Entity cur = frame.entity;
      if (walk.claimsEffectSpans && textSpanDeclaresEffect(cur)) {
        walk.effectSpans.push_back(cur);
        continue;
      }
      const auto* shadow = registry_.try_get<ShadowEntityComponent>(cur);
      const Entity dataCur = shadow != nullptr ? shadow->lightEntity : cur;
      const bool hidden = isSpanOccurrenceHidden(cur, dataCur, frame.parentHidden);
      if (walk.collectsPatterns && !hidden) {
        collectSpanPattern(cur, dataCur, /*forStroke=*/false, walk);
        collectSpanPattern(cur, dataCur, /*forStroke=*/true, walk);
      }
      pushChildren(cur, hidden);
    }
  }

  /**
   * Walk the text content that the instance of \p treeEntity paints, once, when it paints text.
   *
   * A \ref xml_text element renders as a unit, so its descendants are never reached by the
   * ordinary traversal. For a \ref xml_text root in the light tree, each outermost \ref xml_tspan
   * or \ref xml_textPath that declares `clip-path`, `mask`, or `filter` gets its own rendering
   * instance, so the driver wraps that span's glyphs in the effect's layer. Recursion stops at
   * such a span: its instance paints the spans below it, and an effect nested inside another
   * span's effect would need nested layers, which the span instance does not provide yet.
   *
   * When the instance's paint is resolved, the walk also instantiates the tile content of each
   * distinct pattern that a span's own fill or stroke references other than the instance's own,
   * recorded in \ref RenderingInstanceComponent::spanPatternPaints. For an effect span it adds the
   * patterns of the decorations that elements around the span declare. That content is instantiated
   * before the effect span instances, right after the instance's own paint content, which is the
   * order in which the driver renders the tiles. Text whose spans reference no other pattern
   * records nothing.
   *
   * @param treeEntity The entity just instantiated.
   */
  std::vector<Entity> collectTextSpanEffects(Entity treeEntity) {
    const auto* instance = registry_.try_get<RenderingInstanceComponent>(treeEntity);
    if (instance == nullptr) {
      return {};
    }
    if (HasOnlyInitialStyle(registry_.get<ComputedStyleComponent>(treeEntity))) {
      return {};
    }
    const EntityHandle dataHandle = instance->dataHandle(registry_);
    TextSpanWalk walk;
    walk.claimsEffectSpans = registry_.all_of<TextRootComponent>(treeEntity);
    if (!walk.claimsEffectSpans && instance->textSpanRoot == entt::null &&
        !dataHandle.all_of<ComputedTextComponent>()) {
      return {};
    }
    walk.collectsPatterns = instance->visible;
    const Entity textSpanRoot = instance->textSpanRoot;
    walk.ownFill = instance->resolvedFill;
    walk.ownStroke = instance->resolvedStroke;
    walk.spanContextFill = instance->spanContextFill;
    walk.spanContextStroke = instance->spanContextStroke;
    const Entity walkRoot =
        registry_.all_of<ShadowEntityComponent>(treeEntity) ? treeEntity : dataHandle.entity();
    if (walk.collectsPatterns) {
      collectPseudoSpanPatterns(walkRoot, textSpanRoot, walk);
    }
    walkTextSpans(walkRoot, walk);
    if (walk.collectsPatterns) {
      collectDecorationPatterns(walkRoot, textSpanRoot, walk);
    }

    // INVARIANT: The walk can add instances, so do not use the earlier one.
    auto& textInstance = registry_.get<RenderingInstanceComponent>(treeEntity);
    textInstance.lacksReference = textInstance.lacksReference || walk.lacksReference;
    if (!walk.patterns.empty()) {
      textInstance.spanPatternPaints = std::move(walk.patterns);
    }
    return std::move(walk.effectSpans);
  }
#endif

  /// Resolves fill and stroke paint servers for filtered elements (such as `<g>`) whose own
  /// geometry did not trigger paint resolution in `prepareTraversalNode`, so `FillPaint` and
  /// `StrokePaint` filter inputs have their resolved paints and pattern subtrees ready.
  void resolveFilterPaintInputsIfNeeded(Entity styleEntity) {
    const auto& initialInstance = registry_.get<RenderingInstanceComponent>(styleEntity);
    if (!initialInstance.resolvedFilter.has_value()) {
      return;
    }
    const EntityHandle styleHandle(registry_, styleEntity);
    const auto& styleComponent = registry_.get<ComputedStyleComponent>(styleEntity);
    const PropertyRegistry& properties = *styleComponent.properties();
    const Transform2d worldFromEntity = initialInstance.worldFromEntityTransform;

    if (std::holds_alternative<PaintServer::None>(initialInstance.resolvedFill)) {
      if (auto fill = properties.fill.get()) {
        ResolvedPaintServer resolved =
            resolvePaint(ShadowBranchType::OffscreenFill, styleHandle, fill.value(),
                         worldFromEntity, styleComponent.externalFill);
        registry_.get<RenderingInstanceComponent>(styleEntity).resolvedFill = std::move(resolved);
      }
    }
    if (std::holds_alternative<PaintServer::None>(
            registry_.get<RenderingInstanceComponent>(styleEntity).resolvedStroke)) {
      if (auto stroke = properties.stroke.get()) {
        ResolvedPaintServer resolved =
            resolvePaint(ShadowBranchType::OffscreenStroke, styleHandle, stroke.value(),
                         worldFromEntity, styleComponent.externalStroke);
        registry_.get<RenderingInstanceComponent>(styleEntity).resolvedStroke = std::move(resolved);
      }
    }
  }

  /**
   * Traverse a tree, instantiating each entity in the tree.
   *
   * @param treeEntity Current entity in the tree or shadow tree.
   * @param lastRenderedEntityIfSubtree Optional, entity of the last rendered element if this is a
   *   subtree.
   */
  struct TraversalFrame {
    Entity treeEntity = entt::null;
    Entity* lastRenderedEntityIfSubtree = nullptr;
    PreparedTraversalNode prepared;
    Entity nextChild = entt::null;
    bool childrenInitialized = false;
    bool childrenDone = false;
#ifdef DONNER_TEXT_ENABLED
    std::vector<Entity> effectSpans;
    std::size_t nextEffectSpan = 0;
#endif
  };

  std::optional<Entity> takeIsolatedSpineChild(Entity treeEntity,
                                               std::optional<Entity> requiredChild = std::nullopt) {
    if (!onIsolatedSpine_ || isolatedSpineIndex_ + 1 >= isolatedSpine_.size() ||
        isolatedSpine_[isolatedSpineIndex_] != treeEntity) {
      return std::nullopt;
    }
    const Entity nextOnSpine = isolatedSpine_[isolatedSpineIndex_ + 1];
    if (!isCancelled() && (!requiredChild.has_value() || *requiredChild == nextOnSpine)) {
      ++isolatedSpineIndex_;
      return nextOnSpine;
    }
    return Entity(entt::null);
  }

  Entity nextChildToVisit(TraversalFrame& frame) {
    if (!frame.childrenInitialized) {
      frame.childrenInitialized = true;
      if (frame.prepared.selectSwitchChild) {
        const Entity selectedChild = selectSwitchChild(frame.treeEntity);
        frame.childrenDone = true;
        if (const std::optional<Entity> spineChild =
                takeIsolatedSpineChild(frame.treeEntity, selectedChild)) {
          return *spineChild;
        }
        return selectedChild;
      }
      if (const std::optional<Entity> spineChild = takeIsolatedSpineChild(frame.treeEntity)) {
        frame.childrenDone = true;
        return *spineChild;
      }
      frame.nextChild =
          registry_.get<donner::components::TreeComponent>(frame.treeEntity).firstChild();
    }
    if (frame.nextChild == entt::null) {
      frame.childrenDone = true;
      return entt::null;
    }
    const Entity cur = frame.nextChild;
    frame.nextChild = registry_.get<donner::components::TreeComponent>(cur).nextSibling();
    return cur;
  }

  void enterTraversalNode(Entity treeEntity, Entity* lastRenderedEntityIfSubtree,
                          std::vector<TraversalFrame>& stack) {
    if (isCancelled()) {
      return;
    }
    std::optional<PreparedTraversalNode> prepared = prepareTraversalNode(treeEntity);
    if (!prepared.has_value() || isCancelled()) {
      return;
    }
    resolveFilterPaintInputsIfNeeded(prepared->styleEntity);

    TraversalFrame frame{
        .treeEntity = treeEntity,
        .lastRenderedEntityIfSubtree = lastRenderedEntityIfSubtree,
        .prepared = std::move(*prepared),
    };
#ifdef DONNER_TEXT_ENABLED
    if (isCancelled()) {
      return;
    }
    frame.effectSpans = collectTextSpanEffects(treeEntity);
#endif
    stack.push_back(std::move(frame));
  }

  void finishTraversalNode(PreparedTraversalNode& prepared, Entity* lastRenderedEntityIfSubtree) {
    auto& instance = registry_.get<RenderingInstanceComponent>(prepared.styleEntity);
    instance.subtreeLastEntity = lastRenderedEntity_;
    instance.lacksRefusedContent = refusedContents_ != prepared.refusedContentsBefore;
    instance.lacksAnimation = lostAnimations_ != prepared.lostAnimationsBefore;

    if (prepared.layerDepth > 0) {
      instance.subtreeInfo =
          SubtreeInfo{prepared.styleEntity, lastRenderedEntity_, prepared.layerDepth};
    }

    if (prepared.savedContextPaintServers) {
      contextPaintServers_ = std::move(prepared.savedContextPaintServers).value();
    }

    if (lastRenderedEntityIfSubtree) {
      *lastRenderedEntityIfSubtree = lastRenderedEntity_;
    }
  }

  void traverseTree(Entity rootEntity, Entity* lastRenderedEntityIfSubtree = nullptr) {
    std::vector<TraversalFrame> stack;
    enterTraversalNode(rootEntity, lastRenderedEntityIfSubtree, stack);

    while (!stack.empty()) {
      if (isCancelled()) {
        return;
      }
      TraversalFrame& frame = stack.back();
#ifdef DONNER_TEXT_ENABLED
      if (frame.nextEffectSpan < frame.effectSpans.size()) {
        const Entity span = frame.effectSpans[frame.nextEffectSpan++];
        currentTextSpanRoot_ = frame.treeEntity;
        enterTraversalNode(span, nullptr, stack);
        currentTextSpanRoot_ = entt::null;
        continue;
      }
#endif
      if (frame.prepared.traverseChildren && !frame.childrenDone) {
        const Entity child = nextChildToVisit(frame);
        if (child != entt::null) {
          enterTraversalNode(child, nullptr, stack);
          continue;
        }
      }
      if (cancelled_) {
        return;
      }
      finishTraversalNode(frame.prepared, frame.lastRenderedEntityIfSubtree);
      stack.pop_back();
    }
  }

  /// Select the rendered child of a \ref xml_switch; see \ref SelectSwitchChild.
  /// @param switchEntity The `<switch>` element (or its shadow instance).
  Entity selectSwitchChild(Entity switchEntity) const {
    return SelectSwitchChild(registry_, switchEntity, conditionalContext());
  }

  /// Maximum nesting depth for acyclic `<clipPath>` reference chains (`clip-path="url(#...)"` on a
  /// `<clipPath>` element or its children). Matches `kMaximumOffscreenReferenceDepth` so deep
  /// chains fail closed before risking native stack exhaustion.
  static constexpr int kMaxClipPathDepth = 64;

  /// Maximum cumulative `<clipPath>` reference visits allowed while collecting a single element's
  /// clip path, preventing exponential fan-out across DAGs within `kMaxClipPathDepth`.
  static constexpr std::size_t kMaxClipPathVisits = 4096;

  using ClipTransformBounds = SharedClipPathsComponent::TransformBounds;

  struct ClipPathTraversalState {
    RecursionGuard& guard;
    std::size_t visitedReferences = 0;
    bool budgetExceeded = false;
  };

  struct BuiltClipPath {
    std::shared_ptr<const ComputedClipPathsComponent::ClipPathList> list;
    ClipTransformBounds transformBounds;
    int maxRelativeDepth = 0;
    bool cycleDetected = false;
    bool contentRefused = false;
  };

  struct NestedReferenceMapping {
    Transform2d parentFromNested;
    Transform2d parentFromEntity;
    bool resetsToRootSpace = false;
  };

  struct ClipPathCollection {
    std::vector<ComputedClipPathsComponent::ClipEntry>& entries;
    ClipPathTraversalState& state;
    Transform2d rootClipFromReference;
    Entity clipPathRoot = entt::null;
    ClipTransformBounds transformBounds;
    std::size_t flattenedCount = 0;
    int layer = 0;
    int depth = 0;
    int maxRelativeDepth = 0;
    bool useSharedLists = true;
    bool inRootSpace = false;
    bool hasRootSpaceReset = false;
    bool geometryRefused = false;
    bool cycleDetected = false;
    bool hasAnyChildren = false;
    bool contentRefused = false;
    bool valid = true;
  };

  Transform2d clipPathFromEntityTransform(EntityHandle entity, Entity clipPathRoot) const {
    if (entity.entity() == clipPathRoot) {
      return Transform2d();
    }
    const ScopedTransformReferenceBoxPass referenceBoxPass(registry_);
    Transform2d clipPathFromEntity;
    Entity current = entity.entity();
    LayoutSystem layout;
    while (current != entt::null && current != clipPathRoot) {
      // INVARIANT: Use the content transform for the entity too. The `x` and `y` of a `<use>` also
      // move its own clip.
      const Transform2d parentFromCurrent =
          layout.getEntityContentFromParentTransform(EntityHandle(registry_, current));
      clipPathFromEntity = clipPathFromEntity * parentFromCurrent;
      const auto* tree = registry_.try_get<donner::components::TreeComponent>(current);
      if (!tree) {
        break;
      }
      current = tree->parent();
    }
    return clipPathFromEntity;
  }

  static bool isFiniteClipTransform(const Transform2d& clipFromEntity) {
    for (double value : clipFromEntity.data) {
      if (!std::isfinite(value)) {
        return false;
      }
    }
    return true;
  }

  static ClipTransformBounds measureClipTransformBounds(const Transform2d& parentFromSource) {
    const double row0 = std::abs(parentFromSource.data[0]) + std::abs(parentFromSource.data[1]);
    const double row1 = std::abs(parentFromSource.data[2]) + std::abs(parentFromSource.data[3]);
    const double col0 = std::abs(parentFromSource.data[0]) + std::abs(parentFromSource.data[2]);
    const double col1 = std::abs(parentFromSource.data[1]) + std::abs(parentFromSource.data[3]);
    return {
        .maxLinearNorm = std::max({row0, row1, col0, col1}),
        .maxTranslation =
            std::max(std::abs(parentFromSource.data[4]), std::abs(parentFromSource.data[5])),
    };
  }

  static ClipTransformBounds mergeClipTransformBounds(const ClipTransformBounds& lhs,
                                                      const ClipTransformBounds& rhs) {
    return {
        .maxLinearNorm = std::max(lhs.maxLinearNorm, rhs.maxLinearNorm),
        .maxTranslation = std::max(lhs.maxTranslation, rhs.maxTranslation),
    };
  }

  static bool isBoundedClipTransformNorms(const ClipTransformBounds& bounds, double ceiling) {
    return std::isfinite(bounds.maxLinearNorm) && std::isfinite(bounds.maxTranslation) &&
           bounds.maxLinearNorm <= ceiling && bounds.maxTranslation <= ceiling;
  }

  static std::optional<double> safeMultiplyBelowCeiling(double lhs, double rhs, double ceiling) {
    if (rhs > 1.0 && lhs > ceiling / rhs) {
      return std::nullopt;
    }
    return lhs * rhs;
  }

  static std::optional<ClipTransformBounds> composeClipTransformBounds(
      const ClipTransformBounds& innerBounds, const Transform2d& outerFromInner) {
    constexpr double kSafeCeiling = std::numeric_limits<double>::max() / 4.0;
    if (!isFiniteClipTransform(outerFromInner) ||
        !isBoundedClipTransformNorms(innerBounds, std::numeric_limits<double>::max())) {
      return std::nullopt;
    }
    const ClipTransformBounds outerBounds = measureClipTransformBounds(outerFromInner);
    if (!isBoundedClipTransformNorms(outerBounds, kSafeCeiling)) {
      return std::nullopt;
    }
    const auto composedLinear = safeMultiplyBelowCeiling(innerBounds.maxLinearNorm,
                                                         outerBounds.maxLinearNorm, kSafeCeiling);
    const auto scaledTranslation = safeMultiplyBelowCeiling(
        innerBounds.maxTranslation, outerBounds.maxLinearNorm, kSafeCeiling);
    if (!composedLinear || !scaledTranslation ||
        *scaledTranslation > kSafeCeiling - outerBounds.maxTranslation) {
      return std::nullopt;
    }
    return ClipTransformBounds{
        .maxLinearNorm = *composedLinear,
        .maxTranslation = *scaledTranslation + outerBounds.maxTranslation,
    };
  }

  static bool isFiniteNonemptyClipBox(const Box2d& box) {
    return std::isfinite(box.topLeft.x) && std::isfinite(box.topLeft.y) &&
           std::isfinite(box.width()) && std::isfinite(box.height()) && box.width() > 0.0 &&
           box.height() > 0.0;
  }

  static std::optional<NestedReferenceMapping> resolveNestedReferenceMapping(
      ClipPathUnits units, const std::optional<Box2d>& objectBox,
      const Transform2d& referenceFromEntity, const Transform2d& rootClipFromReference,
      const Transform2d& userFromTargetClipPath) {
    const Transform2d rootClipFromEntity = referenceFromEntity * rootClipFromReference;
    if (units == ClipPathUnits::UserSpaceOnUse) {
      const Transform2d parentFromNested = userFromTargetClipPath * rootClipFromEntity;
      if (!isFiniteClipTransform(rootClipFromEntity) || !isFiniteClipTransform(parentFromNested)) {
        return std::nullopt;
      }
      return NestedReferenceMapping{
          .parentFromNested = parentFromNested,
          .parentFromEntity = rootClipFromEntity,
          .resetsToRootSpace = false,
      };
    }

    // INVARIANT: A `<clipPath>` has no box here. Keep the definition space for its nested clip, or
    // the whole clip would be rejected.
    if (!objectBox) {
      if (!isFiniteClipTransform(userFromTargetClipPath)) {
        return std::nullopt;
      }
      return NestedReferenceMapping{
          .parentFromNested = userFromTargetClipPath,
          .parentFromEntity = Transform2d(),
          .resetsToRootSpace = true,
      };
    }
    if (!isFiniteClipTransform(rootClipFromEntity)) {
      return std::nullopt;
    }
    if (!isFiniteNonemptyClipBox(*objectBox)) {
      return std::nullopt;
    }
    const Transform2d entityFromNormalized =
        Transform2d::Scale(objectBox->size()) * Transform2d::Translate(objectBox->topLeft);
    const Transform2d rootClipFromNormalized =
        entityFromNormalized * userFromTargetClipPath * rootClipFromEntity;
    if (!isFiniteClipTransform(rootClipFromNormalized)) {
      return std::nullopt;
    }
    return NestedReferenceMapping{
        .parentFromNested = rootClipFromNormalized,
        .parentFromEntity = rootClipFromEntity,
        .resetsToRootSpace = false,
    };
  }

  Path basicShapeClipPath(EntityHandle entity, const ClipPath& clip) {
    return ShapeSystem().basicShapeClipPath(entity, clip, circleClipBudget_);
  }

  void appendClipShapeEntry(std::shared_ptr<const Path> path, const Transform2d& rootClipFromEntity,
                            ClipRule clipRule, bool hasOwnClipRule, int layer,
                            ClipPathCollection& collection) {
    if (collection.flattenedCount == std::numeric_limits<std::size_t>::max()) {
      collection.valid = false;
      return;
    }
    collection.entries.emplace_back(
        ComputedClipPathsComponent::ClipPath{std::move(path), rootClipFromEntity, clipRule,
                                             hasOwnClipRule, layer, 0, collection.inRootSpace});
    collection.hasRootSpaceReset = collection.hasRootSpaceReset || collection.inRootSpace;
    ++collection.flattenedCount;
    collection.transformBounds = mergeClipTransformBounds(
        collection.transformBounds, measureClipTransformBounds(rootClipFromEntity));
  }

  bool tryAttachSharedNestedClip(const BuiltClipPath& child, const NestedReferenceMapping& mapping,
                                 ClipPathCollection& collection) {
    if (!child.list || collection.flattenedCount >
                           std::numeric_limits<std::size_t>::max() - child.list->flattenedCount) {
      return false;
    }
    const auto composed =
        composeClipTransformBounds(child.transformBounds, mapping.parentFromNested);
    if (!composed) {
      return false;
    }
    collection.transformBounds = mergeClipTransformBounds(collection.transformBounds, *composed);
    if (!mapping.resetsToRootSpace) {
      const auto entityCheck =
          composeClipTransformBounds(ClipTransformBounds{}, mapping.parentFromEntity);
      if (!entityCheck) {
        return false;
      }
      collection.transformBounds =
          mergeClipTransformBounds(collection.transformBounds, *entityCheck);
    }
    collection.flattenedCount += child.list->flattenedCount;
    collection.hasRootSpaceReset =
        collection.hasRootSpaceReset || mapping.resetsToRootSpace || child.list->hasRootSpaceReset;
    collection.geometryRefused = collection.geometryRefused || child.list->geometryRefused;
    collection.contentRefused = collection.contentRefused || child.contentRefused;
    collection.entries.emplace_back(ComputedClipPathsComponent::NestedClipPath{
        .list = child.list,
        .parentFromNested = mapping.parentFromNested,
        .layerOffset = collection.layer + 1,
        .resetsToRootSpace = mapping.resetsToRootSpace,
    });
    return true;
  }

  bool collectUnsharedClipPath(EntityHandle clipPathHandle, const Transform2d& rootClipFromNested,
                               int nestedLayer, int nestedDepth, bool nestedInRootSpace,
                               ClipPathCollection& parent) {
    if (nestedDepth >= kMaxClipPathDepth || parent.state.visitedReferences >= kMaxClipPathVisits) {
      parent.state.budgetExceeded = true;
      return false;
    }
    ++parent.state.visitedReferences;
    ClipPathCollection unshared{parent.entries, parent.state, rootClipFromNested};
    unshared.transformBounds = parent.transformBounds;
    unshared.flattenedCount = parent.flattenedCount;
    unshared.layer = nestedLayer;
    unshared.depth = nestedDepth;
    unshared.useSharedLists = false;
    unshared.inRootSpace = parent.inRootSpace || nestedInRootSpace;
    const bool valid = populateClipPathCollection(clipPathHandle, nestedLayer, unshared);
    parent.cycleDetected = parent.cycleDetected || unshared.cycleDetected;
    parent.maxRelativeDepth = std::max(parent.maxRelativeDepth, 1 + unshared.maxRelativeDepth);
    if (valid) {
      parent.flattenedCount = unshared.flattenedCount;
      parent.transformBounds = unshared.transformBounds;
      parent.hasRootSpaceReset = parent.hasRootSpaceReset || unshared.hasRootSpaceReset;
      parent.geometryRefused = parent.geometryRefused || unshared.geometryRefused;
      parent.contentRefused = parent.contentRefused || unshared.contentRefused;
    }
    return valid;
  }

  bool collectNestedClipReference(EntityHandle targetClipPath,
                                  const NestedReferenceMapping& mapping,
                                  ClipPathCollection& collection) {
    const auto guardEntry = collection.state.guard.scoped(targetClipPath);
    if (!collection.useSharedLists) {
      return collectUnsharedClipPath(targetClipPath, mapping.parentFromNested, collection.layer + 1,
                                     collection.depth + 1, mapping.resetsToRootSpace, collection);
    }
    const std::size_t savedVisits = collection.state.visitedReferences;
    const BuiltClipPath child =
        buildOrReuseSharedClipPath(targetClipPath, collection.state, collection.depth + 1);
    collection.cycleDetected = collection.cycleDetected || child.cycleDetected;
    collection.maxRelativeDepth = std::max(collection.maxRelativeDepth, 1 + child.maxRelativeDepth);
    if (collection.state.budgetExceeded || !child.list) {
      collection.contentRefused = collection.contentRefused || child.contentRefused;
      return false;
    }
    if (tryAttachSharedNestedClip(child, mapping, collection)) {
      return true;
    }
    collection.state.visitedReferences = savedVisits;
    return collectUnsharedClipPath(targetClipPath, mapping.parentFromNested, collection.layer + 1,
                                   collection.depth + 1, mapping.resetsToRootSpace, collection);
  }

  /// The box of \p entity, which has the path \p clipPathData or is a `<use>` or a text. It is
  /// empty if nothing has a box, and nullopt for a `<clipPath>`.
  std::optional<Box2d> nestedClipObjectBox(EntityHandle entity,
                                           const ComputedPathComponent* clipPathData) {
    if (clipPathData) {
      return clipPathData->localBounds();
    }
    if (IsValidClipPath(entity)) {
      return std::nullopt;
    }
    return ShapeSystem().getShapeBounds(entity, &circleClipBudget_).value_or(Box2d());
  }

  /// Adds an empty clip for a `<use>` or a text without a box for its clip, and marks the clip as
  /// refused if a limit refused to measure the box.
  bool appendEmptyNestedClip(ClipPathCollection& collection) {
    // INVARIANT: Keep the child, also if no limit refused the box. A refused path in its content is
    // a reason to have no box, and the mark for it comes with the content.
    appendClipShapeEntry(emptyClipGeometry_, Transform2d(), ClipRule::NonZero, true,
                         collection.layer + 1, collection);
    collection.geometryRefused = collection.geometryRefused || circleClipBudget_.rejected;
    return collection.valid;
  }

  std::optional<NestedReferenceMapping> resolveTargetNestedMapping(
      EntityHandle entity, const ResolvedClipPath& resolved,
      const ComputedPathComponent* clipPathData, const Transform2d& referenceFromEntity,
      const Transform2d& rootClipFromReference) {
    const auto& targetClipAbsTransform =
        LayoutSystem().getAbsoluteTransformComponent(resolved.reference.handle);
    if (!targetClipAbsTransform.valid) {
      return std::nullopt;
    }
    const std::optional<Box2d> objectBox = resolved.units == ClipPathUnits::ObjectBoundingBox
                                               ? nestedClipObjectBox(entity, clipPathData)
                                               : std::nullopt;
    return resolveNestedReferenceMapping(resolved.units, objectBox, referenceFromEntity,
                                         rootClipFromReference,
                                         targetClipAbsTransform.worldFromEntity);
  }

  bool collectNestedBasicShape(EntityHandle entity, const ClipPath& clip,
                               const Transform2d& rootClipFromEntity,
                               ClipPathCollection& collection) {
    if (!isFiniteClipTransform(rootClipFromEntity)) {
      return false;
    }
    appendClipShapeEntry(std::make_shared<const Path>(basicShapeClipPath(entity, clip)),
                         rootClipFromEntity, clip.clipRule(), true, collection.layer + 1,
                         collection);
    collection.geometryRefused = collection.geometryRefused || circleClipBudget_.rejected;
    return collection.valid;
  }

  /// Marks the clip as refused if \p reference, a clip path that does not resolve, lost its id.
  void appendLostNestedClip(const Reference& reference, ClipPathCollection& collection) {
    if (IsReferenceLost(registry_, reference)) {
      appendClipShapeEntry(emptyClipGeometry_, Transform2d(), ClipRule::NonZero, true,
                           collection.layer + 1, collection);
      collection.geometryRefused = true;
    }
  }

  bool collectNestedClipForEntity(EntityHandle entity, const ComputedPathComponent* clipPathData,
                                  ClipPathCollection& collection) {
    const auto& absoluteTransform = LayoutSystem().getAbsoluteTransformComponent(entity);
    if (!absoluteTransform.valid) {
      return false;
    }
    const auto* computedStyle = entity.try_get<ComputedStyleComponent>();
    const ClipPath* clip =
        computedStyle ? computedStyle->properties()->clipPath.getStoredValue() : nullptr;
    if (!clip) {
      return true;
    }
    const Transform2d referenceFromEntity =
        clipPathFromEntityTransform(entity, collection.clipPathRoot);
    if (!std::holds_alternative<Reference>(clip->value)) {
      return collectNestedBasicShape(
          entity, *clip, referenceFromEntity * collection.rootClipFromReference, collection);
    }
    const ResolvedClipPath resolved = resolveClipPath(entity, *clip);
    if (!resolved.valid()) {
      appendLostNestedClip(std::get<Reference>(clip->value), collection);
      return true;
    }
    if (collection.state.guard.hasRecursion(resolved.reference.handle)) {
      collection.cycleDetected = true;
      return true;
    }
    if (collection.depth + 1 >= kMaxClipPathDepth ||
        collection.state.visitedReferences >= kMaxClipPathVisits) {
      collection.maxRelativeDepth = std::max(collection.maxRelativeDepth, 1);
      collection.state.budgetExceeded = true;
      return false;
    }

    const auto mapping = resolveTargetNestedMapping(
        entity, resolved, clipPathData, referenceFromEntity, collection.rootClipFromReference);
    if (!mapping) {
      return !clipPathData && appendEmptyNestedClip(collection);
    }
    return collectNestedClipReference(resolved.reference.handle, *mapping, collection);
  }

  static bool clipChildIsVisible(const PropertyRegistry& style, bool enforceVisibility) {
    return !enforceVisibility || (style.visibility.get().value() == Visibility::Visible &&
                                  style.display.get().value() != Display::None);
  }

#ifdef DONNER_TEXT_ENABLED
  /// Whether a part of \p text that can be visible is not in a clip because a limit refused it or
  /// the path it is on.
  static bool clipLacksTextContent(EntityHandle text) {
    const auto& computed = text.get<ComputedTextComponent>();
    return computed.lacksContent ||
           std::ranges::any_of(computed.spans, [&](const ComputedTextComponent::TextSpan& span) {
             if (!span.textPathRefused || span.start == span.end) {
               return false;
             }
             const auto* style =
                 text.registry()->try_get<ComputedStyleComponent>(span.sourceEntity);
             return style == nullptr || clipChildIsVisible(*style->properties(), true);
           });
  }
#endif

  void recordClipFontDependencies(EntityHandle dataEntity) {
#ifdef DONNER_TEXT_ENABLED
    if (const auto* dependencies = dataEntity.try_get<FontMetricDependenciesComponent>()) {
      if (auto* manager = registry_.ctx().find<FontManager>()) {
        manager->recordDependencies(dependencies->fontDependencies);
      }
    }
#else
    (void)dataEntity;
#endif
  }

  /// Returns the shared clip geometry of \p owner, building it with \p build on first use. Every
  /// clip record built from the same clip child references these paths instead of owning a copy.
  /// The faces consulted by the build are recorded again for each later reuse, so every element
  /// clipped by shared text depends on its fonts.
  template <typename Build>
  const SharedClipGeometryComponent& sharedClipGeometry(EntityHandle owner, Build build) {
    auto& shared = owner.get_or_emplace<SharedClipGeometryComponent>();
#ifdef DONNER_TEXT_ENABLED
    auto* fontManager = registry_.ctx().find<FontManager>();
    if (!shared.built) {
      std::optional<FontManager::DependencyCapture> capture;
      if (fontManager) {
        capture.emplace(*fontManager, shared.fontDependencies);
      }
      build(shared);
      shared.built = true;
    } else if (fontManager) {
      fontManager->recordDependencies(shared.fontDependencies);
    }
#else
    if (!shared.built) {
      build(shared);
      shared.built = true;
    }
#endif
    return shared;
  }

  void appendClipGeometry(const ComputedPathComponent* clipPathData, EntityHandle dataEntity,
                          EntityHandle textEntity, EntityHandle instanceEntity,
                          const Transform2d& rootClipFromEntity, ClipRule clipRule,
                          ClipPathCollection& collection) {
    if (!isFiniteClipTransform(rootClipFromEntity)) {
      collection.valid = false;
      return;
    }
    if (clipPathData) {
      recordClipFontDependencies(dataEntity);
      if (instanceEntity.entity() != dataEntity.entity()) {
        recordClipFontDependencies(instanceEntity);
      }
      const auto& shared =
          sharedClipGeometry(dataEntity, [&](SharedClipGeometryComponent& geometry) {
            geometry.paths.push_back(std::make_shared<const Path>(clipPathData->spline));
          });
      appendClipShapeEntry(shared.paths.front(), rootClipFromEntity, clipRule, false,
                           collection.layer, collection);
    }
#ifdef DONNER_TEXT_ENABLED
    else if (auto* textEngine = registry_.ctx().find<TextEngine>()) {
      const auto& shared =
          sharedClipGeometry(textEntity, [&](SharedClipGeometryComponent& geometry) {
            auto& budget = registry_.ctx().emplace<BitmapSilhouetteBudget>();
            const std::size_t refusalsBefore = budget.refusals;
            for (Path& glyphPath : textEngine->computedClipGlyphPaths(textEntity, budget)) {
              if (!glyphPath.empty()) {
                geometry.paths.push_back(std::make_shared<const Path>(std::move(glyphPath)));
              }
            }
            geometry.geometryRefused =
                budget.refusals != refusalsBefore || clipLacksTextContent(textEntity);
            // INVARIANT: every clip child has a record. A nested clip without records clips
            // nothing.
            if (geometry.paths.empty()) {
              geometry.paths.push_back(emptyClipGeometry_);
            }
          });
      collection.geometryRefused = collection.geometryRefused || shared.geometryRefused;
      for (const std::shared_ptr<const Path>& glyphPath : shared.paths) {
        appendClipShapeEntry(glyphPath, rootClipFromEntity, clipRule, false, collection.layer,
                             collection);
      }
    }
#else
    (void)textEntity;
#endif
  }

  /// Whether an element with the data \p data has a shape for the clip path that contains it.
  static bool isClipShape(EntityHandle data) {
    switch (data.get<ElementTypeComponent>().type()) {
      case ElementType::Circle:
      case ElementType::Ellipse:
      case ElementType::Path:
      case ElementType::Polygon:
      case ElementType::Polyline:
      case ElementType::Rect:
      case ElementType::Text:
      case ElementType::Use: return true;
      default: return false;
    }
  }

  /// Whether a limit refused the path of the clip path child \p entity, its attributes, its style
  /// or an animation.
  bool isRefusedClipChild(EntityHandle entity) const {
    if (ShapeSystem::geometryHandle(entity).all_of<RefusedComputedPathComponent>()) {
      return true;
    }
    const auto* shadow = entity.try_get<ShadowEntityComponent>();
    const EntityHandle data = shadow ? EntityHandle(registry_, shadow->lightEntity) : entity;
    return (documentLostStylesheet_ || LacksRefusedValues(entity, data) ||
            lacksAnimation(entity)) &&
           isClipShape(data);
  }

  /// Marks the clip as refused if a limit refused its child \p entity.
  void appendRefusedClipChild(EntityHandle entity, bool enforceVisibility,
                              ClipPathCollection& collection) {
    const auto* style = entity.try_get<ComputedStyleComponent>();
    if (!isRefusedClipChild(entity) || !style ||
        !(clipChildIsVisible(*style->properties(), enforceVisibility) || lacksAnimation(entity))) {
      return;
    }
    appendRefusedClipRecord(collection);
  }

  /// Adds an empty clip child, and marks the clip as refused.
  void appendRefusedClipRecord(ClipPathCollection& collection) {
    // INVARIANT: Every clip child has a record, or a clip path that lost its only child has no list
    // to hold the mark.
    appendClipShapeEntry(emptyClipGeometry_, Transform2d(), ClipRule::NonZero, false,
                         collection.layer, collection);
    collection.hasAnyChildren = true;
    collection.geometryRefused = true;
  }

  void appendClipPathFromEntity(EntityHandle entity, bool enforceVisibility,
                                ClipPathCollection& collection) {
    if (!collection.valid) {
      return;
    }
    const auto& absoluteTransform = LayoutSystem().getAbsoluteTransformComponent(entity);
    if (!absoluteTransform.valid) {
      collection.valid = false;
      return;
    }
    const auto geometry = PrepareClipGeometry(entity, enforceVisibility);
    if (!geometry) {
      appendRefusedClipChild(entity, enforceVisibility, collection);
      return;
    }
    if (geometry->isText) {
      // INVARIANT: Clip a text as a group. Its glyphs are separate entries, so that `evenodd`
      // works.
      appendWithOwnClip(entity, collection,
                        [&] { appendPreparedClipGeometry(entity, *geometry, collection); });
      return;
    }
    if (!collectNestedClipForEntity(entity, geometry->path, collection)) {
      collection.geometryRefused = collection.geometryRefused || isRefusedClipChild(entity);
      collection.valid = false;
      return;
    }
    appendPreparedClipGeometry(entity, *geometry, collection);
  }

  /// Adds the shape or the glyphs of \p entity, which are in \p geometry.
  void appendPreparedClipGeometry(EntityHandle entity, const ClipGeometry& geometry,
                                  ClipPathCollection& collection) {
    collection.hasAnyChildren = true;
    collection.geometryRefused = collection.geometryRefused || isRefusedClipChild(entity);
    const Transform2d referenceFromEntity =
        clipPathFromEntityTransform(entity, collection.clipPathRoot);
    const Transform2d rootClipFromEntity = referenceFromEntity * collection.rootClipFromReference;
    appendClipGeometry(
        geometry.path, geometry.dataEntity, geometry.textEntity, entity, rootClipFromEntity,
        geometry.style->properties()->clipRule.get().value_or(ClipRule::NonZero), collection);
  }

  /// Ends a group of records with a marker, so that the clip before the group applies to all of it.
  /// @param flattenedBegin Number of records before the group, with those of its clip.
  /// @param layer Layer of the marker. The records of the group and of its clip have greater ones.
  /// @param collection Collection to add the marker to.
  /// @return False if there are too many records to count.
  bool appendClipGroup(std::size_t flattenedBegin, int layer, ClipPathCollection& collection) {
    if (collection.flattenedCount == std::numeric_limits<std::size_t>::max()) {
      return false;
    }
    collection.entries.emplace_back(ComputedClipPathsComponent::ClipPath{
        emptyClipGeometry_, Transform2d{}, ClipRule::NonZero, false, layer,
        collection.flattenedCount - flattenedBegin});
    ++collection.flattenedCount;
    return true;
  }

  /// Adds what \p appendContent adds, clipped as a group by the `clip-path` of \p owner.
  /// @param owner A `<use>` or a text.
  /// @param collection Collection to add to.
  /// @param appendContent Adds the content of \p owner to \p collection.
  template <typename AppendContent>
  void appendWithOwnClip(EntityHandle owner, ClipPathCollection& collection,
                         const AppendContent& appendContent) {
    const std::size_t entryBegin = collection.entries.size();
    const std::size_t flattenedBegin = collection.flattenedCount;
    if (!collection.valid || !collectNestedClipForEntity(owner, nullptr, collection)) {
      collection.valid = false;
      return;
    }
    const int ownClipLayers = collection.entries.size() != entryBegin ? 1 : 0;
    const std::size_t contentBegin = collection.flattenedCount;
    const std::size_t contentEntryBegin = collection.entries.size();
    collection.layer += ownClipLayers;
    appendContent();
    collection.layer -= ownClipLayers;
    if (!collection.valid || ownClipLayers == 0) {
      return;
    }
    // INVARIANT: Remove the clip of a `<use>` that shows no shape or text. It would clip the next
    // child.
    if (collection.flattenedCount == contentBegin) {
      collection.entries.erase(collection.entries.begin() + entryBegin, collection.entries.end());
      collection.flattenedCount = flattenedBegin;
      return;
    }
    // INVARIANT: A single record is a shape without a clip of its own. It needs no group, which
    // would cost the renderer another mask.
    auto* onlyShape =
        collection.entries.size() == contentEntryBegin + 1
            ? std::get_if<ComputedClipPathsComponent::ClipPath>(&collection.entries.back())
            : nullptr;
    if (onlyShape) {
      onlyShape->layer = collection.layer;
      return;
    }
    // INVARIANT: Make a group, because the content can have a clip of its own or several glyphs.
    collection.valid = appendClipGroup(contentBegin, collection.layer, collection);
  }

  /// Marks the clip as refused if a limit refused the copy of the `<use>` \p child, or the target
  /// of the `<use>` lost its id. Such a `<use>` shows nothing, so its own `clip-path` is not
  /// needed. That clip can need the box of the missing copy, and the child would then be dropped
  /// with the mark.
  /// @return Whether the copy was refused or the target is lost.
  bool recordRefusedClipUse(EntityHandle child, bool useVisible,
                            const ComputedShadowTreeComponent* shadow,
                            ClipPathCollection& collection) {
    // INVARIANT: A target that lost its id is not known, so it can be visible.
    const bool isTargetLost = child.all_of<RefusedUseContentComponent>();
    useVisible = useVisible || isTargetLost;
    if (!isTargetLost && (!shadow || !shadow->isRefused(ShadowBranchType::Main))) {
      return false;
    }
    if (useVisible || ShadowTreeSystem::refusedUseHasVisibleTarget(registry_, child)) {
      // INVARIANT: Add an empty record. A nested clip without records clips nothing.
      appendClipShapeEntry(emptyClipGeometry_, Transform2d(), ClipRule::NonZero, false,
                           collection.layer, collection);
      collection.contentRefused = true;
      collection.hasAnyChildren = true;
    }
    return true;
  }

  void appendClipUseChild(EntityHandle child, ClipPathCollection& collection) {
    const auto* useStyle = child.try_get<ComputedStyleComponent>();
    if (!useStyle || !useStyle->properties() || HasOnlyInitialStyle(*useStyle) ||
        useStyle->properties()->display.get().value() == Display::None) {
      return;
    }
    const bool useVisible = clipChildIsVisible(*useStyle->properties(), true);
    const auto* shadow = child.try_get<ComputedShadowTreeComponent>();
    if (recordRefusedClipUse(child, useVisible, shadow, collection) || !useVisible || !shadow ||
        !shadow->mainBranch) {
      return;
    }
    const Entity shadowRoot = shadow->mainBranch->shadowRoot();
    if (shadowRoot != entt::null && passesConditionalProcessing(shadowRoot)) {
      appendWithOwnClip(child, collection, [&] {
        appendClipPathFromEntity(EntityHandle(registry_, shadowRoot), true, collection);
      });
    }
  }

  void appendClipChildGeometryAndUse(EntityHandle child, ClipPathCollection& collection) {
    if (!passesConditionalProcessing(child.entity())) {
      return;
    }
    appendClipPathFromEntity(child, true, collection);
    const auto* type = child.try_get<ElementTypeComponent>();
    if (!type || type->type() != ElementType::Use) {
      return;
    }
    appendClipUseChild(child, collection);
  }

  void appendClipChildAndUse(EntityHandle child, ClipPathCollection& collection) {
    if (!collection.valid) {
      return;
    }
    const std::size_t entryCount = collection.entries.size();
    const std::size_t savedFlattenedCount = collection.flattenedCount;
    const ClipTransformBounds savedTransformBounds = collection.transformBounds;
    const bool hadChildren = collection.hasAnyChildren;
    const bool savedContentRefused = collection.contentRefused;
    const bool savedGeometryRefused = collection.geometryRefused;
    appendClipChildGeometryAndUse(child, collection);
    if (!collection.valid) {
      collection.entries.erase(collection.entries.begin() + entryCount, collection.entries.end());
      collection.flattenedCount = savedFlattenedCount;
      collection.transformBounds = savedTransformBounds;
      collection.hasAnyChildren = hadChildren;
      if (!collection.state.budgetExceeded) {
        collection.contentRefused = savedContentRefused;
        collection.valid = true;
        if (collection.geometryRefused && !savedGeometryRefused) {
          appendRefusedClipRecord(collection);
        }
      }
    }
  }

  bool populateClipPathCollection(EntityHandle clipPathHandle, int baseLayer,
                                  ClipPathCollection& collection) {
    const std::size_t entryBegin = collection.entries.size();
    const std::size_t flattenedBegin = collection.flattenedCount;
    const Entity savedClipPathRoot = collection.clipPathRoot;
    collection.clipPathRoot = clipPathHandle.entity();
    collection.layer = baseLayer;
    collection.geometryRefused = collection.geometryRefused || lacksAnimation(clipPathHandle);
    collection.valid = collectNestedClipForEntity(clipPathHandle, nullptr, collection);
    const std::size_t childFlattenedBegin = collection.flattenedCount;
    const bool hasGroupClip = collection.entries.size() != entryBegin;
    if (hasGroupClip) {
      collection.layer = baseLayer + 1;
    }
    donner::components::ForAllChildren(
        clipPathHandle, [&](EntityHandle child) { appendClipChildAndUse(child, collection); });
    collection.clipPathRoot = savedClipPathRoot;
    const bool valid =
        collection.valid && !collection.state.budgetExceeded && collection.hasAnyChildren &&
        (!hasGroupClip || appendClipGroup(childFlattenedBegin, baseLayer, collection));
    if (!valid) {
      collection.entries.erase(collection.entries.begin() + entryBegin, collection.entries.end());
      collection.flattenedCount = flattenedBegin;
    }
    return valid;
  }

  void recordSharedClipFonts(std::span<const FontFaceDependency> dependencies) {
#ifdef DONNER_TEXT_ENABLED
    if (auto* fontManager = registry_.ctx().find<FontManager>()) {
      fontManager->recordDependencies(dependencies);
    }
#else
    (void)dependencies;
#endif
  }

  void cacheBuiltClipPath(
      SharedClipPathsComponent& shared,
      const std::shared_ptr<const ComputedClipPathsComponent::ClipPathList>& builtList,
      std::vector<FontFaceDependency>&& capturedFonts, const ClipPathCollection& collection,
      std::size_t visitsBefore) {
    if (!collection.state.budgetExceeded && !collection.cycleDetected) {
      shared.list = builtList;
      shared.fontDependencies = std::move(capturedFonts);
      shared.maxRelativeDepth = collection.maxRelativeDepth;
      shared.visitCount = collection.state.visitedReferences - visitsBefore;
      shared.transformBounds = collection.transformBounds;
      shared.contentRefused = collection.contentRefused;
      shared.built = true;
      return;
    }
    if (collection.depth != 0 || visitsBefore != 0) {
      return;
    }
    if (collection.state.budgetExceeded && !collection.cycleDetected) {
      shared.list = nullptr;
      shared.maxRelativeDepth = kMaxClipPathDepth;
      shared.visitCount = collection.state.visitedReferences - visitsBefore;
      shared.contentRefused = collection.contentRefused;
      shared.built = true;
    } else if (!collection.state.budgetExceeded && collection.cycleDetected) {
      shared.topLevelCyclicList = builtList;
      shared.topLevelCyclicFontDependencies = std::move(capturedFonts);
      shared.topLevelCyclicContentRefused = collection.contentRefused;
      shared.topLevelCyclicBuilt = true;
    }
  }

  std::optional<BuiltClipPath> tryReuseCachedClipPath(const SharedClipPathsComponent& shared,
                                                      ClipPathTraversalState& state, int depth) {
    if (shared.built) {
      if (depth + shared.maxRelativeDepth >= kMaxClipPathDepth ||
          state.visitedReferences + shared.visitCount > kMaxClipPathVisits) {
        state.budgetExceeded = true;
        return BuiltClipPath{.maxRelativeDepth = shared.maxRelativeDepth};
      }
      state.visitedReferences += shared.visitCount;
      recordSharedClipFonts(shared.fontDependencies);
      return BuiltClipPath{
          .list = shared.list,
          .transformBounds = shared.transformBounds,
          .maxRelativeDepth = shared.maxRelativeDepth,
          .cycleDetected = false,
          .contentRefused = shared.contentRefused,
      };
    }
    if (depth == 0 && state.visitedReferences == 0 && shared.topLevelCyclicBuilt) {
      ++state.visitedReferences;
      recordSharedClipFonts(shared.topLevelCyclicFontDependencies);
      return BuiltClipPath{.list = shared.topLevelCyclicList,
                           .cycleDetected = true,
                           .contentRefused = shared.topLevelCyclicContentRefused};
    }
    return std::nullopt;
  }

  BuiltClipPath buildOrReuseSharedClipPath(EntityHandle clipPathHandle,
                                           ClipPathTraversalState& state, int depth) {
    if (depth >= kMaxClipPathDepth || state.visitedReferences >= kMaxClipPathVisits) {
      state.budgetExceeded = true;
      return {};
    }

    auto& shared = clipPathHandle.get_or_emplace<SharedClipPathsComponent>();
    if (const auto cached = tryReuseCachedClipPath(shared, state, depth)) {
      return *cached;
    }

    const std::size_t visitsBefore = state.visitedReferences;
    ++state.visitedReferences;

    std::vector<FontFaceDependency> capturedFonts;
#ifdef DONNER_TEXT_ENABLED
    std::optional<FontManager::DependencyCapture> capture;
    if (auto* fontManager = registry_.ctx().find<FontManager>()) {
      capture.emplace(*fontManager, capturedFonts);
    }
#endif

    std::vector<ComputedClipPathsComponent::ClipEntry> entries;
    ClipPathCollection collection{entries, state, Transform2d()};
    collection.depth = depth;
    const bool valid = populateClipPathCollection(clipPathHandle, /*baseLayer=*/0, collection);

#ifdef DONNER_TEXT_ENABLED
    if (!valid) {
      capturedFonts.clear();
    }
    capture.reset();
#endif

    std::shared_ptr<const ComputedClipPathsComponent::ClipPathList> builtList;
    if (valid) {
      auto list = std::make_shared<ComputedClipPathsComponent::ClipPathList>();
      list->entries = std::move(entries);
      list->flattenedCount = collection.flattenedCount;
      list->hasRootSpaceReset = collection.hasRootSpaceReset;
      list->geometryRefused = collection.geometryRefused;
      list->contentRefused = collection.contentRefused;
      builtList = std::move(list);
    }

    cacheBuiltClipPath(shared, builtList, std::move(capturedFonts), collection, visitsBefore);
    return {
        .list = std::move(builtList),
        .transformBounds = collection.transformBounds,
        .maxRelativeDepth = collection.maxRelativeDepth,
        .cycleDetected = collection.cycleDetected,
        .contentRefused = collection.contentRefused,
    };
  }

  /// The trees of \p host, or for a shared pattern those of the instance that has it.
  const ComputedShadowTreeComponent* offscreenTrees(EntityHandle host,
                                                    ShadowBranchType branchType) const {
    if (const auto* shared = host.try_get<SharedPatternTreesComponent>()) {
      if (const Entity sharedHost = shared->host(branchType); sharedHost != entt::null) {
        host = EntityHandle(*host.registry(), sharedHost);
      }
    }
    return host.try_get<ComputedShadowTreeComponent>();
  }

  /// Whether a limit refused the tree of \p host for \p branchType.
  bool isOffscreenTreeRefused(EntityHandle host, ShadowBranchType branchType) const {
    const auto* trees = offscreenTrees(host, branchType);
    return trees && trees->isRefused(branchType);
  }

  std::optional<SubtreeInfo> instantiateOffscreenSubtree(EntityHandle shadowHostHandle,
                                                         ShadowBranchType branchType,
                                                         Entity targetEntity = entt::null) {
    const auto* computedShadowTree = offscreenTrees(shadowHostHandle, branchType);
    if (!computedShadowTree) {
      return std::nullopt;
    }

    const std::optional<size_t> maybeShadowIndex =
        targetEntity != entt::null
            ? computedShadowTree->findOffscreenShadow(branchType, targetEntity)
            : computedShadowTree->findOffscreenShadow(branchType);
    if (!maybeShadowIndex) {
      return std::nullopt;
    }

    Entity firstEntity = computedShadowTree->offscreenShadowRoot(maybeShadowIndex.value());

    // INVARIANT: Reuse a subtree that was traversed before, for example by another shadow entity
    // with the same light entity. A second traversal would emplace duplicate instances, which
    // asserts. `resolveMask` finds mask recursion before this.
    if (const auto* root = registry_.try_get<RenderingInstanceComponent>(firstEntity)) {
      const Entity lastEntity = root->subtreeLastEntity;
      return SubtreeInfo{firstEntity, lastEntity != entt::null ? lastEntity : firstEntity, 0};
    }

    const Entity savedOffscreenRoot = std::exchange(offscreenRoot_, firstEntity);
    const bool savedOnIsolatedSpine = std::exchange(onIsolatedSpine_, false);
    const Entity savedLastRenderedEntity = lastRenderedEntity_;
    // INVARIANT: Restore the counts. This content is not a part of the box of the element that uses
    // it. Only the renderer knows whether the element shows it, and counts its losses when it does.
    const std::size_t savedRefusedContents = refusedContents_;
    const std::size_t savedLostAnimations = lostAnimations_;
    Entity lastEntity = entt::null;
    traverseTree(firstEntity, &lastEntity);
    refusedContents_ = savedRefusedContents;
    lostAnimations_ = savedLostAnimations;
    onIsolatedSpine_ = savedOnIsolatedSpine;
    offscreenRoot_ = savedOffscreenRoot;
    // INVARIANT: Restore the last rendered entity. Only the element that uses this content draws
    // it, so it must not end the tree of that element.
    lastRenderedEntity_ = savedLastRenderedEntity;

    if (lastEntity != entt::null) {
      return SubtreeInfo{firstEntity, lastEntity, 0};
    } else {
      return std::nullopt;
    }
  }

  ResolvedPaintServer resolveExternalHostPaint(ShadowBranchType branchType) {
    const ResolvedPaintServer resolved =
        StyleSystem::externalHostPaint(registry_, branchType == ShadowBranchType::OffscreenStroke);
    if (const auto* reference = std::get_if<PaintResolvedReference>(&resolved);
        reference && reference->reference.handle.all_of<ComputedPatternComponent>()) {
      StyleSystem::rejectExternalHostResource(registry_);
      if (reference->fallback) {
        return PaintServer::Solid(*reference->fallback);
      }
      return PaintServer::None();
    }
    return resolved;
  }

  /// Records on a text instance the paints that `context-fill` and `context-stroke` take in its
  /// spans: the current context element's paints, resolved like the text's own context paint.
  void resolveSpanContextPaints(EntityHandle dataHandle, RenderingInstanceComponent& instance) {
    if (!dataHandle.all_of<ComputedTextComponent>() && instance.textSpanRoot == entt::null) {
      return;
    }
    instance.spanContextFill =
        resolvePaint(ShadowBranchType::OffscreenFill, dataHandle,
                     PaintServer(PaintServer::ContextFill()), instance.worldFromEntityTransform);
    instance.spanContextStroke =
        resolvePaint(ShadowBranchType::OffscreenStroke, dataHandle,
                     PaintServer(PaintServer::ContextStroke()), instance.worldFromEntityTransform);
  }

  /// The element that has the tree of the pattern \p patternElement for \p styleHandle. An instance
  /// shares the tree of the element it shows if that element refers to the same pattern. Otherwise,
  /// for example if it inherits the paint from a `<use>`, it has a tree of its own, or in offscreen
  /// content shares one with other instances of the element.
  EntityHandle patternTreeHost(EntityHandle styleHandle, ShadowBranchType branchType,
                               Entity patternElement) const {
    if (const auto* shadow = styleHandle.try_get<ShadowEntityComponent>()) {
      const EntityHandle dataHandle(registry_, shadow->lightEntity);
      if (const auto* offscreen = dataHandle.try_get<OffscreenShadowTreeComponent>()) {
        const auto target = offscreen->branchTargetEntity(registry_, branchType);
        if (target && target->handle.entity() == patternElement) {
          return dataHandle;
        }
      }
    }
    return styleHandle;
  }

  ResolvedPaintServer resolvePatternReference(ShadowBranchType branchType, EntityHandle styleHandle,
                                              const PaintServer::ElementReference& ref,
                                              const ResolvedReference& resolvedRef) {
    const Entity patternElement = resolvedRef.handle.entity();
    if (activePatternElements_.contains(patternElement)) {
      return ref.fallback ? ResolvedPaintServer(PaintServer::Solid(ref.fallback.value()))
                          : ResolvedPaintServer(PaintServer::None());
    }
    if (isAtOffscreenReferenceLimit()) {
      return PaintResolvedReference{resolvedRef, ref.fallback, std::nullopt, std::nullopt,
                                    /*contentRefused=*/true};
    }
    activePatternElements_.insert(patternElement);
    const EntityHandle treeHost = patternTreeHost(styleHandle, branchType, patternElement);
    auto subtree = instantiateOffscreenSubtree(treeHost, branchType);
    activePatternElements_.erase(patternElement);
    return PaintResolvedReference{resolvedRef, ref.fallback, std::move(subtree), std::nullopt,
                                  isOffscreenTreeRefused(treeHost, branchType)};
  }

  ResolvedPaintServer resolvePaint(ShadowBranchType branchType, EntityHandle styleHandle,
                                   const PaintServer& paint, const Transform2d& worldFromEntity,
                                   bool externalHost = false) {
    if (externalHost) {
      return resolveExternalHostPaint(branchType);
    }
    if (paint.is<PaintServer::Solid>()) {
      return paint.get<PaintServer::Solid>();
    }
    if (paint.is<PaintServer::ElementReference>()) {
      const PaintServer::ElementReference& ref = paint.get<PaintServer::ElementReference>();
      if (auto resolvedRef = resolvePaintServerReference(ref.reference);
          resolvedRef && IsValidPaintServer(resolvedRef->handle)) {
        if (resolvedRef->handle.all_of<ComputedPatternComponent>()) {
          return resolvePatternReference(branchType, styleHandle, ref, resolvedRef.value());
        }
        return PaintResolvedReference{resolvedRef.value(), ref.fallback,
                                      instantiateOffscreenSubtree(styleHandle, branchType),
                                      std::nullopt};
      }
      return ref.fallback ? ResolvedPaintServer(PaintServer::Solid(ref.fallback.value()))
                          : ResolvedPaintServer(PaintServer::None());
    }
    if (paint.is<PaintServer::ContextFill>()) {
      return resolveContextPaint(contextPaintServers_.contextFill, /*seededFromStroke=*/false,
                                 worldFromEntity);
    }
    if (paint.is<PaintServer::ContextStroke>()) {
      return resolveContextPaint(contextPaintServers_.contextStroke, /*seededFromStroke=*/true,
                                 worldFromEntity);
    }
    return PaintServer::None();
  }

  /**
   * Substitute a `context-fill` / `context-stroke` paint with the context element's resolved
   * paint. Solid colors and `none` pass through unchanged; gradient/pattern references are
   * augmented with a \ref PaintContextRemap so the renderer evaluates them in the context
   * element's space (objectBoundingBox units against the context bounding box, coordinates
   * remapped from the context element's user space into the consuming entity's space).
   *
   * @param storedPaint The context element's resolved paint.
   * @param seededFromStroke True if this paint came from the context element's stroke (used for
   *   draw-time resolution of marker contexts).
   * @param worldFromEntity The consuming entity's world transform, in the same tree-world as
   *   \ref ContextPaintServers::worldFromContextTransform.
   */
  /// Rejects a pattern reference belonging to another document's registry (external `<use>`),
  /// matching \ref resolveExternalHostPaint.
  ResolvedPaintServer rejectCrossRegistryPattern(const PaintResolvedReference& ref) {
    StyleSystem::rejectExternalHostResource(registry_);
    if (ref.fallback) {
      return PaintServer::Solid(*ref.fallback);
    }
    return PaintServer::None();
  }

  ResolvedPaintServer resolveContextPaint(const ResolvedPaintServer& storedPaint,
                                          bool seededFromStroke,
                                          const Transform2d& worldFromEntity) {
    const auto* ref = std::get_if<PaintResolvedReference>(&storedPaint);
    if (!ref) {
      return storedPaint;
    }
    if (ref->reference.handle.registry() != &registry_ &&
        ref->reference.handle.all_of<ComputedPatternComponent>()) {
      return rejectCrossRegistryPattern(*ref);
    }

    PaintResolvedReference augmented = *ref;
    if (augmented.contextRemap && augmented.contextRemap->resolveAtDrawTime) {
      // INVARIANT: Do not compose a transform here, and keep the original context bounds. The
      // renderer driver computes the transform from the active marker context at draw time, and
      // would overwrite it.
      return augmented;
    }

    if (contextPaintServers_.resolveAtDrawTime) {
      // INVARIANT: Marker content is placed per path vertex at draw time, so the driver computes
      // the transform then. A paint that was itself inherited keeps its original context bounds, or
      // its `objectBoundingBox` units would refer to the wrong element.
      const Box2d contextBounds = augmented.contextRemap ? augmented.contextRemap->contextBounds
                                                         : contextPaintServers_.contextBounds;
      const bool lacksRefusedContent = augmented.contextRemap
                                           ? augmented.contextRemap->lacksRefusedContent
                                           : contextPaintServers_.lacksRefusedContent;
      augmented.contextRemap =
          PaintContextRemap{contextBounds, Transform2d(), /*resolveAtDrawTime=*/true,
                            seededFromStroke, lacksRefusedContent};
    } else {
      const Transform2d entityFromContextTransform =
          contextPaintServers_.worldFromContextTransform * worldFromEntity.inverse();
      if (augmented.contextRemap) {
        // INVARIANT: A paint that was itself inherited keeps its original context bounds. Its
        // transform goes on from there: originalContext -> contextElement -> thisEntity.
        augmented.contextRemap->entityFromContextTransform =
            augmented.contextRemap->entityFromContextTransform * entityFromContextTransform;
      } else {
        augmented.contextRemap =
            PaintContextRemap{contextPaintServers_.contextBounds, entityFromContextTransform,
                              /*resolveAtDrawTime=*/false, /*seededFromStroke=*/false,
                              contextPaintServers_.lacksRefusedContent};
      }
    }

    return augmented;
  }

  /**
   * Compute the bounding box of a shadow-tree host's content in the host's local space, used as
   * the context bounding box for `context-fill` / `context-stroke` paints with
   * `objectBoundingBox` units.
   *
   * Accumulates bottom-up: each element's box is the union of its own tight path bounds and its
   * children's boxes mapped through the child transforms, taking an axis-aligned bounding box at
   * every level. This matches how resvg computes group bounding boxes (`Group::bounding_box`), so
   * rotated subtrees produce the same (level-wise AABB) context box as the reference renders.
   *
   * @param rootEntity Style/shadow entity of the shadow-tree host (e.g. the \ref xml_use element).
   * @param[out] lacksContent Set if a limit refused content of the box.
   */
  Box2d computeSubtreeContextBounds(Entity rootEntity, bool& lacksContent) {
    return subtreeBoundsInLocalSpace(rootEntity, lacksContent).value_or(Box2d());
  }

  /// Object bounding box of a `<text>` element (light or shadow occurrence) in its local space,
  /// or `std::nullopt` when @p dataHandle is not a text root or has empty bounds.
  std::optional<Box2d> textObjectBoundsInLocalSpace(Entity entity, EntityHandle dataHandle) {
#ifdef DONNER_TEXT_ENABLED
    if (!dataHandle.all_of<TextRootComponent>()) {
      return std::nullopt;
    }
    const auto* textEngine = registry_.ctx().find<TextEngine>();
    if (textEngine == nullptr) {
      return std::nullopt;
    }
    Box2d textBox;
    if (registry_.all_of<ShadowEntityComponent>(entity)) {
      const auto* text = dataHandle.try_get<ComputedTextComponent>();
      if (text == nullptr) {
        return std::nullopt;
      }
      const auto styleContext = BuildShadowTextStyleContext(registry_, entity, *text);
      if (!styleContext) {
        return std::nullopt;
      }
      textBox = textEngine->occurrenceGeometry(dataHandle, *styleContext).emBoxBounds;
    } else {
      textBox = textEngine->computedObjectBoundingBox(dataHandle);
    }
    return textBox.isEmpty() ? std::nullopt : std::optional(textBox);
#else
    (void)entity;
    (void)dataHandle;
    return std::nullopt;
#endif
  }

  /// Whether @p entity renders in the current tree and may contribute to subtree context bounds.
  bool isRenderedForSubtreeBounds(Entity entity, EntityHandle dataHandle) const {
    if (!HasRenderableType(dataHandle) ||
        IsFilterElementFamily(dataHandle.get<ElementTypeComponent>().type())) {
      return false;
    }
    if (const auto* behavior = dataHandle.try_get<RenderingBehaviorComponent>()) {
      if (behavior->behavior == RenderingBehavior::Nonrenderable && !ignoreNonrenderable_) {
        return false;
      }
      if (behavior->behavior == RenderingBehavior::ShadowOnlyChildren &&
          !IsInstanceRoot(registry_, entity)) {
        return false;
      }
    }
    if (IsSizedElementEmpty(registry_, entity, dataHandle)) {
      return false;
    }
    const auto* style = registry_.try_get<ComputedStyleComponent>(entity);
    return !style || !style->properties() ||
           style->properties()->display.get().value() != Display::None;
  }

  struct SubtreeBoundsFrame {
    Transform2d worldFromEntity;
    Transform2d entityFromWorld;
    std::optional<Box2d> bounds;
    Entity nextChild = entt::null;
  };

  std::optional<SubtreeBoundsFrame> prepareSubtreeBoundsFrame(Entity entity, bool& lacksContent) {
    const auto* shadowEntityComponent = registry_.try_get<ShadowEntityComponent>(entity);
    const EntityHandle dataHandle(
        registry_, shadowEntityComponent ? shadowEntityComponent->lightEntity : entity);
    if (!isRenderedForSubtreeBounds(entity, dataHandle)) {
      return std::nullopt;
    }
    const std::optional<Transform2d> maybeWorldFromEntity =
        tryResolveWorldFromEntityTransform(entity);
    if (!maybeWorldFromEntity.has_value()) {
      return std::nullopt;
    }

    lacksContent = lacksContent || isContentRefused(EntityHandle(registry_, entity), dataHandle);
    SubtreeBoundsFrame frame{
        .worldFromEntity = *maybeWorldFromEntity,
        .entityFromWorld = maybeWorldFromEntity->inverse(),
    };
    const auto addBox = [&frame](const Box2d& box) {
      frame.bounds = frame.bounds ? Box2d::Union(*frame.bounds, box) : box;
    };

    if (const auto* path = ShapeSystem::geometryHandle(EntityHandle(registry_, entity))
                               .try_get<ComputedPathComponent>();
        path && !path->spline.empty()) {
      addBox(path->localBounds());
    }
    if (const std::optional<Box2d> textBounds = textObjectBoundsInLocalSpace(entity, dataHandle)) {
      addBox(*textBounds);
      return frame;
    }
    if (RendersWithoutChildren(dataHandle.try_get<RenderingBehaviorComponent>())) {
      return frame;
    }
    frame.nextChild = registry_.get<donner::components::TreeComponent>(entity).firstChild();
    return frame;
  }

  /**
   * Bounds of @p rootEntity's own geometry plus its descendants, in the coordinate space
   * established by @p rootEntity (i.e. the space its children live in). See
   * \ref computeSubtreeContextBounds.
   */
  std::optional<Box2d> subtreeBoundsInLocalSpace(Entity rootEntity, bool& lacksContent) {
    std::vector<SubtreeBoundsFrame> stack;
    if (std::optional<SubtreeBoundsFrame> rootFrame =
            prepareSubtreeBoundsFrame(rootEntity, lacksContent)) {
      stack.push_back(std::move(*rootFrame));
    } else {
      return std::nullopt;
    }

    while (!stack.empty()) {
      SubtreeBoundsFrame& frame = stack.back();
      if (frame.nextChild != entt::null) {
        const Entity cur = frame.nextChild;
        frame.nextChild = registry_.get<donner::components::TreeComponent>(cur).nextSibling();
        if (std::optional<SubtreeBoundsFrame> childFrame =
                prepareSubtreeBoundsFrame(cur, lacksContent)) {
          stack.push_back(std::move(*childFrame));
        }
        continue;
      }

      SubtreeBoundsFrame finished = std::move(stack.back());
      stack.pop_back();
      if (stack.empty()) {
        return finished.bounds;
      }
      if (finished.bounds.has_value()) {
        SubtreeBoundsFrame& parent = stack.back();
        const Transform2d entityFromChild = finished.worldFromEntity * parent.entityFromWorld;
        const Box2d transformed = entityFromChild.transformBox(*finished.bounds);
        parent.bounds = parent.bounds ? Box2d::Union(*parent.bounds, transformed) : transformed;
      }
    }

    return std::nullopt;
  }

  /// Whether a limit refused a part of the paint server \p handle other than the content of a
  /// pattern.
  static bool LacksPaintServerValues(EntityHandle handle) {
    const auto* gradient = handle.try_get<ComputedGradientComponent>();
    const auto* pattern = handle.try_get<ComputedPatternComponent>();
    return (gradient && gradient->lacksRefusedValues) || (pattern && pattern->lacksRefusedValues);
  }

  /// Whether a limit refused the paint server of \p paint, or a part of it other than the content
  /// of a pattern.
  /// @param paint Paint of an element.
  /// @param resolved What \ref resolvePaint returned for \p paint.
  bool isPaintLost(const std::optional<PaintServer>& paint, const ResolvedPaintServer& resolved) {
    if (const auto* reference = std::get_if<PaintResolvedReference>(&resolved)) {
      return LacksPaintServerValues(reference->reference.handle);
    }
    if (!paint) {
      return false;
    }
    if (paint->is<PaintServer::ContextFill>()) {
      return contextPaintServers_.lost.fill;
    }
    if (paint->is<PaintServer::ContextStroke>()) {
      return contextPaintServers_.lost.stroke;
    }
    return paint->is<PaintServer::ElementReference>() &&
           IsReferenceLost(registry_, paint->get<PaintServer::ElementReference>().reference);
  }

  /// Finds which paints of \p instance a limit refused, and marks the instance, unless they are
  /// only for the `context-fill` and `context-stroke` of its content.
  LostPaints findLostPaints(const PropertyRegistry& properties, bool setsContextColors,
                            RenderingInstanceComponent& instance) {
    const LostPaints lost{.fill = isPaintLost(properties.fill.get(), instance.resolvedFill),
                          .stroke = isPaintLost(properties.stroke.get(), instance.resolvedStroke)};
    instance.lacksReference |= !setsContextColors && (lost.fill || lost.stroke);
    return lost;
  }

  /// Marks \p instance if it is visible and one of its markers lost its id.
  void findLostMarkers(const PropertyRegistry& properties, RenderingInstanceComponent& instance) {
    const auto isLost = [this](const std::optional<Reference>& marker) {
      return marker && IsReferenceLost(registry_, *marker);
    };
    if (instance.visible &&
        (isLost(properties.markerStart.get()) || isLost(properties.markerMid.get()) ||
         isLost(properties.markerEnd.get()))) {
      instance.lacksReference = true;
    }
  }

  /// Clips \p instance with a basic shape, or with nothing if \p clip refers to a clip path that a
  /// limit refused.
  void setBasicClip(const ClipPath& clip, RenderingInstanceComponent& instance,
                    ComputedClipPathsComponent& paths) {
    const bool isLost = std::holds_alternative<Reference>(clip.value);
    instance.basicClipPath = true;
    paths.basicShape.emplace(isLost ? emptyClipGeometry_
                                    : std::make_shared<const Path>(basicShapeClipPath(
                                          instance.styleHandle(registry_), clip)),
                             Transform2d(), isLost ? ClipRule::NonZero : clip.clipRule(), true, 0);
    paths.geometryRefused = isLost || circleClipBudget_.rejected;
  }

  void instantiateClipPath(EntityHandle dataHandle, Entity styleEntity,
                           RenderingInstanceComponent& instance, const ClipPath& clip) {
    const auto* reference = std::get_if<Reference>(&clip.value);
    const ResolvedClipPath resolved = resolveClipPath(dataHandle, clip);
    if (reference && !resolved.valid() && !IsReferenceLost(registry_, *reference)) {
      return;
    }
    auto& paths = registry_.emplace<ComputedClipPathsComponent>(styleEntity);
#ifdef DONNER_TEXT_ENABLED
    std::optional<FontManager::DependencyCapture> capture;
    auto* fontManager = registry_.ctx().find<FontManager>();
    if (fontManager) {
      capture.emplace(*fontManager, paths.fontDependencies);
    }
#endif
    if (!resolved.valid()) {
      setBasicClip(clip, instance, paths);
    } else {
      instance.clipPath = resolved;
      RecursionGuard guard;
      guard.add(styleEntity);
      ClipPathTraversalState state{guard};
      BuiltClipPath built =
          buildOrReuseSharedClipPath(resolved.reference.handle, state, /*depth=*/0);
      paths.sharedList = std::move(built.list);
      paths.geometryRefused =
          state.budgetExceeded || (paths.sharedList && paths.sharedList->geometryRefused);
      paths.hasRefusedContent = built.contentRefused;
    }
#ifdef DONNER_TEXT_ENABLED
    capture.reset();
    if (fontManager) {
      paths.fontResourceRevision = fontManager->fontResourceRevision();
      paths.hostFontKey = fontManager->hostFontKey();
    }
#endif
  }

  ResolvedClipPath resolveClipPath(EntityHandle dataHandle, const ClipPath& clip) {
    const auto* reference = std::get_if<Reference>(&clip.value);
    if (!reference) {
      return ResolvedClipPath{ResolvedReference{EntityHandle()}, ClipPathUnits::Default};
    }
    if (auto resolvedRef = reference->resolve(*dataHandle.registry());
        resolvedRef && IsValidClipPath(resolvedRef->handle)) {
      return ResolvedClipPath{
          resolvedRef.value(),
          PresentedClipPathUnits(*resolvedRef->handle.registry(), resolvedRef->handle.entity())};
    }

    return ResolvedClipPath{ResolvedReference{EntityHandle()}, ClipPathUnits::Default};
  }

  /// Whether resolving \p maskHandle would recurse, because it or the mask of its own `mask`
  /// property is active.
  bool maskHasDirectCycle(EntityHandle maskHandle) const {
    const Entity maskElement = maskHandle.entity();
    if (activeMaskElements_.contains(maskElement)) {
      return true;
    }
    // INVARIANT: Look one mask ahead. A mask whose own mask is already active is part of a cycle,
    // so the reference to it is invalid too.
    const auto* maskStyle = maskHandle.try_get<ComputedStyleComponent>();
    if (!maskStyle || !maskStyle->properties()) {
      return false;
    }
    const auto* nestedMasks = maskStyle->properties()->maskImage.getStoredValue();
    if (!nestedMasks) {
      return false;
    }
    for (const MaskImageSource& src : *nestedMasks) {
      if (const auto* nestedMask = std::get_if<Reference>(&src.value)) {
        const auto nestedRef = nestedMask->resolve(*maskHandle.registry());
        if (nestedRef && activeMaskElements_.contains(nestedRef->handle.entity())) {
          return true;
        }
      }
    }
    return false;
  }

  EntityHandle resolveOffscreenShadowHost(EntityHandle styleHandle) const {
    if (const auto* shadowEntity = styleHandle.try_get<ShadowEntityComponent>()) {
      return EntityHandle(*styleHandle.registry(), shadowEntity->lightEntity);
    }
    return styleHandle;
  }

  bool isShadowBudgetRejected() const {
    const auto* budget = registry_.ctx().find<ShadowTreeResourceBudget>();
    return budget != nullptr && budget->rejected();
  }

  bool hasRejectedMaskBranches(EntityHandle styleHandle) const {
    if (const auto* offscreen = styleHandle.try_get<OffscreenShadowTreeComponent>();
        offscreen != nullptr && offscreen->maskBranchesRejected()) {
      return true;
    }
    const EntityHandle shadowTreeHost = resolveOffscreenShadowHost(styleHandle);
    if (shadowTreeHost == styleHandle) {
      return false;
    }
    const auto* offscreen = shadowTreeHost.try_get<OffscreenShadowTreeComponent>();
    return offscreen != nullptr && offscreen->maskBranchesRejected();
  }

  /// Finds the `<mask>` that \p ref refers to, if it can be a layer of the mask of \p styleHandle.
  /// The result is empty if it cannot.
  /// @param styleHandle Element with the mask.
  /// @param ref Reference of the layer.
  /// @param outRefused Set to true if a limit refused the `<mask>` or its copy.
  ResolvedReference findMaskElement(EntityHandle styleHandle, const Reference& ref,
                                    bool& outRefused) const {
    const auto resolvedRef = ref.resolve(*styleHandle.registry());
    if (!resolvedRef && IsReferenceLost(registry_, ref)) {
      outRefused = true;
      return {};
    }
    if (!resolvedRef || !IsValidMask(resolvedRef->handle) ||
        maskHasDirectCycle(resolvedRef->handle)) {
      return {};
    }
    if (isAtOffscreenReferenceLimit()) {
      outRefused = true;
      return {};
    }
    const auto* computedShadow =
        resolveOffscreenShadowHost(styleHandle).try_get<ComputedShadowTreeComponent>();
    if (computedShadow == nullptr ||
        !computedShadow
             ->findOffscreenShadow(ShadowBranchType::OffscreenMask, resolvedRef->handle.entity())
             .has_value()) {
      outRefused |= isShadowBudgetRejected();
      return {};
    }
    return *resolvedRef;
  }

  /// Finds the `<mask>` of each layer in \p images, or returns std::nullopt if a limit refused one.
  std::optional<std::vector<ResolvedReference>> findMaskElements(
      EntityHandle styleHandle, const std::vector<MaskImageSource>& images) const {
    std::vector<ResolvedReference> result(images.size());
    bool refused = false;
    for (std::size_t i = 0; i < images.size() && !refused; ++i) {
      if (const auto* ref = std::get_if<Reference>(&images[i].value)) {
        result[i] = findMaskElement(styleHandle, *ref, refused);
      }
    }
    return refused ? std::nullopt : std::optional(std::move(result));
  }

  void populateMaskElementLayer(EntityHandle styleHandle, const ResolvedReference& mask,
                                ResolvedMaskLayer& layer) {
    const Entity maskElement = mask.handle.entity();
    activeMaskElements_.insert(maskElement);
    layer.subtreeInfo = instantiateOffscreenSubtree(resolveOffscreenShadowHost(styleHandle),
                                                    ShadowBranchType::OffscreenMask, maskElement);
    activeMaskElements_.erase(maskElement);
    layer.reference = mask;
    layer.contentUnits =
        PresentedMaskComponent(*mask.handle.registry(), maskElement)->maskContentUnits;
  }

  /// Fills in the image of \p layer.
  /// @param styleHandle Element with the mask.
  /// @param src Source of the layer.
  /// @param mask The `<mask>` of the layer, or empty if the layer has none.
  /// @param layer Layer to fill in.
  /// @return False if the layer has no image.
  bool populateMaskLayerSource(EntityHandle styleHandle, const MaskImageSource& src,
                               const ResolvedReference& mask, ResolvedMaskLayer& layer) {
    if (mask.valid()) {
      populateMaskElementLayer(styleHandle, mask, layer);
      return true;
    }
    if (const auto* lin = std::get_if<CssLinearGradient>(&src.value)) {
      layer.cssImage = lin;
      return true;
    }
    if (const auto* radial = std::get_if<CssRadialGradient>(&src.value)) {
      layer.cssImage = radial;
      return true;
    }
    layer.isNone = true;
    return false;
  }

  template <typename T>
  static T IndexedMaskProp(const std::vector<T>* values, std::size_t index, T fallback) {
    return (values == nullptr || values->empty()) ? fallback : (*values)[index % values->size()];
  }

  ResolvedMaskLayerResourceBudget& maskLayerBudget() {
    if (auto* budget = registry_.ctx().find<ResolvedMaskLayerResourceBudget>()) {
      return *budget;
    }
    return registry_.ctx().emplace<ResolvedMaskLayerResourceBudget>();
  }

  static bool IsCssOnlyMaskImages(const std::vector<MaskImageSource>& images) {
    return std::none_of(images.begin(), images.end(), [](const MaskImageSource& src) {
      return std::holds_alternative<Reference>(src.value);
    });
  }

  /// Whether the mask is valid CSS that needs more layers, stops or content than we draw.
  bool isMaskOverLimits(EntityHandle styleHandle,
                        const std::vector<MaskImageSource>& images) const {
    return MaskImagesExceedLimits(images) || hasRejectedMaskBranches(styleHandle);
  }

  static ResolvedMask MakeRejectedMask() {
    ResolvedMask rejected;
    rejected.sharedLayers = ResolvedMask::RejectedEmptyMaskLayers();
    return rejected;
  }

  std::shared_ptr<const std::vector<ResolvedMaskLayer>> buildMaskLayers(
      EntityHandle styleHandle, const PropertyRegistry& properties,
      const std::vector<MaskImageSource>& images, bool& outAnyValidLayer, bool& outBudgetRejected) {
    const auto* modes = properties.maskMode.getStoredValue();
    const auto* repeats = properties.maskRepeat.getStoredValue();
    const auto* positions = properties.maskPosition.getStoredValue();
    const auto* clips = properties.maskClip.getStoredValue();
    const auto* origins = properties.maskOrigin.getStoredValue();
    const auto* sizes = properties.maskSize.getStoredValue();
    const auto* composites = properties.maskComposite.getStoredValue();

    // INVARIANT: Look for a refused layer before any content is instantiated. The renderer draws
    // the instances of a layer like other content if no mask refers to them.
    const std::optional<std::vector<ResolvedReference>> maskElements =
        findMaskElements(styleHandle, images);
    outAnyValidLayer = false;
    outBudgetRejected = !maskElements;
    if (!maskElements) {
      return nullptr;
    }

    std::vector<ResolvedMaskLayer> built;
    built.reserve(images.size());
    for (std::size_t i = 0; i < images.size(); ++i) {
      ResolvedMaskLayer layer;
      layer.mode = IndexedMaskProp(modes, i, MaskMode::MatchSource);
      layer.repeat = IndexedMaskProp(repeats, i, MaskRepeat{});
      layer.position = IndexedMaskProp(positions, i, MaskPosition{});
      layer.clip = IndexedMaskProp(clips, i, MaskGeometryBox::BorderBox);
      layer.origin = IndexedMaskProp(origins, i, MaskGeometryBox::BorderBox);
      layer.size = IndexedMaskProp(sizes, i, MaskSize{});
      layer.composite = IndexedMaskProp(composites, i, MaskComposite::Add);
      outAnyValidLayer |=
          populateMaskLayerSource(styleHandle, images[i], (*maskElements)[i], layer);
      built.push_back(std::move(layer));
    }
    if (!outAnyValidLayer) {
      return nullptr;
    }
    return std::make_shared<const std::vector<ResolvedMaskLayer>>(std::move(built));
  }

  std::optional<ResolvedMask> lookupCachedCssMaskLayers(
      const std::shared_ptr<const void>& styleOwner, bool cacheable) const {
    if (!cacheable) {
      return std::nullopt;
    }
    const auto it = sharedCssMaskLayersCache_.find(styleOwner);
    if (it == sharedCssMaskLayersCache_.end()) {
      return std::nullopt;
    }
    if (it->second == nullptr) {
      return ResolvedMask{};
    }
    ResolvedMask cached;
    cached.sharedLayers = it->second;
    cached.computedStyleOwner = styleOwner;
    return cached;
  }

  static ResolvedMask FinalizeResolvedMask(
      std::shared_ptr<const std::vector<ResolvedMaskLayer>> shared,
      std::shared_ptr<const void> styleOwner) {
    if (shared == nullptr || shared->empty()) {
      return {};
    }
    ResolvedMask result;
    result.sharedLayers = std::move(shared);
    result.computedStyleOwner = std::move(styleOwner);
    if (result.sharedLayers->size() == 1 && (*result.sharedLayers)[0].isMaskElement()) {
      result.reference = (*result.sharedLayers)[0].reference;
      result.subtreeInfo = (*result.sharedLayers)[0].subtreeInfo;
      result.contentUnits = (*result.sharedLayers)[0].contentUnits;
    }
    return result;
  }

  ResolvedMask resolveMaskLayers(EntityHandle styleHandle, const PropertyRegistry& properties) {
    const auto* images = properties.maskImage.getStoredValue();
    if (!images || images->empty()) {
      return {};
    }
    if (isMaskOverLimits(styleHandle, *images)) {
      return MakeRejectedMask();
    }

    const auto* styleComp = styleHandle.try_get<ComputedStyleComponent>();
    const std::shared_ptr<const void> styleOwner = styleComp ? styleComp->style : nullptr;
    const bool cacheable = styleOwner != nullptr && IsCssOnlyMaskImages(*images);
    if (auto cached = lookupCachedCssMaskLayers(styleOwner, cacheable)) {
      return std::move(*cached);
    }

    if (!maskLayerBudget().reserve(images->size())) {
      return MakeRejectedMask();
    }

    bool anyValidLayer = false;
    bool budgetRejected = false;
    auto shared = buildMaskLayers(styleHandle, properties, *images, anyValidLayer, budgetRejected);
    if (budgetRejected) {
      return MakeRejectedMask();
    }
    if (cacheable) {
      sharedCssMaskLayersCache_.emplace(styleOwner, shared);
    }
    return anyValidLayer ? FinalizeResolvedMask(std::move(shared), styleOwner) : ResolvedMask{};
  }

  /// Sets the mask of \p instance. If the `mask` attribute found no room, the mask is a rejected
  /// one, which hides the element.
  void instantiateMask(Entity styleEntity, RenderingInstanceComponent& instance,
                       const PropertyRegistry& properties) {
    if (properties.hasMaskLayers()) {
      if (auto resolved = resolveMaskLayers(EntityHandle(registry_, styleEntity), properties);
          resolved.valid()) {
        instance.mask = std::move(resolved);
      }
    } else if (lacksMaskAttribute(styleEntity, properties)) {
      instance.mask = MakeRejectedMask();
    }
  }

  std::optional<ResolvedMarkerLengths> resolveMarkerLengths(EntityHandle dataHandle,
                                                            EntityHandle markerHandle) {
    Registry& registry = *dataHandle.registry();
    const Entity target = markerHandle.entity();
    const std::array<std::string_view, 4> names = {"markerWidth", "markerHeight", "refX", "refY"};
    if (std::none_of(names.begin(), names.end(), [&](std::string_view name) {
          return ContextualLengthFor(registry, target, name) != nullptr;
        })) {
      return std::nullopt;
    }
    LayoutSystem layout;
    const Box2d viewport = layout.getViewBoxAround(markerHandle);
    const Box2d referenceViewport =
        layout.overridesViewBox(markerHandle) ? layout.getViewBox(markerHandle) : viewport;
    const auto& marker = markerHandle.get<MarkerComponent>();
    const std::array<Lengthd, 4> bases = {marker.markerWidth, marker.markerHeight, marker.refX,
                                          marker.refY};
    std::array<double, 4> resolved;
    for (std::size_t i = 0; i < names.size(); ++i) {
      AnimationValueContext context;
      context.viewBox = i < 2 ? viewport : referenceViewport;
      context.extent = i % 2 == 0 ? Lengthd::Extent::X : Lengthd::Extent::Y;
      const Lengthd length =
          ResolveContextualLength(registry, target, names[i], bases[i], context).value_or(bases[i]);
      resolved[i] = length.toPixels(context.viewBox, context.fontMetrics, context.extent);
    }
    return ResolvedMarkerLengths{resolved[0], resolved[1], resolved[2], resolved[3]};
  }

  bool isMarkerReferenceBlocked(Entity markerElement) {
    if (!activeMarkerStack_.empty() &&
        cyclicMarkerReferences_.count({activeMarkerStack_.back(), markerElement})) {
      return true;
    }
    if (activeMarkerElements_.contains(markerElement)) {
      if (!activeMarkerStack_.empty()) {
        cyclicMarkerReferences_.insert({activeMarkerStack_.back(), markerElement});
      }
      return true;
    }
    return false;
  }

  ResolvedMarker resolveMarker(EntityHandle dataHandle, EntityHandle styleHandle,
                               const Reference& reference, ShadowBranchType branchType) {
    auto resolvedRef = reference.resolve(*styleHandle.registry());
    if (!resolvedRef || !IsValidMarker(resolvedRef->handle)) {
      return ResolvedMarker{ResolvedReference{EntityHandle()}, std::nullopt, MarkerUnits::Default};
    }
    const Entity markerElement = resolvedRef->handle.entity();
    if (isMarkerReferenceBlocked(markerElement)) {
      return ResolvedMarker{ResolvedReference{EntityHandle()}, std::nullopt, MarkerUnits::Default};
    }

    const EntityHandle shadowTreeHost = resolveOffscreenShadowHost(styleHandle);
    const auto* computedShadow = shadowTreeHost.try_get<ComputedShadowTreeComponent>();
    const bool isTooDeep = isAtOffscreenReferenceLimit();
    const bool refused = isTooDeep || (computedShadow && computedShadow->isRefused(branchType));
    if (!refused &&
        (!computedShadow || !computedShadow->findOffscreenShadow(branchType).has_value())) {
      return ResolvedMarker{ResolvedReference{EntityHandle()}, std::nullopt, MarkerUnits::Default};
    }

    activeMarkerElements_.insert(markerElement);
    activeMarkerStack_.push_back(markerElement);
    auto subtree =
        isTooDeep ? std::nullopt : instantiateOffscreenSubtree(shadowTreeHost, branchType);
    activeMarkerStack_.pop_back();
    activeMarkerElements_.erase(markerElement);
    return ResolvedMarker{
        resolvedRef.value(), std::move(subtree),
        PresentedMarkerComponent(*resolvedRef->handle.registry(), resolvedRef->handle.entity())
            ->markerUnits,
        resolveMarkerLengths(dataHandle, resolvedRef->handle), refused};
  }

private:
  static std::shared_ptr<DocumentResourceFamilyBudget> EnsureResourceFamily(Registry& registry) {
    auto& family = registry.ctx().emplace<DocumentResourceFamilyContext>().budget;
    if (!family) {
      family = std::make_shared<DocumentResourceFamilyBudget>();
    }
    return family;
  }

  // NOLINTNEXTLINE(cppcoreguidelines-avoid-const-or-ref-data-members)
  Registry& registry_;  //!< Registry being operated on for rendering..
  /// Covers preparations outside a draw. During a draw it joins the epoch of the draw.
  ScopedClipBitmapDecodeEpoch clipBitmapDecodeEpoch_{EnsureResourceFamily(registry_)};
  /// Geometry of group markers and of text without glyph shapes, which have no path of their own.
  const std::shared_ptr<const Path> emptyClipGeometry_ = std::make_shared<const Path>();
  /// Value of \ref HasLostStylesheet when this pass started.
  const bool documentLostStylesheet_ = HasLostStylesheet(registry_);
  CircleClipGeometryBudget circleClipBudget_;  //!< Shared by all basic-shape clips in this pass.
  bool verbose_;                               //!< If true, enable verbose logging.
  ParseWarningSink& warningSink_;              //!< Receives warnings about external paint.
  bool ignoreNonrenderable_;                   //!< If true, skip the Nonrenderable behavior check.

  int drawOrder_ = 0;  //!< The current draw order index.
#ifdef DONNER_TEXT_ENABLED
  /// Decoration patterns recorded so far, at most \ref kMaxDecorationPatternPaints.
  std::size_t decorationPatternCount_ = 0;
  /// The last text whose box a decoration pattern needed, and that box.
  std::optional<std::pair<Entity, Box2d>> decoratedTextBox_;
#endif
  bool feImageFragment_ = false;  //!< Whether this traversal instantiates an feImage fragment.
  /// Root \ref xml_text entity for the one effect-carrying span about to be instantiated. Cleared
  /// by \ref prepareTraversalNode as soon as that span consumes it.
  Entity currentTextSpanRoot_ = entt::null;
  /// The last entity rendered in the tree being traversed, not counting its offscreen content.
  Entity lastRenderedEntity_ = entt::null;
  /// Cached participating `::first-letter` source entities per text root for this pass.
  std::unordered_map<Entity, std::unordered_set<Entity>> firstLetterSourceCache_;
  /// Number of instances so far that lack content because a limit refused it.
  std::size_t refusedContents_ = 0;
  /// Number of elements so far that lack an animation because of a limit.
  std::size_t lostAnimations_ = 0;
  /// Root of the offscreen subtree, such as pattern or marker content, being instantiated.
  Entity offscreenRoot_ = entt::null;
  /// Holds the current paint servers for resolving the `context-fill` and `context-stroke` paint
  /// values.
  ContextPaintServers contextPaintServers_;

  /// Transform from the SVG document viewBox space to the viewport that clips the root `<svg>`: the
  /// viewBox fit and the document's zoom and pan, without any root `<svg>` `transform`.
  Transform2d clipViewportFromDocumentWorld_;

  /// Transform from the SVG document viewBox space to the canvas (viewBox fit * root transform
  /// * zoom and pan).
  Transform2d canvasFromDocumentWorldTransform_;
  bool canvasTransformValid_ = true;

  /// User's preferred languages for evaluating the `systemLanguage` conditional processing
  /// attribute. Defaults to {"en"} when the document context is unavailable.
  std::vector<RcString> userLanguages_ = {RcString("en")};

public:
  /// Whether traversal stopped early due to the caller's cancellation callback.
  bool wasCancelled() const { return cancelled_; }

private:
  bool isCancelled() {
    if (cancelled_) {
      return true;
    }
    if (shouldCancel_ != nullptr && *shouldCancel_ && (*shouldCancel_)()) {
      cancelled_ = true;
      return true;
    }
    return false;
  }

  /// Extension IRIs the host declared, for evaluating `requiredExtensions`. Empty by default.
  std::vector<RcString> supportedExtensions_;
  const std::function<bool()>* shouldCancel_ = nullptr;
  std::span<const Entity> isolatedSpine_;
  std::size_t isolatedSpineIndex_ = 0;
  bool onIsolatedSpine_ = false;
  bool cancelled_ = false;

  /// The cached languages and extensions, for conditional-processing evaluation. The result
  /// borrows this object's lists, so use it within the evaluation call that receives it.
  ConditionalProcessingContext conditionalContext() const UTILS_LIFETIME_BOUND {
    return ConditionalProcessingContext{.userLanguages = userLanguages_,
                                        .supportedExtensions = supportedExtensions_};
  }

  std::size_t activeOffscreenReferenceDepth() const {
    return activeMaskElements_.size() + activeMarkerElements_.size() +
           activePatternElements_.size();
  }

  /// Whether as many masks, markers and patterns are open as can be inside each other. The content
  /// of one more is refused.
  bool isAtOffscreenReferenceLimit() const {
    return activeOffscreenReferenceDepth() >= RenderingContext::kMaximumOffscreenReferenceDepth;
  }

  /// Tracks mask elements currently being rendered to detect mutual recursion
  /// (e.g., mask1→mask2→mask1). When a mask reference resolves to an element already in this
  /// set, the cycle is broken by treating the mask attribute as "none".
  SmallFlatSet<Entity, 8> activeMaskElements_;

  /// Tracks pattern elements currently being instantiated so recursive pattern fill/stroke
  /// references drop only the cycle-closing paint layer while keeping the element's other layers.
  SmallFlatSet<Entity, 8> activePatternElements_;

  /// Tracks marker elements currently being instantiated so recursive marker references stop
  /// after the first level instead of repeatedly expanding the same cycle.
  SmallFlatSet<Entity, 8> activeMarkerElements_;

  /// Marker expansion order, used to identify the exact reference edge that closes a cycle.
  SmallVector<Entity, 8> activeMarkerStack_;

  /// Cycle-closing marker reference edges, keyed by source and target marker. Decisions remain
  /// active while all markers on one host shape are resolved, so a reciprocal marker does not
  /// expand the same cycle again from the opposite endpoint.
  std::set<std::pair<Entity, Entity>> cyclicMarkerReferences_;

  /// Per-rebuild cache of immutable CSS-only resolved mask layers keyed by the shared immutable
  /// ComputedStyleComponent::style payload, preventing O(N * L) per-instance copies.
  std::unordered_map<std::shared_ptr<const void>,
                     std::shared_ptr<const std::vector<ResolvedMaskLayer>>>
      sharedCssMaskLayersCache_;
};

/**
 * Points \p entity's offscreen shadow tree branch \p branchType at \p reference when it names an
 * element that has \p TargetComponent, and otherwise drops the branch. A branch therefore follows
 * an edit that retargets or removes the reference after an earlier render built it.
 */
template <typename TargetComponent>
void SyncOffscreenBranch(Registry& registry, Entity entity, ShadowBranchType branchType,
                         const Reference* reference) {
  if (reference != nullptr) {
    if (auto resolvedRef = reference->resolve(registry);
        resolvedRef && resolvedRef->handle.all_of<TargetComponent>()) {
      registry.get_or_emplace<OffscreenShadowTreeComponent>(entity).setBranchHref(branchType,
                                                                                  reference->href);
      return;
    }
  }
  if (auto* offscreen = registry.try_get<OffscreenShadowTreeComponent>(entity)) {
    offscreen->clearBranch(branchType);
  }
}

void InstantiatePaintShadowTree(Registry& registry, Entity entity, ShadowBranchType branchType,
                                const std::optional<PaintServer>& paint,
                                ParseWarningSink& warningSink) {
  const Reference* reference = paint && paint->is<PaintServer::ElementReference>()
                                   ? &paint->get<PaintServer::ElementReference>().reference
                                   : nullptr;
  SyncOffscreenBranch<PatternComponent>(registry, entity, branchType, reference);
}

struct CachedMaskShadowBranches {
  std::optional<RcString> primaryHref;
  std::shared_ptr<const std::vector<Reference>> extraRefs;
  bool budgetRejected = false;
};

struct MaskShadowBranchState {
  static_assert(MaskShadowBranchResourceBudget::kMaximumExtraBranchRefs ==
                ShadowTreeResourceBudget::kMaximumGeneratedEntities);

  MaskShadowBranchResourceBudget& budget;
  std::unordered_map<std::shared_ptr<const void>, CachedMaskShadowBranches> cache;
};

CachedMaskShadowBranches BuildCachedMaskShadowBranches(const std::vector<Reference>& uniqueMaskRefs,
                                                       MaskShadowBranchResourceBudget& budget) {
  CachedMaskShadowBranches result;
  if (uniqueMaskRefs.empty()) {
    return result;
  }
  if (uniqueMaskRefs.size() > 1) {
    const std::size_t extraCount = uniqueMaskRefs.size() - 1;
    if (!budget.reserveExtraRefs(extraCount)) {
      result.budgetRejected = true;
      return result;
    }
    result.extraRefs = std::make_shared<const std::vector<Reference>>(uniqueMaskRefs.begin() + 1,
                                                                      uniqueMaskRefs.end());
  }
  result.primaryHref = uniqueMaskRefs[0].href;
  return result;
}

CachedMaskShadowBranches ResolveUniqueMaskBranches(Registry& registry,
                                                   const std::vector<MaskImageSource>& maskImages,
                                                   MaskShadowBranchState& state) {
  std::vector<Reference> uniqueMaskRefs;
  std::unordered_set<std::string_view> seenHrefs;
  std::set<Entity> seenTargets;
  for (const MaskImageSource& src : maskImages) {
    const auto* ref = std::get_if<Reference>(&src.value);
    if (ref == nullptr || !seenHrefs.insert(std::string_view(ref->href)).second) {
      continue;
    }
    if (!state.budget.reserveResolution()) {
      CachedMaskShadowBranches rejected;
      rejected.budgetRejected = true;
      return rejected;
    }
    if (auto resolved = ref->resolve(registry);
        resolved && resolved->handle.all_of<MaskComponent>()) {
      if (seenTargets.insert(resolved->handle.entity()).second) {
        uniqueMaskRefs.push_back(*ref);
      }
    }
  }
  return BuildCachedMaskShadowBranches(uniqueMaskRefs, state.budget);
}

void ApplyMaskShadowBranches(Registry& registry, Entity entity,
                             const CachedMaskShadowBranches& branches) {
  if (branches.budgetRejected) {
    auto& offscreen = registry.get_or_emplace<OffscreenShadowTreeComponent>(entity);
    offscreen.clearBranch(ShadowBranchType::OffscreenMask);
    offscreen.clearExtraMaskBranches();
    offscreen.setMaskBranchesRejected(true);
    return;
  }
  if (!branches.primaryHref.has_value()) {
    if (auto* offscreen = registry.try_get<OffscreenShadowTreeComponent>(entity)) {
      offscreen->clearBranch(ShadowBranchType::OffscreenMask);
      offscreen->clearExtraMaskBranches();
      offscreen->setMaskBranchesRejected(false);
    }
    return;
  }
  auto& offscreen = registry.get_or_emplace<OffscreenShadowTreeComponent>(entity);
  offscreen.setBranchHref(ShadowBranchType::OffscreenMask, *branches.primaryHref);
  offscreen.setExtraMaskBranches(branches.extraRefs);
  offscreen.setMaskBranchesRejected(false);
}

void InstantiateMaskShadowTree(Registry& registry, Entity entity,
                               const ComputedStyleComponent& styleComponent,
                               MaskShadowBranchState& state) {
  const auto* maskImages = styleComponent.properties()->maskImage.getStoredValue();
  if (maskImages == nullptr || maskImages->empty()) {
    ApplyMaskShadowBranches(registry, entity, {});
    return;
  }
  if (styleComponent.style != nullptr) {
    if (const auto it = state.cache.find(styleComponent.style); it != state.cache.end()) {
      ApplyMaskShadowBranches(registry, entity, it->second);
      return;
    }
    auto resolved = ResolveUniqueMaskBranches(registry, *maskImages, state);
    auto [inserted, _] = state.cache.emplace(styleComponent.style, std::move(resolved));
    ApplyMaskShadowBranches(registry, entity, inserted->second);
    return;
  }
  ApplyMaskShadowBranches(registry, entity,
                          ResolveUniqueMaskBranches(registry, *maskImages, state));
}

void InstantiateMarkerShadowTree(Registry& registry, Entity entity, ShadowBranchType branchType,
                                 const std::optional<Reference>& reference,
                                 ParseWarningSink& warningSink) {
  SyncOffscreenBranch<MarkerComponent>(registry, entity, branchType,
                                       reference ? &*reference : nullptr);
}

/// Configuration for hit-testing based on the pointer-events property.
struct HitTestConfig {
  bool testFill;              ///< Whether to test fill intersection.
  bool testStroke;            ///< Whether to test stroke intersection.
  bool requireVisible;        ///< Whether element must be visible.
  bool requirePaintedFill;    ///< Whether fill must be non-none.
  bool requirePaintedStroke;  ///< Whether stroke must be non-none.
};

/// Returns the hit-test configuration for a given PointerEvents value. That of `none` and
/// `bounding-box` tests neither fill nor stroke, because the caller handles these values itself.
HitTestConfig configFromPointerEvents(PointerEvents pe) {
  switch (pe) {
    case PointerEvents::Auto:
    case PointerEvents::VisiblePainted: return {true, true, true, true, true};
    case PointerEvents::None: return {false, false, false, false, false};
    case PointerEvents::BoundingBox: return {false, false, false, false, false};
    case PointerEvents::VisibleFill: return {true, false, true, false, false};
    case PointerEvents::VisibleStroke: return {false, true, true, false, false};
    case PointerEvents::Visible: return {true, true, true, false, false};
    case PointerEvents::Painted: return {true, true, false, true, true};
    case PointerEvents::Fill: return {true, false, false, false, false};
    case PointerEvents::Stroke: return {false, true, false, false, false};
    case PointerEvents::All: return {true, true, false, false, false};
  }
  UTILS_UNREACHABLE();
}

/**
 * Whether \p entity sits in a `<defs>` reached only through `<g>` ancestors. Inside an external
 * use's instance the definition is presented, so the walk stops at the instance root.
 */
bool IsUnpresentedDefinition(const Registry& registry, Entity entity) {
  const Entity instanceRoot = ExternalUseInstanceRoot(registry);
  for (Entity current = entity; current != instanceRoot;) {
    current = registry.get<donner::components::TreeComponent>(current).parent();
    const auto* type =
        current != entt::null ? registry.try_get<ElementTypeComponent>(current) : nullptr;
    if (type == nullptr || current == instanceRoot) {
      return false;
    }
    if (type->type() == ElementType::Defs) {
      return true;
    }
    if (type->type() != ElementType::G) {
      return false;
    }
  }
  return false;
}

void InstantiateMainShadowTrees(Registry& registry, ParseWarningSink& warningSink) {
  registry.ctx().get<ResourceManagerContext>().beginExternalSVGAdmissionPass();
  registry.clear<RefusedUseContentComponent>();
  for (auto view = registry.view<ShadowTreeComponent>(); auto entity : view) {
    auto [shadowTreeComponent] = view.get(entity);
    if (IsDormantDefinitionUse(registry, entity, shadowTreeComponent)) {
      continue;
    }
    if (auto targetEntity = shadowTreeComponent.mainTargetEntity(registry)) {
      auto& shadow = registry.get_or_emplace<ComputedShadowTreeComponent>(entity);
      // INVARIANT: Keep a main branch that exists already. `populateInstance` asserts that there is
      // only one.
      if (shadow.mainBranch) {
        continue;
      }
      createShadowTreeSystem().populateInstance(
          EntityHandle(registry, entity), shadow, ShadowBranchType::Main, targetEntity.value(),
          shadowTreeComponent.mainHref().value(), warningSink);

      // INVARIANT: Flag the new entities. Each has an empty computed style that the passes below
      // dereference, and the style pass may visit only dirty entities.
      if (shadow.mainBranch) {
        for (const Entity shadowEntity : shadow.mainBranch->shadowEntities) {
          registry.get_or_emplace<DirtyFlagsComponent>(shadowEntity)
              .mark(DirtyFlagsComponent::Style);
        }
      }
    } else if (shadowTreeComponent.mainHref()) {
      const RcString href = shadowTreeComponent.mainHref().value();
      if (Reference(href).isExternal(registry)) {
        AttachExternalUse(registry, entity, href, warningSink);
      } else {
        ParseDiagnostic err;
        err.reason = std::string("Warning: Failed to resolve shadow tree target with href '") +
                     shadowTreeComponent.mainHref().value_or("") + "'";
        warningSink.add(std::move(err));
        if (IsReferenceLost(registry, Reference(href))) {
          registry.emplace<RefusedUseContentComponent>(entity);
        }
      }
    }
  }
}

}  // namespace

bool IsRefusedUse(EntityHandle style, EntityHandle data) {
  const auto* trees = style.try_get<ComputedShadowTreeComponent>();
  return (trees != nullptr && trees->isRefused(ShadowBranchType::Main)) ||
         data.all_of<RefusedUseContentComponent>();
}

bool LacksRefusedValues(EntityHandle style, EntityHandle data) {
  const auto* computed = style.try_get<ComputedStyleComponent>();
  return (computed != nullptr && computed->isRefused()) || data.all_of<NoAttributeRoomComponent>();
}

bool IsDormantDefinitionUse(Registry& registry, Entity entity,
                            const ShadowTreeComponent& shadowTree) {
  const auto* hostType = registry.try_get<ElementTypeComponent>(entity);
  if (hostType == nullptr || hostType->type() != ElementType::Use) {
    return false;
  }
  const std::optional<RcString> href = shadowTree.mainHref();
  if (!href || Reference(*href).isExternal(registry) || !shadowTree.mainTargetEntity(registry)) {
    return false;
  }
  return IsUnpresentedDefinition(registry, entity);
}

RenderingContext::RenderingContext(Registry& registry) : registry_(registry) {}

namespace {

bool IsProvablySameContextPaint(const std::optional<ResolvedPaintServer>& lhs,
                                const std::optional<ResolvedPaintServer>& rhs) {
  return lhs.has_value() == rhs.has_value() && (!lhs || IsProvablySamePaint(*lhs, *rhs));
}

/// Remove \ref DirtyFlagsComponent::ContentFrame from every entity, dropping components left
/// without flags.
/// @param registry Document registry.
/// @return The entities that carried the flag.
std::vector<Entity> StripContentFrameMarks(Registry& registry) {
  std::vector<Entity> marked;
  std::vector<Entity> clean;
  for (const auto& [entity, dirty] : registry.view<DirtyFlagsComponent>().each()) {
    if (!dirty.test(DirtyFlagsComponent::ContentFrame)) {
      continue;
    }
    marked.push_back(entity);
    dirty.clear(DirtyFlagsComponent::ContentFrame);
    if (dirty.flags == DirtyFlagsComponent::None) {
      clean.push_back(entity);
    }
  }
  registry.remove<DirtyFlagsComponent>(clean.begin(), clean.end());
  return marked;
}

/**
 * Sets \ref DirtyFlagsComponent::ContentFrame marks aside while the render tree is prepared, so
 * they cause no preparation work, and puts them back afterwards. A changed frame needs no
 * preparation: the next draw reads the bound frame. Only drawing consumes the marks, so a
 * preparation for a hit test or a bounds query between a binding and the next frame leaves them
 * for that frame's renderer and does no work for them. Spreading the marks to what draws the
 * element happens in the drawing preparation and in a compositor's reference invalidation.
 */
class ContentFrameMarksAside {
public:
  /// Set aside the marks in \p registry.
  explicit ContentFrameMarksAside(Registry& registry) : registry_(registry) {
    if (HasContentFrameMarks(registry_)) {
      marked_ = StripContentFrameMarks(registry_);
    }
  }

  /// Put the marks back on the entities that still exist.
  ~ContentFrameMarksAside() {
    for (const Entity entity : marked_) {
      if (registry_.valid(entity)) {
        registry_.get_or_emplace<DirtyFlagsComponent>(entity).mark(
            DirtyFlagsComponent::ContentFrame);
      }
    }
  }

  ContentFrameMarksAside(const ContentFrameMarksAside&) = delete;
  ContentFrameMarksAside& operator=(const ContentFrameMarksAside&) = delete;

  /// Whether any mark was set aside.
  bool any() const { return !marked_.empty(); }

private:
  Registry& registry_;
  std::vector<Entity> marked_;
};

}  // namespace

void RenderingContext::setInitialContextPaint(const ResolvedPaintServer& fill,
                                              const ResolvedPaintServer& stroke) {
  const std::optional<ResolvedPaintServer> newFill = fill;
  const std::optional<ResolvedPaintServer> newStroke = stroke;
  if (IsProvablySameContextPaint(initialContextFill_, newFill) &&
      IsProvablySameContextPaint(initialContextStroke_, newStroke)) {
    return;
  }
  initialContextFill_ = newFill;
  initialContextStroke_ = newStroke;
  getRenderTreeState(registry_).needsInstanceRebuild = true;
}

void RenderingContext::clearInitialContextPaint() {
  if (!initialContextFill_ && !initialContextStroke_) {
    return;
  }
  initialContextFill_.reset();
  initialContextStroke_.reset();
  getRenderTreeState(registry_).needsInstanceRebuild = true;
}

void RenderingContext::setIsolatedTarget(Entity target) {
  if (isolatedTarget_ == target) {
    return;
  }
  isolatedTarget_ = target;
  getRenderTreeState(registry_).needsInstanceRebuild = true;
}

void RenderingContext::clearIsolatedTarget() {
  setIsolatedTarget(entt::null);
}

namespace {

void RecordUnrenderedChangesBeforePrepare(Registry& registry, RenderTreeState& renderState) {
  renderState.hasUnrenderedChanges = true;
  if (renderState.needsFullRebuild || renderState.needsFullStyleRecompute ||
      renderState.needsInstanceRebuild) {
    renderState.unrenderedNeedsFullRebuild = true;
  }
  if (renderState.unrenderedNeedsFullRebuild) {
    renderState.unrenderedDirtyFlags.clear();
    return;
  }
  const auto dirtyView = registry.view<DirtyFlagsComponent>();
  for (const Entity entity : dirtyView) {
    const uint16_t flags = dirtyView.get<DirtyFlagsComponent>(entity).flags;
    if (flags != DirtyFlagsComponent::Flags::None) {
      renderState.unrenderedDirtyFlags[entity] |= flags;
    }
  }
}

}  // namespace

namespace {

/// Warn once per document if measuring transform reference boxes exceeded the visit limit.
void ReportTransformBoxLimitOnce(Registry& registry, ParseWarningSink& warningSink) {
  auto* boxes = registry.ctx().find<TransformReferenceBoxes>();
  if (boxes == nullptr || !boxes->limitExceeded || boxes->limitReported ||
      !warningSink.isEnabled()) {
    return;
  }
  boxes->limitReported = true;
  warningSink.add(ParseDiagnostic::Warning("Transform reference box visit limit exceeded",
                                           FileOffset::Offset(0)));
}

/// Warns about what the prepared frame of \p registry lacks, if no warning has told it yet.
void ReportMissingParts(Registry& registry, ParseWarningSink& warningSink) {
  ReportOmittedFilters(registry, warningSink);
  // INVARIANT: Ask here and not in the passes. A query without a warning sink can have prepared the
  // frame.
  StyleSystem::reportUnreportedLimit(registry, warningSink);
  auto* animations = registry.ctx().find<AnimationResourceBudget>();
  if (animations && warningSink.isEnabled() && animations->reportLimitWarning()) {
    warningSink.add(ParseDiagnostic::Warning(
        "Animation work limit exceeded; some elements lack animations", FileOffset::Offset(0)));
  }
  ReportTransformBoxLimitOnce(registry, warningSink);
}

bool IsRenderTreeCurrent(const RenderTreeState& renderState, bool hasDirtyEntities) {
  return renderState.hasBeenBuilt && !renderState.needsFullStyleRecompute &&
         !renderState.needsFullRebuild && !renderState.needsInstanceRebuild && !hasDirtyEntities;
}

bool IsPreparationCancelled(const std::function<bool()>& shouldCancel) {
  return shouldCancel && shouldCancel();
}

/// Keep detached nodes alive while the document is prepared. A callback of the application can
/// release the last handle to one.
std::optional<DetachedNodeCollectionDeferral> DeferDetachedNodeCollection(Registry& registry) {
  const auto* context = registry.ctx().find<SVGDocumentContext>();
  return context != nullptr ? std::make_optional(context->deferDetachedNodeCollection())
                            : std::nullopt;
}

}  // namespace

void RenderingContext::instantiateRenderTree(bool verbose, ParseWarningSink& warningSink,
                                             StylePassScheduler scheduler) {
  std::ignore = instantiateRenderTreeInterruptibly(verbose, warningSink, {}, std::move(scheduler));
}

void MergeNewWarnings(const ParseWarningSink& warnings, std::vector<ParseDiagnostic>& reported,
                      ParseWarningSink& destination) {
  std::vector<ParseDiagnostic> added;
  std::copy_if(warnings.warnings().begin(), warnings.warnings().end(), std::back_inserter(added),
               [&](const ParseDiagnostic& warning) {
                 return std::find(reported.begin(), reported.end(), warning) == reported.end();
               });
  destination.mergeRecorded(added.size(), warnings.warningAttempts(),
                            warnings.resourceLimitExceeded(),
                            [&](std::size_t index) { return added[index]; });
  reported.insert(reported.end(), added.begin(), added.end());
}

bool RenderingContext::instantiateRenderTreeInterruptibly(bool verbose,
                                                          ParseWarningSink& warningSink,
                                                          const std::function<bool()>& shouldCancel,
                                                          StylePassScheduler scheduler) {
  // INVARIANT: Collect before anything reads the tree, because a callback of the last frame can
  // have released elements.
  NodeLifetimeCollector::CollectPutOff(registry_);
  const auto deferral = DeferDetachedNodeCollection(registry_);
  StyleResourceBudget* const styleWork = StyleResourceBudget::ActiveBudget(registry_);
  const auto usageBefore =
      styleWork != nullptr ? std::make_optional(styleWork->frameUsage()) : std::nullopt;
  // INVARIANT: Two passes. Only the first one finds the files that paint needs, and the second one
  // uses them. The resource loader can change the document each time so that it needs another file.
  // That file is loaded for the next frame.
  constexpr int kMaximumPasses = 2;
  std::vector<ParseDiagnostic> reported;
  const auto update = [&] {
    // INVARIANT: Leave room for the warnings of earlier passes. They come again and are not merged.
    ParseWarningSink passWarnings = warningSink.remainingAllowance(reported);
    const bool isUpdated = updateRenderTree(verbose, passWarnings, shouldCancel, scheduler);
    MergeNewWarnings(passWarnings, reported, warningSink);
    return isUpdated;
  };
  for (int pass = 1; update(); ++pass) {
    if (pass == kMaximumPasses || !ImportedGradients::LoadMissed(registry_, warningSink)) {
      ReportMissingParts(registry_, warningSink);
      return true;
    }
    // INVARIANT: Only the repeated pass is drawn, so only its work counts for the frame.
    if (usageBefore) {
      styleWork->restoreFrameUsage(*usageBefore);
    }
    getRenderTreeState(registry_).needsInstanceRebuild = true;
  }
  return false;
}

bool RenderingContext::updateRenderTree(bool verbose, ParseWarningSink& warningSink,
                                        const std::function<bool()>& shouldCancel,
                                        const StylePassScheduler& scheduler) {
  if (IsPreparationCancelled(shouldCancel)) {
    return false;
  }

  if (!registry_.ctx().contains<ExternalUseStyleContext>()) {
    ExternalUseStyleRetention::RestoreStandalone(registry_);
  }

  auto& renderState = getRenderTreeState(registry_);
  StyleSystem::beginDraw(registry_);
  const ContentFrameMarksAside contentFrames(registry_);
  const bool hasDirtyEntities = !registry_.view<DirtyFlagsComponent>().empty();

  if (IsRenderTreeCurrent(renderState, hasDirtyEntities)) {
    renderState.counters.contentFrameOnlyPrepares += contentFrames.any() ? 1 : 0;
    return true;
  }
  const StyleResourceBudget::ScopedOccurrenceWork preparationStyleWork(registry_);

  if (renderState.hasBeenBuilt) {
    RecordUnrenderedChangesBeforePrepare(registry_, renderState);
  }

  if (!ensureComputedComponentsInterruptibly(warningSink, scheduler, shouldCancel)) {
    return false;
  }

  ++renderState.counters.instanceRebuilds;
  if (IsPreparationCancelled(shouldCancel) ||
      !instantiateRenderTreeWithPrecomputedTree(verbose, warningSink, shouldCancel)) {
    StyleSystem::discardComputedStylesForFullRestyle(registry_);
    renderState.needsFullRebuild = true;
    renderState.requestFullStyleRecompute();
    renderState.needsInstanceRebuild = true;
    return false;
  }

  renderState.needsFullRebuild = false;
  renderState.needsFullStyleRecompute = false;
  renderState.needsInstanceRebuild = false;
  renderState.hasBeenBuilt = true;
  renderState.markPreRenderQueriesCurrent();
  return true;
}

void RenderingContext::consumeContentFrameMarks() {
  std::ignore = StripContentFrameMarks(registry_);
  if (auto* renderState = registry_.ctx().find<RenderTreeState>()) {
    renderState->imagesAdvancedAheadOfDraw = false;
  }
}

void RenderingContext::consumePendingRenderInvalidation() {
  if (auto* renderState = registry_.ctx().find<RenderTreeState>()) {
    renderState->hasUnrenderedChanges = false;
    renderState->unrenderedNeedsFullRebuild = false;
    renderState->unrenderedDirtyFlags.clear();
  }
}

void RenderingContext::ensureComputedComponents(ParseWarningSink& warningSink,
                                                StylePassScheduler scheduler) {
  std::ignore = ensureComputedComponentsInterruptibly(warningSink, std::move(scheduler), {});
}

bool RenderingContext::ensureComputedComponentsInterruptibly(
    ParseWarningSink& warningSink, StylePassScheduler scheduler,
    const std::function<bool()>& shouldCancel) {
  const auto deferral = DeferDetachedNodeCollection(registry_);
  if (shouldCancel && shouldCancel()) {
    return false;
  }

  InvalidateReferenceDependents(registry_);
  auto& renderState = getRenderTreeState(registry_);
  const bool hasDirtyEntities = !registry_.view<DirtyFlagsComponent>().empty();

  if (!renderState.needsFullStyleRecompute && !renderState.needsFullRebuild && !hasDirtyEntities) {
    return true;
  }
  const StyleResourceBudget::ScopedOccurrenceWork preparationStyleWork(registry_);

  if (renderState.hasBeenBuilt) {
    RecordUnrenderedChangesBeforePrepare(registry_, renderState);
  }

  if (!tryRetainedUpdate(warningSink, scheduler)) {
    ++renderState.counters.fullRebuilds;
    ComputedComponentsResult rebuildResult =
        rebuildComputedComponents(renderState, warningSink, scheduler, shouldCancel);
    if (rebuildResult == ComputedComponentsResult::NeedsFullStyleRecompute) {
      renderState.requestFullStyleRecompute();
      rebuildResult = rebuildComputedComponents(renderState, warningSink, scheduler, shouldCancel);
    }
    if (rebuildResult == ComputedComponentsResult::Cancelled) {
      StyleSystem::discardComputedStylesForFullRestyle(registry_);
      renderState.needsFullRebuild = true;
      renderState.requestFullStyleRecompute();
      renderState.needsInstanceRebuild = true;
      renderState.computeEditedFrameStyles = nullptr;
      return false;
    }
    registry_.clear<DirtyFlagsComponent>();
    renderState.needsFullRebuild = false;
    renderState.needsFullStyleRecompute = false;
    renderState.needsInstanceRebuild = true;
  }
  renderState.computeEditedFrameStyles = nullptr;
  return true;
}

RenderingContext::ComputedComponentsResult RenderingContext::rebuildComputedComponents(
    RenderTreeState& renderState, ParseWarningSink& warningSink, StylePassScheduler scheduler,
    const std::function<bool()>& shouldCancel) {
  if (shouldCancel && shouldCancel()) {
    return ComputedComponentsResult::Cancelled;
  }
  ShadowTreeSystem::beginRebuild(registry_);
  if (auto* maskBranchBudget = registry_.ctx().find<MaskShadowBranchResourceBudget>()) {
    maskBranchBudget->reset();
  } else {
    registry_.ctx().emplace<MaskShadowBranchResourceBudget>();
  }
  const auto shadowView = registry_.view<ComputedShadowTreeComponent>();
  const std::vector<Entity> shadowHosts(shadowView.begin(), shadowView.end());
  for (const Entity entity : shadowHosts) {
    if (shouldCancel && shouldCancel()) {
      return ComputedComponentsResult::Cancelled;
    }
    if (!registry_.valid(entity)) {
      continue;
    }
    if (auto* shadow = registry_.try_get<ComputedShadowTreeComponent>(entity)) {
      createShadowTreeSystem().teardown(registry_, *shadow);
      ++renderState.counters.shadowTreeTeardowns;
    }
  }
  registry_.clear<ComputedShadowTreeComponent>();
  ShadowTreeSystem::destroyOrphanedInstances(registry_);
  // INVARIANT: Shadow trees and layout read these view boxes on demand, so none may be left from
  // the frame before. The size of an `<svg>`, or the `<svg>` an element is in, may have changed.
  registry_.clear<ComputedViewBoxComponent>();
  registry_.clear<RenderingInstanceComponent>();
  ClearComputedClipPaths(registry_);
  registry_.clear<FontPaintDependenciesComponent>();

  // INVARIANT: `ApplyAnimationPresentation` writes animated values into the cached computed styles.
  // A document with such values needs a whole restyle, or the next pass would start from animated
  // styles instead of the base ones.
  if (!registry_.view<AnimatedValuesComponent>().empty()) {
    renderState.requestFullStyleRecompute();
  }

  return createComputedComponents(renderState, warningSink, scheduler, shouldCancel);
}

bool RenderingContext::tryRetainedUpdate(ParseWarningSink& warningSink,
                                         StylePassScheduler scheduler) {
  auto& renderState = getRenderTreeState(registry_);
  if (!renderState.retainedUpdatesEnabled || !renderState.hasBeenBuilt ||
      renderState.needsFullRebuild || renderState.needsFullStyleRecompute) {
    return false;
  }
  if (const auto apply = renderState.applyLiveStyleUpdate) {
    return apply(registry_, warningSink, scheduler);
  }
  const std::optional<RetainedUpdatePlan> plan = PlanRetainedUpdate(registry_);
  if (!plan) {
    return false;
  }

  ++renderState.counters.retainedUpdates;
  renderState.counters.retargetedUses += plan->retargetedUses.size();
  ApplyRetainedUpdate(registry_, *plan, warningSink, scheduler);
  registry_.clear<DirtyFlagsComponent>();
  // INVARIANT: The instances still describe the previous frame, so the next instantiation must
  // rebuild them.
  renderState.needsInstanceRebuild = true;
  return true;
}

namespace {

/// The part of a stroke that can cover a point.
struct StrokePart {
  Path centerline;              ///< Path to stroke. Empty if the stroke has nothing near the point.
  std::optional<Path> outline;  ///< Outline of the stroke, or none to go by the distance instead.
};

/// The path of a stroke hit test, with its prepared bounds if there are any.
struct StrokeHitPath {
  const Path& path;
  const std::optional<Box2d>& bounds;
};

/// Whether \p point is further than \p distance from \p box along an axis. Returns false if a value
/// is NaN.
bool IsFurtherFromBox(const Box2d& box, const Vector2d& point, double distance) {
  return point.x < box.topLeft.x - distance || point.x > box.bottomRight.x + distance ||
         point.y < box.topLeft.y - distance || point.y > box.bottomRight.y + distance;
}

/// Whether \p point is not finite, or too far from the bounds of a path to be within \p reach of
/// it.
bool IsOutOfReach(const StrokeHitPath& hitPath, const Vector2d& point, double reach) {
  return !std::isfinite(point.x) || !std::isfinite(point.y) ||
         (hitPath.bounds && IsFurtherFromBox(*hitPath.bounds, point, reach));
}

/// Furthest that a stroke paints from its path, or infinity if that is too far for a number. Round
/// caps and joins reach as far as butt caps and bevel joins.
double StrokeReach(const StrokeStyle& stroke) {
  return StrokeCullHalfExtent(
      stroke.width, stroke.cap == LineCap::Square ? StrokeLinecap::Square : StrokeLinecap::Butt,
      stroke.join == LineJoin::Miter ? StrokeLinejoin::Miter : StrokeLinejoin::Bevel,
      stroke.miterLimit);
}

/// Returns the part of a stroke that is at most \p margin away from \p point, with its outline. The
/// commands of the path and the outline are charged to \p budget.
StrokePart StrokePartNearPoint(const StrokeHitPath& hitPath, const StrokeStyle& stroke,
                               const Vector2d& point, double margin, StrokeHitBudget& budget) {
  // INVARIANT: No cap or join reaches past this distance, so the rest of the path cannot affect the
  // result.
  const double reach = StrokeReach(stroke) + margin;
  if (IsOutOfReach(hitPath, point, reach)) {
    return StrokePart{};
  }
  budget.countVisitedCommands(hitPath.path.commands().size());
  budget.spend(hitPath.path.commands().size());
  StrokePart part{.centerline = PathPartNearPoint(hitPath.path, point, reach)};
  if (part.centerline.empty()) {
    return part;
  }
  bool usedCoarserOutline = false;
  StrokeRefusal refusal;
  Path outline = part.centerline.strokeToFill(
      stroke, StrokeHitFlattenTolerance(part.centerline.bounds(), stroke.width),
      &usedCoarserOutline, &refusal);
  if (!outline.empty()) {
    budget.spendOutline(outline.points().size(), usedCoarserOutline);
    part.outline = std::move(outline);
  } else if (!refusal.refused()) {
    part.centerline = Path();
  } else {
    // INVARIANT: A refused outline costs as much as the largest one, whatever the cause. Otherwise
    // a query could repeat the work of refused outlines without a limit.
    budget.spend(Path::kMaximumStrokeOutputPoints);
  }
  return part;
}

/// Largest factor by which \p destFromSource stretches a distance.
double LargestScale(const Transform2d& destFromSource) {
  const auto& m = destFromSource.data;
  return 0.5 * (std::hypot(m[0] + m[3], m[1] - m[2]) + std::hypot(m[0] - m[3], m[1] + m[2]));
}

/// Bounds of the control points of a segment.
Box2d SegmentHull(const Vector2d& start, std::span<const Vector2d> points) {
  Box2d hull = Box2d::CreateEmpty(start);
  for (const Vector2d& point : points) {
    hull.addPoint(point);
  }
  return hull;
}

/// Appends one segment as a subpath of its own.
void AppendSegment(PathBuilder& builder, Path::Verb verb, const Vector2d& start,
                   std::span<const Vector2d> points) {
  builder.moveTo(start);
  switch (verb) {
    case Path::Verb::QuadTo: builder.quadTo(points[0], points[1]); break;
    case Path::Verb::CurveTo: builder.curveTo(points[0], points[1], points[2]); break;
    default: builder.lineTo(points[0]); break;
  }
}

/// Whether a path passes within \p distance of \p documentPoint, as a distance in the document.
/// Used without budget, so it copies a limited number of segments near the point at a time.
bool PathIsWithinDocumentDistance(const StrokeHitPath& hitPath, const Vector2d& documentPoint,
                                  const Transform2d& entityFromDocument, double distance,
                                  StrokeHitBudget& budget) {
  constexpr std::size_t kMaximumCopiedPoints = 64 * 1024;
  const Vector2d point = entityFromDocument.transformPosition(documentPoint);
  const double reach = distance * LargestScale(entityFromDocument);
  if (IsOutOfReach(hitPath, point, reach)) {
    return false;
  }
  budget.countVisitedCommands(hitPath.path.commands().size());

  const Transform2d documentFromEntity = entityFromDocument.inverse();
  PathBuilder nearSegments;
  std::size_t copiedPoints = 0;
  const auto copiedSegmentsAreNear = [&] {
    copiedPoints = 0;
    return std::exchange(nearSegments, PathBuilder())
        .build()
        .transformed(documentFromEntity)
        .isOnPath(documentPoint, distance);
  };
  Vector2d current;
  for (const Path::Command& command : hitPath.path.commands()) {
    // INVARIANT: A ClosePath has no points of its own, but refers to the start of its subpath. Take
    // that one point, or points.back() below reads out of bounds.
    const std::span<const Vector2d> points = hitPath.path.points().subspan(
        command.pointIndex, std::max<std::size_t>(1, Path::pointsPerVerb(command.verb)));
    if (command.verb != Path::Verb::MoveTo &&
        !IsFurtherFromBox(SegmentHull(current, points), point, reach)) {
      AppendSegment(nearSegments, command.verb, current, points);
      copiedPoints += points.size() + 1;
    }
    current = points.back();
    if (copiedPoints >= kMaximumCopiedPoints && copiedSegmentsAreNear()) {
      return true;
    }
  }
  return copiedSegmentsAreNear();
}

/// Whether \p point, in the space of \p path, is in the area of a stroke.
bool StrokeContains(const StrokeHitPath& path, const StrokeStyle& stroke, const Vector2d& point,
                    bool buildOutline, StrokeHitBudget& budget) {
  if (!buildOutline) {
    return PathIsWithinDocumentDistance(path, point, Transform2d(), stroke.width * 0.5, budget);
  }
  const StrokePart part = StrokePartNearPoint(path, stroke, point, 0.0, budget);
  if (part.centerline.empty()) {
    return false;
  }
  return part.outline ? part.outline->isInside(point, FillRule::NonZero, 0.0)
                      : part.centerline.isOnPath(point, stroke.width * 0.5);
}

/// Whether \p documentPoint is at most \p tolerance outside the area of a stroke, as a distance in
/// the document. A tolerance that is not positive and finite has no such points, and neither has a
/// transform without a usable inverse.
bool StrokeIsWithinDocumentDistance(const StrokeHitPath& path, const StrokeStyle& stroke,
                                    const Vector2d& documentPoint,
                                    const Transform2d& entityFromDocument, double tolerance,
                                    bool buildOutline, StrokeHitBudget& budget) {
  // INVARIANT: Use the largest scale. The document distance reaches furthest in the entity where
  // the entity is drawn smallest, so a smaller margin would miss points there.
  const double largestScale = LargestScale(entityFromDocument);
  const double margin = tolerance * largestScale;
  if (!std::isnormal(entityFromDocument.determinant()) || !std::isfinite(margin) || margin <= 0.0) {
    return false;
  }
  // INVARIANT: Without an outline, take the stroke as equally wide in all directions, at its
  // narrowest in the document. This can miss caps, joins and, under an uneven scale, a point near a
  // wide side. A wider one would hit points further than the tolerance from the stroke.
  const double distanceWithoutOutline = stroke.width * 0.5 / largestScale + tolerance;
  if (!buildOutline) {
    return PathIsWithinDocumentDistance(path, documentPoint, entityFromDocument,
                                        distanceWithoutOutline, budget);
  }
  const StrokePart part = StrokePartNearPoint(
      path, stroke, entityFromDocument.transformPosition(documentPoint), margin, budget);
  if (part.centerline.empty()) {
    return false;
  }

  const Transform2d documentFromEntity = entityFromDocument.inverse();
  if (part.outline) {
    return part.outline->transformed(documentFromEntity)
        .isInside(documentPoint, FillRule::NonZero, tolerance);
  }
  return part.centerline.transformed(documentFromEntity)
      .isOnPath(documentPoint, distanceWithoutOutline);
}

/// Whether a fill covers \p documentPoint, or is so close to it that the user of a pointer cannot
/// tell. The latter helps to hit a fill that is thinner than a pixel, also one without any area. It
/// reaches at most \p tolerance in the document, and no further than a tenth of a unit of the path.
bool FillContains(const Path& path, FillRule fillRule, const Vector2d& documentPoint,
                  const Transform2d& entityFromDocument, double tolerance) {
  constexpr double kMaximumEntityDistance = 0.1;
  if (!std::isnormal(entityFromDocument.determinant())) {
    return false;
  }
  const Transform2d documentFromEntity = entityFromDocument.inverse();
  const double nearDistance =
      std::isfinite(tolerance) && tolerance > 0.0
          ? std::min(tolerance, kMaximumEntityDistance * LargestScale(documentFromEntity))
          : 0.0;

  // INVARIANT: This distance must never be too small for the tests below, or it rules out a hit. It
  // only saves copying the path for the many points that are far from the fill.
  const double reach = std::max(
      nearDistance, 2.0 * FillBoundaryTolerance(documentFromEntity.transformBox(path.bounds())));
  if (!path.isInside(entityFromDocument.transformPosition(documentPoint), fillRule,
                     reach * LargestScale(entityFromDocument))) {
    return false;
  }

  const Path documentPath = path.transformed(documentFromEntity);
  return HasFillAtPoint(documentPath, fillRule, documentPoint) ||
         (nearDistance > 0.0 && documentPath.isInside(documentPoint, fillRule, nearDistance));
}

/// Matches RendererDriver::kMaximumClipGeometryPaths so hit-testing fails closed on the same
/// oversized clip DAGs as rendering.
constexpr std::size_t kMaximumHitClipShapes = 1024;
constexpr int kMaximumHitClipEvalDepth = 128;
constexpr std::size_t kMaximumHitClipAncestorDepth = 256;

bool IsFiniteHitTransform(const Transform2d& transform) {
  return std::ranges::all_of(transform.data, [](double value) { return std::isfinite(value); });
}

bool IsInvertibleHitTransform(const Transform2d& transform) {
  return IsFiniteHitTransform(transform) && std::isnormal(transform.determinant());
}

/// Work that one hit test may still do to find out which clips contain the point. The step that
/// reaches a limit is completed. If a hit test needs more, it cannot know the topmost element, so
/// nothing further is hit.
struct ClipHitBudget {
  /// Shapes of clips plus the commands of their paths.
  std::size_t commands = 512 * 1024;
  /// Pairs of segments to compare in paths that have the point on their edge.
  std::size_t segmentPairs = 64 * 1024 * 1024;
  /// Whether a hit test needed more than one of the limits.
  bool exceeded = false;

  /// Takes \p amount from \p limit, one of the limits above.
  /// @return False if a limit is exceeded, so that the work must not be done.
  bool spend(std::size_t& limit, std::size_t amount) {
    exceeded = exceeded || limit == 0;
    limit -= std::min(limit, amount);
    return !exceeded;
  }
};

/// Same as \ref HasFillAtPoint for a shape of a clip, within the limits of \p budget.
bool ClipFillContainsPoint(const Path& path, FillRule fillRule, const Vector2d& point,
                           ClipHitBudget& budget) {
  if (!budget.spend(budget.commands, path.commands().size()) ||
      !IsPointInFillArea(path, fillRule, point)) {
    return false;
  }
  if (!path.isOnPath(point, FillBoundaryTolerance(path.bounds()))) {
    return true;
  }
  // INVARIANT: On an edge, HasFillAtPoint compares the segments of the path in pairs, up to a limit
  // of about 4 million for each path. A curve can have several segments, so assume 16 for each
  // command. Even two curves can have up to 2048 intersections, which it compares with each other.
  constexpr std::size_t kMaximumSegments = 2048;
  constexpr std::size_t kCurveIntersectionWork = 512 * 1024;
  const std::size_t segments = std::min(16 * path.commands().size(), kMaximumSegments);
  const bool hasCurves = std::ranges::any_of(path.commands(), [](const Path::Command& command) {
    return command.verb == Path::Verb::QuadTo || command.verb == Path::Verb::CurveTo;
  });
  const std::size_t work = std::max(segments * segments, hasCurves ? kCurveIntersectionWork : 0);
  return budget.spend(budget.segmentPairs, work) && HasFillAtPoint(path, fillRule, point);
}

bool HitClipShapeContainsPoint(const ComputedClipPathsComponent::ClipPath& shape,
                               const Transform2d& userFromObjectBox,
                               const Transform2d& userFromClipPath, const Vector2d& ownerPoint,
                               ClipHitBudget& budget) {
  if (!shape.path || shape.path->empty()) {
    return false;
  }
  const Transform2d userFromEntryBase =
      shape.inRootSpace ? userFromObjectBox : (userFromObjectBox * userFromClipPath);
  const Transform2d ownerFromShape = shape.parentFromEntity * userFromEntryBase;
  if (!IsInvertibleHitTransform(ownerFromShape)) {
    return false;
  }
  const Vector2d shapePoint = ownerFromShape.inverse().transformPosition(ownerPoint);
  const FillRule fillRule =
      shape.clipRule == ClipRule::EvenOdd ? FillRule::EvenOdd : FillRule::NonZero;
  return ClipFillContainsPoint(*shape.path, fillRule, shapePoint, budget);
}

/// Evaluates flattened clip shapes in reverse order using the same layer and group-marker rules
/// as the raster clip mask builder.
struct HitClipLayerEvaluator {
  std::span<const ComputedClipPathsComponent::ClipPath> shapes;
  const Transform2d& userFromObjectBox;
  const Transform2d& userFromClipPath;
  Vector2d ownerPoint;
  ClipHitBudget& budget;
  std::ptrdiff_t index = 0;
  bool valid = true;

  bool hasNextAtLayer(int layer, std::ptrdiff_t lowerBound) const {
    return valid && index >= lowerBound && shapes[static_cast<std::size_t>(index)].layer == layer;
  }

  bool hasNextAboveLayer(int layer, std::ptrdiff_t lowerBound) const {
    return valid && index >= lowerBound && shapes[static_cast<std::size_t>(index)].layer > layer;
  }

  bool evaluateShape(const ComputedClipPathsComponent::ClipPath& shape, std::ptrdiff_t lowerBound,
                     int depth) {
    if (shape.groupPathCount == 0) {
      return HitClipShapeContainsPoint(shape, userFromObjectBox, userFromClipPath, ownerPoint,
                                       budget);
    }
    if (index < lowerBound ||
        shape.groupPathCount > static_cast<std::size_t>(index - lowerBound + 1) ||
        shapes[static_cast<std::size_t>(index)].layer <= shape.layer) {
      valid = false;
      return false;
    }
    const std::ptrdiff_t groupBegin = index + 1 - static_cast<std::ptrdiff_t>(shape.groupPathCount);
    const bool hit =
        evaluateLayer(shapes[static_cast<std::size_t>(index)].layer, groupBegin, depth + 1);
    valid = valid && index == groupBegin - 1;
    return hit;
  }

  bool evaluateLayer(int layer, std::ptrdiff_t lowerBound, int depth) {
    if (depth >= kMaximumHitClipEvalDepth) {
      valid = false;
      return false;
    }
    bool layerHit = false;
    while (hasNextAtLayer(layer, lowerBound)) {
      const auto& shape = shapes[static_cast<std::size_t>(index--)];
      bool shapeHit = evaluateShape(shape, lowerBound, depth);
      if (hasNextAboveLayer(layer, lowerBound)) {
        // INVARIANT: Consume nested shapes even when shapeHit is false, or index loses alignment.
        const bool nestedHit =
            evaluateLayer(shapes[static_cast<std::size_t>(index)].layer, lowerBound, depth + 1);
        shapeHit = shapeHit && nestedHit;
      }
      layerHit = layerHit || shapeHit;
    }
    return layerHit;
  }
};

bool HitClipListContainsPoint(const RenderingContext::HitClip& clip, const Vector2d& ownerPoint,
                              ClipHitBudget& budget) {
  if (!clip.clipPathList) {
    return true;
  }
  const std::size_t count = clip.clipPathList->flattenedCount;
  if (count == 0 || count > kMaximumHitClipShapes || !budget.spend(budget.commands, count)) {
    return false;
  }
  std::vector<ComputedClipPathsComponent::ClipPath> shapes;
  shapes.reserve(count);
  ComputedClipPathsComponent wrapper;
  wrapper.sharedList = clip.clipPathList;
  const bool complete =
      wrapper.forEachClipPath([&](const ComputedClipPathsComponent::ClipPath& shape) -> bool {
        if (shapes.size() >= kMaximumHitClipShapes) {
          return false;
        }
        shapes.push_back(shape);
        return true;
      });
  if (!complete || shapes.empty()) {
    return false;
  }
  HitClipLayerEvaluator evaluator{
      .shapes = shapes,
      .userFromObjectBox = clip.userFromObjectBox,
      .userFromClipPath = clip.userFromClipPath,
      .ownerPoint = ownerPoint,
      .budget = budget,
      .index = static_cast<std::ptrdiff_t>(shapes.size()) - 1,
  };
  const bool hit = evaluator.evaluateLayer(shapes.back().layer, 0, 0);
  return evaluator.valid && evaluator.index == -1 && hit;
}

bool HitClipContainsPoint(const RenderingContext::HitClip& clip, const Vector2d& documentPoint,
                          ClipHitBudget& budget) {
  if (clip.emptyClip || !IsFiniteHitTransform(clip.ownerFromDocument)) {
    return false;
  }
  const Vector2d ownerPoint = clip.ownerFromDocument.transformPosition(documentPoint);
  if (!std::isfinite(ownerPoint.x) || !std::isfinite(ownerPoint.y)) {
    return false;
  }
  if (clip.clipRect && !clip.clipRect->contains(ownerPoint)) {
    return false;
  }
  if (clip.basicShape) {
    return HitClipShapeContainsPoint(*clip.basicShape, Transform2d(), Transform2d(), ownerPoint,
                                     budget);
  }
  return HitClipListContainsPoint(clip, ownerPoint, budget);
}

bool ClipsContainPoint(const RenderingContext::HitClipNode* clipChain,
                       const Vector2d& documentPoint) {
  ClipHitBudget budget;
  for (const RenderingContext::HitClipNode* node = clipChain; node != nullptr;
       node = node->parent.get()) {
    if (!HitClipContainsPoint(node->clip, documentPoint, budget)) {
      return false;
    }
  }
  return true;
}

bool HitGeometryContainsShape(const RenderingContext::HitGeometry& geometry, const Path& path,
                              const Vector2d& point, const Vector2d& localPoint,
                              double strokeTolerance, StrokeHitBudget& budget) {
  if (geometry.testFill && geometry.documentBounds.contains(point) &&
      FillContains(path, geometry.fillRule, point, geometry.entityFromDocumentTransform,
                   strokeTolerance)) {
    return true;
  }
  if (!geometry.testStroke || !(geometry.stroke.width > 0.0)) {
    return false;
  }
  // INVARIANT: Decide this once. Both tests below must use the same method, also if the first one
  // spends the budget.
  const bool buildOutline = budget.allowsOutlineOf(path.commands().size());
  const StrokeHitPath hitPath{.path = path, .bounds = geometry.pathBounds};
  if (StrokeContains(hitPath, geometry.stroke, localPoint, buildOutline, budget)) {
    return true;
  }
  return StrokeIsWithinDocumentDistance(hitPath, geometry.stroke, point,
                                        geometry.entityFromDocumentTransform, strokeTolerance,
                                        buildOutline, budget);
}

}  // namespace

bool RenderingContext::HitGeometry::contains(const Vector2d& point, const Path* path,
                                             double strokeTolerance,
                                             StrokeHitBudget& budget) const {
  const Vector2d localPoint = entityFromDocumentTransform.transformPosition(point);
  if (textBounds) {
    return textBounds->contains(localPoint) && ClipsContainPoint(clipChain.get(), point);
  }
  if (boundsOnly) {
    return documentBounds.contains(point) && ClipsContainPoint(clipChain.get(), point);
  }
  if (path == nullptr) {
    return false;
  }
  return HitGeometryContainsShape(*this, *path, point, localPoint, strokeTolerance, budget) &&
         ClipsContainPoint(clipChain.get(), point);
}

namespace {
/// Whether the fill of content painted with \p properties receives pointer events.
bool HitTestsFill(const HitTestConfig& config, const PropertyRegistry& properties) {
  return config.testFill &&
         (!config.requirePaintedFill || properties.fill.get().value() != PaintServer::None());
}

/// Whether the stroke of content painted with \p properties receives pointer events.
bool HitTestsStroke(const HitTestConfig& config, const PropertyRegistry& properties) {
  return config.testStroke &&
         (!config.requirePaintedStroke || properties.stroke.get().value() != PaintServer::None());
}

void ConfigureHitPaint(Registry& registry, Entity entity, const ComputedStyleComponent& style,
                       const HitTestConfig& config, RenderingContext::HitGeometry& geometry) {
  geometry.testFill = HitTestsFill(config, *style.properties());
  geometry.testStroke = HitTestsStroke(config, *style.properties());
  const EntityHandle handle(registry, entity);
  if (geometry.testStroke) {
    geometry.stroke = SolidStrokeStyle(
        *style.properties(), LayoutSystem::resolveStrokeWidth(
                                 handle, handle, style.properties()->strokeWidth.get().value()));
  }
  geometry.fillRule = style.properties()->fillRule.get().value();
}

std::optional<Box2d> TextHitBounds([[maybe_unused]] Registry& registry,
                                   [[maybe_unused]] Entity entity,
                                   [[maybe_unused]] EntityHandle textData) {
#ifdef DONNER_TEXT_ENABLED
  // INVARIANT: Look for the text root on the light entity. Shadow text has no such component of its
  // own.
  if (textData.all_of<TextRootComponent>() && registry.ctx().contains<TextEngine>()) {
    TextEngine& textEngine = registry.ctx().get<TextEngine>();
    if (registry.all_of<ShadowEntityComponent>(entity)) {
      const auto* text = textData.try_get<ComputedTextComponent>();
      if (text == nullptr) {
        return Box2d();
      }
      const auto styleContext = BuildShadowTextStyleContext(registry, entity, *text);
      if (!styleContext) {
        return Box2d();
      }
      return textEngine.computedInkBounds(textData, *styleContext);
    }
    return textEngine.computedInkBounds(textData);
  }
#endif
  return std::nullopt;
}

bool HasLoadedImageContent(EntityHandle dataHandle) {
  if (const auto* loadedRaster = dataHandle.try_get<LoadedImageComponent>();
      loadedRaster != nullptr && loadedRaster->image.has_value()) {
    return true;
  }
  if (const auto* loadedLottie = dataHandle.try_get<LoadedLottieImageComponent>();
      loadedLottie != nullptr && loadedLottie->animation != nullptr) {
    return true;
  }
  const auto* loadedSvg = dataHandle.try_get<LoadedSVGImageComponent>();
  return loadedSvg != nullptr && loadedSvg->subDocument != nullptr;
}

Box2d SizedElementHitBox(Registry& registry, Entity entity, EntityHandle dataHandle) {
  const EntityHandle child(registry, entity);
  if (const auto* sized = child.try_get<ComputedShadowSizedElementComponent>()) {
    return sized->bounds;
  }
  if (const auto* sized = child.try_get<ComputedSizedElementComponent>()) {
    return sized->bounds;
  }
  if (const auto* sized = dataHandle.try_get<ComputedSizedElementComponent>()) {
    return sized->bounds;
  }
  return Box2d();
}

/// Returns the entity-space hit box of an `<image>` or a `<foreignObject>`, which is empty if the
/// element is not hit at all. Other elements have none.
std::optional<Box2d> EmbeddedContentHitBounds(Registry& registry,
                                              const RenderingInstanceComponent& instance,
                                              Entity entity, PointerEvents pointerEvents,
                                              HitTestMode mode) {
  const EntityHandle dataHandle = instance.dataHandle(registry);
  const auto* type = dataHandle.try_get<ElementTypeComponent>();
  if (type != nullptr && type->type() == ElementType::ForeignObject) {
    // SPEC: SVG 2 section 15.6, The 'pointer-events' property: a `foreignObject` is hit in its
    // whole rectangle like a raster image, whatever is drawn in it.
    return SizedElementHitBox(registry, entity, dataHandle);
  }
  if (type == nullptr || type->type() != ElementType::Image) {
    return std::nullopt;
  }
  const bool allowUnloaded =
      mode == HitTestMode::EditorSelection || pointerEvents == PointerEvents::BoundingBox;
  if (!allowUnloaded && !HasLoadedImageContent(dataHandle)) {
    return Box2d();
  }
  return SizedElementHitBox(registry, entity, dataHandle);
}

std::optional<Box2d> LocalHitBounds(Registry& registry, const RenderingInstanceComponent& instance,
                                    Entity entity, PointerEvents pointerEvents, HitTestMode mode) {
  if (const auto textBounds = TextHitBounds(registry, entity, instance.dataHandle(registry))) {
    return textBounds;
  }
  return EmbeddedContentHitBounds(registry, instance, entity, pointerEvents, mode);
}

#ifdef DONNER_TEXT_ENABLED
/// Get the object bounding box of the `<text>` \p dataHandle rendered by \p entity in its local
/// space, if it is not empty.
std::optional<Box2d> TextObjectBoundsInLocalSpace(Registry& registry, Entity entity,
                                                  EntityHandle dataHandle) {
  const auto* textEngine = registry.ctx().find<TextEngine>();
  if (textEngine == nullptr || !dataHandle.all_of<TextRootComponent>()) {
    return std::nullopt;
  }
  Box2d textBox;
  if (registry.all_of<ShadowEntityComponent>(entity)) {
    const auto* text = dataHandle.try_get<ComputedTextComponent>();
    const auto styleContext =
        text ? BuildShadowTextStyleContext(registry, entity, *text) : std::nullopt;
    if (!styleContext) {
      return std::nullopt;
    }
    textBox = textEngine->occurrenceGeometry(dataHandle, *styleContext).emBoxBounds;
  } else {
    textBox = textEngine->computedObjectBoundingBox(dataHandle);
  }
  return textBox.isEmpty() ? std::nullopt : std::optional(textBox);
}
#endif

std::optional<Box2d> ClipObjectBoundingBox(Registry& registry, Entity owner,
                                           EntityHandle dataHandle) {
#ifdef DONNER_TEXT_ENABLED
  if (dataHandle.all_of<TextRootComponent>() && registry.ctx().contains<TextEngine>()) {
    return TextObjectBoundsInLocalSpace(registry, owner, dataHandle);
  }
#else
  (void)dataHandle;
#endif
  return ShapeSystem().getShapeBounds(EntityHandle(registry, owner));
}

void PopulateHitClipPath(Registry& registry, Entity entity,
                         const RenderingInstanceComponent& instance,
                         RenderingContext::HitClip& clip) {
  const auto* clipPaths = registry.try_get<ComputedClipPathsComponent>(entity);
  if (clipPaths == nullptr || clipPaths->empty()) {
    clip.emptyClip = true;
    return;
  }
  if (clipPaths->basicShape.has_value()) {
    clip.basicShape = clipPaths->basicShape;
    return;
  }
  if (instance.clipPath && instance.clipPath->valid()) {
    clip.userFromClipPath = LayoutSystem()
                                .getAbsoluteTransformComponent(instance.clipPath->reference.handle)
                                .worldFromEntity;
    if (instance.clipPath->units == ClipPathUnits::ObjectBoundingBox) {
      const std::optional<Box2d> objectBox =
          ClipObjectBoundingBox(registry, entity, instance.dataHandle(registry));
      if (!objectBox || objectBox->isEmpty()) {
        clip.emptyClip = true;
        return;
      }
      clip.userFromObjectBox =
          Transform2d::Scale(objectBox->size()) * Transform2d::Translate(objectBox->topLeft);
    }
  }
  clip.clipPathList = clipPaths->sharedList;
  if (!clip.clipPathList) {
    clip.emptyClip = true;
  }
}

std::optional<RenderingContext::HitClip> BuildHitClipForEntity(Registry& registry, Entity entity) {
  const auto* instance = registry.try_get<RenderingInstanceComponent>(entity);
  if (instance == nullptr || (!instance->clipRect.has_value() && !instance->hasClipPath())) {
    return std::nullopt;
  }
  RenderingContext::HitClip clip;
  const Transform2d documentFromOwner =
      LayoutSystem().getEntityFromWorldTransform(EntityHandle(registry, entity));
  if (!IsInvertibleHitTransform(documentFromOwner)) {
    clip.emptyClip = true;
    return clip;
  }
  clip.ownerFromDocument = documentFromOwner.inverse();
  clip.clipRect = instance->clipRect;
  if (instance->hasClipPath()) {
    PopulateHitClipPath(registry, entity, *instance, clip);
  }
  return clip;
}

/// Per-pass cache sharing immutable ancestor clip chains across sibling elements.
struct HitClipChainCache {
  struct Entry {
    bool visible = true;
    std::size_t depthFromRoot = 0;
    std::shared_ptr<const RenderingContext::HitClipNode> chain;
  };

  std::unordered_map<Entity, Entry> byEntity;
};

void MarkInvisibleAncestors(HitClipChainCache& cache, std::span<const Entity> entities) {
  for (const Entity entity : entities) {
    cache.byEntity[entity] = HitClipChainCache::Entry{.visible = false};
  }
}

bool CollectUncachedClipAncestors(Registry& registry, Entity entity, HitClipChainCache& cache,
                                  std::vector<Entity>& ancestors, std::size_t& baseDepth,
                                  std::shared_ptr<const RenderingContext::HitClipNode>& chain) {
  const auto* documentContext = registry.ctx().find<SVGDocumentContext>();
  const Entity rootEntity =
      documentContext != nullptr ? documentContext->rootEntity : Entity(entt::null);
  for (Entity current = entity; current != entt::null && registry.valid(current);) {
    if (const auto found = cache.byEntity.find(current); found != cache.byEntity.end()) {
      if (!found->second.visible) {
        MarkInvisibleAncestors(cache, ancestors);
        return false;
      }
      if (ancestors.size() + found->second.depthFromRoot > kMaximumHitClipAncestorDepth) {
        return false;
      }
      baseDepth = found->second.depthFromRoot;
      chain = found->second.chain;
      return true;
    }
    if (ancestors.size() + 1 > kMaximumHitClipAncestorDepth) {
      return false;
    }
    ancestors.push_back(current);
    if (current == rootEntity) {
      break;
    }
    const auto* tree = registry.try_get<donner::components::TreeComponent>(current);
    current = tree != nullptr ? tree->parent() : Entity(entt::null);
  }
  return true;
}

bool CollectHitClips(Registry& registry, Entity entity,
                     std::shared_ptr<const RenderingContext::HitClipNode>& outChain,
                     HitClipChainCache& cache) {
  std::vector<Entity> ancestors;
  std::size_t baseDepth = 0;
  std::shared_ptr<const RenderingContext::HitClipNode> currentChain;
  if (!CollectUncachedClipAncestors(registry, entity, cache, ancestors, baseDepth, currentChain)) {
    return false;
  }
  for (std::size_t i = ancestors.size(); i > 0; --i) {
    const Entity anc = ancestors[i - 1];
    ++baseDepth;
    if (std::optional<RenderingContext::HitClip> clip = BuildHitClipForEntity(registry, anc)) {
      if (clip->emptyClip) {
        MarkInvisibleAncestors(cache, std::span<const Entity>(ancestors).first(i));
        return false;
      }
      currentChain = std::make_shared<const RenderingContext::HitClipNode>(
          RenderingContext::HitClipNode{std::move(*clip), std::move(currentChain)});
    }
    cache.byEntity.emplace(anc,
                           HitClipChainCache::Entry{
                               .visible = true, .depthFromRoot = baseDepth, .chain = currentChain});
  }
  outChain = std::move(currentChain);
  return true;
}

bool IsHitTestableInstance(const Registry& registry, const RenderingInstanceComponent* instance,
                           Entity entity) {
  return instance != nullptr && !instance->feImageFragment &&
         RenderingContext::EventTargetEntity(registry, entity) != entt::null;
}
}  // namespace

Entity RenderingContext::EventTargetEntity(const Registry& registry, Entity entity) {
  // INVARIANT: A `<use>` shadow root is attached under the element that instantiated it, while
  // offscreen roots are detached. So only `<use>` content leaves its shadow tree here.
  while (entity != entt::null && registry.all_of<ShadowEntityComponent>(entity)) {
    const auto* tree = registry.try_get<donner::components::TreeComponent>(entity);
    entity = tree != nullptr ? tree->parent() : Entity(entt::null);
  }
  return entity;
}

std::vector<Entity> RenderingContext::ShadowEventPath(const Registry& registry, Entity hit) {
  std::vector<Entity> result;
  while (const auto* shadow = registry.try_get<ShadowEntityComponent>(hit)) {
    if (result.size() == 128) {
      return {};
    }
    result.push_back(shadow->lightEntity);
    const auto* tree = registry.try_get<donner::components::TreeComponent>(hit);
    if (!tree || tree->parent() == entt::null) {
      return {};
    }
    hit = tree->parent();
  }
  return result;
}

std::optional<std::pair<Entity, Transform2d>> RenderingContext::useReference(Entity use) {
  ParseWarningSink sink = ParseWarningSink::Disabled();
  instantiateRenderTree(false, sink);
  const StyleResourceBudget::ScopedOccurrenceWork queryStyleWork(registry_);
  const auto* tree = registry_.try_get<ComputedShadowTreeComponent>(use);
  if (!tree || !tree->mainBranch || tree->mainBranch->shadowRoot() == entt::null) {
    return std::nullopt;
  }
  const Entity source = tree->mainLightRoot();
  const Transform2d sourceFromLocal =
      LayoutSystem().getEntityFromWorldTransform(EntityHandle(registry_, source));
  const Transform2d instanceFromLocal = LayoutSystem().getEntityFromWorldTransform(
      EntityHandle(registry_, tree->mainBranch->shadowRoot()));
  if (sourceFromLocal.determinant() == 0.0 || instanceFromLocal.determinant() == 0.0) {
    return std::nullopt;
  }
  const Transform2d instanceFromSource = sourceFromLocal.inverse() * instanceFromLocal;
  if (!std::ranges::all_of(instanceFromSource.data,
                           [](double value) { return std::isfinite(value); })) {
    return std::nullopt;
  }
  return std::pair(source, instanceFromSource);
}

std::optional<Box2d> RenderingContext::useWorldBounds(Entity use, bool includeStroke) {
  ParseWarningSink sink = ParseWarningSink::Disabled();
  instantiateRenderTree(false, sink);
  const StyleResourceBudget::ScopedOccurrenceWork queryStyleWork(registry_);
  const auto* tree = registry_.try_get<ComputedShadowTreeComponent>(use);
  if (!tree || !tree->mainBranch || tree->mainBranch->shadowRoot() == entt::null) {
    return std::nullopt;
  }
  return ShapeSystem().getShapeWorldBounds(EntityHandle(registry_, tree->mainBranch->shadowRoot()),
                                           includeStroke);
}

std::vector<Box2d> RenderingContext::sharedUseWorldBounds(Entity use) {
  ParseWarningSink sink = ParseWarningSink::Disabled();
  instantiateRenderTree(false, sink);
  const StyleResourceBudget::ScopedOccurrenceWork queryStyleWork(registry_);
  std::vector<Box2d> bounds;
  const auto* tree = registry_.try_get<ComputedShadowTreeComponent>(use);
  if (!tree || tree->mainLightRoot() == entt::null) {
    return bounds;
  }
  const auto candidates =
      registry_.view<const ComputedShadowTreeComponent, const RenderingInstanceComponent>();
  for (Entity candidate : candidates) {
    const auto& instance = candidates.get<const RenderingInstanceComponent>(candidate);
    const auto& shadow = candidates.get<const ComputedShadowTreeComponent>(candidate);
    if (candidate == use || !instance.visible || instance.feImageFragment ||
        shadow.mainLightRoot() != tree->mainLightRoot() ||
        shadow.mainBranch->shadowRoot() == entt::null ||
        EventTargetEntity(registry_, candidate) == entt::null) {
      continue;
    }
    if (const auto box = ShapeSystem().getShapeWorldBounds(
            EntityHandle(registry_, shadow.mainBranch->shadowRoot()), /*includeStroke=*/true)) {
      bounds.push_back(*box);
    }
  }
  return bounds;
}

namespace {

void AppendFiniteTransform(std::vector<Transform2d>& transforms, const Transform2d& transform) {
  if (std::ranges::all_of(transform.data, [](double value) { return std::isfinite(value); })) {
    transforms.push_back(transform);
  }
}

}  // namespace

std::vector<Transform2d> RenderingContext::sharedUseTransforms(Entity use) {
  ParseWarningSink sink = ParseWarningSink::Disabled();
  instantiateRenderTree(false, sink);
  const StyleResourceBudget::ScopedOccurrenceWork queryStyleWork(registry_);
  std::vector<Transform2d> transforms;
  const auto* tree = registry_.try_get<ComputedShadowTreeComponent>(use);
  if (!tree || tree->mainLightRoot() == entt::null) {
    return transforms;
  }
  const Entity source = tree->mainLightRoot();
  const Transform2d sourceFromLocal =
      LayoutSystem().getEntityFromWorldTransform(EntityHandle(registry_, source));
  if (sourceFromLocal.determinant() == 0.0) {
    return transforms;
  }
  const auto candidates =
      registry_.view<const ComputedShadowTreeComponent, const RenderingInstanceComponent>();
  for (Entity candidate : candidates) {
    const auto& instance = candidates.get<const RenderingInstanceComponent>(candidate);
    const auto& shadow = candidates.get<const ComputedShadowTreeComponent>(candidate);
    if (candidate == use || !instance.visible || instance.feImageFragment ||
        shadow.mainLightRoot() != source || shadow.mainBranch->shadowRoot() == entt::null ||
        EventTargetEntity(registry_, candidate) == entt::null) {
      continue;
    }
    const Transform2d instanceFromLocal = LayoutSystem().getEntityFromWorldTransform(
        EntityHandle(registry_, shadow.mainBranch->shadowRoot()));
    const Transform2d instanceFromSource = sourceFromLocal.inverse() * instanceFromLocal;
    AppendFiniteTransform(transforms, instanceFromSource);
  }
  return transforms;
}

std::vector<std::optional<Box2d>> RenderingContext::useContentWorldBounds(
    Entity use, std::span<const Entity> lightEntities, bool includeStroke) {
  ParseWarningSink sink = ParseWarningSink::Disabled();
  instantiateRenderTree(false, sink);
  const StyleResourceBudget::ScopedOccurrenceWork queryStyleWork(registry_);
  std::vector<std::optional<Box2d>> result(lightEntities.size());
  std::unordered_map<Entity, std::size_t> requested;
  requested.reserve(lightEntities.size());
  for (std::size_t i = 0; i < lightEntities.size(); ++i) {
    requested.emplace(lightEntities[i], i);
  }
  for (const Entity occurrence : registry_.view<const ShadowEntityComponent>()) {
    const auto& shadow = registry_.get<const ShadowEntityComponent>(occurrence);
    const auto found = requested.find(shadow.lightEntity);
    if (found == requested.end() || EventTargetEntity(registry_, occurrence) != use) {
      continue;
    }
    Entity boundsRoot = occurrence;
    if (const auto* nested = registry_.try_get<ComputedShadowTreeComponent>(occurrence);
        nested && nested->mainBranch && nested->mainBranch->shadowRoot() != entt::null) {
      boundsRoot = nested->mainBranch->shadowRoot();
    }
    if (const auto bounds =
            ShapeSystem().getShapeWorldBounds(EntityHandle(registry_, boundsRoot), includeStroke)) {
      auto& destination = result[found->second];
      destination = destination ? std::make_optional(Box2d::Union(*destination, *bounds)) : bounds;
    }
  }
  return result;
}

namespace {

std::vector<Entity> SharedUseOccurrences(Registry& registry, Entity use) {
  const auto* tree = registry.try_get<ComputedShadowTreeComponent>(use);
  if (!tree || tree->mainLightRoot() == entt::null) {
    return {};
  }
  std::vector<Entity> result{use};
  const Entity source = tree->mainLightRoot();
  const auto candidates =
      registry.view<const ComputedShadowTreeComponent, const RenderingInstanceComponent>();
  for (Entity candidate : candidates) {
    const auto& instance = candidates.get<const RenderingInstanceComponent>(candidate);
    const auto& shadow = candidates.get<const ComputedShadowTreeComponent>(candidate);
    if (candidate != use && instance.visible && !instance.feImageFragment &&
        shadow.mainLightRoot() == source && shadow.mainBranch &&
        shadow.mainBranch->shadowRoot() != entt::null &&
        RenderingContext::EventTargetEntity(registry, candidate) != entt::null) {
      result.push_back(candidate);
    }
  }
  return result;
}

std::vector<std::optional<Box2d>> RequestedOccurrenceBounds(Registry& registry,
                                                            std::span<const Entity> occurrences,
                                                            std::span<const Entity> lightEntities,
                                                            bool includeStroke) {
  std::vector<std::optional<Box2d>> result(occurrences.size());
  std::unordered_map<Entity, std::size_t> occurrenceIndices;
  occurrenceIndices.reserve(occurrences.size());
  for (std::size_t i = 0; i < occurrences.size(); ++i) {
    occurrenceIndices.emplace(occurrences[i], i);
  }
  const std::unordered_set<Entity> requested(lightEntities.begin(), lightEntities.end());
  for (const Entity shadowEntity : registry.view<const ShadowEntityComponent>()) {
    const auto& shadow = registry.get<const ShadowEntityComponent>(shadowEntity);
    const auto occurrence =
        occurrenceIndices.find(RenderingContext::EventTargetEntity(registry, shadowEntity));
    if (!requested.contains(shadow.lightEntity) || occurrence == occurrenceIndices.end()) {
      continue;
    }
    Entity boundsRoot = shadowEntity;
    if (const auto* nested = registry.try_get<ComputedShadowTreeComponent>(shadowEntity);
        nested && nested->mainBranch && nested->mainBranch->shadowRoot() != entt::null) {
      boundsRoot = nested->mainBranch->shadowRoot();
    }
    if (const auto bounds =
            ShapeSystem().getShapeWorldBounds(EntityHandle(registry, boundsRoot), includeStroke)) {
      auto& destination = result[occurrence->second];
      destination = destination ? std::make_optional(Box2d::Union(*destination, *bounds)) : bounds;
    }
  }
  return result;
}

}  // namespace

std::vector<std::optional<Box2d>> RenderingContext::sharedUseContentWorldBounds(
    Entity use, std::span<const Entity> lightEntities, bool includeStroke) {
  ParseWarningSink sink = ParseWarningSink::Disabled();
  instantiateRenderTree(false, sink);
  const StyleResourceBudget::ScopedOccurrenceWork queryStyleWork(registry_);
  const std::vector<Entity> occurrences = SharedUseOccurrences(registry_, use);
  return RequestedOccurrenceBounds(registry_, occurrences, lightEntities, includeStroke);
}

namespace {

bool BoxOverlapsRect(const Box2d& bounds, const Box2d& rect) {
  return bounds.topLeft.x <= rect.bottomRight.x && bounds.bottomRight.x >= rect.topLeft.x &&
         bounds.topLeft.y <= rect.bottomRight.y && bounds.bottomRight.y >= rect.topLeft.y;
}

bool BoxCrossesRect(const Box2d& bounds, const Box2d& rect) {
  return BoxOverlapsRect(bounds, rect) &&
         !(bounds.contains(rect.topLeft) && bounds.contains(rect.bottomRight));
}

bool BoxEnclosedByRect(const Box2d& bounds, const Box2d& rect) {
  // INVARIANT: Allow for rounding in the transform between the two spaces, or a box with the same
  // edges as the rectangle can count as outside.
  const Box2d tolerantRect = rect.inflatedBy(1e-6);
  return tolerantRect.contains(bounds.topLeft) && tolerantRect.contains(bounds.bottomRight);
}

bool FilledPathMatchesRect(const Path& path, FillRule fillRule, const Transform2d& rectFromPath,
                           const Box2d& rect, RectMatch match, PathWorkBudget& budget) {
  const Box2d bounds = path.transformedBounds(rectFromPath);
  if (match == RectMatch::Encloses) {
    return BoxEnclosedByRect(bounds, rect);
  }
  if (!BoxOverlapsRect(bounds, rect)) {
    return false;
  }
  if (match == RectMatch::Marquee) {
    return FilledPathIntersectsRect(path, fillRule, rectFromPath, rect, &budget);
  }
  // INVARIANT: Test a corner too. `FilledPathIntersectsRect` skips a rectangle that is wholly
  // inside the fill, and all its corners are inside then.
  const Path pathInRectSpace = path.transformed(rectFromPath);
  return FilledPathIntersectsRect(pathInRectSpace, fillRule, Transform2d(), rect, &budget) ||
         IsPointInFillArea(pathInRectSpace, fillRule, rect.topLeft);
}

bool LocalBoundsMatchRect(const Box2d& localBounds, const Transform2d& rectFromLocal,
                          const Box2d& rect, RectMatch match, PathWorkBudget& budget) {
  return FilledPathMatchesRect(PathBuilder().addRect(localBounds).build(), FillRule::NonZero,
                               rectFromLocal, rect, match, budget);
}

/// Whether a path may fill some of a rectangle, if its area is too complex to find. Never false for
/// a path that does. A rectangle wholly inside the fill touches no edge, so this tests a corner
/// too.
bool MayFillPartOfRect(const Path& path, FillRule fillRule, const Transform2d& rectFromPath,
                       const Box2d& rect) {
  return AnySegmentMayTouchRect(path, rectFromPath, rect) ||
         IsPointInFillArea(path.transformed(rectFromPath), fillRule, rect.topLeft);
}

/// Match the area that a path fills, for the DOM queries.
/// @return Whether it matches, or `std::nullopt` if the path fills nothing that could match.
std::optional<bool> FilledAreaMatchesRect(const Path& path, FillRule fillRule,
                                          const Transform2d& rectFromPath, const Box2d& rect,
                                          RectMatch match, PathWorkBudget& budget) {
  const Box2d bounds = path.transformedBounds(rectFromPath);
  if (!BoxOverlapsRect(bounds, rect)) {
    return false;
  }
  const bool encloses = match == RectMatch::Encloses;
  const Box2d aroundPath = bounds.inflatedBy(1.0);

  // INVARIANT: Any area inside the rectangle settles an intersection, and any area outside it rules
  // out an enclosure. If the whole path is inside, any area at all settles both.
  const bool pathInside = BoxEnclosedByRect(bounds, rect);
  const RectSide side = encloses && !pathInside ? RectSide::Outside : RectSide::Inside;
  if (SampledEdgeHasFill(path, fillRule, rectFromPath, pathInside ? aroundPath : rect, side,
                         &budget)) {
    return side == RectSide::Inside;
  }

  const FilledArea area = FindFilledArea(path, fillRule, rectFromPath, encloses ? aroundPath : rect,
                                         PathBooleanOptions().maxIntersections, &budget);
  if (area.tooComplex) {
    // INVARIANT: The area is unknown. Never miss a shape that intersects the rectangle, and never
    // claim an enclosure that is not one.
    return encloses ? pathInside : MayFillPartOfRect(path, fillRule, rectFromPath, rect);
  }
  if (!area.bounds) {
    return std::nullopt;
  }
  return !encloses || BoxEnclosedByRect(*area.bounds, rect);
}

/// Whether a stroke could reach the rectangle, judged without building its outline.
bool StrokeMayReachRect(const ComputedStyleComponent& style, const Path& path,
                        const Transform2d& documentFromLocal, double strokeWidth, const Box2d& rect,
                        const Transform2d& rectFromDocument) {
  const auto& properties = *style.properties();
  const double reach = StrokeCullHalfExtent(strokeWidth, properties.strokeLinecap.get().value(),
                                            properties.strokeLinejoin.get().value(),
                                            properties.strokeMiterlimit.get().value());
  if (!std::isfinite(reach)) {
    return true;
  }
  // INVARIANT: Cover both spaces. The width applies in local space, or in document space for a
  // non-scaling stroke, and either can reach further.
  const Box2d documentBounds =
      Box2d::Union(documentFromLocal.transformBox(path.bounds().inflatedBy(reach)),
                   path.transformedBounds(documentFromLocal).inflatedBy(reach));
  return BoxOverlapsRect(rectFromDocument.transformBox(documentBounds), rect);
}

/// Match a stroke without its outline, by the bounds of the path segments, widened by half the
/// stroke width. This can match beside a diagonal segment, and leaves out miter joins.
bool WidenedSegmentsMatchRect(const Path& path, const Transform2d& documentFromLocal,
                              double strokeWidth, const Box2d& rect,
                              const Transform2d& rectFromDocument, RectMatch match) {
  const Transform2d rectFromLocal = documentFromLocal * rectFromDocument;
  // INVARIANT: Use the larger scale, because the width can apply in either space.
  const double halfWidth =
      0.5 * strokeWidth * std::max(LargestScale(rectFromLocal), LargestScale(rectFromDocument));
  if (match == RectMatch::Encloses) {
    return BoxEnclosedByRect(path.transformedBounds(rectFromLocal).inflatedBy(halfWidth), rect);
  }
  Vector2d current;
  for (const Path::Command& command : path.commands()) {
    // INVARIANT: A ClosePath has no points of its own, but refers to the start of its subpath. Take
    // that one point, or points.back() below reads out of bounds.
    const std::span<const Vector2d> points = path.points().subspan(
        command.pointIndex, std::max<std::size_t>(1, Path::pointsPerVerb(command.verb)));
    if (command.verb != Path::Verb::MoveTo &&
        BoxOverlapsRect(
            rectFromLocal.transformBox(SegmentHull(current, points)).inflatedBy(halfWidth), rect)) {
      return true;
    }
    current = points.back();
  }
  return false;
}

bool StrokeMatchesRect(EntityHandle child, const Path& path, const Transform2d& documentFromLocal,
                       double strokeWidth, const Box2d& rect, const Transform2d& rectFromDocument,
                       RectMatch match, RectQueryBudget& budget) {
  if (!StrokeMayReachRect(child.get<ComputedStyleComponent>(), path, documentFromLocal, strokeWidth,
                          rect, rectFromDocument)) {
    return false;
  }
  if (budget.strokes.allowsOutlineOf(path.commands().size())) {
    budget.strokes.spend(path.commands().size());
    // INVARIANT: Include unpainted strokes, which `pointer-events: stroke` tests. The caller
    // already accounts for the paint.
    bool usedCoarserOutline = false;
    bool outlineRefused = false;
    const Path outline = ShapeSystem().strokeOutlineInWorld(child, path, documentFromLocal,
                                                            /*includeUnpainted=*/true,
                                                            &usedCoarserOutline, &outlineRefused);
    if (!outline.empty()) {
      budget.strokes.spendOutline(outline.points().size(), usedCoarserOutline);
      return FilledPathMatchesRect(outline, FillRule::NonZero, rectFromDocument, rect, match,
                                   budget.paths);
    }
    if (!outlineRefused) {
      return false;
    }
    budget.strokes.spend(Path::kMaximumStrokeOutputPoints);
  }
  return WidenedSegmentsMatchRect(path, documentFromLocal, strokeWidth, rect, rectFromDocument,
                                  match);
}

/// Match the fill of a shape. For the DOM queries, a fill without area is not sensitive.
/// @return Whether it matches, or `std::nullopt` if there is no fill to test.
std::optional<bool> FillMatchesRect(const RenderingContext::HitGeometry& geometry, const Path& path,
                                    const Transform2d& documentFromLocal, const Box2d& rect,
                                    const Transform2d& rectFromDocument, RectMatch match,
                                    PathWorkBudget& budget) {
  if (!geometry.testFill) {
    return std::nullopt;
  }
  if (match == RectMatch::Marquee) {
    return BoxOverlapsRect(geometry.documentBounds, rect) &&
           FilledPathIntersectsRect(path, geometry.fillRule, documentFromLocal, rect, &budget);
  }
  return FilledAreaMatchesRect(path, geometry.fillRule, documentFromLocal * rectFromDocument, rect,
                               match, budget);
}

/// Match the fill and stroke of a shape. Any part is enough to intersect the rectangle, but all
/// parts have to be enclosed by it.
bool ShapeMatchesRect(EntityHandle child, const RenderingContext::HitGeometry& geometry,
                      const Path& path, const Transform2d& documentFromLocal, const Box2d& rect,
                      const Transform2d& rectFromDocument, RectMatch match,
                      RectQueryBudget& budget) {
  const std::optional<bool> fillMatches = FillMatchesRect(geometry, path, documentFromLocal, rect,
                                                          rectFromDocument, match, budget.paths);
  const bool fillDecides = fillMatches == (match != RectMatch::Encloses);
  if (fillDecides || !geometry.testStroke || geometry.stroke.width <= 0.0) {
    return fillMatches.value_or(false);
  }
  return StrokeMatchesRect(child, path, documentFromLocal, geometry.stroke.width, rect,
                           rectFromDocument, match, budget);
}

/// Whether content with this transform has an area to match. The DOM queries also find content that
/// has a very small scale.
bool CanMatchAtScale(const Transform2d& documentFromLocal, RectMatch match) {
  const double determinant = documentFromLocal.determinant();
  const double minimumDeterminant = match == RectMatch::Marquee ? 1e-12 : 0.0;
  return std::isfinite(determinant) && determinant != 0.0 &&
         std::abs(determinant) >= minimumDeterminant;
}

bool HitGeometryMatchesRect(EntityHandle child, const RenderingContext::HitGeometry& geometry,
                            const Path* path, const Box2d& rect,
                            const Transform2d& rectFromDocument, RectMatch match,
                            RectQueryBudget& budget) {
  const Transform2d documentFromLocal = geometry.entityFromDocumentTransform.inverse();
  if (!CanMatchAtScale(documentFromLocal, match)) {
    return false;
  }
  const Transform2d rectFromLocal = documentFromLocal * rectFromDocument;
  if (geometry.textBounds) {
    return LocalBoundsMatchRect(*geometry.textBounds, rectFromLocal, rect, match, budget.paths);
  }
  if (!path) {
    // INVARIANT: The DOM queries only test graphics elements, but `pointer-events: bounding-box`
    // also gives groups bounds.
    return match == RectMatch::Marquee && geometry.boundsOnly &&
           BoxCrossesRect(geometry.documentBounds, rect);
  }
  return geometry.boundsOnly
             ? LocalBoundsMatchRect(path->bounds(), rectFromLocal, rect, match, budget.paths)
             : ShapeMatchesRect(child, geometry, *path, documentFromLocal, rect, rectFromDocument,
                                match, budget);
}

/// What one hit test already knows about the elements that it looked at, and the work that it has
/// left. Create one for each hit test, because it does not follow changes of the document.
struct HitTestCache {
  HitClipChainCache clips;
  ShapeWorldBoundsCache bounds;
  ClipHitBudget clipBudget;
  /// Whether the point is inside each clip that was tested. \ref clips owns the nodes.
  std::unordered_map<const RenderingContext::HitClipNode*, bool> clipResults;
#ifdef DONNER_TEXT_ENABLED
  TextEngine::CellHitBudget textBudget;
#endif

  /// Whether \p point, which is the same for the whole hit test, is inside all clips of \p chain.
  bool clipsContain(const RenderingContext::HitClipNode* chain, const Vector2d& point) {
    for (const auto* node = chain; node != nullptr; node = node->parent.get()) {
      const auto [known, isNew] = clipResults.try_emplace(node, false);
      if (isNew) {
        known->second = HitClipContainsPoint(node->clip, point, clipBudget);
      }
      if (!known->second) {
        return false;
      }
    }
    return true;
  }
};

/// Which elements to prepare for a hit test.
enum class HitCandidates {
  WithHitArea,  //!< Only elements that something can hit.
  WithGroups,   //!< Also groups without a hit area of their own, for their bounds.
};

/// Whether \p handle, which is neither text nor embedded content, is one of \p candidates. A group
/// only has a hit area with `pointer-events: bounding-box`.
bool IsHitCandidate(EntityHandle handle, const RenderingContext::HitGeometry& geometry,
                    HitCandidates candidates) {
  ParseWarningSink sink = ParseWarningSink::Disabled();
  return candidates == HitCandidates::WithGroups || geometry.boundsOnly ||
         ShapeSystem().createComputedPathIfShape(handle, sink) != nullptr;
}

/// Prepare the geometry of an element for a hit test.
/// @param registry Document registry. @param entity Rendered entity.
/// @param geometry Receives the geometry. @param path Receives the path of a shape, or null. It is
/// borrowed until the next document mutation.
/// @param mode Hit eligibility policy. @param cache Cache of this hit test.
/// @param candidates Which elements to prepare.
/// @return False if the element cannot be hit.
bool PrepareHitGeometry(Registry& registry, Entity entity, RenderingContext::HitGeometry& geometry,
                        const Path*& path, HitTestMode mode, HitTestCache& cache,
                        HitCandidates candidates = HitCandidates::WithHitArea) {
  path = nullptr;
  const auto* instance = registry.try_get<RenderingInstanceComponent>(entity);
  if (!IsHitTestableInstance(registry, instance, entity)) {
    return false;
  }
  ParseWarningSink sink = ParseWarningSink::Disabled();
  const auto& style = StyleSystem().computeStyle(EntityHandle(registry, entity), sink);
  const PointerEvents pointerEvents = mode == HitTestMode::EditorSelection
                                          ? PointerEvents::VisiblePainted
                                          : style.properties()->pointerEvents.get().value();
  const HitTestConfig config = configFromPointerEvents(pointerEvents);
  if (pointerEvents == PointerEvents::None || (config.requireVisible && !instance->visible)) {
    return false;
  }
  ConfigureHitPaint(registry, entity, style, config, geometry);
  const Transform2d documentFromEntity =
      LayoutSystem().getEntityFromWorldTransform(EntityHandle(registry, entity));
  geometry.entityFromDocumentTransform = documentFromEntity.inverse();
  if (!CollectHitClips(registry, entity, geometry.clipChain, cache.clips)) {
    return false;
  }
  geometry.textBounds = LocalHitBounds(registry, *instance, entity, pointerEvents, mode);
  if (geometry.textBounds) {
    geometry.documentBounds = documentFromEntity.transformBox(*geometry.textBounds);
    return !geometry.textBounds->isEmpty();
  }
  const EntityHandle handle(registry, entity);
  geometry.boundsOnly = pointerEvents == PointerEvents::BoundingBox;
  // INVARIANT: The bounds of a group include all of its content, and measuring them lays out the
  // text of each `<use>` instance in it. Do not measure a group that cannot be hit.
  if (!IsHitCandidate(handle, geometry, candidates)) {
    return false;
  }
  const auto bounds = ShapeSystem().getShapeWorldBounds(handle, cache.bounds);
  if (!bounds) {
    return false;
  }
  geometry.documentBounds = bounds->inflatedBy(geometry.stroke.width);
  if (const auto* computed = ShapeSystem().createComputedPathIfShape(handle, sink)) {
    path = &computed->spline;
    geometry.pathBounds = computed->localBounds();
  }
  return true;
}

}  // namespace

std::vector<Entity> RenderingContext::findUseIntersections(Entity use, const Box2d& rect,
                                                           std::size_t maximumHits) {
  ParseWarningSink sink = ParseWarningSink::Disabled();
  instantiateRenderTree(false, sink);
  const StyleResourceBudget::ScopedOccurrenceWork queryStyleWork(registry_);
  const auto* tree = registry_.try_get<ComputedShadowTreeComponent>(use);
  std::vector<Entity> hits;
  if (!tree || !tree->mainBranch || tree->mainBranch->shadowRoot() == entt::null) {
    return hits;
  }
  RectQueryBudget budget;
  HitTestCache cache;
  donner::components::ForAllChildrenRecursivePruned(
      EntityHandle(registry_, tree->mainBranch->shadowRoot()), [&](EntityHandle child) {
        if (hits.size() >= maximumHits) {
          return false;
        }
        HitGeometry geometry;
        const Path* path = nullptr;
        if (PrepareHitGeometry(registry_, child.entity(), geometry, path,
                               HitTestMode::EditorSelection, cache) &&
            HitGeometryMatchesRect(child, geometry, path, rect, Transform2d(), RectMatch::Marquee,
                                   budget)) {
          hits.push_back(child.entity());
        }
        return hits.size() < maximumHits;
      });
  return hits;
}

bool RenderingContext::matchesRect(Entity entity, const Box2d& rect,
                                   const Transform2d& rectFromDocument, RectMatch match,
                                   RectQueryBudget& budget) {
  // INVARIANT: Outlines intersect only if they share an area. Without a small margin, a line, a
  // point or a shape that only touches the rectangle is missed, unlike in Chromium.
  constexpr double kTouchMargin = 1e-3;
  const Box2d testRect = match == RectMatch::Intersects ? rect.inflatedBy(kTouchMargin) : rect;
  Entity root = entity;
  if (const auto* tree = registry_.try_get<ComputedShadowTreeComponent>(entity);
      tree && tree->mainBranch && tree->mainBranch->shadowRoot() != entt::null) {
    root = tree->mainBranch->shadowRoot();
  }
  bool matches = false;
  HitTestCache cache;
  donner::components::ForAllChildrenRecursivePruned(
      EntityHandle(registry_, root), [&](EntityHandle child) {
        HitGeometry geometry;
        const Path* path = nullptr;
        matches = matches || (PrepareHitGeometry(registry_, child.entity(), geometry, path,
                                                 HitTestMode::SvgPointerEvents, cache) &&
                              HitGeometryMatchesRect(child, geometry, path, testRect,
                                                     rectFromDocument, match, budget));
        return !matches;
      });
  return matches;
}

namespace {

/// Tracks and deduplicates clip-chain nodes and path storage retained by captured snapshots.
struct CapturedClipByteBudget {
  std::size_t maximumPathBytes = 0;
  std::size_t& retainedBytes;
  std::unordered_set<const RenderingContext::HitClipNode*> seenNodes;
  std::unordered_set<const Path*> seenPaths;
  std::unordered_set<const ComputedClipPathsComponent::ClipPathList*> seenLists;

  /// Charges \p path once against \ref maximumPathBytes.
  bool chargePath(const Path* path) {
    if (path == nullptr || !seenPaths.insert(path).second) {
      return true;
    }
    const std::optional<std::size_t> bytes = path->retainedBytes();
    if (!bytes || *bytes > maximumPathBytes - retainedBytes) {
      return false;
    }
    retainedBytes += *bytes;
    return true;
  }

  /// Charges a single clip entry or queues its nested list for traversal.
  bool chargeEntry(const ComputedClipPathsComponent::ClipEntry& entry,
                   std::vector<const ComputedClipPathsComponent::ClipPathList*>& stack) {
    if (const auto* shape = std::get_if<ComputedClipPathsComponent::ClipPath>(&entry)) {
      return chargePath(shape->path.get());
    }
    const auto* nested = std::get_if<ComputedClipPathsComponent::NestedClipPath>(&entry);
    if (nested != nullptr && nested->list != nullptr &&
        seenLists.insert(nested->list.get()).second) {
      stack.push_back(nested->list.get());
    }
    return true;
  }

  /// Charges every unique path reachable from \p list without recursion.
  bool chargeList(const ComputedClipPathsComponent::ClipPathList* list) {
    if (list == nullptr || !seenLists.insert(list).second) {
      return true;
    }
    std::vector<const ComputedClipPathsComponent::ClipPathList*> stack{list};
    while (!stack.empty()) {
      const ComputedClipPathsComponent::ClipPathList* current = stack.back();
      stack.pop_back();
      for (const auto& entry : current->entries) {
        if (!chargeEntry(entry, stack)) {
          return false;
        }
      }
    }
    return true;
  }

  /// Charges every unvisited node and unique path in \p node's ancestor clip chain.
  bool chargeClipChain(const RenderingContext::HitClipNode* node) {
    for (; node != nullptr; node = node->parent.get()) {
      if (!seenNodes.insert(node).second) {
        return true;
      }
      if (sizeof(RenderingContext::HitClipNode) > maximumPathBytes - retainedBytes) {
        return false;
      }
      retainedBytes += sizeof(RenderingContext::HitClipNode);
      if (node->clip.basicShape.has_value() && !chargePath(node->clip.basicShape->path.get())) {
        return false;
      }
      if (!chargeList(node->clip.clipPathList.get())) {
        return false;
      }
    }
    return true;
  }
};

}  // namespace

#ifdef DONNER_TEXT_ENABLED
namespace {

/// Whether a descendant element of \p textRoot owns some of its text.
bool HasTextOfDescendants(EntityHandle textRoot) {
  const auto* text = textRoot.try_get<ComputedTextComponent>();
  return text != nullptr && std::ranges::any_of(text->spans, [&](const auto& span) {
           return span.sourceEntity != textRoot.entity();
         });
}

/// Whether \p entity has the computed value `pointer-events: bounding-box`.
bool UsesBoundingBoxForPointerEvents(Registry& registry, Entity entity) {
  ParseWarningSink sink = ParseWarningSink::Disabled();
  const auto& style = StyleSystem().computeStyle(EntityHandle(registry, entity), sink);
  return style.properties()->pointerEvents.get().value() == PointerEvents::BoundingBox;
}

/// Whether text owned by \p entity can receive pointer events, if it has the paint for them.
bool CanReceivePointerEvents(Registry& registry, Entity entity) {
  ParseWarningSink sink = ParseWarningSink::Disabled();
  const auto& style = StyleSystem().computeStyle(EntityHandle(registry, entity), sink);
  const PointerEvents pointerEvents = style.properties()->pointerEvents.get().value();
  return pointerEvents != PointerEvents::None &&
         (pointerEvents == PointerEvents::BoundingBox ||
          !configFromPointerEvents(pointerEvents).requireVisible ||
          style.properties()->visibility.get().value() == Visibility::Visible);
}

/// Whether any element of the `<use>` instance of a text can receive pointer events.
bool InstanceCanReceivePointerEvents(Registry& registry, const ComputedTextComponent& text,
                                     const TextStyleContext& styles) {
  return std::ranges::any_of(text.spans,
                             [&](const auto& span) {
                               const Entity content = styles.styleEntityFor(span.sourceEntity);
                               return content != entt::null &&
                                      CanReceivePointerEvents(registry, content);
                             }) ||
         std::ranges::any_of(styles.entities | std::views::values, [&](Entity element) {
           return UsesBoundingBoxForPointerEvents(registry, element);
         });
}

/// Whether text owned by \p entity receives pointer events under its own computed style.
/// \p pseudoStyle is the style that a `::first-line` or `::first-letter` rule paints the text with,
/// or null if the text has the style of \p entity.
bool TextReceivesPointerEvents(Registry& registry, Entity entity,
                               const PropertyRegistry* pseudoStyle) {
  if (!CanReceivePointerEvents(registry, entity)) {
    return false;
  }
  ParseWarningSink sink = ParseWarningSink::Disabled();
  const auto& style = StyleSystem().computeStyle(EntityHandle(registry, entity), sink);
  const PointerEvents pointerEvents = style.properties()->pointerEvents.get().value();
  if (pointerEvents == PointerEvents::BoundingBox) {
    return true;
  }
  const HitTestConfig config = configFromPointerEvents(pointerEvents);
  const PropertyRegistry& paint = pseudoStyle != nullptr ? *pseudoStyle : *style.properties();
  return HitTestsFill(config, paint) || HitTestsStroke(config, paint);
}

/// Decides for one point which of the elements that have a character cell there are hit.
class TextHitFilter {
public:
  /// Creates a filter for \p point, in document coordinates, in the text rendered by \p textRoot.
  /// \p clipBudget is the work left for clips.
  TextHitFilter(Registry& registry, Entity textRoot, const Vector2d& point,
                ClipHitBudget& clipBudget)
      : registry_(registry), textRoot_(textRoot), point_(point), clipBudget_(clipBudget) {}

  /// Whether text owned by \p content receives pointer events and is not clipped away.
  /// \p pseudoStyle is the pseudo-element style that paints the text, or null if it has none.
  bool accepts(Entity content, const PropertyRegistry* pseudoStyle) {
    return !clipBudget_.exceeded && content != entt::null &&
           TextReceivesPointerEvents(registry_, content, pseudoStyle) && isInsideClips(content);
  }

private:
  /// Whether the point is inside the clips of \p content and its ancestors below the text root.
  bool isInsideClips(Entity content) {
    bool inside = true;
    std::vector<Entity> pending;
    for (Entity current = content; current != entt::null && current != textRoot_;) {
      if (const auto known = insideClips_.find(current); known != insideClips_.end()) {
        inside = known->second;
        break;
      }
      pending.push_back(current);
      const auto* tree = registry_.try_get<donner::components::TreeComponent>(current);
      current = tree != nullptr ? tree->parent() : Entity(entt::null);
    }
    for (const Entity entity : pending | std::views::reverse) {
      inside = inside && isInsideOwnClip(entity);
      insideClips_.emplace(entity, inside);
    }
    return inside;
  }

  bool isInsideOwnClip(Entity entity) const {
    const std::optional<RenderingContext::HitClip> clip = BuildHitClipForEntity(registry_, entity);
    return !clip || HitClipContainsPoint(*clip, point_, clipBudget_);
  }

  Registry& registry_;
  Entity textRoot_;
  Vector2d point_;
  ClipHitBudget& clipBudget_;
  /// INVARIANT: Holds the result for every element visited so far, its ancestors' clips included,
  /// so that one query tests each clip at most once.
  std::unordered_map<Entity, bool> insideClips_;
};

/// Whether \p point, in document coordinates, is in the bounding box of the `<text>` rendered by
/// \p entity.
bool TextBoundingBoxContains(Registry& registry, Entity entity, EntityHandle textRoot,
                             const Vector2d& point) {
  const auto bounds = TextObjectBoundsInLocalSpace(registry, entity, textRoot);
  return bounds && bounds->contains(LayoutSystem()
                                        .getEntityFromWorldTransform(EntityHandle(registry, entity))
                                        .inverse()
                                        .transformPosition(point));
}

/// Get the topmost element that \p filter accepts, or `entt::null`.
/// @param registry Document registry. @param filter Filter for the point.
/// @param hits Characters at the point, topmost first.
/// @param boxes Elements whose bounding box has the point, topmost first.
/// @param instanceStyles Style mapping of a rendered `<use>` instance; null for authored text.
Entity FirstElementHit(Registry& registry, TextHitFilter& filter,
                       std::span<const TextEngine::TextHit> hits,
                       std::span<const TextEngine::BoxHit> boxes,
                       const TextStyleContext* instanceStyles) {
  const auto rendered = [&](Entity source) {
    return instanceStyles != nullptr ? instanceStyles->styleEntityFor(source) : source;
  };
  // SPEC: SVG 2 section 15.6, The 'pointer-events' property: with `bounding-box`, an element is hit
  // in its whole bounding box, so also between its characters.
  const auto acceptedBox = [&](std::span<const TextEngine::BoxHit> candidates) -> Entity {
    for (const TextEngine::BoxHit& box : candidates) {
      const Entity element = rendered(box.element);
      if (element != entt::null && UsesBoundingBoxForPointerEvents(registry, element) &&
          filter.accepts(element, nullptr)) {
        return element;
      }
    }
    return entt::null;
  };
  for (const TextEngine::TextHit& hit : hits) {
    const auto above = static_cast<std::size_t>(
        std::ranges::find_if(boxes, [&](const auto& box) { return box.firstRun <= hit.run; }) -
        boxes.begin());
    if (const Entity element = acceptedBox(boxes.first(above)); element != entt::null) {
      return element;
    }
    boxes = boxes.subspan(above);
    const Entity content = rendered(hit.source);
    if (filter.accepts(content, hit.pseudoStyle.get()) &&
        !(hit.onlyInSpacing && UsesBoundingBoxForPointerEvents(registry, content))) {
      return content;
    }
  }
  return acceptedBox(boxes);
}

/// Find the topmost element of a text that receives pointer events at a point: an element that owns
/// a character there, or one with `pointer-events: bounding-box` whose box has the point.
/// @param registry Document registry. @param entity Rendered entity of the text.
/// @param textRoot The authored `<text>`. @param point Point in document coordinates.
/// @param cache Cache of this hit test.
/// @return The element, in the tree of \p entity, or `entt::null`. Clips of
///   \p entity and its ancestors are not tested.
Entity FindTextContent(Registry& registry, Entity entity, EntityHandle textRoot,
                       const Vector2d& point, HitTestCache& cache) {
  const auto* textEngine = registry.ctx().find<TextEngine>();
  const auto* text = textRoot.try_get<ComputedTextComponent>();
  if (textEngine == nullptr || text == nullptr) {
    return entt::null;
  }
  std::optional<TextStyleContext> instanceStyles;
  if (registry.all_of<ShadowEntityComponent>(entity)) {
    instanceStyles = BuildShadowTextStyleContext(registry, entity, *text);
    // INVARIANT: The text of a `<use>` instance is laid out for each hit test, so skip text that
    // cannot be hit anywhere.
    if (!instanceStyles || !InstanceCanReceivePointerEvents(registry, *text, *instanceStyles)) {
      return entt::null;
    }
  }

  // SPEC: SVG 2 section 15.6, The 'pointer-events' property: text is hit-tested on a character cell
  // basis, and each text content element's own value decides whether its cells receive events.
  const Transform2d entityFromDocumentTransform =
      LayoutSystem().getEntityFromWorldTransform(EntityHandle(registry, entity)).inverse();
  TextHitFilter filter(registry, entity, point, cache.clipBudget);
  std::vector<TextEngine::BoxHit> boxes;
  const std::vector<TextEngine::TextHit> hits = textEngine->textSourcesAtPosition(
      textRoot, entityFromDocumentTransform.transformPosition(point),
      instanceStyles ? &*instanceStyles : nullptr, &cache.textBudget, &boxes);
  return FirstElementHit(registry, filter, hits, boxes,
                         instanceStyles ? &*instanceStyles : nullptr);
}

/// Whether the `<text>` rendered by \p entity is hit at \p point under the pointer-events rules.
bool TextIsHit(Registry& registry, Entity entity, EntityHandle textRoot, const Vector2d& point,
               HitTestCache& cache) {
  if (!CanReceivePointerEvents(registry, entity) && !HasTextOfDescendants(textRoot)) {
    return false;
  }
  std::shared_ptr<const RenderingContext::HitClipNode> clips;
  if (!CollectHitClips(registry, entity, clips, cache.clips)) {
    return false;
  }
  // INVARIANT: The text of a `<use>` instance is laid out for each hit test, so its clips are
  // tested first. Other text is looked at first, so that clips of text elsewhere cost nothing.
  const bool isInstance = registry.all_of<ShadowEntityComponent>(entity);
  if (isInstance && !cache.clipsContain(clips.get(), point)) {
    return false;
  }
  return (FindTextContent(registry, entity, textRoot, point, cache) != entt::null ||
          (UsesBoundingBoxForPointerEvents(registry, entity) &&
           TextBoundingBoxContains(registry, entity, textRoot, point))) &&
         cache.clipsContain(clips.get(), point);
}

}  // namespace
#endif

Entity RenderingContext::textContentAt(Entity hit, [[maybe_unused]] const Vector2d& point) {
#ifdef DONNER_TEXT_ENABLED
  const auto* instance = registry_.try_get<RenderingInstanceComponent>(hit);
  if (instance == nullptr || !HasTextOfDescendants(instance->dataHandle(registry_))) {
    return hit;
  }
  const StyleResourceBudget::ScopedOccurrenceWork queryStyleWork(registry_);
  HitTestCache cache;
  const Entity content =
      FindTextContent(registry_, hit, instance->dataHandle(registry_), point, cache);
  return content != entt::null ? content : hit;
#else
  return hit;
#endif
}

std::optional<std::vector<RenderingContext::HitRecord>> RenderingContext::captureHitGeometry(
    std::size_t maximumRecords, std::size_t maximumPathBytes) {
  ParseWarningSink sink = ParseWarningSink::Disabled();
  instantiateRenderTree(false, sink);
  const StyleResourceBudget::ScopedOccurrenceWork queryStyleWork(registry_);
  maximumRecords = std::min<std::size_t>(maximumRecords, 65536);
  maximumPathBytes = std::min<std::size_t>(maximumPathBytes, 32 * 1024 * 1024);
  std::size_t visited = 0;
  std::size_t retainedBytes = 0;
  HitTestCache cache;
  CapturedClipByteBudget clipBudget{maximumPathBytes, retainedBytes, {}, {}, {}};
  std::vector<HitRecord> records;
  auto view = registry_.view<RenderingInstanceComponent>();
  for (auto it = view.rbegin(); it != view.rend(); ++it) {
    if (++visited > maximumRecords) {
      return std::nullopt;
    }
    HitGeometry geometry;
    const Path* path = nullptr;
    if (!PrepareHitGeometry(registry_, *it, geometry, path, HitTestMode::SvgPointerEvents, cache,
                            HitCandidates::WithGroups)) {
      continue;
    }
    const auto bytes = path != nullptr ? path->retainedBytes() : std::optional<std::size_t>(0);
    if (!bytes || *bytes > maximumPathBytes - retainedBytes) {
      return std::nullopt;
    }
    retainedBytes += *bytes;
    if (!clipBudget.chargeClipChain(geometry.clipChain.get())) {
      return std::nullopt;
    }
    records.push_back(HitRecord{*it, std::move(geometry), path != nullptr ? *path : Path()});
  }
  return records;
}

namespace {

/// Whether \p entity is hit at \p point, in document coordinates, if no limit is exceeded.
bool InstanceContainsPoint(Registry& registry, Entity entity, const Vector2d& point,
                           HitTestMode mode, double strokeTolerance, HitTestCache& cache,
                           StrokeHitBudget& budget) {
#ifdef DONNER_TEXT_ENABLED
  if (mode == HitTestMode::SvgPointerEvents) {
    const auto* instance = registry.try_get<RenderingInstanceComponent>(entity);
    if (!IsHitTestableInstance(registry, instance, entity)) {
      return false;
    }
    const EntityHandle data = instance->dataHandle(registry);
    if (data.all_of<TextRootComponent>() && registry.ctx().contains<TextEngine>()) {
      return TextIsHit(registry, entity, data, point, cache);
    }
  }
#endif
  RenderingContext::HitGeometry geometry;
  const Path* path = nullptr;
  if (!PrepareHitGeometry(registry, entity, geometry, path, mode, cache)) {
    return false;
  }
  const auto clips = std::exchange(geometry.clipChain, nullptr);
  return geometry.contains(point, path, strokeTolerance, budget) &&
         cache.clipsContain(clips.get(), point);
}

/// Whether \p entity is hit at \p point, in document coordinates.
bool InstanceIsHit(Registry& registry, Entity entity, const Vector2d& point, HitTestMode mode,
                   double strokeTolerance, HitTestCache& cache, StrokeHitBudget& budget) {
  return !cache.clipBudget.exceeded &&
         InstanceContainsPoint(registry, entity, point, mode, strokeTolerance, cache, budget) &&
         !cache.clipBudget.exceeded;
}

}  // namespace

Entity RenderingContext::findIntersecting(const Vector2d& point, HitTestMode mode,
                                          double strokeTolerance) {
  ParseWarningSink disabledSink = ParseWarningSink::Disabled();
  instantiateRenderTree(false, disabledSink);
  const StyleResourceBudget::ScopedOccurrenceWork queryStyleWork(registry_);

  StrokeHitBudget budget;
  HitTestCache cache;
  auto view = registry_.view<RenderingInstanceComponent>();
  for (auto it = view.rbegin(); it != view.rend(); ++it) {
    if (InstanceIsHit(registry_, *it, point, mode, strokeTolerance, cache, budget)) {
      return *it;
    }
  }

  return entt::null;
}

std::vector<Entity> RenderingContext::findAllIntersecting(const Vector2d& point, HitTestMode mode,
                                                          double strokeTolerance) {
  ParseWarningSink disabledSink = ParseWarningSink::Disabled();
  instantiateRenderTree(false, disabledSink);
  const StyleResourceBudget::ScopedOccurrenceWork queryStyleWork(registry_);

  StrokeHitBudget budget;
  HitTestCache cache;
  std::vector<Entity> results;

  auto view = registry_.view<RenderingInstanceComponent>();
  for (auto it = view.rbegin(); it != view.rend(); ++it) {
    if (InstanceIsHit(registry_, *it, point, mode, strokeTolerance, cache, budget)) {
      results.push_back(*it);
    }
  }

  return results;
}

std::vector<Entity> RenderingContext::findIntersectingRect(const Box2d& rect) {
  ParseWarningSink disabledSink = ParseWarningSink::Disabled();
  instantiateRenderTree(false, disabledSink);
  const StyleResourceBudget::ScopedOccurrenceWork queryStyleWork(registry_);

  std::vector<Entity> results;
  ShapeWorldBoundsCache boundsCache;

  auto view = registry_.view<RenderingInstanceComponent>();
  for (auto it = view.rbegin(); it != view.rend(); ++it) {
    const auto& instance = view.get<RenderingInstanceComponent>(*it);
    // INVARIANT: feImage fragment instances are drawn only into their fragment, not into the
    // document, so they must not be hit.
    if (instance.dataEntity == entt::null || instance.feImageFragment) {
      continue;
    }

    const auto bounds =
        ShapeSystem().getShapeWorldBounds(instance.styleHandle(registry_), boundsCache);
    if (bounds && bounds->topLeft.x <= rect.bottomRight.x &&
        bounds->bottomRight.x >= rect.topLeft.x && bounds->topLeft.y <= rect.bottomRight.y &&
        bounds->bottomRight.y >= rect.topLeft.y) {
      results.push_back(*it);
    }
  }

  return results;
}

std::optional<Box2d> RenderingContext::getWorldBounds(Entity entity) {
  ParseWarningSink disabledSink = ParseWarningSink::Disabled();
  instantiateRenderTree(false, disabledSink);
  const StyleResourceBudget::ScopedOccurrenceWork queryStyleWork(registry_);

  const auto* instance = registry_.try_get<RenderingInstanceComponent>(entity);
  if (!instance || instance->dataEntity == entt::null) {
    return std::nullopt;
  }

  return ShapeSystem().getShapeWorldBounds(instance->styleHandle(registry_));
}

namespace {

/// Marks the shadow root of an feImage fragment whose instantiation produced no rendering
/// instances (for example a target with `display: none`, or an empty group). Cleared with the
/// rendering instances, so a later instantiation runs again.
struct FeImageFragmentWithoutContentTag {};

/// Removes the rendering instances and derived clip state without requesting a rebuild or restyle.
void ClearRenderInstances(Registry& registry) {
  registry.clear<RenderingInstanceComponent>();
  registry.clear<FeImageFragmentWithoutContentTag>();
  ClearComputedClipPaths(registry);
}

}  // namespace

void RenderingContext::invalidateRenderTree() {
  ClearRenderInstances(registry_);
  auto& renderState = getRenderTreeState(registry_);
  renderState.needsFullRebuild = true;
  renderState.requestFullStyleRecompute();
}

namespace {

/// Whether a computed style has another color scheme if the user prefers the other one. An element
/// whose style is not computed yet needs no invalidation.
bool AnyColorSchemeDependsOnPreference(const Registry& registry) {
  for (const auto& [entity, style] : registry.view<const ComputedStyleComponent>().each()) {
    const PropertyRegistry* properties = style.properties();
    const SupportedColorSchemes* schemes =
        properties ? properties->colorScheme.getStoredValue() : nullptr;
    if (schemes && schemes->dependsOnPreference()) {
      return true;
    }
  }
  return false;
}

}  // namespace

bool RenderingContext::setMedia(const css::MediaSettings& settings,
                                std::optional<Vector2d> viewport) {
  auto& documentContext = registry_.ctx().get<SVGDocumentContext>();
  const css::MediaEnvironment previous = DocumentMediaEnvironment(registry_);
  // INVARIANT: System colors depend on the color scheme without a rule that queries it.
  const bool colorSchemeChanged = documentContext.mediaSettings.colorScheme != settings.colorScheme;
  documentContext.mediaSettings = settings;
  documentContext.mediaViewport = viewport;
  const bool importsMayChange =
      ImportedGradients::HasAny(registry_) && previous != DocumentMediaEnvironment(registry_);
  const bool rulesChanged = UpdateStylesheetMedia(registry_);
  const bool stylesChanged =
      rulesChanged || (colorSchemeChanged && AnyColorSchemeDependsOnPreference(registry_));
  if (!stylesChanged && !importsMayChange) {
    return false;
  }
  if (stylesChanged && !getRenderTreeState(registry_).hasBeenBuilt) {
    // INVARIANT: The next pass keeps the styles of a document that was never drawn, so discard them
    // here. A query may have computed them, or a document that paints with a gradient of this one.
    StyleSystem::discardComputedStyles(registry_);
  }
  invalidateRenderTree();
  return true;
}

namespace {

std::optional<PaintServer> PseudoLayerPaint(const std::shared_ptr<const PropertyRegistry>& props,
                                            bool forStroke) {
  if (!props) {
    return std::nullopt;
  }
  const auto& prop = forStroke ? props->stroke : props->fill;
  return prop.isSpecified() ? prop.get() : std::nullopt;
}

Entity FindAncestorTextWithPseudoStyles(const Registry& registry, Entity lightEntity) {
  for (Entity cur = lightEntity; cur != entt::null;) {
    if (registry.all_of<ComputedTextPseudoStylesComponent>(cur)) {
      return cur;
    }
    const auto* tree = registry.try_get<donner::components::TreeComponent>(cur);
    cur = tree ? tree->parent() : entt::null;
  }
  return entt::null;
}

bool HasNonWhitespaceChars(std::string_view text) {
  return std::any_of(text.begin(), text.end(), [](unsigned char ch) {
    return ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n' && ch != '\f' && ch != '\v';
  });
}

bool IsHiddenByConditionalForFirstLetterScan(const Registry& registry, Entity cur) {
  const auto* conditional = registry.try_get<ConditionalProcessingComponent>(cur);
  if (!conditional) {
    return false;
  }
  const auto* documentContext = registry.ctx().find<SVGDocumentContext>();
  const ConditionalProcessingContext context =
      documentContext
          ? ConditionalProcessingContext{.userLanguages = documentContext->userLanguages,
                                         .supportedExtensions =
                                             documentContext->supportedExtensions}
          : ConditionalProcessingContext{};
  return !EvaluateConditionalProcessing(*conditional, context);
}

/// Per-pass cache sharing first-letter candidates and referenced `<textPath>` usability.
struct FirstLetterScanCache {
  std::unordered_map<Entity, std::unordered_set<Entity>> candidates;
  std::unordered_map<Entity, bool> usablePaths;
};

bool IsHiddenForFirstLetterScan(Registry& registry, Entity cur, bool isRoot,
                                FirstLetterScanCache& cache) {
  if ((!isRoot && registry.all_of<TextRootComponent>(cur)) ||
      IsHiddenByConditionalForFirstLetterScan(registry, cur) ||
      StyleSystem::isHiddenTextPathForFirstLetter(registry, cur, &cache.usablePaths)) {
    return true;
  }
  const auto* style = registry.try_get<ComputedStyleComponent>(cur);
  return style && style->properties() &&
         style->properties()->display.get().value() == Display::None;
}

struct FirstLetterCandidateState {
  bool foundStart = false;
  bool foundLetter = false;
  bool inLeadingPunctuation = false;
  bool done = false;
  GraphemeBreaker graphemeBreaker;
};

bool IsFirstLetterScanWhitespace(char32_t cp) {
  return cp == U' ' || cp == U'\t' || cp == U'\r' || cp == U'\n' || cp == U'\f' || cp == U'\v' ||
         cp == 0x00A0;
}

bool IsFirstLetterScanBidiControl(char32_t cp) {
  return cp == 0x061C || cp == 0x200E || cp == 0x200F || (cp >= 0x202A && cp <= 0x202E) ||
         (cp >= 0x2066 && cp <= 0x2069);
}

bool PreservesNewlinesForFirstLetterScan(const Registry& registry, Entity cur) {
  const auto* style = registry.try_get<ComputedStyleComponent>(cur);
  if (!style || !style->properties()) {
    return false;
  }
  const auto& prop = style->properties()->whiteSpace;
  return prop.isSpecified() && PreservesSegmentBreaks(prop.getOr(WhiteSpace::Normal));
}

bool StepFirstLetterCandidateBeforeLetter(char32_t cp, FirstLetterCandidateState& state) {
  if (IsFirstLetterScanWhitespace(cp)) {
    if (state.foundStart) {
      state.done = true;
    }
    return false;
  }
  state.foundStart = true;
  const bool breaks = state.graphemeBreaker.breakBefore(cp);
  if (state.inLeadingPunctuation && !breaks) {
    return true;
  }
  if (IsFirstLetterPunctuation(cp)) {
    state.inLeadingPunctuation = true;
    return true;
  }
  state.inLeadingPunctuation = false;
  state.foundLetter = true;
  return true;
}

bool StepFirstLetterCandidateAfterLetter(char32_t cp, FirstLetterCandidateState& state) {
  if (IsFirstLetterScanWhitespace(cp)) {
    state.done = true;
    return false;
  }
  if (!state.graphemeBreaker.breakBefore(cp)) {
    return true;
  }
  if (IsFirstLetterPunctuation(cp)) {
    return true;
  }
  state.done = true;
  return false;
}

bool StepFirstLetterCandidateCodepoint(char32_t cp, bool preservesNewlines,
                                       FirstLetterCandidateState& state) {
  if (ForcedBreakControl(cp) != 0 || (preservesNewlines && (cp == U'\n' || cp == U'\r'))) {
    state.done = true;
    return false;
  }
  if (IsFirstLetterScanBidiControl(cp)) {
    return false;
  }
  return state.foundLetter ? StepFirstLetterCandidateAfterLetter(cp, state)
                           : StepFirstLetterCandidateBeforeLetter(cp, state);
}

void ScanDirectTextForFirstLetter(const Registry& registry, Entity cur, std::string_view slice,
                                  std::unordered_set<Entity>& out,
                                  FirstLetterCandidateState& state) {
  if (state.done || slice.empty()) {
    return;
  }
  if (registry.all_of<TextPathComponent>(cur)) {
    if (HasNonWhitespaceChars(slice)) {
      out.insert(cur);
    }
    return;
  }
  const bool preservesNewlines = PreservesNewlinesForFirstLetterScan(registry, cur);
  bool matched = false;
  for (std::size_t offset = 0; offset < slice.size() && !state.done;) {
    const auto [cp, len] = Utf8::NextCodepoint(slice.substr(offset));
    if (StepFirstLetterCandidateCodepoint(cp, preservesNewlines, state)) {
      matched = true;
    }
    offset += static_cast<std::size_t>(len);
  }
  if (matched) {
    out.insert(cur);
  }
}

void ScanTextChunkRange(const Registry& registry, Entity cur, const TextComponent& text,
                        std::size_t begin, std::size_t end, std::unordered_set<Entity>& out,
                        FirstLetterCandidateState& state) {
  for (std::size_t i = begin; i < end && !state.done; ++i) {
    ScanDirectTextForFirstLetter(registry, cur, text.textChunks[i], out, state);
  }
}

/// An element whose children \ref CollectFirstLetterCandidates still has to visit.
struct FirstLetterScanFrame {
  Entity entity = entt::null;     ///< Element with a \ref TextComponent.
  Entity nextChild = entt::null;  ///< Next child to visit, or null after the last one.
  std::size_t chunkBegin = 0;     ///< First text chunk that was not scanned yet.
};

/// Start the scan of \p cur. Returns nothing if its text and children do not count.
std::optional<FirstLetterScanFrame> EnterFirstLetterScanFrame(Registry& registry, Entity cur,
                                                              bool isRoot,
                                                              std::unordered_set<Entity>& out,
                                                              FirstLetterCandidateState& state,
                                                              FirstLetterScanCache& cache) {
  if (IsHiddenForFirstLetterScan(registry, cur, isRoot, cache)) {
    return std::nullopt;
  }
  const auto* text = registry.try_get<TextComponent>(cur);
  if (!text) {
    return std::nullopt;
  }
  if (text->textChunks.empty()) {
    ScanDirectTextForFirstLetter(registry, cur, text->text, out, state);
  }
  return FirstLetterScanFrame{
      .entity = cur,
      .nextChild = NextChildSplittingText(registry, cur, /*fromParent=*/true),
  };
}

/// Add the elements whose text is part of the first letter of \p textRootEntity to \p out. Visits
/// text and child elements in document order until \p state is done.
void CollectFirstLetterCandidates(Registry& registry, Entity textRootEntity,
                                  std::unordered_set<Entity>& out, FirstLetterCandidateState& state,
                                  FirstLetterScanCache& cache) {
  std::vector<FirstLetterScanFrame> stack;
  if (const auto root =
          EnterFirstLetterScanFrame(registry, textRootEntity, /*isRoot=*/true, out, state, cache)) {
    stack.push_back(*root);
  }

  while (!stack.empty() && !state.done) {
    FirstLetterScanFrame& frame = stack.back();
    const auto& text = registry.get<TextComponent>(frame.entity);
    const Entity child = frame.nextChild;
    const std::size_t chunkEnd =
        child != entt::null
            ? FirstChunkAfterChild(text, EntityHandle(registry, child), frame.chunkBegin)
            : text.textChunks.size();
    ScanTextChunkRange(registry, frame.entity, text, frame.chunkBegin, chunkEnd, out, state);
    if (child == entt::null) {
      stack.pop_back();
      continue;
    }
    if (state.done) {
      return;
    }

    frame.chunkBegin = chunkEnd;
    frame.nextChild = NextChildSplittingText(registry, child, /*fromParent=*/false);
    if (const auto childFrame =
            EnterFirstLetterScanFrame(registry, child, /*isRoot=*/false, out, state, cache)) {
      stack.push_back(*childFrame);
    }
  }
}

/// Returns the cached set of light-tree entities that may participate in `::first-letter` for
/// \p textRootEntity. The returned reference aliases an entry stored in \p cache and must not
/// outlive \p cache.
const std::unordered_set<Entity>& GetFirstLetterCandidateEntities(
    Registry& registry, Entity textRootEntity, FirstLetterScanCache& cache UTILS_LIFETIME_BOUND) {
  auto [it, inserted] = cache.candidates.try_emplace(textRootEntity);
  if (!inserted) {
    return it->second;
  }
  if (const auto* computed = registry.try_get<ComputedTextComponent>(textRootEntity)) {
    for (const auto& span : computed->spans) {
      if (span.hasFirstLetterPseudoStyle) {
        it->second.insert(span.sourceEntity);
      }
    }
    return it->second;
  }
  FirstLetterCandidateState state;
  CollectFirstLetterCandidates(registry, textRootEntity, it->second, state, cache);
  return it->second;
}

bool SpanSourceParticipatesInFirstLetter(Registry& registry, Entity textRootEntity,
                                         Entity spanSourceEntity, FirstLetterScanCache& cache) {
  return GetFirstLetterCandidateEntities(registry, textRootEntity, cache)
      .contains(spanSourceEntity);
}

void InstantiateOccurrenceFirstLinePaintTrees(Registry& registry, Entity entity,
                                              Entity spanSourceEntity, Entity textRootEntity,
                                              const PropertyRegistry& properties,
                                              const ComputedTextPseudoStylesComponent& pseudo,
                                              bool lineMayUsePattern,
                                              ParseWarningSink& warningSink) {
  if (spanSourceEntity != textRootEntity || !lineMayUsePattern) {
    InstantiatePaintShadowTree(registry, entity, ShadowBranchType::OffscreenFirstLineFill,
                               std::nullopt, warningSink);
    InstantiatePaintShadowTree(registry, entity, ShadowBranchType::OffscreenFirstLineStroke,
                               std::nullopt, warningSink);
    return;
  }
  const ComputedTextComponent::TextSpan::PseudoPropertyMask emptyMask;
  StyleSystem::OccurrencePseudoMetadata lineMeta;
  const std::optional<PropertyRegistry> occFirstLine = StyleSystem::tryResolveOccurrencePseudoStyle(
      registry, textRootEntity, textRootEntity, entity, properties, /*hasFirstLine=*/true,
      /*hasFirstLetter=*/false, PseudoPaintOnlyMask(), emptyMask, &lineMeta);
  InstantiatePaintShadowTree(
      registry, entity, ShadowBranchType::OffscreenFirstLineFill,
      occFirstLine && lineMeta.overridesFill ? occFirstLine->fill.get() : std::nullopt,
      warningSink);
  InstantiatePaintShadowTree(
      registry, entity, ShadowBranchType::OffscreenFirstLineStroke,
      occFirstLine && lineMeta.overridesStroke ? occFirstLine->stroke.get() : std::nullopt,
      warningSink);
}

void InstantiateOccurrenceFirstLetterPaintTrees(
    Registry& registry, Entity entity, Entity spanSourceEntity, Entity textRootEntity,
    const PropertyRegistry& properties, const ComputedTextPseudoStylesComponent& pseudo,
    bool lineMayUsePattern, FirstLetterScanCache& firstLetterCache, ParseWarningSink& warningSink) {
  const bool letterMayUsePattern =
      pseudo.firstLetterRaw &&
      (lineMayUsePattern || HasPotentialPseudoPatternPaint(*pseudo.firstLetterRaw));
  if (!letterMayUsePattern || !SpanSourceParticipatesInFirstLetter(
                                  registry, textRootEntity, spanSourceEntity, firstLetterCache)) {
    InstantiatePaintShadowTree(registry, entity, ShadowBranchType::OffscreenFirstLetterFill,
                               std::nullopt, warningSink);
    InstantiatePaintShadowTree(registry, entity, ShadowBranchType::OffscreenFirstLetterStroke,
                               std::nullopt, warningSink);
    return;
  }
  const ComputedTextComponent::TextSpan::PseudoPropertyMask& paintMask = PseudoPaintOnlyMask();
  StyleSystem::OccurrencePseudoMetadata letterMeta;
  const std::optional<PropertyRegistry> occFirstLetter =
      StyleSystem::tryResolveOccurrencePseudoStyle(
          registry, textRootEntity, spanSourceEntity, entity, properties,
          /*hasFirstLine=*/pseudo.firstLineRaw != nullptr, /*hasFirstLetter=*/true, paintMask,
          paintMask, &letterMeta);
  InstantiatePaintShadowTree(
      registry, entity, ShadowBranchType::OffscreenFirstLetterFill,
      occFirstLetter && letterMeta.overridesFill ? occFirstLetter->fill.get() : std::nullopt,
      warningSink);
  InstantiatePaintShadowTree(
      registry, entity, ShadowBranchType::OffscreenFirstLetterStroke,
      occFirstLetter && letterMeta.overridesStroke ? occFirstLetter->stroke.get() : std::nullopt,
      warningSink);
}

void InstantiateOccurrencePseudoPaintTrees(Registry& registry, Entity entity,
                                           Entity spanSourceEntity, Entity textRootEntity,
                                           const PropertyRegistry& properties,
                                           FirstLetterScanCache& firstLetterCache,
                                           ParseWarningSink& warningSink) {
  const auto& pseudo = registry.get<ComputedTextPseudoStylesComponent>(textRootEntity);
  const bool lineMayUsePattern =
      pseudo.firstLineRaw && HasPotentialPseudoPatternPaint(*pseudo.firstLineRaw);
  InstantiateOccurrenceFirstLinePaintTrees(registry, entity, spanSourceEntity, textRootEntity,
                                           properties, pseudo, lineMayUsePattern, warningSink);
  InstantiateOccurrenceFirstLetterPaintTrees(registry, entity, spanSourceEntity, textRootEntity,
                                             properties, pseudo, lineMayUsePattern,
                                             firstLetterCache, warningSink);
}

void InstantiateTextPseudoPaintTrees(Registry& registry, Entity entity,
                                     const PropertyRegistry& properties,
                                     FirstLetterScanCache& firstLetterCache,
                                     ParseWarningSink& warningSink) {
  if (const auto* shadow = registry.try_get<ShadowEntityComponent>(entity)) {
    const Entity textRoot = FindAncestorTextWithPseudoStyles(registry, shadow->lightEntity);
    if (textRoot != entt::null) {
      InstantiateOccurrencePseudoPaintTrees(registry, entity, shadow->lightEntity, textRoot,
                                            properties, firstLetterCache, warningSink);
    }
    return;
  }
  const auto* pseudoStyles = registry.try_get<ComputedTextPseudoStylesComponent>(entity);
  InstantiatePaintShadowTree(
      registry, entity, ShadowBranchType::OffscreenFirstLineFill,
      pseudoStyles ? PseudoLayerPaint(pseudoStyles->firstLine, false) : std::nullopt, warningSink);
  InstantiatePaintShadowTree(
      registry, entity, ShadowBranchType::OffscreenFirstLineStroke,
      pseudoStyles ? PseudoLayerPaint(pseudoStyles->firstLine, true) : std::nullopt, warningSink);
  InstantiatePaintShadowTree(
      registry, entity, ShadowBranchType::OffscreenFirstLetterFill,
      pseudoStyles ? PseudoLayerPaint(pseudoStyles->firstLetter, false) : std::nullopt,
      warningSink);
  InstantiatePaintShadowTree(
      registry, entity, ShadowBranchType::OffscreenFirstLetterStroke,
      pseudoStyles ? PseudoLayerPaint(pseudoStyles->firstLetter, true) : std::nullopt, warningSink);
}

bool InstantiateStyledPaintTrees(Registry& registry, ParseWarningSink& warningSink,
                                 const std::function<bool()>& shouldCancel) {
  auto& maskBranchBudget = registry.ctx().contains<MaskShadowBranchResourceBudget>()
                               ? registry.ctx().get<MaskShadowBranchResourceBudget>()
                               : registry.ctx().emplace<MaskShadowBranchResourceBudget>();
  MaskShadowBranchState maskBranchState{maskBranchBudget, {}};
  FirstLetterScanCache firstLetterCache;
  for (auto view = registry.view<ComputedStyleComponent>(); auto entity : view) {
    if (shouldCancel && shouldCancel()) {
      return false;
    }
    auto [styleComponent] = view.get(entity);

    const auto& properties = *styleComponent.properties();

    InstantiatePaintShadowTree(registry, entity, ShadowBranchType::OffscreenFill,
                               StyleSystem::localPaintForInstantiation(styleComponent, false),
                               warningSink);
    InstantiatePaintShadowTree(registry, entity, ShadowBranchType::OffscreenStroke,
                               StyleSystem::localPaintForInstantiation(styleComponent, true),
                               warningSink);
    InstantiateTextPseudoPaintTrees(registry, entity, properties, firstLetterCache, warningSink);
    InstantiateMaskShadowTree(registry, entity, styleComponent, maskBranchState);
    InstantiateMarkerShadowTree(registry, entity, ShadowBranchType::OffscreenMarkerStart,
                                properties.markerStart.get(), warningSink);
    InstantiateMarkerShadowTree(registry, entity, ShadowBranchType::OffscreenMarkerMid,
                                properties.markerMid.get(), warningSink);
    InstantiateMarkerShadowTree(registry, entity, ShadowBranchType::OffscreenMarkerEnd,
                                properties.markerEnd.get(), warningSink);
  }
  return true;
}

void PopulateAndStyleOffscreenBranch(Registry& registry, Entity entity, ShadowBranchType branchType,
                                     Entity targetEntity, const RcString& href,
                                     ParseWarningSink& warningSink) {
  auto& computedShadow = registry.get_or_emplace<ComputedShadowTreeComponent>(entity);
  const std::optional<size_t> maybeInstanceIndex = createShadowTreeSystem().populateInstance(
      EntityHandle(registry, entity), computedShadow, branchType, targetEntity, href, warningSink);
  if (maybeInstanceIndex) {
    const std::span<const Entity> shadowEntities =
        computedShadow.offscreenShadowEntities(maybeInstanceIndex.value());
    StyleSystem().computeStylesFor(registry, shadowEntities, warningSink);
  }
}

void PopulateOffscreenPaintTrees(Registry& registry, ParseWarningSink& warningSink) {
  for (auto view = registry.view<OffscreenShadowTreeComponent>(); auto entity : view) {
    auto [offscreenTree] = view.get(entity);
    for (auto [branchType, ref] : offscreenTree.branches()) {
      if (auto targetEntity = offscreenTree.branchTargetEntity(registry, branchType)) {
        PopulateAndStyleOffscreenBranch(registry, entity, branchType, targetEntity.value(),
                                        ref.href, warningSink);
      } else {
        ParseDiagnostic err;
        err.reason =
            std::string("Warning: Failed to resolve offscreen shadow tree target with href '") +
            ref.href + "'";
        warningSink.add(std::move(err));
      }
    }
    for (const Reference& extraRef : offscreenTree.extraMaskBranches()) {
      // INVARIANT: One refused mask hides the element, so stop there. Many elements can share a
      // long list of masks.
      const auto* trees = registry.try_get<ComputedShadowTreeComponent>(entity);
      if (trees && trees->isRefused(ShadowBranchType::OffscreenMask)) {
        break;
      }
      if (auto targetEntity = extraRef.resolve(registry)) {
        PopulateAndStyleOffscreenBranch(registry, entity, ShadowBranchType::OffscreenMask,
                                        targetEntity->handle.entity(), extraRef.href, warningSink);
      }
    }
  }
}

/// Whether an element has a resolved fill and stroke: a shape, text, a `<use>`, whose content can
/// take its paint through `context-fill` and `context-stroke`, or any element with a filter, which
/// can read `FillPaint` and `StrokePaint`.
bool HasResolvedPaint(ElementType type, const PropertyRegistry& properties) {
  constexpr std::array kPaintedTypes = {
      ElementType::A,    ElementType::Circle,   ElementType::Ellipse,  ElementType::Line,
      ElementType::Path, ElementType::Polygon,  ElementType::Polyline, ElementType::Rect,
      ElementType::Text, ElementType::TextPath, ElementType::TSpan,    ElementType::Use};
  const std::vector<FilterEffect>* filter = properties.filter.getStoredValue();
  return (filter && !filter->empty()) ||
         std::ranges::find(kPaintedTypes, type) != kPaintedTypes.end();
}

/// Gives the content of offscreen trees the patterns that it inherits. The elements that this
/// content copies have trees only for their own style, which lacks what a `<use>` in the content
/// passes on. Markers need no such trees, because instances are drawn with those of the element
/// they copy.
class NestedPaintTreeBuilder {
public:
  NestedPaintTreeBuilder(Registry& registry, ParseWarningSink& warningSink)
      : registry_(registry), warningSink_(warningSink) {}

  /// Adds the instances \p entities of an offscreen tree.
  void add(std::span<const Entity> entities) {
    pending_.insert(pending_.end(), entities.begin(), entities.end());
  }

  /// Builds the trees for the added instances, and for those in the new trees. Returns the
  /// instances of each new tree.
  std::vector<std::vector<Entity>> build() {
    for (std::size_t index = 0; index < pending_.size(); ++index) {
      const Entity instance = pending_[index];
      const auto* style = registry_.try_get<ComputedStyleComponent>(instance);
      if (!style || !style->properties()) {
        continue;
      }
      // INVARIANT: Copy the values out of the style. Each new tree adds computed styles.
      const auto fill = StyleSystem::localPaintForInstantiation(*style, false);
      const auto stroke = StyleSystem::localPaintForInstantiation(*style, true);
      const auto* shadow = registry_.try_get<ShadowEntityComponent>(instance);
      const Entity element = shadow ? shadow->lightEntity : entt::null;
      const auto* type = shadow ? registry_.try_get<ElementTypeComponent>(element) : nullptr;
      const bool hasPaint = type && HasResolvedPaint(type->type(), *style->properties());

      if (hasPaint) {
        buildPattern(instance, element, ShadowBranchType::OffscreenFill, fill);
        buildPattern(instance, element, ShadowBranchType::OffscreenStroke, stroke);
      }
    }
    return std::move(created_);
  }

private:
  /// Gives \p entity, an instance of \p element, its tree of a pattern.
  void buildPattern(Entity entity, Entity element, ShadowBranchType branchType,
                    const std::optional<PaintServer>& paint) {
    if (!paint || !paint->is<PaintServer::ElementReference>()) {
      return;
    }
    const Reference& reference = paint->get<PaintServer::ElementReference>().reference;
    const std::optional<ResolvedReference> pattern = reference.resolve(registry_);
    if (!pattern || !pattern->handle.all_of<PatternComponent>()) {
      return;
    }
    const Entity patternElement = pattern->handle.entity();
    if (const auto* offscreen = registry_.try_get<OffscreenShadowTreeComponent>(element)) {
      const auto target = offscreen->branchTargetEntity(registry_, branchType);
      if (target && target->handle.entity() == patternElement) {
        return;
      }
    }

    // INVARIANT: The instances of one element share the tree of a pattern. The elements and
    // patterns then limit the number of trees, and patterns that refer to each other come to an
    // end.
    const auto [it, isFirst] =
        patternHosts_.try_emplace({element, branchType, patternElement}, entity);
    if (!isFirst) {
      auto& shared = registry_.get_or_emplace<SharedPatternTreesComponent>(entity);
      (branchType == ShadowBranchType::OffscreenStroke ? shared.strokeHost : shared.fillHost) =
          it->second;
      return;
    }
    InstantiatePaintShadowTree(registry_, entity, branchType, paint, warningSink_);
    populate(entity, branchType, reference.href);
  }

  void populate(Entity host, ShadowBranchType branchType, const RcString& href) {
    const auto* offscreen = registry_.try_get<OffscreenShadowTreeComponent>(host);
    const auto target =
        offscreen ? offscreen->branchTargetEntity(registry_, branchType) : std::nullopt;
    if (!target) {
      return;
    }
    auto& computedShadow = registry_.get_or_emplace<ComputedShadowTreeComponent>(host);
    if (computedShadow.findOffscreenShadow(branchType)) {
      return;
    }
    const std::optional<std::size_t> index =
        createShadowTreeSystem().populateInstance(EntityHandle(registry_, host), computedShadow,
                                                  branchType, target->handle, href, warningSink_);
    if (!index) {
      return;
    }
    const std::span<const Entity> content = computedShadow.offscreenShadowEntities(*index);
    StyleSystem().computeStylesFor(registry_, content, warningSink_);
    created_.emplace_back(content.begin(), content.end());
    add(content);
  }

  Registry& registry_;
  ParseWarningSink& warningSink_;
  std::vector<Entity> pending_;               ///< Instances added so far, in the order of the work.
  std::vector<std::vector<Entity>> created_;  ///< Instances of each tree built so far.
  /// The instance that has the tree, by the element it copies, the paint and the pattern.
  std::map<std::tuple<Entity, ShadowBranchType, Entity>, Entity> patternHosts_;
};

void InstantiateNestedPaintTrees(Registry& registry, ParseWarningSink& warningSink) {
  NestedPaintTreeBuilder builder(registry, warningSink);
  for (const auto& [host, shadow] : registry.view<const ComputedShadowTreeComponent>().each()) {
    for (const auto& branch : shadow.branches) {
      builder.add(branch.shadowEntities);
    }
  }
  std::ignore = builder.build();
}

#ifdef DONNER_TEXT_ENABLED
/**
 * Warn once per document when it contains text and the packaged fallback font is unavailable,
 * since text that matches no other font then has no face to draw with.
 *
 * @param registry Document registry.
 * @param fontManager The document's font manager.
 * @param warningSink Receives the warning.
 */
void ReportMissingFallbackFontOnce(Registry& registry, FontManager& fontManager,
                                   ParseWarningSink& warningSink) {
  if (!warningSink.isEnabled() || registry.ctx().contains<MissingFallbackFontReported>() ||
      registry.view<TextRootComponent>().empty() || fontManager.fallbackFont()) {
    return;
  }

  registry.ctx().emplace<MissingFallbackFontReported>();
  warningSink.add(ParseDiagnostic::Warning(
      "Packaged fallback font (Public Sans) is unavailable; text that matches no @font-face, "
      "provider or system font is not rendered",
      FileOffset::Offset(0)));
}
#endif

}  // namespace

void ForgetMissingFallbackFontReport(Registry& registry) {
  registry.ctx().erase<MissingFallbackFontReported>();
}

void ForgetTransformReferenceBoxLimitReport(Registry& registry) {
  if (auto* boxes = registry.ctx().find<TransformReferenceBoxes>()) {
    boxes->limitReported = false;
  }
}

namespace {

bool ComputeFrameStyles(Registry& registry, ParseWarningSink& warningSink,
                        StylePassScheduler scheduler, RenderTreeState::StylePassRefused refused) {
  StyleSystem styleSystem;
  using Restyle = StyleSystem::FullRestyle;
  styleSystem.computeAllStyles(registry, warningSink, Restyle::ComputeMissing, scheduler);
  if (refused && refused(registry)) {
    return false;
  }

  // INVARIANT: Advance the animations before computing clone styles, layout and geometry, which use
  // the animated values.
  ApplyAnimationPresentation(registry, AnimationPass::BeforeResources);
  PaintSystem().createShadowTrees(registry, warningSink);
  InstantiateMainShadowTrees(registry, warningSink);
  styleSystem.computeAllStyles(registry, warningSink, Restyle::ComputeMissing, scheduler);
  return !refused || !refused(registry);
}

void AdvanceNewlyLoadedAnimatedImages(Registry& registry) {
  const double currentTime = registry.ctx().get<components::SVGDocumentContext>().documentTime;
  if (currentTime != 0.0) {
    components::AdvanceAnimatedImagesForDraw(registry, currentTime,
                                             components::kDefaultMaxGifDecodeBytesPerDraw,
                                             /*markContentFrameDirty=*/false);
  }
}

}  // namespace

#ifdef DONNER_TEXT_ENABLED
namespace {

void RecomputeStylesIfFontMetricFontSizesPresent(Registry& registry, ParseWarningSink& warningSink,
                                                 StylePassScheduler scheduler,
                                                 bool installedNewProvider) {
  auto* fallback = registry.ctx().find<AnimationFallbackFontMetricsState>();
  if (StyleSystem::invalidateFontMetricStyles(registry)) {
    if (fallback) {
      fallback->used = false;
    }
    // INVARIANT: Keep the shadow trees of the first pass, because font metrics do not change what a
    // reference refers to. The animations must start from the values without them, as in the first
    // pass.
    RestoreAnimationPresentation(registry);
    registry.ctx().get<AnimationStyleContext>().enabled = false;
    StyleSystem().computeAllStyles(registry, warningSink, StyleSystem::FullRestyle::ComputeMissing,
                                   scheduler);
    ApplyAnimationPresentation(registry, AnimationPass::AfterResources);
  } else if (installedNewProvider && fallback && fallback->used) {
    fallback->used = false;
    if (auto* animationStyle = registry.ctx().find<AnimationStyleContext>();
        animationStyle && animationStyle->enabled) {
      animationStyle->enabled = false;
      StyleSystem::discardComputedStyles(registry);
      StyleSystem().computeAllStyles(registry, warningSink,
                                     StyleSystem::FullRestyle::ComputeMissing, scheduler);
    }
    RestoreAnimationPresentation(registry);
    ApplyAnimationPresentation(registry, AnimationPass::AfterResources);
  }
}

}  // namespace
#endif

RenderingContext::ComputedComponentsResult RenderingContext::computeFrameStylesForRebuild(
    RenderTreeState& renderState, ParseWarningSink& warningSink, StylePassScheduler scheduler,
    const std::function<bool()>& shouldCancel) {
  // INVARIANT: Load the stylesheet imports before any style is computed. They change which rules
  // match anywhere in the document, so discard every cached style, also those that queries computed
  // before the first render.
  const bool importsReloaded =
      registry_.ctx().get<components::ResourceManagerContext>().loadStylesheetImports(warningSink);
  if (IsPreparationCancelled(shouldCancel)) {
    return ComputedComponentsResult::Cancelled;
  }
  if (importsReloaded) {
    renderState.requestFullStyleRecompute();
  }
  // INVARIANT: Discard the computed styles only here, or the document tree is computed twice. Both
  // style passes below compute only entities without a computed style: the first the document tree,
  // the second the shadow-tree clones instantiated after it.
  if (renderState.hasBeenBuilt && renderState.needsFullStyleRecompute) {
    StyleSystem::discardComputedStylesForFullRestyle(registry_);
  } else if (importsReloaded) {
    StyleSystem::discardComputedStyles(registry_);
  }
  if (renderState.computeEditedFrameStyles && !renderState.needsFullStyleRecompute) {
    if (!renderState.computeEditedFrameStyles(registry_, warningSink, scheduler,
                                              ComputeFrameStyles)) {
      return ComputedComponentsResult::NeedsFullStyleRecompute;
    }
  } else {
    std::ignore = ComputeFrameStyles(registry_, warningSink, scheduler, nullptr);
  }
  return IsPreparationCancelled(shouldCancel) ? ComputedComponentsResult::Cancelled
                                              : ComputedComponentsResult::Completed;
}

bool RenderingContext::prepareFontAndTextContext(ParseWarningSink& warningSink,
                                                 StylePassScheduler scheduler,
                                                 const std::function<bool()>& shouldCancel) {
  // INVARIANT: Synchronize the `@font-face` rules before loading font resources, or removed and
  // edited stylesheets would still apply.
  StyleSystem::synchronizeDocumentFontFaces(registry_);
  registry_.ctx().get<components::ResourceManagerContext>().loadResources(
      warningSink, TextEngine::fontSourceCheck(registry_));
  if (IsPreparationCancelled(shouldCancel)) {
    return false;
  }
  AdvanceNewlyLoadedAnimatedImages(registry_);

#ifdef DONNER_TEXT_ENABLED
  // INVARIANT: Set up the fonts after loadResources(), which loads the `@font-face` data.
  {
    auto& resourceManager = registry_.ctx().get<components::ResourceManagerContext>();
    auto& fontManager = registry_.ctx().emplace<FontManager>(registry_);
    bool fontFacesChanged = false;
    if (const auto& order = resourceManager.layeredFontFaceOrder()) {
      fontFacesChanged =
          fontManager.synchronizeLayeredResourceFaces(resourceManager.fontFaces(), *order);
    } else {
      for (const auto& face : resourceManager.fontFaces()) {
        fontManager.addFontFace(face);
      }
    }
    if (fontFacesChanged) {
      const auto roots = registry_.view<const components::ComputedTextComponent>();
      const std::vector<Entity> invalidated(roots.begin(), roots.end());
      for (const Entity root : invalidated) {
        const Entity owner = components::InvalidateTextLayout(EntityHandle(registry_, root));
        if (owner != entt::null) {
          registry_.remove<components::ComputedTextComponent>(owner);
        }
      }
    }
    auto& textEngine = registry_.ctx().emplace<TextEngine>(fontManager, registry_);
    const bool installedNewProvider = !registry_.ctx().contains<FontMetricsProvider>();
    TextEngine::installFontMetricsProvider(registry_, textEngine);
    ReportMissingFallbackFontOnce(registry_, fontManager, warningSink);
    RecomputeStylesIfFontMetricFontSizesPresent(registry_, warningSink, scheduler,
                                                installedNewProvider);
  }
  if (IsPreparationCancelled(shouldCancel)) {
    return false;
  }
#else
  (void)scheduler;
#endif
  return true;
}

namespace {

/// Drops the cached text layouts. They depend on the viewport of the text, on the size of the
/// document and canvas, and on the viewport of a path that the text follows.
void DropCachedTextLayouts(Registry& registry) {
  for (const Entity textRoot : registry.view<ComputedTextGeometryComponent>()) {
    std::ignore = InvalidateTextLayout(EntityHandle(registry, textRoot));
  }
}

}  // namespace

bool RenderingContext::instantiateComputedSubsystems(ParseWarningSink& warningSink,
                                                     const std::function<bool()>& shouldCancel) {
  if (!InstantiateStyledPaintTrees(registry_, warningSink, shouldCancel) ||
      IsPreparationCancelled(shouldCancel)) {
    return false;
  }

  using PhaseFn = void (*)(Registry&, ParseWarningSink&);
  constexpr std::array<PhaseFn, 8> kPhases = {
      &PopulateOffscreenPaintTrees,
      &InstantiateNestedPaintTrees,
      [](Registry& reg, ParseWarningSink& sink) {
        ShapeSystem::ensureTransformReferenceBoxProvider(reg);
        LayoutSystem().instantiateAllComputedComponents(reg, sink);
        DropCachedTextLayouts(reg);
      },
      // INVARIANT: Compute shapes before text. A `<textPath>` that references a basic shape needs
      // the equivalent path of that shape.
      [](Registry& reg, ParseWarningSink& sink) {
        ShapeSystem().instantiateAllComputedPaths(reg, sink);
      },
      [](Registry& reg, ParseWarningSink& sink) {
        TextSystem().instantiateAllComputedComponents(reg, sink);
      },
      [](Registry& reg, ParseWarningSink& sink) {
        LayoutSystem().recomputeBoxDependentTransforms(reg, sink);
      },
      [](Registry& reg, ParseWarningSink& sink) {
        PaintSystem().instantiateAllComputedComponents(reg, sink);
      },
      [](Registry& reg, ParseWarningSink& sink) { InstantiateComputedFilters(reg, sink); },
  };

  for (const PhaseFn phase : kPhases) {
    phase(registry_, warningSink);
    if (IsPreparationCancelled(shouldCancel)) {
      return false;
    }
  }
  return true;
}

RenderingContext::ComputedComponentsResult RenderingContext::createComputedComponents(
    RenderTreeState& renderState, ParseWarningSink& warningSink, StylePassScheduler scheduler,
    const std::function<bool()>& shouldCancel) {
  if (IsPreparationCancelled(shouldCancel)) {
    return ComputedComponentsResult::Cancelled;
  }

  OwnerMeasuredViewportScope measuredViewportScope(registry_);

  RestoreAnimationPresentation(registry_);

  if (!registry_.ctx().contains<AnimationStyleContext>()) {
    registry_.ctx().emplace<AnimationStyleContext>();
  }
  registry_.ctx().get<AnimationStyleContext>().enabled = false;

  const ComputedComponentsResult styleResult =
      computeFrameStylesForRebuild(renderState, warningSink, scheduler, shouldCancel);
  if (styleResult != ComputedComponentsResult::Completed) {
    return styleResult;
  }

  if (!prepareFontAndTextContext(warningSink, scheduler, shouldCancel) ||
      !instantiateComputedSubsystems(warningSink, shouldCancel)) {
    return ComputedComponentsResult::Cancelled;
  }

  return ComputedComponentsResult::Completed;
}

namespace {

/// The rendered range of an feImage fragment branch: its root and the branch entity drawn last.
/// Empty when none of the branch's entities has a rendering instance.
std::optional<RenderingContext::FeImageSubtreeResult> FeImageBranchRange(
    const Registry& registry, const ComputedShadowTreeComponent::BranchStorage& branch,
    Entity root) {
  Entity lastEntity = entt::null;
  int lastDrawOrder = 0;
  for (const Entity entity : branch.shadowEntities) {
    const auto* instance = registry.try_get<RenderingInstanceComponent>(entity);
    if (instance != nullptr && (lastEntity == entt::null || instance->drawOrder > lastDrawOrder)) {
      lastEntity = entity;
      lastDrawOrder = instance->drawOrder;
    }
  }
  if (lastEntity == entt::null) {
    return std::nullopt;
  }
  return RenderingContext::FeImageSubtreeResult{root, lastEntity};
}

/// Entities that the shadow trees of this document have now.
std::size_t GeneratedShadowEntities(const Registry& registry) {
  const auto* budget = registry.ctx().find<ShadowTreeResourceBudget>();
  return budget ? budget->generatedEntities() : 0;
}

/// Copies \p target for an `<feImage>` of \p host, if \p reserveRebuild allows it after a copy of
/// \p destroyedEntities was destroyed. Returns the index of the branch.
std::optional<std::size_t> PopulateFeImageBranch(
    EntityHandle host, ComputedShadowTreeComponent& shadow, Entity target,
    std::size_t destroyedEntities, const std::function<bool(std::size_t)>& reserveRebuild,
    ParseWarningSink& warningSink) {
  // INVARIANT: Count before anything is built. A copy without visible content costs the same, and
  // its caller gets no result.
  if (reserveRebuild && !reserveRebuild(destroyedEntities)) {
    return std::nullopt;
  }
  return createShadowTreeSystem().populateInstance(host, shadow, ShadowBranchType::OffscreenFeImage,
                                                   target, RcString(), warningSink);
}

}  // namespace

std::optional<RenderingContext::FeImageSubtreeResult> RenderingContext::createFeImageShadowTree(
    Entity hostEntity, Entity targetEntity, bool verbose,
    const std::function<bool(std::size_t)>& reserveRebuild) {
  ParseWarningSink disabledSink = ParseWarningSink::Disabled();
  const std::size_t entitiesBefore = GeneratedShadowEntities(registry_);
  auto& computedShadow = registry_.get_or_emplace<ComputedShadowTreeComponent>(hostEntity);

  // INVARIANT: Keep at most one branch per target. The render tree and these branches stay while
  // nothing is dirty, so building another every frame would leave the entities and instances of the
  // old one behind.
  for (size_t index = 0; index < computedShadow.offscreenShadowCount(); ++index) {
    auto& branch = computedShadow.branches[index];
    if (branch.branchType != ShadowBranchType::OffscreenFeImage ||
        branch.lightTarget != targetEntity) {
      continue;
    }
    const Entity root = computedShadow.offscreenShadowRoot(index);
    if (root == entt::null || registry_.all_of<FeImageFragmentWithoutContentTag>(root)) {
      return std::nullopt;
    }
    if (std::optional<FeImageSubtreeResult> retained =
            FeImageBranchRange(registry_, branch, root)) {
      return retained;
    }
    // INVARIANT: Build the branch again if its instances were cleared while the shadow tree stayed.
    // Its styles may have changed, so it cannot be used as it is.
    ComputedShadowTreeComponent stale;
    stale.branches.push_back(std::move(branch));
    computedShadow.branches.erase(computedShadow.branches.begin() +
                                  static_cast<std::ptrdiff_t>(index));
    createShadowTreeSystem().teardown(registry_, stale);
    break;
  }

  const std::optional<size_t> maybeIndex = PopulateFeImageBranch(
      EntityHandle(registry_, hostEntity), computedShadow, targetEntity,
      entitiesBefore - GeneratedShadowEntities(registry_), reserveRebuild, disabledSink);

  if (!maybeIndex) {
    return std::nullopt;
  }

  const std::span<const Entity> fragmentEntities =
      computedShadow.offscreenShadowEntities(maybeIndex.value());
  StyleSystem().computeStylesFor(registry_, fragmentEntities, disabledSink);
  // INVARIANT: Share pattern trees only inside the fragment. Each fragment is destroyed alone.
  NestedPaintTreeBuilder nestedTrees(registry_, disabledSink);
  nestedTrees.add(fragmentEntities);
  std::vector<std::vector<Entity>> trees = nestedTrees.build();
  trees.emplace_back(fragmentEntities.begin(), fragmentEntities.end());
  for (const std::vector<Entity>& tree : trees) {
    LayoutSystem().sizeNestedUseInstances(registry_, tree, disabledSink);
    ShapeSystem().instantiateShadowComputedPaths(registry_, tree, disabledSink);
  }

  const Entity shadowRoot = computedShadow.offscreenShadowRoot(maybeIndex.value());
  if (shadowRoot == entt::null) {
    return std::nullopt;
  }

  Entity lastEntity = entt::null;
  {
    // INVARIANT: Share one pass across the fragment and any pattern subtrees traversed inside it,
    // so each transform reference box is measured once and shares the visit limit.
    const ScopedTransformReferenceBoxPass referenceBoxPass(registry_);
    LayoutSystem().cacheAbsoluteTransforms(registry_, trees.back());
    RenderingContextImpl impl(registry_, verbose, disabledSink);
    impl.beginFeImageFragment();
    impl.traverseTree(shadowRoot, &lastEntity);
  }

  registry_.sort<RenderingInstanceComponent>(
      [](const RenderingInstanceComponent& lhs, const RenderingInstanceComponent& rhs) {
        return lhs.drawOrder < rhs.drawOrder;
      });

  if (lastEntity == entt::null) {
    registry_.emplace_or_replace<FeImageFragmentWithoutContentTag>(shadowRoot);
    return std::nullopt;
  }

  return FeImageSubtreeResult{shadowRoot, lastEntity};
}

namespace {

/// Builds the ancestor spine from `rootEntity` down to `isolatedTarget` when isolated-target
/// rendering is active. Sets `outUnreachable` to true if `isolatedTarget` is not a descendant of
/// `rootEntity`.
std::vector<Entity> BuildIsolatedTargetSpine(const Registry& registry, Entity rootEntity,
                                             Entity instanceRoot, Entity isolatedTarget,
                                             bool& outUnreachable) {
  outUnreachable = false;
  std::vector<Entity> isolatedSpine;
  if (isolatedTarget == entt::null || instanceRoot != entt::null || isolatedTarget == rootEntity) {
    return isolatedSpine;
  }

  constexpr std::size_t kMaximumIsolatedSpineDepth = 1024;
  for (Entity current = isolatedTarget; current != entt::null && registry.valid(current) &&
                                        isolatedSpine.size() < kMaximumIsolatedSpineDepth;) {
    isolatedSpine.push_back(current);
    if (current == rootEntity) {
      std::ranges::reverse(isolatedSpine);
      return isolatedSpine;
    }
    const auto* tree = registry.try_get<donner::components::TreeComponent>(current);
    current = tree != nullptr ? tree->parent() : Entity(entt::null);
  }

  isolatedSpine.clear();
  outUnreachable = true;
  return isolatedSpine;
}

/// Acquire the gradients of other documents that \p properties paint with.
void AcquireImportedPaint(Registry& registry, const PropertyRegistry& properties,
                          ParseWarningSink& warningSink) {
  for (const auto* property : {&properties.fill, &properties.stroke}) {
    const PaintServer* paint = property->getStoredValue();
    const auto* ref = paint ? std::get_if<PaintServer::ElementReference>(&paint->value) : nullptr;
    if (ref && !std::string_view(ref->reference.href).starts_with("#")) {
      std::ignore = ImportedGradients::Acquire(registry, ref->reference, warningSink);
    }
  }
}

/// Acquires the gradients of other documents for all that an `<feImage>` draws: its element, and
/// what that refers to with `<use>`, or as a mask, pattern or marker. A clip path has no paint. The
/// instances are created while the document is drawn, when nothing can be loaded. Starts from the
/// filters of the rendering instances, because a filter that nothing uses draws nothing, and its
/// gradients would count toward the limits of the document.
class FeImagePaintFinder {
public:
  FeImagePaintFinder(Registry& registry, ParseWarningSink& warningSink)
      : registry_(registry),
        warningSink_(warningSink),
        conditions_{
            .userLanguages = registry.ctx().get<SVGDocumentContext>().userLanguages,
            .supportedExtensions = registry.ctx().get<SVGDocumentContext>().supportedExtensions} {}

  void run() {
    for (const auto& [entity, instance] :
         registry_.view<const RenderingInstanceComponent>().each()) {
      if (!instance.resolvedFilter) {
        continue;
      }
      if (const auto* filter = std::get_if<ResolvedReference>(&*instance.resolvedFilter)) {
        addImages(filter->handle.entity());
      } else {
        addFilters(std::get<std::vector<FilterEffect>>(*instance.resolvedFilter));
      }
    }
    while (!pending_.empty()) {
      const Content content = pending_.back();
      pending_.pop_back();
      // INVARIANT: Visit each element at most twice: once in its own place, and once as a copy.
      // Elements can be used many times, and in a circle. One that is not drawn in its own place
      // can still be drawn through a reference.
      const auto known = visited_.find(content.entity);
      if ((known == visited_.end() || (content.isCopy && !known->second)) && isDrawn(content)) {
        visited_.insert_or_assign(content.entity, content.isCopy);
        visit(content);
      }
    }
  }

private:
  /// What leads to an element.
  enum class Origin { Parent, FeImage, Use, Resource };

  struct Content {
    Entity entity;
    Origin origin;
    bool inText = false;  //!< Whether it is in a `<text>`.
    /// Whether it is drawn as a copy, in a `<use>` or for a pattern that has it as a template. Then
    /// it can have another style: it inherits from other elements, and other rules match.
    bool isCopy = false;
  };

  ElementType typeOf(Entity entity) const {
    const auto* type = registry_.try_get<ElementTypeComponent>(entity);
    return type != nullptr ? type->type() : ElementType::Unknown;
  }

  /// Whether the traversal of an instance tree enters the instance of \p content.
  bool isDrawn(const Content& content) const {
    const auto* style = registry_.try_get<ComputedStyleComponent>(content.entity);
    if (style == nullptr) {
      return false;
    }
    const ElementType type = typeOf(content.entity);
    const bool isMask = type == ElementType::Mask;
    // SPEC: SVG 2 section 5.6.1 and the definitions of these elements: conditional processing and
    // `display` have no effect on a mask, pattern or marker that an element refers to.
    if (content.origin == Origin::Resource &&
        (isMask || type == ElementType::Pattern || type == ElementType::Marker)) {
      return true;
    }
    if (!CanBeRendered(EntityHandle(registry_, content.entity), conditions_) ||
        (content.origin == Origin::Parent && needsReference(content.entity))) {
      return false;
    }
    return content.isCopy || ignoresDisplay(type, content.origin) ||
           style->properties()->display.get() != Display::None;
  }

  /// Whether an instance of \p content can need the paint of the element. A hidden shape does not
  /// paint, but its filter can use the paint. Any other element can pass it on to visible content.
  bool needsPaint(const Content& content, const PropertyRegistry& properties) const {
    return content.isCopy || properties.filter.getStoredValue() != nullptr ||
           !registry_.any_of<ComputedPathComponent, RefusedComputedPathComponent>(content.entity) ||
           properties.visibility.get().value() == Visibility::Visible;
  }

  /// Whether the content of \p entity is drawn only where another element refers to it.
  bool needsReference(Entity entity) const {
    const auto* behavior = registry_.try_get<RenderingBehaviorComponent>(entity);
    return behavior != nullptr && behavior->behavior == RenderingBehavior::ShadowOnlyChildren;
  }

  /// Whether the instance of an element of \p type is drawn even if the element has
  /// `display: none`. The style sheet of the user agent sets that for each `<symbol>`, and the
  /// style of an instance below a `<use>` replaces it.
  static bool ignoresDisplay(ElementType type, Origin origin) {
    return (type == ElementType::Symbol && origin == Origin::Use) ||
           (type == ElementType::Mask && origin != Origin::Parent);
  }

  void addFilters(const std::vector<FilterEffect>& effects) {
    for (const FilterEffect& effect : effects) {
      if (!effect.is<FilterEffect::ElementReference>()) {
        continue;
      }
      const Reference& reference = effect.get<FilterEffect::ElementReference>().reference;
      if (const auto filter = reference.resolve(registry_)) {
        addImages(filter->handle.entity());
      }
    }
  }

  /// Add the elements that the `<feImage>` primitives of \p filter draw.
  void addImages(Entity filter) {
    const auto* computed = registry_.try_get<ComputedFilterComponent>(filter);
    if (computed == nullptr || !visitedFilters_.insert(filter).second) {
      return;
    }
    for (const FilterNode& node : computed->filterGraph.nodes) {
      const auto* image = std::get_if<filter_primitive::Image>(&node.primitive);
      if (image == nullptr || !image->isFragmentReference) {
        continue;
      }
      addTarget(Reference(image->href), Origin::FeImage);
    }
  }

  void visit(const Content& content) {
    const Entity entity = content.entity;
    const PropertyRegistry& properties =
        *registry_.get<ComputedStyleComponent>(entity).properties();
    const bool usesPaint = needsPaint(content, properties);
    if (usesPaint) {
      AcquireImportedPaint(registry_, properties, warningSink_);
    }
    // INVARIANT: The filter of a `<mask>` is never drawn, see `resolveElementFilter`.
    if (const std::vector<FilterEffect>* effects = properties.filter.getStoredValue();
        effects != nullptr && typeOf(entity) != ElementType::Mask) {
      addFilters(*effects);
    }
    if (const auto* pseudo = registry_.try_get<ComputedTextPseudoStylesComponent>(entity)) {
      for (const auto* style : {pseudo->firstLine.get(), pseudo->firstLetter.get()}) {
        if (style != nullptr) {
          AcquireImportedPaint(registry_, *style, warningSink_);
        }
      }
    }
    addResources(entity, usesPaint);

    // INVARIANT: A `<use>`, or a pattern without content, shows its target and not its children.
    if (const auto* tree = registry_.try_get<ShadowTreeComponent>(entity)) {
      if (const auto target = tree->mainTargetEntity(registry_)) {
        pending_.push_back(
            {.entity = target->handle.entity(),
             .origin = typeOf(entity) == ElementType::Use ? Origin::Use : Origin::Resource,
             .isCopy = true});
      }
      return;
    }
    addChildren(content);
  }

  void addTarget(const Reference& reference, Origin origin) {
    if (const auto target = reference.resolve(registry_)) {
      pending_.push_back({target->handle.entity(), origin});
    }
  }

  /// Add the masks and markers of \p entity, and with \p usesPaint its patterns.
  void addResources(Entity entity, bool usesPaint) {
    const auto* offscreen = registry_.try_get<OffscreenShadowTreeComponent>(entity);
    if (offscreen == nullptr) {
      return;
    }
    for (const auto& [type, reference] : offscreen->branches()) {
      if (usesPaint ||
          (type != ShadowBranchType::OffscreenFill && type != ShadowBranchType::OffscreenStroke)) {
        addTarget(reference, Origin::Resource);
      }
    }
    // INVARIANT: Read each list once. Many elements can share a long list of masks.
    const std::span<const Reference> masks = offscreen->extraMaskBranches();
    if (!masks.empty() && visitedMaskLists_.insert(masks.data()).second) {
      for (const Reference& mask : masks) {
        addTarget(mask, Origin::Resource);
      }
    }
  }

  /// Add the children of \p content that can be drawn.
  void addChildren(const Content& content) {
    const Entity entity = content.entity;
    const bool inText = content.inText || typeOf(entity) == ElementType::Text;
    // INVARIANT: Select the child of a `<switch>` once, and not again for each child. The selection
    // looks at all of them.
    if (!inText && typeOf(entity) == ElementType::Switch) {
      if (const Entity child = SelectSwitchChild(registry_, entity, conditions_);
          child != entt::null) {
        pending_.push_back({child, Origin::Parent, false, content.isCopy});
      }
      return;
    }
    for (Entity child = registry_.get<donner::components::TreeComponent>(entity).lastChild();
         child != entt::null;
         child = registry_.get<donner::components::TreeComponent>(child).previousSibling()) {
      if (RendersChild(registry_, entity, inText, child, conditions_)) {
        pending_.push_back({child, Origin::Parent, inText, content.isCopy});
      }
    }
  }

  Registry& registry_;
  ParseWarningSink& warningSink_;
  ConditionalProcessingContext conditions_;
  std::vector<Content> pending_;
  /// The elements that were visited, and whether as a copy.
  std::unordered_map<Entity, bool> visited_;
  std::unordered_set<Entity> visitedFilters_;
  std::unordered_set<const Reference*> visitedMaskLists_;
};

/// The elements whose transform depends on the bounds of their content. With an \p instanceRoot,
/// only those in that external instance: the absolute transforms of the elements around it are
/// different when another instance is drawn from the same document.
std::vector<Entity> DrawnBoxDependentEntities(Registry& registry, Entity instanceRoot) {
  const auto boxDependent = registry.view<BoxDependentTransformTag>();
  if (boxDependent.empty() || instanceRoot == entt::null) {
    return {boxDependent.begin(), boxDependent.end()};
  }
  std::vector<Entity> drawn;
  donner::components::ForAllChildrenRecursive(EntityHandle(registry, instanceRoot),
                                              [&](EntityHandle element) {
                                                if (element.all_of<BoxDependentTransformTag>()) {
                                                  drawn.push_back(element.entity());
                                                }
                                              });
  return drawn;
}

}  // namespace

bool RenderingContext::instantiateRenderTreeWithPrecomputedTree(
    bool verbose, ParseWarningSink& warningSink, const std::function<bool()>& shouldCancel) {
  // INVARIANT: Clear only the old instances here, without requesting a full restyle. Computed
  // paths are already up to date, and `ShapeSystem::createComputedPathIfShape()` recomputes them
  // while `needsFullStyleRecompute` is set.
  ClearRenderInstances(registry_);
  ImportedGradients::BeginPass(registry_);
  // INVARIANT: The budget counts the layers of one instance tree. Retained updates rebuild that
  // tree without new computed components, and a sum over updates would come to hide every mask.
  if (auto* maskLayerBudget = registry_.ctx().find<ResolvedMaskLayerResourceBudget>()) {
    maskLayerBudget->reset();
  }

  // INVARIANT: An external use draws only its instance, whether or not this document itself is
  // rendered.
  const Entity instanceRoot = ExternalUseInstanceRoot(registry_);
  const Entity rootEntity = instanceRoot != entt::null
                                ? instanceRoot
                                : registry_.ctx().get<SVGDocumentContext>().rootEntity;

  ContextPaintServers initialContext;
  if (initialContextFill_.has_value()) {
    initialContext.contextFill = *initialContextFill_;
  }
  if (initialContextStroke_.has_value()) {
    initialContext.contextStroke = *initialContextStroke_;
  }

  bool isolatedTargetUnreachable = false;
  const std::vector<Entity> isolatedSpine = BuildIsolatedTargetSpine(
      registry_, rootEntity, instanceRoot, isolatedTarget_, isolatedTargetUnreachable);
  if (isolatedTargetUnreachable) {
    return true;
  }

  RenderingContextImpl impl(registry_, verbose, warningSink, initialContext,
                            /*ignoreNonrenderable=*/false, shouldCancel ? &shouldCancel : nullptr,
                            isolatedSpine);
  {
    // INVARIANT: Compute these transforms together and keep the pass open during traversal so
    // offscreen pattern and mask subtrees (including in an external `<use>`) reuse measured boxes
    // and share the visit limit.
    const ScopedTransformReferenceBoxPass referenceBoxPass(registry_);
    LayoutSystem().cacheAbsoluteTransforms(registry_,
                                           DrawnBoxDependentEntities(registry_, instanceRoot));
    impl.traverseTree(rootEntity);
  }
  if (impl.wasCancelled()) {
    invalidateRenderTree();
    StyleSystem::discardComputedStylesForFullRestyle(registry_);
    return false;
  }
  FeImagePaintFinder(registry_, warningSink).run();
  ImportedGradients::EndPass(registry_);

  registry_.sort<RenderingInstanceComponent>(
      [](const RenderingInstanceComponent& lhs, const RenderingInstanceComponent& rhs) {
        return lhs.drawOrder < rhs.drawOrder;
      });
  return true;
}

}  // namespace donner::svg::components
