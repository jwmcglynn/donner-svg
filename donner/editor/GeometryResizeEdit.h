#pragma once
/// @file

#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "donner/base/Transform.h"
#include "donner/editor/EditorApp.h"
#include "donner/editor/EditorCommand.h"
#include "donner/editor/GeometryResize.h"
#include "donner/editor/UndoStepRecorder.h"
#include "donner/svg/SVGElement.h"

namespace donner::editor {

/**
 * One resize of a shape that keeps the width of its stroke, by a handle or by a size field.
 *
 * Each step starts from the geometry at the start, and queues the attributes that differ from the
 * step before. A step that the geometry cannot take, such as a stretched circle, puts the start
 * geometry back and scales the `transform`.
 */
class GeometryResizeEdit {
public:
  /// What \ref apply did.
  enum class StepResult {
    Queued,     ///< The element changes.
    Unchanged,  ///< The step gives the same element as the step before.
    TooSmall,   ///< The element would have no width or no height, so the last step stays.
  };

  /// One step of a resize, measured from its start.
  struct Step {
    /// The resize in document coordinates.
    Transform2d documentFromStartDocument;
    /// Transform that gives the same result when the geometry stays as it is.
    Transform2d parentFromEntity;
  };

  /**
   * Start a resize of \p element.
   *
   * @param app Editor that owns \p element. It must have no queued commands for \p element.
   * @param element Element to resize.
   * @param parentFromEntity Transform of \p element.
   * @param documentFromEntity Mapping from the coordinates of the geometry to the document.
   * @return The resize, or \c std::nullopt if \p element is locked or its stroke scales with it,
   *   because of \ref EditorApp::scaleStrokes or because \ref GeometryResize does not support it.
   */
  [[nodiscard]] static std::optional<GeometryResizeEdit> Begin(
      EditorApp& app, const svg::SVGElement& element, const Transform2d& parentFromEntity,
      const Transform2d& documentFromEntity);

  /**
   * The start of another resize of the same element, which begins where this one ends. Use it while
   * the commands of this resize are still queued, because the document has the old geometry then.
   */
  [[nodiscard]] GeometryResizeEdit next() const;

  /// Queue the change from the last step to \p step.
  StepResult apply(EditorApp& app, const Step& step);

  /// Queue the change back to the start.
  void restoreStart(EditorApp& app);

  /**
   * Finish the resize and record it as one undo step, unless it ends where it started.
   *
   * @param app Editor that owns the element.
   * @param undoLabel Label of the undo step.
   * @param preserveSelection Whether undo and redo select the element again.
   * @param settle How to write the transform. Used only if a step has scaled it.
   */
  void finish(EditorApp& app, std::string undoLabel, bool preserveSelection,
              EditorCommand::SettleTransformPayload settle);

  /// Transform of the element after the last step.
  [[nodiscard]] const Transform2d& parentFromEntity() const { return current_.parentFromEntity; }

  /// Text of the `style` attribute after the last step, or \c std::nullopt if the resize does not
  /// change it.
  [[nodiscard]] std::optional<std::string> styleText() const;

  /// Whether the last step gives the element of the start.
  [[nodiscard]] bool isAtStart() const { return current_ == start_; }

private:
  /// The element after a step.
  struct Pose {
    std::vector<GeometryAttribute> attributes;
    /// Mapping from the geometry that \ref geometry_ has read to \ref attributes.
    Transform2d newLocalFromOldLocal;
    Transform2d parentFromEntity;
    Transform2d documentFromEntity;

    /// Whether both give the same element.
    bool operator==(const Pose& other) const;
  };

  GeometryResizeEdit(svg::SVGElement element, GeometryResize geometry, Pose start)
      : element_(std::move(element)),
        geometry_(std::move(geometry)),
        start_(std::move(start)),
        current_(start_) {}

  StepResult write(EditorApp& app, Pose pose);

  svg::SVGElement element_;
  GeometryResize geometry_;
  Pose start_;
  Pose current_;  ///< After the last step.
  bool transformQueued_ = false;
  std::optional<UndoStart> undoStart_;
};

}  // namespace donner::editor
