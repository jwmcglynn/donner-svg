#pragma once
/// @file

#include <memory>

#include "donner/svg/renderer/RendererInterfaceFwd.h"
#include "donner/svg/renderer/RendererOptions.h"

namespace donner::svg {

/// @cond INTERNAL
/**
 * Create the renderer backend that the build selects. Exactly one of RendererTinySkiaBackend.cc and
 * RendererGeodeBackend.cc is linked, and each defines this function for its own backend.
 *
 * It returns the backend itself and not a wrapper that forwards to it. A wrapper that misses a
 * method silently falls back to the default in \ref RendererInterface, which for `drawBitmap` is
 * correct but slow.
 *
 * @param options Options of the renderer. Only the verbosity and the Geode device are used here;
 *   \ref Renderer sets the scheduler.
 */
std::unique_ptr<RendererInterface> CreateRendererImplementation(const RendererOptions& options);
/// @endcond

}  // namespace donner::svg
