#pragma once
/// @file
/// Play-mode session over an authored Scene: cloned runtime World, pause/step/stop and keeping
/// chosen runtime values back into the authored Scene.

#include <cstdint>
#include <memory>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>

#include "donner/base/ParseResult.h"
#include "donner/base/Utils.h"
#include "donner/engine/core/GameLoop.h"
#include "donner/engine/core/InputMap.h"
#include "donner/engine/core/InputRecording.h"
#include "donner/engine/core/Rng.h"
#include "donner/engine/core/Scene.h"
#include "donner/engine/core/System.h"
#include "donner/engine/core/World.h"

namespace donner::engine {

/// Lifecycle state of a \ref PlaySession.
enum class PlayState : uint8_t {
  Stopped,  //!< Not playing; no runtime world exists.
  Running,  //!< Playing; \ref PlaySession::advance steps the simulation.
  Paused,   //!< Frozen; only \ref PlaySession::stepOnce advances the simulation.
};

/// Output as the enumerator name.
std::ostream& operator<<(std::ostream& os, PlayState state);

/// Which field of a live entity to copy back into the authored \ref Scene.
enum class KeepField : uint8_t {
  Name,               //!< Entity name.
  Transform2D,        //!< Local 2D transform.
  Transform3D,        //!< Local 3D transform.
  Component,          //!< One entire component in \ref SceneComponents.
  ComponentProperty,  //!< One property of one component in \ref SceneComponents.
};

/// Identifies a single live value to promote from play mode back to the authored \ref Scene.
struct KeepTarget {
  StableId entityId;                               //!< Stable ID of an entity in the scene.
  KeepField field = KeepField::ComponentProperty;  //!< Field to copy.
  std::string component;  //!< Component name (for Component and ComponentProperty).
  std::string property;   //!< Property name (for ComponentProperty).
};

/// Options for \ref PlaySession.
struct PlaySessionOptions {
  GameLoopOptions loop;                  //!< Fixed-step clock settings.
  SceneLimits sceneLimits;               //!< Limits enforced when cloning and instantiating.
  PrefabResolver prefabResolver;         //!< Optional resolver if the scene contains prefabs.
  std::vector<std::string> actionNames;  //!< Action names recorded into \ref InputRecording.
};

/**
 * Runs a \ref Scene in an isolated play-mode clone without mutating the authored scene.
 *
 * Pausing freezes the live \ref World so an inspector or editor can examine or tweak runtime
 * values. \ref keepChange copies one chosen runtime value back into the authored scene so it
 * survives \ref stop; all other runtime changes are discarded on stop.
 *
 * ```
 * PlaySession session(authoredScene);
 * session.systems().add(std::make_unique<MySystem>(), 100);
 * session.start(42);
 * session.advance(1.0 / 60.0, inputMap);
 * session.pause();
 * session.keepTransform2D(playerId);
 * session.stop();
 * ```
 */
class PlaySession {
public:
  /**
   * Creates a stopped session bound to \p authoredScene. The caller must keep \p authoredScene
   * alive for the lifetime of the session.
   *
   * @param authoredScene The source-of-truth scene edited outside play mode.
   * @param options Loop, scene limit and prefab options.
   */
  explicit PlaySession(Scene& authoredScene, PlaySessionOptions options = {});

  /// Current lifecycle state.
  PlayState state() const { return state_; }

  /// True while \ref state is Running or Paused.
  bool active() const { return state_ != PlayState::Stopped; }

  /// Systems run each simulation step. Register systems before calling \ref start.
  SystemScheduler& systems() UTILS_LIFETIME_BOUND { return systems_; }

  /// Systems scheduler (const).
  const SystemScheduler& systems() const UTILS_LIFETIME_BOUND { return systems_; }

  /**
   * Clones the authored scene into a fresh runtime \ref World, seeds \ref rng, attaches all
   * registered systems, and enters \ref PlayState::Running.
   *
   * @param seed Random seed for this run.
   */
  ParseResult<bool> start(uint64_t seed = 0);

  /// Pauses a running session. No-op when stopped or already paused.
  void pause();

  /// Resumes a paused session. No-op when stopped or already running.
  void resume();

  /// Destroys the runtime world and returns to \ref PlayState::Stopped.
  void stop();

  /**
   * Advances the session by \p elapsedSeconds of real time, sampling \p input once per fixed step.
   *
   * @param elapsedSeconds Wall-clock seconds since the last frame.
   * @param input Input map sampled for each fixed step.
   */
  FrameTiming advance(double elapsedSeconds, InputMap& input);

  /**
   * Advances the session by \p elapsedSeconds using a fixed \p frame for every step.
   *
   * @param elapsedSeconds Wall-clock seconds since the last frame.
   * @param frame Action frame supplied to each step.
   */
  FrameTiming advance(double elapsedSeconds, const ActionFrame& frame);

  /**
   * Runs exactly one simulation step immediately while paused (or running). Has no effect while
   * stopped.
   *
   * @param frame Action frame for this step.
   * @return True if a step ran.
   */
  bool stepOnce(const ActionFrame& frame = {});

  /**
   * Copies one live value from the play \ref World back into the authored \ref Scene.
   *
   * Fails closed if the session is stopped, if the entity does not exist in both the live world
   * and the authored scene, or if the requested component/property is missing.
   *
   * @param target Entity and field to copy.
   * @return True if the authored scene changed, false if it already had the same value, or an
   *   error diagnostic.
   */
  ParseResult<bool> keepChange(const KeepTarget& target);

  /// Convenience wrapper for keeping an entity's live name.
  ParseResult<bool> keepName(StableId entityId);

  /// Convenience wrapper for keeping an entity's live 2D transform.
  ParseResult<bool> keepTransform2D(StableId entityId);

  /// Convenience wrapper for keeping an entity's live 3D transform.
  ParseResult<bool> keepTransform3D(StableId entityId);

  /// Convenience wrapper for keeping one component from live \ref SceneComponents.
  ParseResult<bool> keepComponent(StableId entityId, std::string_view component);

  /// Convenience wrapper for keeping one property from live \ref SceneComponents.
  ParseResult<bool> keepComponentProperty(StableId entityId, std::string_view component,
                                          std::string_view property);

  /// Live play world, or nullptr when stopped.
  World* world() UTILS_LIFETIME_BOUND { return world_.get(); }

  /// Live play world (const), or nullptr when stopped.
  const World* world() const UTILS_LIFETIME_BOUND { return world_.get(); }

  /// Authored scene bound to this session.
  Scene& authoredScene() UTILS_LIFETIME_BOUND { return authoredScene_; }

  /// Authored scene (const).
  const Scene& authoredScene() const UTILS_LIFETIME_BOUND { return authoredScene_; }

  /// Fixed-step loop controlling simulation time.
  GameLoop& loop() UTILS_LIFETIME_BOUND { return loop_; }

  /// Fixed-step loop (const).
  const GameLoop& loop() const UTILS_LIFETIME_BOUND { return loop_; }

  /// Gameplay RNG for the active run.
  Rng& rng() UTILS_LIFETIME_BOUND { return rng_; }

  /// Input state as of the most recent step.
  const InputState& inputState() const UTILS_LIFETIME_BOUND { return inputState_; }

  /// Per-step input frames recorded during the current run.
  const InputRecording& recording() const UTILS_LIFETIME_BOUND { return recording_; }

  /// Deterministic state hash of the live world, or 0 when stopped.
  uint64_t stateHash() const;

private:
  void executeSingleStep(uint64_t stepIndex, const ActionFrame& frame);

  Scene& authoredScene_;
  PlaySessionOptions options_;
  SystemScheduler systems_;
  GameLoop loop_;
  Rng rng_{0};
  InputState inputState_;
  InputRecording recording_;
  std::unique_ptr<World> world_;
  PlayState state_ = PlayState::Stopped;
};

}  // namespace donner::engine
