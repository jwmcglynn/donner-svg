#pragma once
/// @file

#include <cstddef>
#include <memory>

#include "donner/base/EcsRegistry.h"
#include "donner/svg/components/filter/FilterGraph.h"

/// What \ref donner::svg::RenderSnapshot needs to know about filters. A build without filters links
/// an implementation that records none.
namespace donner::svg::renderer_detail {

/// Whether snapshots of this build record filter layers.
bool SnapshotsRecordFilters();

/// Bytes that a copy of \p graph needs, for the limit on the filters of a snapshot. Zero when
/// snapshots do not record filters.
std::size_t FilterGraphCopyBytes(const components::FilterGraph& graph);

/**
 * Copy of \p graph that a snapshot can replay after its document is gone, or null when snapshots do
 * not record filters. The copy has no reference to a document: an image that was not prepared
 * during capture is unavailable to the replay.
 */
std::shared_ptr<const components::FilterGraph> CopyFilterGraphForReplay(
    const components::FilterGraph& graph);

/// Copies the computed state of the filter element \p source to \p target.
void CopyComputedFilter(EntityHandle source, EntityHandle target);

}  // namespace donner::svg::renderer_detail
