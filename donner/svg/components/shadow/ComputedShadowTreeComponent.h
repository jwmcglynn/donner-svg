#pragma once
/// @file

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "donner/base/EcsRegistry.h"
#include "donner/base/Utils.h"
#include "donner/svg/components/shadow/ShadowBranch.h"

// TODO(jwmcglynn): Automatically delete ComputedShadowTreeComponent when ShadowTreeComponent is
// removed.

namespace donner::svg::components {

/**
 * An instantiated \ref ShadowTreeComponent, which points to the roots of parallel entity trees.
 *
 * This component attaches to the shadow host (where the tree is instantiated), and contains one or
 * more shadow trees. Each shadow tree is a tree of entities, which are all children of the shadow
 * host.
 *
 * Each entity in the shadow tree has a \ref ShadowEntityComponent attached.
 */
struct ComputedShadowTreeComponent {
  /// Default constructor.
  ComputedShadowTreeComponent() = default;

  /// Get the target element for the main branch root, or \c entt::null if there is no main branch.
  Entity mainLightRoot() const { return mainBranch ? mainBranch->lightTarget : entt::null; }

  /// Get the number of additional shadow trees (offscreen trees).
  size_t offscreenShadowCount() const { return branches.size(); }

  /**
   * Get the target element for the offscreen shadow tree.
   *
   * @param index The index of the offscreen shadow tree, must be less than \ref
   * offscreenShadowCount().
   */
  std::span<const Entity> offscreenShadowEntities(size_t index) const UTILS_LIFETIME_BOUND {
    assert(index < offscreenShadowCount());
    return std::span<const Entity>(branches[index].shadowEntities);
  }

  /**
   * Get the target element for the offscreen shadow tree.
   *
   * @param index The index of the offscreen shadow tree, must be less than \ref
   * offscreenShadowCount().
   */
  Entity offscreenShadowRoot(size_t index) const {
    assert(index < offscreenShadowCount());
    return branches[index].shadowRoot();
  }

  /**
   * Find the index of the offscreen shadow tree with the given branch type.
   *
   * @param branchType The branch type to search for.
   * @returns The index of the offscreen shadow tree, or \c std::nullopt if not found.
   */
  std::optional<size_t> findOffscreenShadow(ShadowBranchType branchType) const {
    for (size_t i = 0; i < offscreenShadowCount(); ++i) {
      if (branches[i].branchType == branchType) {
        return i;
      }
    }

    return std::nullopt;
  }

  /// Find the offscreen shadow tree matching both \p branchType and \p lightTarget.
  std::optional<size_t> findOffscreenShadow(ShadowBranchType branchType, Entity lightTarget) const {
    for (size_t i = 0; i < offscreenShadowCount(); ++i) {
      if (branches[i].branchType == branchType && branches[i].lightTarget == lightTarget) {
        return i;
      }
    }

    return std::nullopt;
  }

  /// Records whether a limit refused the tree of \p branchType, so that nothing was copied.
  void setRefused(ShadowBranchType branchType, bool refused) {
    const std::uint32_t bit = std::uint32_t{1} << static_cast<std::uint32_t>(branchType);
    refusedBranches_ = refused ? refusedBranches_ | bit : refusedBranches_ & ~bit;
  }

  /// Whether a limit refused the tree of \p branchType. The content of a tree that is missing for
  /// another reason, such as a reference to itself, is not lost.
  bool isRefused(ShadowBranchType branchType) const {
    return ((refusedBranches_ >> static_cast<std::uint32_t>(branchType)) & 1U) != 0;
  }

  /// Storage for a single shadow tree.
  struct BranchStorage {
    /// Which branch this storage belongs to, there may be only one instance of each type.
    ShadowBranchType branchType;
    /// The root of the "light" tree that this shadow tree reflects.
    Entity lightTarget;
    /// All of the entities in this shadow tree, in order of traversal.
    std::vector<Entity> shadowEntities;
    /// Reservation in \ref ShadowTreeResourceBudget charged for this branch, or 0 if none.
    std::uint64_t budgetReservationId = 0;

    /// The root of the shadow tree.
    Entity shadowRoot() const {
      if (!shadowEntities.empty()) {
        return shadowEntities.front();
      } else {
        return entt::null;
      }
    }
  };

  /// If set, points to main branch of the shadow tree, or \c std::nullopt if there is no main
  /// branch instantiated.
  std::optional<BranchStorage> mainBranch;

  /// Storage for additional shadow trees, such as \ref ShadowBranchType::OffscreenFill or
  /// \ref ShadowBranchType::OffscreenStroke.
  std::vector<BranchStorage> branches;

private:
  std::uint32_t refusedBranches_ = 0;  ///< One bit for each \ref ShadowBranchType.
};

}  // namespace donner::svg::components

DONNER_DECLARE_ECS_STORAGE_EXTERN(::donner::svg::components::ComputedShadowTreeComponent)
