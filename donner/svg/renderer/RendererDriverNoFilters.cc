/// @file
/// The filter functions of \ref donner::svg::RendererDriver for a build without filters. The render
/// tree of such a build has no instance with a filter, so there is nothing to prepare or push.
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "donner/svg/renderer/RendererDriver.h"
#include "donner/svg/renderer/RendererDriverInternal.h"

namespace donner::svg {

namespace renderer_detail {

std::vector<Entity> CollectOffscreenFeImageShadowEntities(Registry& /*registry*/) {
  return {};
}

bool RootBackgroundIsBelowFilter(Registry& /*registry*/,
                                 const components::RenderingInstanceComponent& /*instance*/) {
  return false;
}

FilterOutputBounds BoundFilterOutput(Registry& /*registry*/, Entity /*entity*/,
                                     const components::RenderingInstanceComponent& /*instance*/,
                                     const FilterObjectBoundsSource& /*objectBounds*/) {
  return {.unknownReason = "filter (not in this build)"};
}

}  // namespace renderer_detail

std::shared_ptr<RendererDriver::FilterState> RendererDriver::CreateFilterState(
    RendererInterface& /*renderer*/) {
  return nullptr;
}

void RendererDriver::prepareFilterGraphs(Registry& /*registry*/,
                                         std::span<const Entity> /*entities*/) {}

std::optional<std::size_t> RendererDriver::preparedFilterStageCount(Entity /*entity*/) const {
  return std::nullopt;
}

void RendererDriver::addPreparedFilterRegions(Entity /*entity*/,
                                              const Transform2d& /*surfaceFromEntity*/,
                                              Box2d& /*bounds*/) const {}

components::FilterStandardInputUsage RendererDriver::preparedFilterInputs(Entity /*entity*/) const {
  return {};
}

bool RendererDriver::preparedFilterLostContent(
    Registry& /*registry*/, Entity /*entity*/,
    const components::RenderingInstanceComponent& /*instance*/) {
  return false;
}

std::uint64_t RendererDriver::preparedFilterReplayWork(Entity /*entity*/) const {
  return 0;
}

void RendererDriver::pushFilterStages(Entity /*entity*/, const Transform2d& /*surfaceFromEntity*/,
                                      std::uint32_t /*elementLayers*/) {}

void RendererDriver::popFilterStages(std::size_t /*count*/) {}

void RendererDriver::clearPreparedFilters() {}

RendererFilterPreparationBudget* RendererDriver::activeFilterBudget() const {
  return nullptr;
}

bool RendererDriver::resetOwnedFilterBudget() {
  return renderer_.filterPreparationBudget() == nullptr;
}

void RendererDriver::shareFilterObservations(RendererDriver& /*nested*/) const {}

std::shared_ptr<void> RendererDriver::suspendFilters() {
  return nullptr;
}

void RendererDriver::syncFilterPreparationStats() {}

bool RendererDriver::beginPreparedFilterImageCacheWrites() {
  return false;
}

void RendererDriver::finishPreparedFilterImageCacheWrites(bool /*commit*/,
                                                          bool /*ownsCacheWrites*/) {}

void RendererDriver::observePreparedFilterImageDocument(
    const std::weak_ptr<const void>& /*document*/) {}

std::optional<Box2d> RendererDriver::filterObjectBounds(
    Registry& /*registry*/, Entity /*entity*/,
    const components::RenderingInstanceComponent& /*instance*/) {
  return std::nullopt;
}

}  // namespace donner::svg
