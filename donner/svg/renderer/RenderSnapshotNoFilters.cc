#include "donner/svg/renderer/RenderSnapshotFilters.h"

namespace donner::svg::renderer_detail {

bool SnapshotsRecordFilters() {
  return false;
}

std::size_t FilterGraphCopyBytes(const components::FilterGraph& /*graph*/) {
  return 0;
}

std::shared_ptr<const components::FilterGraph> CopyFilterGraphForReplay(
    const components::FilterGraph& /*graph*/) {
  return nullptr;
}

void CopyComputedFilter(EntityHandle /*source*/, EntityHandle /*target*/) {}

}  // namespace donner::svg::renderer_detail
