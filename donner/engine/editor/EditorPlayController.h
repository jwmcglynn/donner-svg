#pragma once
/// @file
/// Play-mode lifecycle controller: clones the open scene into a live \ref World, runs a
/// registered \ref GameModule, supports pause/step/stop, restores the authored scene byte-for-byte
/// on stop, and promotes explicitly kept runtime changes back into the authored scene.

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "donner/engine/core/GameLoop.h"
#include "donner/engine/core/InputMap.h"
#include "donner/engine/core/Rng.h"
#include "donner/engine/core/System.h"
#include "donner/engine/core/World.h"
#include "donner/engine/editor/EditorModel.h"
#include "donner/engine/editor/EditorPanels.h"
#include "donner/engine/editor/GameModule.h"

namespace donner::engine {

/// Manages Play / Pause / Step / Stop sessions over an \ref EditorModel.
class EditorPlayController {
public:
  /// Constructs a stopped play controller.
  explicit EditorPlayController(GameLoopOptions loopOptions = {});

  /// Registers \p module and immediately invokes \ref GameModule::registerComponents on \p model.
  void setGameModule(std::shared_ptr<GameModule> module, EditorModel& model);

  /// Registered game module, or nullptr if none registered.
  const std::shared_ptr<GameModule>& gameModule() const { return module_; }

  /// Current play mode state (`Editing`, `Playing`, or `Paused`).
  EditorPlayModeState state() const { return state_; }

  /// True while `Playing` or `Paused`.
  bool active() const { return state_ != EditorPlayModeState::Editing; }

  /// Starts Play Mode from an isolated clone of \p model's open scene.
  EditorStatus start(EditorModel& model, uint64_t seed = 0);

  /// Pauses a running session (no-op if not playing).
  void pause();

  /// Resumes a paused session (no-op if not paused).
  void resume();

  /// Toggles between `Playing` and `Paused` when active.
  void togglePause();

  /// Advances simulation time by \p elapsedSeconds while `Playing`.
  FrameTiming advance(double elapsedSeconds);

  /// Runs exactly one fixed simulation step while `Playing` or `Paused`.
  bool stepOnce(const std::optional<ActionFrame>& explicitFrame = std::nullopt);

  /// Invokes the active module's \ref GameModule::draw hook.
  void draw(ISceneViewport& viewport) const;

  /// Stops Play Mode, destroys the runtime \ref World, restores the authored scene byte-for-byte,
  /// and applies any explicitly kept changes as one undoable command.
  EditorStatus stop(EditorModel& model);

  /// Marks an entity's live \ref Transform3D to be copied back to the authored scene on \ref stop.
  EditorStatus keepTransform3D(EditorModel& model, StableId entityId);

  /// Marks an entity's live \ref Transform2D to be copied back to the authored scene on \ref stop.
  EditorStatus keepTransform2D(EditorModel& model, StableId entityId);

  /// Marks one live component property to be copied back to the authored scene on \ref stop.
  EditorStatus keepComponentProperty(EditorModel& model, StableId entityId,
                                     std::string_view componentName, std::string_view propertyName);

  /// Marks an entity's live name to be copied back to the authored scene on \ref stop.
  EditorStatus keepEntityName(EditorModel& model, StableId entityId);

  /// Number of changes currently queued to be kept back into the authored scene on \ref stop.
  size_t pendingKeptChangeCount() const { return keptChanges_.size(); }

  /// Builds an \ref InspectorPlayBridge for the currently selected entity in \p model.
  InspectorPlayBridge buildInspectorBridge(EditorModel& model);

  /// Live play-mode scene mirror synced from \ref world, or nullptr while editing.
  const EditorScene* liveScene() const { return active() ? &liveScene_ : nullptr; }

  /// Live play-mode \ref World, or nullptr while editing.
  World* world() { return world_.get(); }
  /// Const access to the live play-mode \ref World.
  const World* world() const { return world_.get(); }

  /// Input map fed to the simulation while playing.
  InputMap& inputMap() { return inputMap_; }

  /// Elapsed startup time of the most recent \ref start call in milliseconds.
  double lastStartDurationMs() const { return lastStartDurationMs_; }

  /// Number of fixed simulation steps executed during the current (or last) play run.
  uint64_t stepCount() const { return loop_.stepCount(); }

private:
  struct KeptChange {
    enum class Kind : uint8_t {
      Name,
      Transform2D,
      Transform3D,
      ComponentProperty,
    };
    Kind kind = Kind::Transform3D;
    StableId entityId;
    std::string name;
    Transform2D transform2d;
    Transform3D transform3d;
    std::string componentName;
    std::string propertyName;
    json::JsonValue propertyValue;
  };

  EditorStatus instantiateWorldFromScene(const EditorScene& scene);
  void syncLiveSceneFromWorld();
  void runFixedStep(uint64_t stepIndex, const ActionFrame& frame);
  void upsertKeptChange(KeptChange change);

  std::shared_ptr<GameModule> module_;
  EditorPlayModeState state_ = EditorPlayModeState::Editing;
  GameLoopOptions loopOptions_;
  GameLoop loop_;
  SystemScheduler scheduler_;
  Rng rng_{0};
  InputMap inputMap_;
  InputState inputState_;
  std::unique_ptr<World> world_;
  EditorScene liveScene_;
  EditorScene prePlaySnapshot_;
  std::string prePlayCanonicalJson_;
  std::vector<StableId> prePlaySelection_;
  std::vector<KeptChange> keptChanges_;
  double lastStartDurationMs_ = 0.0;
};

}  // namespace donner::engine
