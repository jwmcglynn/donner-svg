#include "donner/editor/SelectTool.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

#include "donner/base/RcString.h"
#include "donner/base/xml/XMLQualifiedName.h"
#include "donner/css/CSS.h"
#include "donner/css/Declaration.h"
#include "donner/editor/EditorApp.h"
#include "donner/editor/EditorCommand.h"
#include "donner/editor/LockState.h"
#include "donner/editor/SelectionAabb.h"
#include "donner/editor/SelectionTransformHandles.h"
#include "donner/editor/TransformSyntaxPreserving.h"
#include "donner/editor/UndoTimeline.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGGeometryElement.h"
#include "donner/svg/SVGGraphicsElement.h"
#include "donner/svg/SVGUseElement.h"
#include "donner/svg/internal/TransientTransform.h"
#include "donner/svg/source/SourceView.h"

namespace donner::editor {

namespace {

constexpr double kDragThresholdDocUnits = 1.0;
constexpr double kDragThresholdSq = kDragThresholdDocUnits * kDragThresholdDocUnits;
constexpr double kMinScaleDenominator = 1e-9;
constexpr double kRedragHitSlopScreenPx = 2.0;

bool IsFinite(double value) {
  return std::isfinite(value);
}

bool IsFinite(const Transform2d& candidateDocumentFromDocument) {
  for (double value : candidateDocumentFromDocument.data) {
    if (!IsFinite(value)) {
      return false;
    }
  }
  return true;
}

Vector2d CenterOf(const Box2d& box) {
  return (box.topLeft + box.bottomRight) * 0.5;
}

/// The entity \p element names, read under document access. Called when a gesture starts, so the
/// drag preview can name its elements without resolving them against the registry later.
Entity EntityOf(const svg::SVGElement& element) {
  return element.withReadAccess(
      [](svg::DocumentReadAccess&, EntityHandle handle) { return handle.entity(); });
}

Transform2d DocumentFromParentTransform(const svg::SVGElement& element) {
  const std::optional<svg::SVGElement> parent = element.parentElement();
  if (!parent.has_value()) {
    return Transform2d();
  }

  return parent->isa<svg::SVGGraphicsElement>()
             ? parent->cast<svg::SVGGraphicsElement>().elementFromWorld()
             : Transform2d();
}

std::optional<Transform2d> ResizeTransform(const Box2d& startBounds,
                                           SelectionTransformCorner corner,
                                           const Vector2d& documentPoint, bool preserveAspectRatio,
                                           bool resizeFromCenter) {
  const Vector2d center = CenterOf(startBounds);
  const Vector2d startCorner = SelectionTransformCornerPoint(startBounds, corner);
  const Vector2d anchor =
      resizeFromCenter
          ? center
          : SelectionTransformCornerPoint(startBounds, OppositeSelectionTransformCorner(corner));
  const Vector2d startVector = startCorner - anchor;
  const Vector2d currentVector = documentPoint - anchor;
  // INVARIANT: A side without extent, as in a horizontal line, has no scale of its own.
  const bool hasWidth = std::abs(startVector.x) >= kMinScaleDenominator;
  const bool hasHeight = std::abs(startVector.y) >= kMinScaleDenominator;
  if (!hasWidth && !hasHeight) {
    return std::nullopt;
  }

  double scaleX = hasWidth ? currentVector.x / startVector.x : 1.0;
  double scaleY = hasHeight ? currentVector.y / startVector.y : 1.0;
  if (preserveAspectRatio) {
    const bool useScaleX = hasWidth && (!hasHeight || std::abs(scaleX) >= std::abs(scaleY));
    const double uniformScale = useScaleX ? scaleX : scaleY;
    scaleX = uniformScale;
    scaleY = uniformScale;
  }

  const Transform2d resizedDocumentFromStartDocument =
      TransformDocumentAroundPoint(anchor, Transform2d::Scale(scaleX, scaleY));
  if (!IsFinite(resizedDocumentFromStartDocument)) {
    return std::nullopt;
  }
  return resizedDocumentFromStartDocument;
}

std::optional<Transform2d> RotateTransform(const Vector2d& center, double startAngleRadians,
                                           const Vector2d& documentPoint) {
  const double angleDelta = AngleFromCenter(center, documentPoint) - startAngleRadians;
  const Transform2d rotatedDocumentFromStartDocument =
      TransformDocumentAroundPoint(center, Transform2d::Rotate(angleDelta));
  if (!IsFinite(rotatedDocumentFromStartDocument)) {
    return std::nullopt;
  }
  return rotatedDocumentFromStartDocument;
}

// Root groups are layers. Select the outermost group inside the current layer or edit scope.
svg::SVGElement GroupSelectionTarget(const svg::SVGElement& hit, const svg::SVGElement& root,
                                     const std::optional<svg::SVGElement>& scope,
                                     bool rootGroupsAreLayers = true) {
  const svg::SVGElement boundary = scope.value_or(root);
  if (hit == boundary) {
    return hit;
  }
  svg::SVGElement target = hit;
  for (auto parent = hit.parentElement(); parent && *parent != boundary;
       parent = parent->parentElement()) {
    if (parent->tryType() != svg::ElementType::G) {
      continue;
    }
    if (rootGroupsAreLayers && !scope && parent->parentElement() == root) {
      break;
    }
    target = *parent;
  }
  return target;
}

std::vector<Box2d> SelectionBoundsForEditor(const EditorApp& editor,
                                            std::span<const svg::SVGElement> selection,
                                            BoundsCoverage coverage) {
  const auto instanceFromSource = editor.focusedInstanceFromSource();
  if (editor.focusedUse()) {
    return SnapshotSelectionWorldBoundsForUse(selection,
                                              editor.focusedUse()->cast<svg::SVGGraphicsElement>(),
                                              instanceFromSource, coverage);
  }
  return SnapshotSelectionWorldBounds(selection, coverage);
}

/// True when \p selection is one element other than the document root. The root's bounds cover the
/// whole canvas, so re-dragging it from a press inside them would keep every click on the root and
/// no child could be selected from the canvas.
/// @param editor Editor owning the document.
/// @param selection Current selection.
bool IsSingleNonRootSelection(EditorApp& editor, std::span<const svg::SVGElement> selection) {
  return selection.size() == 1 && selection.front() != editor.document().document().svgElement();
}

bool SelectedElementContainsHit(const svg::SVGElement& selected, const svg::SVGElement& hit) {
  if (selected == hit) {
    return true;
  }
  for (const svg::SVGGeometryElement& geometry : CollectRenderableGeometry(selected)) {
    if (geometry == hit) {
      return true;
    }
  }
  for (const svg::SVGTextElement& text : CollectRenderableTextRoots(selected)) {
    if (text == hit) {
      return true;
    }
  }
  for (const svg::SVGImageElement& image : CollectRenderableImages(selected)) {
    if (image == hit) {
      return true;
    }
  }
  return false;
}

struct InlineStyleTransformBaseline {
  bool writesToInlineStyle = false;
  bool writesImportantInlineStyle = false;
  std::optional<RcString> sourceStyleAttributeValue;
};

InlineStyleTransformBaseline CaptureInlineStyleTransformBaseline(const svg::SVGElement& element) {
  const svg::internal::CssCascade transformCascade =
      svg::internal::ClassifyCssCascadedTransform(element);
  const std::optional<RcString> sourceStyleAttributeValue = element.withReadAccess(
      [&element](svg::DocumentReadAccess&, EntityHandle) { return element.getAttribute("style"); });
  return InlineStyleTransformBaseline{
      .writesToInlineStyle = transformCascade != svg::internal::CssCascade::None,
      .writesImportantInlineStyle = transformCascade == svg::internal::CssCascade::Important,
      .sourceStyleAttributeValue = sourceStyleAttributeValue,
  };
}

struct CapturedOpeningTag {
  std::optional<std::size_t> paneOpeningOffset;
  std::string openingTagBytes;
};

CapturedOpeningTag CaptureOpeningTag(const EditorApp& editor, const svg::SVGElement& element) {
  CapturedOpeningTag captured;
  if (!editor.document().hasSourceView()) {
    return captured;
  }
  const svg::source::SourceView& view = editor.document().sourceView();
  const std::optional<SourceRange> openRange = view.openingTagRange(element);
  if (!openRange.has_value() || !openRange->start.offset.has_value() ||
      !openRange->end.offset.has_value()) {
    return captured;
  }
  const std::size_t start = *openRange->start.offset;
  const std::size_t end = *openRange->end.offset;
  const std::string_view src = view.sourceText();
  if (start < end && end <= src.size()) {
    captured.paneOpeningOffset = view.documentToPaneOffset(start);
    captured.openingTagBytes.assign(src.substr(start, end - start));
  }
  return captured;
}

std::string BuildTransformAttrValue(const Transform2d& transform,
                                    const std::optional<RcString>& sourceTransformAttributeValue,
                                    bool writesToInlineStyle, bool writesImportantInlineStyle,
                                    const std::optional<RcString>& sourceStyleAttributeValue,
                                    bool fullPrecision) {
  if (writesToInlineStyle) {
    std::string update = "transform: " + std::string(serializeTransformForCssStyle(transform));
    if (writesImportantInlineStyle) {
      update += " !important";
    }
    const std::vector<css::Declaration> updateDecls = css::CSS::ParseStyleAttribute(update);
    const std::vector<css::Declaration> existingDecls = css::CSS::ParseStyleAttribute(
        sourceStyleAttributeValue.has_value() ? std::string_view(*sourceStyleAttributeValue)
                                              : std::string_view());
    return css::mergeStyleDeclarations(existingDecls, updateDecls);
  }
  const RcString serialized =
      fullPrecision ? (transform.isIdentity() ? RcString() : toSVGTransformString(transform))
                    : serializeTransformForWriteback(sourceTransformAttributeValue, transform);
  return std::string(serialized);
}

std::optional<UndoTextChange> PlanParticipantTransformChange(
    std::string_view openingTagBytes, std::optional<std::size_t> paneOpeningOffset,
    const Transform2d& transform, const std::optional<RcString>& sourceTransformAttributeValue,
    bool writesToInlineStyle, bool writesImportantInlineStyle,
    const std::optional<RcString>& sourceStyleAttributeValue, bool fullPrecision) {
  if (!paneOpeningOffset.has_value() || openingTagBytes.empty()) {
    return std::nullopt;
  }
  const std::string_view attrName = writesToInlineStyle ? "style" : "transform";
  const std::string attrValue =
      BuildTransformAttrValue(transform, sourceTransformAttributeValue, writesToInlineStyle,
                              writesImportantInlineStyle, sourceStyleAttributeValue, fullPrecision);
  const std::optional<std::string_view> valueArg = (writesToInlineStyle || !attrValue.empty())
                                                       ? std::optional<std::string_view>(attrValue)
                                                       : std::nullopt;
  const std::optional<svg::source::SourceByteDelta> delta =
      svg::source::SourceView::PlanOpeningTagAttributeChange(
          openingTagBytes, *paneOpeningOffset, xml::XMLQualifiedNameRef(attrName), valueArg);
  if (!delta.has_value() || delta->oldText == delta->newText) {
    return std::nullopt;
  }
  return UndoTextChange{
      .offset = delta->start,
      .oldBytes = delta->oldText,
      .newBytes = delta->newText,
  };
}

}  // namespace

bool SelectTool::tryStartRedragOnSelected(EditorApp& editor, const Vector2d& documentPoint,
                                          MouseModifiers modifiers,
                                          const SelectionBoxes& selectionBoxes,
                                          std::span<const Box2d> occludingBoundsDoc) {
  const auto& currentSelection = editor.selectedElements();
  if (!canStartSelectedRedrag(editor, modifiers, currentSelection)) {
    return false;
  }
  // INVARIANT: The caller supplies the boxes, because a render may own the registry here.
  const double hitSlopDoc =
      modifiers.pixelsPerDocUnit > 0.0 ? kRedragHitSlopScreenPx / modifiers.pixelsPerDocUnit : 0.0;
  if (selectionBoxes.paintDoc.empty() ||
      !selectionBoxes.paintDoc.front().inflatedBy(hitSlopDoc).contains(documentPoint) ||
      !currentSelection.front().isa<svg::SVGGraphicsElement>()) {
    return false;
  }
  for (const Box2d& occludingBounds : occludingBoundsDoc) {
    if (occludingBounds.contains(documentPoint)) {
      return false;
    }
  }

  const svg::SVGElement element = currentSelection.front();
  if (IsLocked(element)) {
    return false;
  }
  const bool isGraphics =
      element.withReadAccess([&element](svg::DocumentReadAccess&, EntityHandle) {
        return element.isa<svg::SVGGraphicsElement>();
      });
  if (!isGraphics) {
    return false;
  }
  const svg::SVGGraphicsElement graphicsElement =
      element.withReadAccess([&element](svg::DocumentReadAccess&, EntityHandle) {
        return element.cast<svg::SVGGraphicsElement>();
      });
  const Transform2d primaryStartTransform = graphicsElement.transform();
  const CapturedOpeningTag primaryOpeningTag = CaptureOpeningTag(editor, element);
  const std::optional<RcString> sourceTransformAttributeValue =
      element.withReadAccess([&element](svg::DocumentReadAccess&, EntityHandle) {
        return element.getAttribute("transform");
      });
  const InlineStyleTransformBaseline inlineStyle = CaptureInlineStyleTransformBaseline(element);

  // INVARIANT: A press abandons a gesture whose release never arrived. A geometry resize has
  // changed the source already, so it still needs its undo step.
  finishGeometryResize(editor);
  dragState_.reset();
  marqueeState_.reset();

  dragState_ = DragState{
      .primary =
          PerElementDrag{
              .element = element,
              .entity = EntityOf(element),
              .startTransform = primaryStartTransform,
              .currentTransform = primaryStartTransform,
              .documentFromParent = DocumentFromParentTransform(element),
              .startDocumentFromElement = graphicsElement.elementFromWorld(),
              .paneOpeningOffset = primaryOpeningTag.paneOpeningOffset,
              .openingTagBytes = primaryOpeningTag.openingTagBytes,
              .sourceTransformAttributeValue = sourceTransformAttributeValue,
              .writesToInlineStyle = inlineStyle.writesToInlineStyle,
              .writesImportantInlineStyle = inlineStyle.writesImportantInlineStyle,
              .sourceStyleAttributeValue = inlineStyle.sourceStyleAttributeValue,
          },
      .extras = {},
      .startDocumentPoint = documentPoint,
      .startBoundsDoc = CombinedSelectionBounds(selectionBoxes.shapeDoc),
      .generation = nextDragGeneration_++,
      .contentIdentity =
          PresentationIdentity{
              .documentGeneration = editor.document().documentGeneration(),
              .documentRevision = editor.document().document().handle()->revision(),
              .version = editor.document().currentFrameVersion(),
              .geometryRevision = editor.document().nonTransformRevision(),
              .fontResourceRevision = editor.document().fontResourceRevision()},
      .currentDocumentPoint = documentPoint,
      .committedDocumentPoint = documentPoint,
  };
  return true;
}

bool SelectTool::canStartSelectedRedrag(EditorApp& editor, MouseModifiers modifiers,
                                        std::span<const svg::SVGElement> selection) const {
  if (editor.focusedUse() || modifiers.shift || modifiers.doubleClick ||
      !IsSingleNonRootSelection(editor, selection)) {
    return false;
  }
  const auto& selected = selection.front();
  return directSelection_ ? selected.tryType() != svg::ElementType::G
                          : selectionTarget(editor, selected) == selected;
}

svg::SVGElement SelectTool::selectionTarget(const EditorApp& editor,
                                            const svg::SVGElement& hit) const {
  if (directSelection_) {
    return hit;
  }
  const auto& document = editor.document().document();
  return document.withReadAccess([&](svg::DocumentReadAccess&) {
    return GroupSelectionTarget(hit, document.svgElement(), editor.editingScope());
  });
}

bool SelectTool::clickHitsCurrentSelection(EditorApp& editor, const Vector2d& documentPoint,
                                           double pixelsPerDocUnit) const {
  const auto& currentSelection = editor.selectedElements();
  if (currentSelection.empty()) {
    return false;
  }

  const std::optional<svg::SVGGraphicsElement> hit =
      editor.hitTest(documentPoint, pixelsPerDocUnit);
  if (!hit.has_value()) {
    return false;
  }

  const svg::SVGElement hitElement = selectionTarget(editor, *hit);
  for (const svg::SVGElement& selected : currentSelection) {
    if (!IsLocked(selected) && SelectedElementContainsHit(selected, hitElement)) {
      return true;
    }
  }

  return false;
}

bool SelectTool::clickHitsImmediatelySelectableElement(EditorApp& editor,
                                                       const Vector2d& documentPoint,
                                                       double pixelsPerDocUnit) const {
  const std::optional<svg::SVGGraphicsElement> hit =
      editor.hitTest(documentPoint, pixelsPerDocUnit);
  return hit.has_value() && !IsLocked(*hit);
}

bool SelectTool::handleFocusDoubleClick(EditorApp& editor,
                                        const std::optional<svg::SVGElement>& hit) {
  if (!hit) {
    return editor.exitGroupEdit();
  }
  if (IsLocked(*hit)) {
    return false;
  }
  svg::SVGElement target = selectionTarget(editor, *hit);
  if (target.tryType() == svg::ElementType::Use) {
    return editor.enterUseEdit(target);
  }
  if (!directSelection_ && target == *hit && !editor.editingScope()) {
    // Single clicks select artwork within a layer. Double-click can isolate the layer itself.
    const auto& doc = editor.document().document();
    target = doc.withReadAccess([&](svg::DocumentReadAccess&) {
      return GroupSelectionTarget(*hit, doc.svgElement(), std::nullopt,
                                  /*rootGroupsAreLayers=*/false);
    });
  }
  if (target.tryType() != svg::ElementType::G || !editor.enterGroupEdit(target)) {
    return false;
  }
  editor.setSelection(selectionTarget(editor, *hit));
  return true;
}

void SelectTool::onMouseDown(EditorApp& editor, const Vector2d& documentPoint,
                             MouseModifiers modifiers) {
  // INVARIANT: A press abandons a gesture whose release never arrived. A geometry resize has
  // changed the source already, so it still needs its undo step.
  finishGeometryResize(editor);
  dragState_.reset();
  marqueeState_.reset();

  const auto isGraphicsElement = [](const svg::SVGElement& element) {
    return element.withReadAccess([&element](svg::DocumentReadAccess&, EntityHandle) {
      return element.isa<svg::SVGGraphicsElement>();
    });
  };
  const auto instanceFromSource = editor.focusedInstanceFromSource();
  const auto makeDragParticipant = [&](const svg::SVGElement& element) {
    const svg::SVGGraphicsElement graphicsElement =
        element.withReadAccess([&element](svg::DocumentReadAccess&, EntityHandle) {
          return element.cast<svg::SVGGraphicsElement>();
        });
    const Transform2d startTransform = graphicsElement.transform();
    const std::optional<RcString> sourceTransformAttributeValue =
        element.withReadAccess([&element](svg::DocumentReadAccess&, EntityHandle) {
          return element.getAttribute("transform");
        });
    const InlineStyleTransformBaseline inlineStyle = CaptureInlineStyleTransformBaseline(element);
    const CapturedOpeningTag openingTag = CaptureOpeningTag(editor, element);
    return PerElementDrag{
        .element = element,
        .entity = EntityOf(element),
        .startTransform = startTransform,
        .currentTransform = startTransform,
        .documentFromParent = DocumentFromParentTransform(element) * instanceFromSource,
        .startDocumentFromElement = graphicsElement.elementFromWorld() * instanceFromSource,
        .paneOpeningOffset = openingTag.paneOpeningOffset,
        .openingTagBytes = openingTag.openingTagBytes,
        .sourceTransformAttributeValue = sourceTransformAttributeValue,
        .writesToInlineStyle = inlineStyle.writesToInlineStyle,
        .writesImportantInlineStyle = inlineStyle.writesImportantInlineStyle,
        .sourceStyleAttributeValue = inlineStyle.sourceStyleAttributeValue,
    };
  };

  const auto selectedBoundsDoc =
      SelectionBoundsForEditor(editor, editor.selectedElements(), BoundsCoverage::Shape);
  const auto selectedPaintBoundsDoc =
      SelectionBoundsForEditor(editor, editor.selectedElements(), BoundsCoverage::Paint);
  const SelectionBoxes selectedBoxes{selectedBoundsDoc, selectedPaintBoundsDoc};
  if (!modifiers.doubleClick && !selectedBoundsDoc.empty() && !editor.selectedElements().empty()) {
    const SelectionTransformHandleIntent handleIntent =
        HitTestSelectionTransformHandles(selectedBoxes, documentPoint, modifiers.pixelsPerDocUnit,
                                         /*includeRotate=*/!modifiers.shift);
    if (handleIntent.kind != SelectionTransformHandleKind::None) {
      const auto& selection = editor.selectedElements();
      const bool allGraphics = std::all_of(selection.begin(), selection.end(), isGraphicsElement);
      if (allGraphics) {
        std::vector<PerElementDrag> extras;
        extras.reserve(selection.size() - 1);
        for (std::size_t i = 1; i < selection.size(); ++i) {
          extras.push_back(makeDragParticipant(selection[i]));
        }

        const Box2d startBounds = CombinedSelectionBounds(selectedBoundsDoc);
        const Vector2d center = CenterOf(startBounds);
        dragState_ = DragState{
            .primary = makeDragParticipant(selection.front()),
            .extras = std::move(extras),
            .gestureKind = handleIntent.kind == SelectionTransformHandleKind::Resize
                               ? DragState::GestureKind::Resize
                               : DragState::GestureKind::Rotate,
            .corner = handleIntent.corner,
            .startDocumentPoint = documentPoint,
            .startBoundsDoc = startBounds,
            .centerDocumentPoint = center,
            .startAngleRadians = AngleFromCenter(center, documentPoint),
            .generation = nextDragGeneration_++,
            .contentIdentity =
                PresentationIdentity{
                    .documentGeneration = editor.document().documentGeneration(),
                    .documentRevision = editor.document().document().handle()->revision(),
                    .version = editor.document().currentFrameVersion(),
                    .geometryRevision = editor.document().nonTransformRevision(),
                    .fontResourceRevision = editor.document().fontResourceRevision()},
            .currentDocumentPoint = documentPoint,
            .committedDocumentPoint = documentPoint,
        };
        cancelLockedGesture();
        beginGeometryResize(editor);
        return;
      }
    }
  }

  const auto hit = editor.hitTest(documentPoint, modifiers.pixelsPerDocUnit);
  if (modifiers.doubleClick && handleFocusDoubleClick(editor, hit)) {
    return;
  }

  // INVARIANT: A press that hits another element may select it, so only a press that hits nothing
  // drags the selection by its box.
  if (!hit.has_value()) {
    if (tryStartRedragOnSelected(editor, documentPoint, modifiers, selectedBoxes)) {
      return;
    }
  }

  if (!hit.has_value()) {
    if (!modifiers.shift) {
      editor.clearSelection();
    }
    marqueeState_ = MarqueeState{
        .startDocumentPoint = documentPoint,
        .currentDocumentPoint = documentPoint,
        .additive = modifiers.shift,
    };
    return;
  }

  const svg::SVGElement element = selectionTarget(editor, *hit);
  if (modifiers.shift) {
    if (IsLocked(*hit)) {
      requestLockedRejectionFlash(*hit);
      return;
    }
    editor.toggleInSelection(element);
    return;
  }

  if (IsLocked(*hit)) {
    editor.clearSelection();
    requestLockedRejectionFlash(*hit);
    return;
  }

  // INVARIANT: A drag of one element of a multi-selection moves all of them.
  const auto& currentSelection = editor.selectedElements();
  const bool elementAlreadySelected =
      std::any_of(currentSelection.begin(), currentSelection.end(),
                  [&element](const svg::SVGElement& selected) { return selected == element; });
  const bool isMultiDrag = elementAlreadySelected && currentSelection.size() > 1;

  std::vector<Box2d> dragStartBoundsDoc;
  std::vector<PerElementDrag> extras;
  if (isMultiDrag) {
    dragStartBoundsDoc.assign(selectedBoundsDoc.begin(), selectedBoundsDoc.end());
    extras.reserve(currentSelection.size() - 1);
    for (const svg::SVGElement& selected : currentSelection) {
      if (selected == element) {
        continue;
      }
      extras.push_back(makeDragParticipant(selected));
    }
  } else {
    const std::array<svg::SVGElement, 1> startSelection{element};
    dragStartBoundsDoc = SelectionBoundsForEditor(editor, startSelection, BoundsCoverage::Shape);
    editor.setSelection(element);
  }

  dragState_ = DragState{
      .primary = makeDragParticipant(element),
      .extras = std::move(extras),
      .startDocumentPoint = documentPoint,
      .startBoundsDoc = CombinedSelectionBounds(dragStartBoundsDoc),
      .generation = nextDragGeneration_++,
      .contentIdentity =
          PresentationIdentity{
              .documentGeneration = editor.document().documentGeneration(),
              .documentRevision = editor.document().document().handle()->revision(),
              .version = editor.document().currentFrameVersion(),
              .geometryRevision = editor.document().nonTransformRevision(),
              .fontResourceRevision = editor.document().fontResourceRevision()},
      .currentDocumentPoint = documentPoint,
      .committedDocumentPoint = documentPoint,
  };
  cancelLockedGesture();
}

void SelectTool::requestLockedRejectionFlash(const svg::SVGElement& element) {
  // Flash the entire locked layer, not just the clicked leaf: clicking a
  // `<rect>` inside a locked `<g>` should outline (and highlight in the Layers
  // panel) the whole `<g>` that actually carries the lock. Resolve to the
  // locked ancestor; fall back to the clicked element if - somehow - it isn't
  // locked (both call sites gate on `IsLocked` first, so this is belt-and-
  // suspenders).
  lockedFlashElement_ = LockedAncestor(element).value_or(element);
  lockedFlashRemainingSeconds_ = kLockedRejectionFlashSeconds;
}

void SelectTool::tickLockedRejectionFlash(float deltaSeconds) {
  if (lockedFlashRemainingSeconds_ <= 0.0f) {
    return;
  }
  lockedFlashRemainingSeconds_ -= deltaSeconds;
  if (lockedFlashRemainingSeconds_ <= 0.0f) {
    lockedFlashRemainingSeconds_ = 0.0f;
    lockedFlashElement_.reset();
  }
}

std::optional<SelectTool::LockedRejectionFlash> SelectTool::lockedRejectionFlash() const {
  if (!lockedFlashElement_.has_value() || lockedFlashRemainingSeconds_ <= 0.0f) {
    return std::nullopt;
  }
  return LockedRejectionFlash{
      .element = *lockedFlashElement_,
      .intensity = lockedFlashRemainingSeconds_ / kLockedRejectionFlashSeconds,
  };
}

std::optional<Transform2d> SelectTool::documentFromStartDocumentForPointer(
    const DragState& state, const Vector2d& deltaDocument, const Vector2d& documentPoint,
    MouseModifiers modifiers) {
  switch (state.gestureKind) {
    case DragState::GestureKind::Move: return Transform2d::Translate(deltaDocument);
    case DragState::GestureKind::Resize:
      return ResizeTransform(state.startBoundsDoc, state.corner, documentPoint, modifiers.shift,
                             modifiers.option);
    case DragState::GestureKind::Rotate:
      return RotateTransform(state.centerDocumentPoint, state.startAngleRadians, documentPoint);
  }
  return std::nullopt;
}

std::optional<Transform2d> SelectTool::parentFromEntityAfterDocumentGesture(
    const PerElementDrag& participant, const Transform2d& documentFromStartDocument) {
  const double determinant = participant.documentFromParent.determinant();
  if (!IsFinite(determinant) || determinant == 0.0) {
    return std::nullopt;
  }

  const Transform2d parentFromDocument = participant.documentFromParent.inverse();
  if (!IsFinite(parentFromDocument)) {
    return std::nullopt;
  }

  Transform2d parentFromEntity;
  if (documentFromStartDocument.isTranslation()) {
    const Vector2d translationParent =
        parentFromDocument.transformVector(documentFromStartDocument.translation());
    parentFromEntity = participant.startTransform * Transform2d::Translate(translationParent);
  } else {
    parentFromEntity = participant.startTransform * participant.documentFromParent *
                       documentFromStartDocument * parentFromDocument;
  }
  return IsFinite(parentFromEntity) ? std::optional<Transform2d>(parentFromEntity) : std::nullopt;
}

std::optional<SelectTool::ParentFromEntityTransforms>
SelectTool::parentFromEntityTransformsAfterDocumentGesture(
    const DragState& state, const Transform2d& documentFromStartDocument) {
  const std::optional<Transform2d> primary =
      parentFromEntityAfterDocumentGesture(state.primary, documentFromStartDocument);
  if (!primary.has_value()) {
    return std::nullopt;
  }

  ParentFromEntityTransforms result{.primary = *primary};
  result.extras.reserve(state.extras.size());
  for (const PerElementDrag& extra : state.extras) {
    const std::optional<Transform2d> converted =
        parentFromEntityAfterDocumentGesture(extra, documentFromStartDocument);
    if (!converted.has_value()) {
      return std::nullopt;
    }
    result.extras.push_back(*converted);
  }
  return result;
}

void SelectTool::cancelLockedGesture() {
  // INVARIANT: Cancel before the first step. The preview would move the element on the canvas and
  // wait after the release for a document that has the new place.
  const auto isLocked = [](const PerElementDrag& participant) {
    return IsLocked(participant.element);
  };
  const auto lockedExtra = std::ranges::find_if(dragState_->extras, isLocked);
  if (isLocked(dragState_->primary)) {
    requestLockedRejectionFlash(dragState_->primary.element);
  } else if (lockedExtra != dragState_->extras.end()) {
    requestLockedRejectionFlash(lockedExtra->element);
  } else {
    return;
  }
  dragState_.reset();
}

void SelectTool::beginGeometryResize(EditorApp& editor) {
  if (!dragState_.has_value()) {
    return;
  }
  if (dragState_->gestureKind != DragState::GestureKind::Resize || !dragState_->extras.empty()) {
    return;
  }
  const PerElementDrag& participant = dragState_->primary;
  dragState_->geometryResize =
      GeometryResizeEdit::Begin(editor, participant.element, participant.startTransform,
                                participant.startDocumentFromElement);
}

void SelectTool::finishGeometryResize(EditorApp& editor) {
  if (!dragState_.has_value() || !dragState_->geometryResize.has_value()) {
    return;
  }
  const PerElementDrag& participant = dragState_->primary;
  dragState_->geometryResize->finish(
      editor, "Resize element", /*preserveSelection=*/false,
      EditorCommand::SettleTransformPayload{
          .transform = participant.currentTransform,
          .sourceTransformAttributeValue = participant.sourceTransformAttributeValue,
          .writesToInlineStyle = participant.writesToInlineStyle,
          .writesImportantInlineStyle = participant.writesImportantInlineStyle,
          .sourceStyleAttributeValue = participant.sourceStyleAttributeValue,
          .fullPrecision = true,
      });
}

bool SelectTool::queueDragPose(EditorApp& editor, const Transform2d& documentFromStartDocument,
                               const ParentFromEntityTransforms& parentFromEntityTransforms) {
  PerElementDrag& primary = dragState_->primary;
  if (dragState_->geometryResize.has_value()) {
    GeometryResizeEdit& resize = *dragState_->geometryResize;
    if (resize.apply(editor, {.documentFromStartDocument = documentFromStartDocument,
                              .parentFromEntity = parentFromEntityTransforms.primary}) ==
        GeometryResizeEdit::StepResult::TooSmall) {
      return false;
    }
    primary.currentTransform = resize.parentFromEntity();
    return true;
  }

  primary.currentTransform = parentFromEntityTransforms.primary;
  if (dragState_->hasMoved &&
      dragState_->currentDocumentFromStartDocument == documentFromStartDocument) {
    return true;
  }
  editor.applyMutation(
      EditorCommand::SetTransformCommand(primary.element, parentFromEntityTransforms.primary));
  for (std::size_t i = 0; i < dragState_->extras.size(); ++i) {
    PerElementDrag& extra = dragState_->extras[i];
    extra.currentTransform = parentFromEntityTransforms.extras[i];
    editor.applyMutation(EditorCommand::SetTransformCommand(extra.element, extra.currentTransform));
  }
  return true;
}

void SelectTool::refreshCommittedDragPose(const EditorApp& editor) {
  const std::uint64_t documentFrameVersion = editor.document().currentFrameVersion();
  if (!editor.document().hasPendingMutations() ||
      documentFrameVersion != dragState_->committedDocumentFrameVersion) {
    dragState_->committedDocumentDelta = dragState_->currentDocumentDelta;
    dragState_->committedDocumentPoint = dragState_->currentDocumentPoint;
    dragState_->committedDocumentFromStartDocument = dragState_->currentDocumentFromStartDocument;
    dragState_->committedDocumentFrameVersion = documentFrameVersion;
  }
}

void SelectTool::onMouseMove(EditorApp& editor, const Vector2d& documentPoint, bool buttonHeld) {
  onMouseMove(editor, documentPoint, buttonHeld, MouseModifiers{});
}

void SelectTool::onMouseMove(EditorApp& editor, const Vector2d& documentPoint, bool buttonHeld,
                             MouseModifiers modifiers) {
  if (!buttonHeld) {
    return;
  }

  if (marqueeState_.has_value()) {
    marqueeState_->currentDocumentPoint = documentPoint;
    return;
  }

  if (!dragState_.has_value()) {
    return;
  }

  const Vector2d deltaDoc = documentPoint - dragState_->startDocumentPoint;

  // INVARIANT: A click that moves less than the threshold between press and release must not write
  // a transform. Past the threshold the element follows the pointer exactly.
  if (!dragState_->hasMoved && deltaDoc.lengthSquared() < kDragThresholdSq) {
    return;
  }

  const std::optional<Transform2d> documentFromStartDocument =
      documentFromStartDocumentForPointer(*dragState_, deltaDoc, documentPoint, modifiers);
  if (!documentFromStartDocument.has_value()) {
    return;
  }

  const std::optional<ParentFromEntityTransforms> parentFromEntityTransforms =
      parentFromEntityTransformsAfterDocumentGesture(*dragState_, *documentFromStartDocument);
  if (!parentFromEntityTransforms.has_value()) {
    return;
  }

  refreshCommittedDragPose(editor);

  if (!queueDragPose(editor, *documentFromStartDocument, *parentFromEntityTransforms)) {
    return;
  }
  dragState_->currentDocumentDelta = deltaDoc;
  dragState_->currentDocumentPoint = documentPoint;
  dragState_->currentDocumentFromStartDocument = *documentFromStartDocument;
  dragState_->hasMoved = true;
}

void SelectTool::beginMarquee(EditorApp& editor, const Vector2d& documentPoint, bool additive) {
  finishGeometryResize(editor);
  dragState_.reset();
  marqueeState_.reset();
  if (!additive) {
    editor.clearSelection();
  }
  marqueeState_ = MarqueeState{
      .startDocumentPoint = documentPoint,
      .currentDocumentPoint = documentPoint,
      .additive = additive,
  };
}

void SelectTool::finishMarquee(EditorApp& editor) {
  // Snapshot what we need from the marquee state *before* clearing
  // it, so the rest of this branch can read clean values without
  // tripping over a reset optional.
  const Box2d rect = *marqueeRect();
  const bool additive = marqueeState_->additive;
  marqueeState_.reset();

  auto hits = editor.hitTestRect(rect);
  std::vector<svg::SVGElement> hitsAsElements;
  hitsAsElements.reserve(hits.size());
  for (const auto& hit : hits) {
    if (IsLocked(hit)) {
      continue;
    }
    const auto target = selectionTarget(editor, hit);
    if (!IsLocked(target) &&
        std::find(hitsAsElements.begin(), hitsAsElements.end(), target) == hitsAsElements.end()) {
      hitsAsElements.push_back(target);
    }
  }

  if (additive) {
    // Shift+marquee appends to the existing selection. Use
    // `addToSelection` so duplicates collapse silently - a marquee
    // that re-grabs an already-selected element shouldn't toggle
    // it off.
    for (const auto& element : hitsAsElements) {
      editor.addToSelection(element);
    }
  } else {
    editor.setSelection(std::move(hitsAsElements));
  }
}

namespace {

const char* DragUndoLabel(bool isResize, bool isRotate, bool multiElement) {
  if (isResize) {
    return multiElement ? "Resize elements" : "Resize element";
  }
  if (isRotate) {
    return multiElement ? "Rotate elements" : "Rotate element";
  }
  return multiElement ? "Move elements" : "Move element";
}

}  // namespace

void SelectTool::onMouseUp(EditorApp& editor, const Vector2d& /*documentPoint*/) {
  if (marqueeState_) {
    finishMarquee(editor);
    return;
  }

  if (!dragState_.has_value()) {
    return;
  }

  if (dragState_->geometryResize.has_value()) {
    finishGeometryResize(editor);
    dragState_.reset();
    return;
  }

  // INVARIANT: A drag is one undo step, and a press that never moved is none. The document already
  // has the last pose, because each move queued it.
  if (dragState_->hasMoved) {
    const char* undoLabel = DragUndoLabel(dragState_->gestureKind == DragState::GestureKind::Resize,
                                          dragState_->gestureKind == DragState::GestureKind::Rotate,
                                          /*multiElement=*/!dragState_->extras.empty());
    editor.recordUndoStep(undoLabel, editor.startUndoStep());

    const bool fullPrecision = dragState_->gestureKind != DragState::GestureKind::Move;
    std::optional<UndoTextChange> primaryChange;
    std::vector<CompletedDragWriteback> extraWritebacks;
    const auto processParticipant = [&](const PerElementDrag& p, bool isPrimary) {
      const std::optional<UndoTextChange> change = PlanParticipantTransformChange(
          p.openingTagBytes, p.paneOpeningOffset, p.currentTransform,
          p.sourceTransformAttributeValue, p.writesToInlineStyle, p.writesImportantInlineStyle,
          p.sourceStyleAttributeValue, fullPrecision);
      if (isPrimary) {
        primaryChange = change;
      } else {
        extraWritebacks.push_back(CompletedDragWriteback{
            .change = change.value_or(UndoTextChange{}),
            .transform = p.currentTransform,
            .sourceTransformAttributeValue = p.sourceTransformAttributeValue,
            .writesToInlineStyle = p.writesToInlineStyle,
            .writesImportantInlineStyle = p.writesImportantInlineStyle,
            .sourceStyleAttributeValue = p.sourceStyleAttributeValue,
        });
      }
      EditorCommand::SettleTransformPayload payload{
          .transform = p.currentTransform,
          .sourceTransformAttributeValue = p.sourceTransformAttributeValue,
          .writesToInlineStyle = p.writesToInlineStyle,
          .writesImportantInlineStyle = p.writesImportantInlineStyle,
          .sourceStyleAttributeValue = p.sourceStyleAttributeValue,
          .fullPrecision = fullPrecision,
      };
      editor.applyMutation(EditorCommand::SettleTransformCommand(
          p.element, std::move(payload), /*suppressUndoDeltaRecording=*/false));
    };

    processParticipant(dragState_->primary, /*isPrimary=*/true);
    for (const auto& extra : dragState_->extras) {
      processParticipant(extra, /*isPrimary=*/false);
    }

    completedDragWriteback_ = CompletedDragWriteback{
        .change = primaryChange.value_or(UndoTextChange{}),
        .transform = dragState_->primary.currentTransform,
        .sourceTransformAttributeValue = dragState_->primary.sourceTransformAttributeValue,
        .writesToInlineStyle = dragState_->primary.writesToInlineStyle,
        .writesImportantInlineStyle = dragState_->primary.writesImportantInlineStyle,
        .sourceStyleAttributeValue = dragState_->primary.sourceStyleAttributeValue,
        .extras = std::move(extraWritebacks),
    };
  }

  dragState_.reset();
}

std::optional<SelectTool::ActiveDragPreview> SelectTool::activeDragPreview() const {
  if (!dragState_.has_value()) {
    return motionPosePreview_;
  }
  if (dragState_->geometryResize.has_value()) {
    return std::nullopt;
  }

  // INVARIANT: Use the entities captured at the start of the gesture. The UI thread reads the
  // preview every frame without document access while the render worker may add storage to the
  // registry, so this must not resolve the elements.
  std::vector<Entity> extraEntities;
  extraEntities.reserve(dragState_->extras.size());
  for (const PerElementDrag& extra : dragState_->extras) {
    extraEntities.push_back(extra.entity);
  }

  ActiveDragPreview result{
      .entity = dragState_->primary.entity,
      .extraEntities = std::move(extraEntities),
      .translation = dragState_->currentDocumentDelta,
      .pointerDocumentPoint = dragState_->currentDocumentPoint,
      .documentFromCachedDocument = dragState_->currentDocumentFromStartDocument,
      .dragGeneration = dragState_->generation,
      .contentIdentity = dragState_->contentIdentity,
      .poses = {},
      .startPoses = {}};
  const auto appendPose = [&](const PerElementDrag& participant) {
    result.startPoses.push_back(PresentationPose{
        .entity = participant.entity, .documentFromElement = participant.startDocumentFromElement});
    result.poses.push_back(PresentationPose{
        .entity = participant.entity,
        .documentFromElement =
            participant.startDocumentFromElement * dragState_->currentDocumentFromStartDocument});
  };
  appendPose(dragState_->primary);
  for (const auto& extra : dragState_->extras) {
    appendPose(extra);
  }
  return result;
}

std::optional<SelectTool::ActiveDragPreview> SelectTool::documentDragPreview(
    const EditorApp& editor) const {
  std::optional<ActiveDragPreview> preview = activeDragPreview();
  if (!preview.has_value() || !editor.document().hasPendingMutations() ||
      editor.document().currentFrameVersion() != dragState_->committedDocumentFrameVersion) {
    return preview;
  }

  preview->translation = dragState_->committedDocumentDelta;
  preview->pointerDocumentPoint = dragState_->committedDocumentPoint;
  preview->documentFromCachedDocument = dragState_->committedDocumentFromStartDocument;
  preview->poses.clear();
  preview->poses.push_back(
      PresentationPose{.entity = dragState_->primary.entity,
                       .documentFromElement = dragState_->primary.startDocumentFromElement *
                                              dragState_->committedDocumentFromStartDocument});
  for (const auto& extra : dragState_->extras) {
    preview->poses.push_back(PresentationPose{
        .entity = extra.entity,
        .documentFromElement =
            extra.startDocumentFromElement * dragState_->committedDocumentFromStartDocument});
  }
  return preview;
}

std::optional<SelectTool::ActiveGesturePreview> SelectTool::activeGesturePreview() const {
  if (!dragState_.has_value()) {
    return std::nullopt;
  }

  ActiveGestureKind kind = ActiveGestureKind::Move;
  switch (dragState_->gestureKind) {
    case DragState::GestureKind::Move: kind = ActiveGestureKind::Move; break;
    case DragState::GestureKind::Resize: kind = ActiveGestureKind::Resize; break;
    case DragState::GestureKind::Rotate: kind = ActiveGestureKind::Rotate; break;
  }

  return ActiveGesturePreview{
      .kind = kind,
      .corner = dragState_->corner,
      .startBoundsDoc = dragState_->startBoundsDoc,
      .documentFromStartDocument = dragState_->currentDocumentFromStartDocument,
      .currentDocumentDelta = dragState_->currentDocumentDelta,
      .hasMoved = dragState_->hasMoved,
  };
}

std::optional<SelectTool::ActiveTransformBoundsPreview> SelectTool::activeTransformBoundsPreview()
    const {
  if (!dragState_.has_value() || !dragState_->hasMoved) {
    return std::nullopt;
  }

  return ActiveTransformBoundsPreview{
      .startBoundsDoc = dragState_->startBoundsDoc,
      .documentFromStartDocument = dragState_->currentDocumentFromStartDocument,
  };
}

std::optional<Box2d> SelectTool::marqueeRect() const {
  if (!marqueeState_.has_value()) {
    return std::nullopt;
  }
  // Build a Box2d from the two end-points, normalizing so topLeft has
  // the smaller (x, y). `Box2d`'s constructor doesn't normalize, so a
  // marquee dragged up-and-left would otherwise produce an inverted
  // box that AABB intersection tests reject.
  const Vector2d a = marqueeState_->startDocumentPoint;
  const Vector2d b = marqueeState_->currentDocumentPoint;
  return Box2d(Vector2d(std::min(a.x, b.x), std::min(a.y, b.y)),
               Vector2d(std::max(a.x, b.x), std::max(a.y, b.y)));
}

}  // namespace donner::editor
