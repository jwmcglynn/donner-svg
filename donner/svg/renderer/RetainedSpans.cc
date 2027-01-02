#include "donner/svg/renderer/RetainedSpans.h"

#include <algorithm>
#include <type_traits>
#include <variant>
#include <vector>

#include "donner/base/MathUtils.h"
#include "donner/svg/components/shape/ComputedPathComponent.h"

namespace donner::svg {

namespace {

/// Marks a registry as already carrying the invalidation listener. Lives in the registry's
/// context, so it goes away with the registry: a later registry allocated at the same address
/// correctly misses it and gets its own connection. Pointer identity alone cannot tell those
/// two cases apart.
struct RetainedSpanListenerInstalled {};

bool TransformsEqual(const Transform2d& lhs, const Transform2d& rhs) {
  return std::equal(std::begin(lhs.data), std::end(lhs.data), std::begin(rhs.data));
}

/// Drops an entity's retained coverage and returns the bytes it was charged.
std::size_t DropRetainedEntry(Registry& registry, Entity entity) {
  auto* entry = registry.try_get<RetainedSpansComponent>(entity);
  if (entry == nullptr) {
    return 0;
  }

  const std::size_t bytes = entry->chargedBytes;
  registry.remove<RetainedSpansComponent>(entity);
  return bytes;
}

/// Returns the heap a paint owns beyond the object itself, which for a gradient is its stops.
std::size_t PaintHeapBytes(const tiny_skia::Paint& paint) {
  return std::visit(
      [](const auto& shader) -> std::size_t {
        using ShaderType = std::decay_t<decltype(shader)>;
        if constexpr (std::is_same_v<ShaderType, tiny_skia::LinearGradient> ||
                      std::is_same_v<ShaderType, tiny_skia::RadialGradient> ||
                      std::is_same_v<ShaderType, tiny_skia::SweepGradient>) {
          return shader.base_.stopsByteSize();
        } else {
          return 0;
        }
      },
      paint.shader);
}

std::size_t SlotBytes(const RetainedSpanSlot& slot) {
  return slot.capture.spans().capacityBytes() + PaintHeapBytes(slot.key.paint) +
         PaintHeapBytes(slot.capture.paint());
}

void ReleaseBytes(RetainedSpanDocumentState& state, std::size_t bytes) {
  state.liveBytes -= std::min(state.liveBytes, bytes);
}

/// Drops an entity's retained coverage when its resolved path changes or goes away.
///
/// The resolved-path signals only fire when the geometry actually differs, so an idle
/// re-render leaves retained coverage intact, and any real outline change removes it before the
/// next draw can replay it.
void OnComputedPathChanged(Registry& registry, Entity entity) {
  const std::size_t bytes = DropRetainedEntry(registry, entity);
  if (bytes == 0) {
    return;
  }

  if (auto* state = registry.ctx().find<RetainedSpanDocumentState>()) {
    ReleaseBytes(*state, bytes);
  }
}

}  // namespace

std::size_t RetainedEntryBytes(const RetainedSpansComponent& entry) {
  return sizeof(RetainedSpansComponent) + SlotBytes(entry.fill) + SlotBytes(entry.stroke);
}

bool operator==(const RetainedSpanKey& lhs, const RetainedSpanKey& rhs) {
  return TransformsEqual(lhs.deviceFromLocal, rhs.deviceFromLocal) && lhs.paint == rhs.paint &&
         lhs.stroke == rhs.stroke && lhs.clipEpoch == rhs.clipEpoch &&
         lhs.surfaceSize == rhs.surfaceSize && lhs.fillRule == rhs.fillRule &&
         lhs.openDashSeam == rhs.openDashSeam && lhs.gapAtStart == rhs.gapAtStart;
}

void EnsureRetainedSpanInvalidationWired(Registry& registry) {
  if (registry.ctx().contains<RetainedSpanListenerInstalled>()) {
    return;
  }

  registry.ctx().emplace<RetainedSpanListenerInstalled>();
  // INVARIANT: Create the entry pool here, so that the listener can never be the first to use it.
  // The listener also runs inside destruction signals, while EnTT iterates over the pools.
  static_cast<void>(registry.storage<RetainedSpansComponent>());
  // INVARIANT: The connection outlives the renderer, so the listener must stay a free function
  // without captured state. It is released with the registry. Other caches listen to the same two
  // signals, so it must drop only its own component.
  registry.on_update<components::ComputedPathComponent>().connect<&OnComputedPathChanged>();
  registry.on_destroy<components::ComputedPathComponent>().connect<&OnComputedPathChanged>();
}

RetainedSpanDocumentState& RetainedSpanStateFor(Registry& registry, std::size_t budgetBytes) {
  // INVARIANT: This does not reset an existing state. EnTT returns the value the context has.
  RetainedSpanDocumentState& state = registry.ctx().emplace<RetainedSpanDocumentState>();
  if (state.budgetBytes != budgetBytes) {
    // INVARIANT: Enable retention again when the budget changes, or a document whose working set
    // did not fit the old budget never retains anything, even if it fits the new one.
    state.budgetBytes = budgetBytes;
    state.disabled = false;
  }
  return state;
}

void ClearRetainedSpans(Registry& registry) {
  // INVARIANT: A draw creates the document state before its first entry, so a document without the
  // state has no entries to clear.
  auto* state = registry.ctx().find<RetainedSpanDocumentState>();
  if (state == nullptr) {
    return;
  }

  registry.clear<RetainedSpansComponent>();
  state->liveBytes = 0;
}

void EvictRetainedSpansToBudget(Registry& registry, std::uint64_t currentFrame) {
  auto* state = registry.ctx().find<RetainedSpanDocumentState>();
  if (state == nullptr || state->liveBytes <= state->budgetBytes) {
    return;
  }

  /// An entry that this frame did not draw. An entry that it did draw is not a candidate, because
  /// the next frame would capture it again.
  struct Candidate {
    Entity entity;
    std::uint64_t lastUsedFrame;
    std::size_t bytes;
  };

  std::vector<Candidate> candidates;
  const auto view = registry.view<const RetainedSpansComponent>();
  candidates.reserve(view.size());
  std::size_t held = 0;
  for (const Entity entity : view) {
    const RetainedSpansComponent& entry = view.get<const RetainedSpansComponent>(entity);
    held += entry.chargedBytes;
    if (entry.lastUsedFrame >= currentFrame) {
      continue;
    }
    candidates.push_back(Candidate{entity, entry.lastUsedFrame, entry.chargedBytes});
  }

  // INVARIANT: Use the recount, not the running total. An entity can be destroyed without this
  // cache being told, and the total then includes memory that is already free. Without the recount,
  // entries are evicted or retention is disabled for no reason.
  state->liveBytes = held;
  if (state->liveBytes <= state->budgetBytes) {
    return;
  }

  donner::CompactSort(candidates.begin(), candidates.end(),
                      [](const Candidate& lhs, const Candidate& rhs) {
                        return lhs.lastUsedFrame < rhs.lastUsedFrame;
                      });

  for (const Candidate& candidate : candidates) {
    if (state->liveBytes <= state->budgetBytes) {
      return;
    }

    DropRetainedEntry(registry, candidate.entity);
    ReleaseBytes(*state, candidate.bytes);
    ++state->evictions;
  }

  if (state->liveBytes <= state->budgetBytes) {
    return;
  }

  // INVARIANT: Disable retention here. This frame drew every remaining entry, so the working set
  // does not fit. Keeping a part of it evicts and captures the same shapes every frame, which costs
  // more than not retaining at all.
  ClearRetainedSpans(registry);
  state->disabled = true;
}

}  // namespace donner::svg
