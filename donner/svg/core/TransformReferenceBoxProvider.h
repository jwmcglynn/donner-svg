#pragma once
/// @file

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <unordered_map>

#include "donner/base/Box.h"
#include "donner/base/EcsRegistry.h"

namespace donner::svg {

/**
 * Registry context callback that computes an element's local object bounding box (`fill-box`) or
 * stroke bounding box (`stroke-box`) in the element's own coordinate space before its `transform`
 * is applied.
 *
 * Registered on `Registry::ctx()` by `ShapeSystem` so `LayoutSystem` can resolve `transform-box`
 * without taking a build dependency on `ShapeSystem` or `TextEngine`.
 */
struct TransformReferenceBoxProvider {
  using ResolveFn = std::optional<Box2d> (*)(Registry&, Entity, bool includeStroke);

  ResolveFn resolve = nullptr;  ///< Resolves the element's local fill-box or stroke-box.
};

/// The reference box of an element, measured from its content.
struct TransformReferenceBox {
  /// The box, or none if nothing contributes to it or if measuring it exceeded a visit limit.
  std::optional<Box2d> box;
  /// Elements visited by this box's own walk.
  std::size_t ownVisits = 0;
  /// Elements visited to measure this box and every transform reference box inside its content.
  std::size_t visits = 0;
  /// Whether this box or one inside its content exceeded the per-box visit limit, or was cut off
  /// by the per-pass visit limit during this pass.
  bool limitExceeded = false;
};

/**
 * Registry context with the reference boxes that the open \ref ScopedTransformReferenceBoxPass
 * has measured. There are none while no pass is open.
 */
struct TransformReferenceBoxes {
  // INVARIANT: Each measured box records its own walk and cumulative descendant visits so the
  // per-box cutoff depends on the content alone, not on which element is queried first. The
  // per-pass limit is the exception: once a pass exhausts its visit allowance across disjoint
  // subtrees, later boxes in that pass fail and are remembered as failed for the rest of the pass.
  /// Repeated visits allowed per element of a box's own walk or of the document.
  static constexpr std::size_t kRepeatedVisitMultiplier = 4;
  /// Base repeated-visit allowance for nested boxes inside one transform reference box, added to
  /// \ref kRepeatedVisitMultiplier times the box's own walk.
  static constexpr std::size_t kMaximumVisits = 65'536;
  /// Base visit allowance across one pass, added to \ref kRepeatedVisitMultiplier times the
  /// document's element count, bounding disjoint nested subtrees.
  static constexpr std::size_t kMaximumPassVisits = 4 * kMaximumVisits;

  /// Boxes by element, without the stroke and with it. An element has an entry only for the box
  /// that its own `transform-box` names. An element without a box has one too.
  std::array<std::unordered_map<Entity, TransformReferenceBox>, 2> byElement;
  int openPasses = 0;          ///< Passes that are open, one inside the other.
  std::size_t passVisits = 0;  ///< Element visits performed during the open pass.
  /// Base per-box visit limit used for this document; tests may lower it.
  std::size_t maximumVisits = kMaximumVisits;
  /// Base per-pass visit limit used for this document; tests may lower it.
  std::size_t maximumPassVisits = kMaximumPassVisits;
  /// Times a box was not available because it was just being measured.
  std::uint64_t refusals = 0;
  /// Whether a box was omitted because of the visit limit since the last full layout.
  bool limitExceeded = false;
  bool limitReported = false;  ///< Whether the document has a warning for that already.
};

/**
 * A pass over a document in which no element changes, so that each reference box has to be measured
 * only once. The box of a group depends on the transforms of the groups in it, and so on their
 * boxes. A pass inside another one shares its boxes. The end of the outermost pass drops them.
 *
 * Do not keep a pass open around an edit, a frame or a bounding box query. These change components.
 */
class ScopedTransformReferenceBoxPass {
public:
  /// Opens a pass. @param registry Document storage, which has to live longer than the pass.
  explicit ScopedTransformReferenceBoxPass(Registry& registry) : registry_(registry) {
    if (!registry.ctx().contains<TransformReferenceBoxes>()) {
      registry.ctx().emplace<TransformReferenceBoxes>();
    }
    ++boxes().openPasses;
  }

  /// Closes the pass.
  ~ScopedTransformReferenceBoxPass() {
    if (--boxes().openPasses == 0) {
      boxes().byElement = {};
      boxes().passVisits = 0;
      boxes().refusals = 0;
    }
  }

  ScopedTransformReferenceBoxPass(const ScopedTransformReferenceBoxPass&) = delete;
  ScopedTransformReferenceBoxPass& operator=(const ScopedTransformReferenceBoxPass&) = delete;

  /// The boxes measured so far.
  TransformReferenceBoxes& boxes() const { return registry_.ctx().get<TransformReferenceBoxes>(); }

  /// The boxes measured so far with (\p includeStroke) or without the stroke.
  std::unordered_map<Entity, TransformReferenceBox>& boxes(bool includeStroke) const {
    return boxes().byElement[static_cast<std::size_t>(includeStroke)];
  }

  /// The box measurement recorded for \p element in this pass, if its transform depended on one.
  std::optional<TransformReferenceBox> boxOf(Entity element) const {
    std::optional<TransformReferenceBox> result;
    for (const auto& measured : boxes().byElement) {
      if (const auto it = measured.find(element); it != measured.end()) {
        if (!result) {
          result = it->second;
        } else {
          result->ownVisits = std::min(result->ownVisits, it->second.ownVisits);
          result->visits = std::max(result->visits, it->second.visits);
          result->limitExceeded = result->limitExceeded || it->second.limitExceeded;
        }
      }
    }
    return result;
  }

  /// Drops the boxes of \p element, because its content changed inside the pass. The caller also
  /// has to drop those of the elements around it. @param element Element with a changed content.
  void forgetBoxesOf(Entity element) const {
    for (auto& measured : boxes().byElement) {
      measured.erase(element);
    }
  }

private:
  Registry& registry_;
};

}  // namespace donner::svg
