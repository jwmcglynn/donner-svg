#include "donner/svg/renderer/RenderSnapshotFilters.h"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <variant>

#include "donner/svg/components/filter/FilterComponent.h"
#include "donner/svg/components/text/TextCopyBytes.h"

namespace donner::svg::renderer_detail {

bool SnapshotsRecordFilters() {
  return true;
}

std::size_t FilterGraphCopyBytes(const components::FilterGraph& graph) {
  using components::SaturatingAddCopyBytes;
  using components::SaturatingMulCopyBytes;
  std::size_t bytes = SaturatingAddCopyBytes(
      sizeof(components::FilterGraph),
      SaturatingMulCopyBytes(graph.nodes.size(), sizeof(components::FilterNode)));
  for (const components::FilterNode& node : graph.nodes) {
    bytes = SaturatingAddCopyBytes(
        bytes, SaturatingMulCopyBytes(node.inputs.size(), sizeof(components::FilterInput)));
    const std::uint64_t primitiveBytes = components::FilterPrimitivePayloadBytes(node.primitive);
    bytes = SaturatingAddCopyBytes(bytes,
                                   static_cast<std::size_t>(std::min<std::uint64_t>(
                                       primitiveBytes, std::numeric_limits<std::size_t>::max())));
    if (node.result) {
      bytes = SaturatingAddCopyBytes(bytes, node.result->size());
    }
  }
  return bytes;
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
