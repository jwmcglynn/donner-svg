#pragma once
/// @file
/// Pluggable \ref GameModule interface implemented by games to run inside the Donner Engine
/// editor's Play Mode and register custom Inspector components.

#include <map>
#include <string>
#include <string_view>

#include "donner/engine/core/System.h"
#include "donner/engine/core/World.h"
#include "donner/engine/editor/EditorTypes.h"
#include "donner/engine/editor/SceneViewport.h"

namespace donner::engine {

/// Component attached to entities inside a play-mode \ref World carrying their authored JSON
/// properties from \ref EditorSceneEntity::components.
struct RuntimeSceneComponents {
  std::map<std::string, EditorPropertyMap> components;  //!< Components keyed by type name.

  /// Equality operator.
  bool operator==(const RuntimeSceneComponents&) const = default;
};

/**
 * Interface that a game implements and registers with \ref EditorPlayController so the editor
 * can inspect game components and run the game in Play Mode from a cloned scene.
 */
class GameModule {
public:
  virtual ~GameModule() = default;

  /// Human-readable module name shown in the editor console and status bar.
  virtual std::string_view name() const = 0;

  /// Registers the game's custom component descriptions (with names, ranges, and units) so the
  /// Inspector displays them automatically without game-specific UI code.
  virtual void registerComponents(ComponentRegistry& registry) { (void)registry; }

  /// Registers simulation systems into \p scheduler before \ref start is called.
  virtual void createSystems(SystemScheduler& scheduler) = 0;

  /// Called once right after the open scene is cloned into \p world and systems are attached.
  virtual void start(World& world, const EditorScene& clonedScene) {
    (void)world;
    (void)clonedScene;
  }

  /// Optional per-step hook invoked right after scheduled systems on each fixed step.
  virtual void step(World& world, const StepContext& context) {
    (void)world;
    (void)context;
  }

  /// Optional per-frame draw hook allowing the module to emit debug or runtime visuals.
  virtual void draw(const World& world, ISceneViewport& viewport) {
    (void)world;
    (void)viewport;
  }

  /// Called when leaving Play Mode before \p world is destroyed.
  virtual void stop(World& world) { (void)world; }
};

}  // namespace donner::engine
