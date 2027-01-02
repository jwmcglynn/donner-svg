#pragma once
/// @file

#include <string>

#include "donner/base/Expected.h"
#include "donner/engine/anim/AnimLimits.h"
#include "donner/engine/anim/Clip.h"
#include "donner/engine/anim/RigFormat.h"
#include "donner/svg/renderer/RendererImage.h"

namespace donner::engine {

/// Configuration for rendering a horizontal filmstrip of animation frames.
struct StripRenderOptions {
  int frameCount = 6;          ///< Number of frames side by side (clamped to `[1, 64]`).
  int frameWidth = 128;        ///< Width of each frame in pixels (clamped to `[16, 1024]`).
  int frameHeight = 128;       ///< Height of each frame in pixels (clamped to `[16, 1024]`).
  bool stepSprings = true;     ///< Whether to simulate springs across sampled timestamps.
  double springStepHz = 60.0;  ///< Fixed simulation rate used between sampled strip frames.
};

/// Renders \p rig in its current pose to an RGBA bitmap of \p width by \p height pixels.
[[nodiscard]] Expected<svg::RendererBitmap, AnimError> RenderRigPose(LoadedRig& rig, int width,
                                                                     int height);

/// Renders \p clip on \p rig as a horizontal strip of frames placed side by side.
[[nodiscard]] Expected<svg::RendererBitmap, AnimError> RenderClipStrip(
    LoadedRig& rig, const Clip& clip, const StripRenderOptions& options = {});

/// Writes an RGBA bitmap to disk as a PNG file.
[[nodiscard]] Expected<void, AnimError> WriteBitmapPng(const std::string& outputPath,
                                                       const svg::RendererBitmap& bitmap);

}  // namespace donner::engine
