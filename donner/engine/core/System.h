#pragma once
/// @file
/// Simulation systems and the scheduler that runs them in a fixed order.

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "donner/engine/core/InputMap.h"
#include "donner/engine/core/Rng.h"
#include "donner/engine/core/World.h"

namespace donner::engine {

/// Everything a system may read or use during one fixed step.
struct StepContext {
  uint64_t stepIndex = 0;             //!< Index of this step, from zero.
  double stepSeconds = 0.0;           //!< Length of the step in seconds.
  const InputState* input = nullptr;  //!< Action state for this step; never null while stepping.
  Rng* rng = nullptr;                 //!< Gameplay random numbers; never null while stepping.
};

/**
 * One piece of game logic that runs every fixed step, such as movement, collision or animation.
 *
 * Systems must be deterministic: their effect may depend only on the world, the step context and
 * their own state.
 */
class System {
public:
  virtual ~System() = default;

  /// Unique name, used to find, remove and report the system.
  virtual std::string_view name() const = 0;

  /// Called by \ref SystemScheduler::attach before the first step on a world, for example to
  /// register hashed components or create singleton entities.
  virtual void attach(World& world) { (void)world; }

  /// Advances the world by one fixed step.
  virtual void step(World& world, const StepContext& context) = 0;
};

/**
 * Runs systems in ascending order; systems with equal order run in the order they were added.
 *
 * ```
 * SystemScheduler systems;
 * systems.add(std::make_unique<MovementSystem>(), 100);
 * systems.add(std::make_unique<CollisionSystem>(), 200);
 * systems.step(world, context);
 * ```
 */
class SystemScheduler {
public:
  /// Most systems in one scheduler.
  static constexpr size_t kMaxSystems = 256;

  /**
   * Adds a system.
   *
   * @param system System to add; null is refused.
   * @param order Position in the run order, lower runs first.
   * @return False if the system is null, a system of the same name exists, or the scheduler is
   *   full.
   */
  bool add(std::unique_ptr<System> system, int order);

  /// Removes a system by name; returns false if there is none.
  bool remove(std::string_view name);

  /// Finds a system by name.
  System* find(std::string_view name) const;

  /// Names in run order.
  std::vector<std::string_view> runOrder() const;

  /// Calls \ref System::attach on every system.
  void attach(World& world);

  /// Runs one step of every system in order.
  void step(World& world, const StepContext& context);

private:
  struct Entry {
    int order = 0;
    uint64_t sequence = 0;
    std::unique_ptr<System> system;
  };

  std::vector<Entry> systems_;
  uint64_t nextSequence_ = 0;
};

}  // namespace donner::engine
