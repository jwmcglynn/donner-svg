#pragma once
/// @file

#include <cstddef>
#include <map>
#include <memory>
#include <span>
#include <vector>

#include "donner/base/EcsRegistry.h"
#include "donner/base/RcString.h"
#include "donner/base/Utils.h"
#include "donner/svg/components/shadow/ShadowBranch.h"
#include "donner/svg/graph/Reference.h"

namespace donner::svg::components {

/**
 * Aggregate budget bounding uncached `<mask>` URL resolutions and retained extra `<mask>` shadow
 * branch references during a render-tree rebuild.
 */
class MaskShadowBranchResourceBudget {
public:
  /// Maximum newly allocated extra `<mask>` branch references retained per rebuild pass.
  static constexpr std::size_t kMaximumExtraBranchRefs = 16 * 1024;
  /// Maximum uncached `<mask>` URL resolutions performed per rebuild pass.
  static constexpr std::size_t kMaximumMaskResolutions = 64 * 1024;

  /// Reset counters before a full render-tree rebuild while preserving any test-configured limits.
  void reset() {
    allocatedExtraRefs_ = 0;
    maskResolutions_ = 0;
    rejected_ = false;
  }

  /// Reserve one uncached `<mask>` URL resolution.
  [[nodiscard]] bool reserveResolution() {
    if (maskResolutions_ >= maxMaskResolutions_) {
      rejected_ = true;
      return false;
    }
    ++maskResolutions_;
    return true;
  }

  /// Reserve \p extraCount newly allocated extra `<mask>` branch references.
  [[nodiscard]] bool reserveExtraRefs(std::size_t extraCount) {
    if (extraCount > maxExtraBranchRefs_ - allocatedExtraRefs_) {
      rejected_ = true;
      return false;
    }
    allocatedExtraRefs_ += extraCount;
    return true;
  }

  /// Number of uncached `<mask>` URL resolutions admitted in the current rebuild.
  [[nodiscard]] std::size_t maskResolutions() const { return maskResolutions_; }
  /// Number of newly allocated extra `<mask>` branch references admitted in the current rebuild.
  [[nodiscard]] std::size_t allocatedExtraRefs() const { return allocatedExtraRefs_; }
  /// Whether either mask-branch limit was exceeded in the current rebuild.
  [[nodiscard]] bool rejected() const { return rejected_; }

  /// Override the uncached `<mask>` URL resolution limit for unit tests.
  void setMaxMaskResolutionsForTesting(std::size_t limit) { maxMaskResolutions_ = limit; }
  /// Override the extra `<mask>` branch reference limit for unit tests.
  void setMaxExtraBranchRefsForTesting(std::size_t limit) { maxExtraBranchRefs_ = limit; }

private:
  std::size_t maxExtraBranchRefs_ = kMaximumExtraBranchRefs;
  std::size_t maxMaskResolutions_ = kMaximumMaskResolutions;
  std::size_t allocatedExtraRefs_ = 0;
  std::size_t maskResolutions_ = 0;
  bool rejected_ = false;
};

/**
 * Defines an offscreen shadow tree attached to the current entity (the shadow host).
 *
 * An offscreen shadow tree is a tree of entities, outside of the main render tree, which are
 * rendered in the process of compositing the current entity. This is used for paint servers, which
 * can be instantiated for `fill` or `stroke` attributes.
 *
 * Supported shadow tree types are defined by \ref ShadowBranchType.
 */
class OffscreenShadowTreeComponent {
public:
  /// Default constructor.
  OffscreenShadowTreeComponent() = default;

  /**
   * Get the href attribute for the shadow tree target, e.g. "#otherEntity".
   *
   * @param branchType The branch type to get the href for.
   * @returns The href attribute, or \c std::nullopt if not set.
   */
  std::optional<RcString> branchHref(ShadowBranchType branchType) const {
    const auto it = branches_.find(branchType);
    if (it != branches_.end()) {
      return std::make_optional(it->second.href);
    } else {
      return std::nullopt;
    }
  }

  /**
   * Set the href attribute for the shadow tree target, which must be an element reference (e.g.
   * "#otherEntity"), replacing any href the branch already had.
   *
   * @param branchType The branch type to set the href for.
   * @param href The href attribute value.
   */
  void setBranchHref(ShadowBranchType branchType, const RcString& href) {
    assert(branchType != ShadowBranchType::Main);
    branches_.insert_or_assign(branchType, Reference(href));
  }

  /**
   * Remove the branch of the given type, if any, for a host that no longer references a target
   * through it.
   *
   * @param branchType The branch type to remove.
   */
  void clearBranch(ShadowBranchType branchType) { branches_.erase(branchType); }

  /**
   * Get the resolved entity for the target of the shadow tree, if the href was able to be resolved.
   *
   * @param registry The registry.
   * @param branchType The branch type to get the resolved entity for.
   * @returns The resolved entity, or \c std::nullopt if not set.
   */
  std::optional<ResolvedReference> branchTargetEntity(Registry& registry,
                                                      ShadowBranchType branchType) const {
    const auto it = branches_.find(branchType);
    if (it != branches_.end()) {
      return it->second.resolve(registry);
    } else {
      return std::nullopt;
    }
  }

  /**
   * Get the underlying map containing each branch and reference.
   */
  const std::map<ShadowBranchType, Reference>& branches() const { return branches_; }

  /// Set additional `<mask>` layer references beyond the primary `OffscreenMask` branch.
  void setExtraMaskBranches(std::shared_ptr<const std::vector<Reference>> refs) {
    extraMaskBranches_ = std::move(refs);
  }

  /// Remove any additional `<mask>` layer references.
  void clearExtraMaskBranches() { extraMaskBranches_.reset(); }

  /// Additional `<mask>` layer references beyond the primary `OffscreenMask` branch.
  [[nodiscard]] std::span<const Reference> extraMaskBranches() const UTILS_LIFETIME_BOUND {
    return extraMaskBranches_ ? std::span<const Reference>(*extraMaskBranches_)
                              : std::span<const Reference>{};
  }

  /// Shared immutable storage for additional `<mask>` layer references.
  [[nodiscard]] const std::shared_ptr<const std::vector<Reference>>& sharedExtraMaskBranches() const
      UTILS_LIFETIME_BOUND {
    return extraMaskBranches_;
  }

  /// Records whether resolving or allocating `<mask>` shadow branches exceeded resource budgets.
  void setMaskBranchesRejected(bool rejected) { maskBranchesRejected_ = rejected; }

  /// True if resolving or allocating `<mask>` shadow branches exceeded resource budgets and the
  /// host's mask must fail closed.
  [[nodiscard]] bool maskBranchesRejected() const { return maskBranchesRejected_; }

private:
  /// Contains all of the branches for this shadow tree.
  std::map<ShadowBranchType, Reference> branches_;
  /// Shared immutable additional `<mask>` references for multi-layer CSS masks.
  std::shared_ptr<const std::vector<Reference>> extraMaskBranches_;
  /// True when mask shadow-branch resolution or allocation exceeded its rebuild budget.
  bool maskBranchesRejected_ = false;
};

}  // namespace donner::svg::components
