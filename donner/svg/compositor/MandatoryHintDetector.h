#pragma once
/// @file

#include <cstdint>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

#include "donner/base/EcsRegistry.h"
#include "donner/svg/compositor/ScopedCompositorHint.h"

namespace donner::svg::components {
struct RenderingInstanceComponent;
}  // namespace donner::svg::components

namespace donner::svg::compositor {

/**
 * Which mandatory-compositing signals `MandatoryHintDetector` acts on.
 *
 * Every signal is handled correctly by the renderer driver's inline
 * `pushClip` / `pushMask` / `pushFilterLayer` path when no hint is published
 * (that inline path is what entities under compositing-breaking ancestors
 * already use), so narrowing the scope trades retained-layer caching for
 * re-render cost without changing pixels.
 *
 * An inline blend mode needs everything below it in the same raster. In
 * `FilterOnly`, `CompositorController` therefore gives no layer to content
 * below such an element; see `MandatoryHintDetector::lastBackdropBlendDrawOrder`.
 */
enum class MandatoryHintScope : uint8_t {
  /// Publish hints for every signal: `isolatedLayer` (opacity < 1,
  /// mix-blend-mode, isolation: isolate), filter, and mask.
  All,
  /// Publish hints only for `resolvedFilter.has_value()`. Filters dominate
  /// re-render cost; opacity groups, blend modes, and masks render inline.
  /// A filter nested under an inline isolation ancestor is NOT promoted
  /// either (extracting it would split the ancestor's isolation group); it
  /// renders fully inline instead.
  FilterOnly,
};

/**
 * Stats produced by `MandatoryHintDetector::reconcile()`. Tests inspect these to
 * verify that the detector published / dropped the right number of hints on a
 * given pass.
 */
struct MandatoryHintDetectorStats {
  /// Number of entities visited with a `RenderingInstanceComponent` this call.
  uint32_t candidatesEvaluated = 0;
  /// Number of `Mandatory` hints newly published this call.
  uint32_t hintsPublished = 0;
  /// Number of hints removed this call because the entity no longer qualifies
  /// (signal cleared) or was destroyed.
  uint32_t hintsDropped = 0;
  /// Post-reconcile size of the internal hint map: the number of `Mandatory`
  /// hints currently held by the detector after this call. Reflects the
  /// steady-state, not the delta.
  uint32_t hintsActive = 0;
};

/**
 * Subsystem that publishes `Mandatory` `CompositorHint` entries for SVG
 * features that force isolated compositing.
 *
 * Under `MandatoryHintScope::All` (the default), a `RenderingInstanceComponent`
 * qualifies for a mandatory hint when any of the following is true:
 *   - `isolatedLayer == true` (covers `opacity < 1`, `mix-blend-mode`,
 *     `isolation: isolate`).
 *   - `resolvedFilter.has_value()` (SVG `filter`).
 *   - `mask.has_value()` (SVG `mask`).
 *
 * Under `MandatoryHintScope::FilterOnly`, only the filter signal qualifies;
 * the other signals render through the driver's inline isolation path. The
 * detector then also finds the last element that blends with the content below
 * it, because no layer may lie below that element.
 *
 * Other fallback-inducing features (`clipPath`, markers, external paint
 * servers) intentionally do NOT force a mandatory promotion - that's the
 * narrower classification handled by `CompositorController::detectFallbackReasons`.
 *
 * The detector owns one `ScopedCompositorHint` per currently-qualifying entity.
 * `reconcile()` diffs the current qualifying set against the held hints so that
 * running it twice in a row on an unchanged registry is a no-op.
 *
 * Non-copyable; movable. The internal hint map is movable and moves preserve
 * the scoped hints (moved-from handles are inert per `ScopedCompositorHint`'s
 * RAII contract).
 */
class MandatoryHintDetector {
public:
  /// Default constructor. Acts on every mandatory signal (`MandatoryHintScope::All`).
  MandatoryHintDetector() = default;

  /// Construct with an explicit signal scope. See `MandatoryHintScope`.
  explicit MandatoryHintDetector(MandatoryHintScope scope) : scope_(scope) {}

  /// Destructor. Drops all outstanding hints via `ScopedCompositorHint` RAII.
  ~MandatoryHintDetector() = default;

  MandatoryHintDetector(const MandatoryHintDetector&) = delete;
  MandatoryHintDetector& operator=(const MandatoryHintDetector&) = delete;

  /// Transfer held mandatory hints and their cleanup ownership.
  MandatoryHintDetector(MandatoryHintDetector&&) noexcept = default;
  /// Replace this detector's hint ownership with another's.
  /// @param other Detector whose hints are transferred.
  MandatoryHintDetector& operator=(MandatoryHintDetector&& other) noexcept = default;

  /**
   * Walk all entities with `RenderingInstanceComponent`; publish a `Mandatory`
   * hint on each entity whose instance exhibits a mandatory-compositing feature
   * (opacity < 1, filter, mask, mix-blend-mode, isolation) and drop hints for
   * entities that no longer qualify. Idempotent: running `reconcile` twice in
   * a row with no ECS changes produces no hint churn.
   *
   * @param registry Registry to inspect.
   */
  void reconcile(Registry& registry);

  /// Drop all held hints. Callers use this when the registry is being reset
  /// (e.g. `CompositorController::resetAllLayers`) so stale hints don't
  /// linger into the rebuilt document. Also forgets `lastBackdropBlendDrawOrder()`.
  void clear() {
    hints_.clear();
    lastBackdropBlendDrawOrder_.reset();
  }

  /// Defuse every outstanding hint's registry pointer, then drop them.
  /// Used from `CompositorController::resetAllLayers` when the underlying
  /// document has been replaced in place - the old Registry was destroyed
  /// and a new one constructed at the same storage address, so the hints'
  /// cached `Registry*` now points at a live object that knows nothing
  /// about the old entity IDs. Running `~ScopedCompositorHint` normally
  /// would call `registry.valid(old_entity)` and SIGSEGV inside entt's
  /// sparse-set lookup. The old `CompositorHintComponent`s went down with
  /// the old entity space, so there's nothing to clean up; just stop the
  /// dtors from touching the rebuilt registry.
  void releaseAllHintsNoClean() {
    for (auto& [entity, hint] : hints_) {
      hint.release();
    }
    clear();
  }

  /// Draw order, at the last `reconcile()`, of the last element that blends with content outside
  /// its parent groups. A layer at or before it would hide content from that element. Always
  /// `std::nullopt` in \ref MandatoryHintScope::All, where such an element has a layer itself.
  [[nodiscard]] std::optional<int> lastBackdropBlendDrawOrder() const {
    return lastBackdropBlendDrawOrder_;
  }

  /// Stats from the most recent `reconcile()` call. Zeroed on entry.
  [[nodiscard]] const MandatoryHintDetectorStats& stats() const { return stats_; }

private:
  /// Returns true if the given rendering instance exhibits a
  /// mandatory-compositing signal covered by @p scope.
  [[nodiscard]] static bool qualifies(const components::RenderingInstanceComponent& instance,
                                      MandatoryHintScope scope);

  /// Returns true if @p entity must have a layer: it qualifies and can be drawn by itself.
  /// @p drawnContent is the result of `DrawnContentDrawOrders`.
  [[nodiscard]] bool needsLayer(Registry& registry, Entity entity,
                                const components::RenderingInstanceComponent& instance,
                                const std::vector<std::pair<int, int>>& drawnContent) const;

  /// Which signals publish hints. Fixed at construction; a consumer that
  /// changes scope reconstructs its compositor.
  MandatoryHintScope scope_ = MandatoryHintScope::All;

  /// One scoped `Mandatory` hint per currently-qualifying entity.
  std::unordered_map<Entity, ScopedCompositorHint> hints_;

  /// See \ref lastBackdropBlendDrawOrder.
  std::optional<int> lastBackdropBlendDrawOrder_;

  MandatoryHintDetectorStats stats_;
};

}  // namespace donner::svg::compositor
