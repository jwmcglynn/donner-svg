#include "donner/editor/GeometryResizeEdit.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <utility>

#include "donner/editor/LockState.h"

namespace donner::editor {

namespace {

/// Smallest scale of a resize. A smaller one would leave a shape that is not drawn.
constexpr double kMinimumScale = 1e-6;

bool SameTransform(const Transform2d& lhs, const Transform2d& rhs) {
  return std::ranges::equal(lhs.data, rhs.data);
}

bool IsFinite(const Transform2d& newLocalFromOldLocal) {
  return std::ranges::all_of(newLocalFromOldLocal.data,
                             [](double value) { return std::isfinite(value); });
}

/// Whether a resize of \p element may write attributes in place of a transform.
bool MayWriteGeometry(const EditorApp& app, const svg::SVGElement& element,
                      const Transform2d& documentFromEntity) {
  // INVARIANT: The editor drops a transform for a locked element, but not an attribute.
  if (app.scaleStrokes() || IsLocked(element)) {
    return false;
  }
  const double determinant = documentFromEntity.determinant();
  return std::isfinite(determinant) && determinant != 0.0;
}

/// Whether \p documentFromStartDocument leaves the element a width and a height. The axes of the
/// resize can be rotated, so this looks at the smallest scale in any direction.
bool KeepsSize(const Transform2d& documentFromStartDocument) {
  const auto& m = documentFromStartDocument.data;
  const double largestScale = std::hypot(m[0], m[1], std::hypot(m[2], m[3]));
  return std::abs(documentFromStartDocument.determinant()) >= kMinimumScale * largestScale;
}

}  // namespace

bool GeometryResizeEdit::Pose::operator==(const Pose& other) const {
  return attributes == other.attributes && SameTransform(parentFromEntity, other.parentFromEntity);
}

std::optional<GeometryResizeEdit> GeometryResizeEdit::Begin(EditorApp& app,
                                                            const svg::SVGElement& element,
                                                            const Transform2d& parentFromEntity,
                                                            const Transform2d& documentFromEntity) {
  if (!MayWriteGeometry(app, element, documentFromEntity)) {
    return std::nullopt;
  }
  std::optional<GeometryResize> geometry =
      GeometryResize::Begin(app.document().document(), element);
  if (!geometry.has_value()) {
    return std::nullopt;
  }
  Pose start{.attributes = geometry->startAttributes(),
             .newLocalFromOldLocal = Transform2d(),
             .parentFromEntity = parentFromEntity,
             .documentFromEntity = documentFromEntity};
  return GeometryResizeEdit(element, *std::move(geometry), std::move(start));
}

GeometryResizeEdit GeometryResizeEdit::next() const {
  return GeometryResizeEdit(element_, geometry_, current_);
}

GeometryResizeEdit::StepResult GeometryResizeEdit::apply(EditorApp& app, const Step& step) {
  const Transform2d newLocalFromOldLocal = start_.newLocalFromOldLocal * start_.documentFromEntity *
                                           step.documentFromStartDocument *
                                           start_.documentFromEntity.inverse();
  if (!KeepsSize(step.documentFromStartDocument) || !IsFinite(newLocalFromOldLocal)) {
    return StepResult::TooSmall;
  }
  Pose pose = start_;
  if (std::optional<std::vector<GeometryAttribute>> attributes =
          geometry_.attributesAfter(newLocalFromOldLocal)) {
    pose.attributes = *std::move(attributes);
    pose.newLocalFromOldLocal = newLocalFromOldLocal;
  } else {
    pose.parentFromEntity = step.parentFromEntity;
    pose.documentFromEntity = start_.documentFromEntity * step.documentFromStartDocument;
  }
  return write(app, std::move(pose));
}

void GeometryResizeEdit::restoreStart(EditorApp& app) {
  (void)write(app, start_);
}

GeometryResizeEdit::StepResult GeometryResizeEdit::write(EditorApp& app, Pose pose) {
  if (pose == current_) {
    return StepResult::Unchanged;
  }
  if (!undoStart_.has_value()) {
    undoStart_ = app.startUndoStep();
  }
  for (std::size_t i = 0; i < pose.attributes.size(); ++i) {
    const GeometryAttribute& attribute = pose.attributes[i];
    if (attribute == current_.attributes[i]) {
      continue;
    }
    app.applyMutation(
        attribute.value.has_value()
            ? EditorCommand::SetAttributeCommand(element_, attribute.name, *attribute.value)
            : EditorCommand::RemoveAttributeCommand(element_, attribute.name));
  }
  if (!SameTransform(pose.parentFromEntity, current_.parentFromEntity)) {
    app.applyMutation(EditorCommand::SetTransformCommand(element_, pose.parentFromEntity));
    transformQueued_ = true;
  }
  current_ = std::move(pose);
  return StepResult::Queued;
}

std::optional<std::string> GeometryResizeEdit::styleText() const {
  const auto style = std::ranges::find(current_.attributes, "style", &GeometryAttribute::name);
  return style != current_.attributes.end() ? style->value : std::nullopt;
}

void GeometryResizeEdit::finish(EditorApp& app, std::string undoLabel, bool preserveSelection,
                                EditorCommand::SettleTransformPayload settle) {
  if (!undoStart_.has_value()) {
    return;
  }
  if (transformQueued_) {
    const bool startTransform = SameTransform(current_.parentFromEntity, start_.parentFromEntity);
    settle.transform = current_.parentFromEntity;
    settle.restoreSourceTransformAttributeValue = startTransform;
    settle.restoreSourceStyleAttributeValue = startTransform;
    // INVARIANT: The geometry may be in the style too. Restoring the style of the start would undo
    // the resize.
    if (const std::optional<std::string> style = styleText()) {
      settle.sourceStyleAttributeValue = RcString(*style);
    }
    app.applyMutation(EditorCommand::SettleTransformCommand(element_, std::move(settle),
                                                            /*suppressUndoDeltaRecording=*/false));
  }
  if (isAtStart()) {
    app.recordRestOfDividedUndoStep(std::move(undoLabel), undoStart_);
  } else {
    app.recordUndoStep(std::move(undoLabel), *undoStart_, preserveSelection);
  }
}

}  // namespace donner::editor
