#pragma once
/// @file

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

/**
 * Registry context with the reference boxes that the open \ref ScopedTransformReferenceBoxPass
 * has measured. It is empty while no pass is open.
 */
struct TransformReferenceBoxes {
  /// Boxes by element, without the stroke and with it. An element has an entry only for the box
  /// that its own `transform-box` names. An element without a box has one too.
  std::array<std::unordered_map<Entity, std::optional<Box2d>>, 2> byElement;
  int openPasses = 0;  ///< Passes that are open, one inside the other.
  /// Times a box was not available because it was just being measured.
  std::uint64_t refusals = 0;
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
      boxes() = TransformReferenceBoxes();
    }
  }

  ScopedTransformReferenceBoxPass(const ScopedTransformReferenceBoxPass&) = delete;
  ScopedTransformReferenceBoxPass& operator=(const ScopedTransformReferenceBoxPass&) = delete;

  /// The boxes measured so far.
  TransformReferenceBoxes& boxes() const { return registry_.ctx().get<TransformReferenceBoxes>(); }

  /// The boxes measured so far with (\p includeStroke) or without the stroke.
  std::unordered_map<Entity, std::optional<Box2d>>& boxes(bool includeStroke) const {
    return boxes().byElement[static_cast<std::size_t>(includeStroke)];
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
