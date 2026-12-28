#include "donner/svg/renderer/RenderSnapshotFilters.h"

#include <variant>

#include "donner/svg/components/filter/FilterComponent.h"

namespace donner::svg::renderer_detail {

bool SnapshotsRecordFilters() {
  return true;
}

std::shared_ptr<const components::FilterGraph> CopyFilterGraphForReplay(
    const components::FilterGraph& graph) {
  auto copy = std::make_shared<components::FilterGraph>(graph);
  for (components::FilterNode& node : copy->nodes) {
    if (auto* image = std::get_if<components::filter_primitive::Image>(&node.primitive)) {
      image->svgSubDocument.reset();
      image->fragmentId = RcString();
    }
  }
  return copy;
}

void CopyComputedFilter(EntityHandle source, EntityHandle target) {
  if (const auto* filter = source.try_get<components::ComputedFilterComponent>()) {
    target.emplace<components::ComputedFilterComponent>(*filter);
  }
  if (source.all_of<components::FilterPrimitiveLimitExceededComponent>()) {
    target.emplace<components::FilterPrimitiveLimitExceededComponent>();
  }
}

}  // namespace donner::svg::renderer_detail
