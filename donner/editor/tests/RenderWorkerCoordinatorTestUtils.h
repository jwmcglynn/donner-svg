#pragma once
/// @file

#include "donner/editor/GlTextureCache.h"
#include "donner/editor/PresentationRenderScheduler.h"
#include "donner/editor/RenderCoordinator.h"
#include "donner/editor/tests/FramePresentationTestAccess.h"
#include "donner/editor/tests/RenderCoordinatorTestAccess.h"
#include "donner/editor/tests/RenderWorkerTestUtils.h"

namespace donner::editor {
namespace render_worker_test_support {

/// Consumes the coordinator's worker results until its worker is idle, as the editor's frame loop
/// does, under the shared stall guard.
/// @param coordinator Render coordinator driving the worker.
/// @param app Editor application state updated from completed results.
/// @param viewport Viewport state passed to result polling.
/// @param textures Texture cache receiving uploaded presentation tiles.
/// @return Whether the worker went idle before the stall guard expired.
inline bool DrainCoordinator(RenderCoordinator& coordinator, EditorApp& app,
                             const ViewportState& viewport, GlTextureCache& textures) {
  return PollUntil([&] { coordinator.pollRenderResult(app, viewport, textures); },
                   [&] { return !coordinator.renderWorker().isBusy(); });
}

}  // namespace render_worker_test_support

using render_worker_test_support::DrainCoordinator;

}  // namespace donner::editor
