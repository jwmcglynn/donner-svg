#include "donner/engine/anim/RigPreviewRenderer.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "donner/svg/renderer/Renderer.h"
#include "donner/svg/renderer/RendererImageIO.h"

namespace donner::engine {
namespace {

constexpr int kMaxStripFrames = 64;
constexpr int kMinFrameDim = 16;
constexpr int kMaxFrameDim = 1024;

void BlitFrameIntoStrip(const svg::RendererBitmap& frame, int frameIndex, int frameWidth,
                        int frameHeight, svg::RendererBitmap& strip) {
  const int copyWidth = std::min(frameWidth, frame.dimensions.x);
  const int copyHeight = std::min(frameHeight, frame.dimensions.y);
  const std::size_t dstOffsetX =
      static_cast<std::size_t>(frameIndex) * static_cast<std::size_t>(frameWidth) * 4u;
  const std::size_t copyBytes = static_cast<std::size_t>(copyWidth) * 4u;

  for (int y = 0; y < copyHeight; ++y) {
    const std::size_t srcRow = static_cast<std::size_t>(y) * frame.rowBytes;
    const std::size_t dstRow = static_cast<std::size_t>(y) * strip.rowBytes + dstOffsetX;
    if (srcRow + copyBytes <= frame.pixels.size() && dstRow + copyBytes <= strip.pixels.size()) {
      std::memcpy(strip.pixels.data() + dstRow, frame.pixels.data() + srcRow, copyBytes);
    }
  }
}

void AdvanceRigToTime(LoadedRig& rig, const Clip& clip, double prevTime, double targetTime,
                      bool stepSprings, double stepHz) {
  if (!stepSprings || !(targetTime > prevTime)) {
    rig.skeleton.applyClipSample(clip.sample(targetTime));
    rig.skeleton.evaluateWorldPoses();
    if (stepSprings) {
      rig.skeleton.stepSprings(1.0 / std::max(1.0, stepHz));
    }
    return;
  }

  const double subDt = 1.0 / std::clamp(stepHz, 15.0, 240.0);
  const double delta = targetTime - prevTime;
  const int steps = std::clamp(static_cast<int>(std::ceil(delta / subDt)), 1, 120);
  const double dt = delta / static_cast<double>(steps);
  for (int s = 1; s <= steps; ++s) {
    const double t = prevTime + dt * static_cast<double>(s);
    rig.skeleton.applyClipSample(clip.sample(t));
    rig.skeleton.evaluateWorldPoses();
    rig.skeleton.stepSprings(dt);
  }
}

}  // namespace

Expected<svg::RendererBitmap, AnimError> RenderRigPose(LoadedRig& rig, int width, int height) {
  if (width < kMinFrameDim || height < kMinFrameDim || width > kMaxFrameDim ||
      height > kMaxFrameDim) {
    return Unexpected(
        AnimError{AnimErrorCode::InvalidValue, "Frame dimensions out of allowed range"});
  }
  rig.document.setCanvasSize(width, height);
  svg::Renderer renderer;
  renderer.draw(rig.document);
  svg::RendererBitmap bitmap = renderer.takeSnapshot();
  if (bitmap.empty()) {
    return Unexpected(AnimError{AnimErrorCode::InvalidValue, "Renderer returned an empty bitmap"});
  }
  return bitmap;
}

Expected<svg::RendererBitmap, AnimError> RenderClipStrip(LoadedRig& rig, const Clip& clip,
                                                         const StripRenderOptions& options) {
  const int frameCount = std::clamp(options.frameCount, 1, kMaxStripFrames);
  const int frameWidth = std::clamp(options.frameWidth, kMinFrameDim, kMaxFrameDim);
  const int frameHeight = std::clamp(options.frameHeight, kMinFrameDim, kMaxFrameDim);

  svg::RendererBitmap strip;
  strip.dimensions = Vector2i(frameCount * frameWidth, frameHeight);
  strip.rowBytes = static_cast<std::size_t>(strip.dimensions.x) * 4u;
  strip.pixels.assign(strip.rowBytes * static_cast<std::size_t>(strip.dimensions.y), 0u);
  strip.alphaType = svg::AlphaType::Unpremultiplied;

  const double duration = clip.effectiveDuration();
  rig.skeleton.resetToRestPose();
  rig.document.setCanvasSize(frameWidth, frameHeight);
  svg::Renderer renderer;

  double prevTime = 0.0;
  for (int i = 0; i < frameCount; ++i) {
    double sampleTime = 0.0;
    if (frameCount > 1 && duration > 0.0) {
      const double denom =
          clip.loop ? static_cast<double>(frameCount) : static_cast<double>(frameCount - 1);
      sampleTime = duration * (static_cast<double>(i) / denom);
    }

    AdvanceRigToTime(rig, clip, prevTime, sampleTime, options.stepSprings, options.springStepHz);
    prevTime = sampleTime;

    rig.skeleton.applyToDocument(rig.document);
    renderer.draw(rig.document);
    const svg::RendererBitmap frame = renderer.takeSnapshot();
    if (frame.empty()) {
      return Unexpected(
          AnimError{AnimErrorCode::InvalidValue, "Renderer produced an empty strip frame"});
    }
    BlitFrameIntoStrip(frame, i, frameWidth, frameHeight, strip);
  }
  return strip;
}

Expected<void, AnimError> WriteBitmapPng(const std::string& outputPath,
                                         const svg::RendererBitmap& bitmap) {
  if (outputPath.empty() || bitmap.empty()) {
    return Unexpected(
        AnimError{AnimErrorCode::InvalidValue, "Cannot write empty bitmap or empty output path"});
  }
  const std::size_t stridePixels = bitmap.rowBytes / 4u;
  if (!svg::RendererImageIO::writeRgbaPixelsToPngFile(outputPath.c_str(), bitmap.pixels,
                                                      bitmap.dimensions.x, bitmap.dimensions.y,
                                                      stridePixels)) {
    return Unexpected(
        AnimError{AnimErrorCode::InvalidValue, "Failed to write PNG file: " + outputPath});
  }
  return {};
}

}  // namespace donner::engine
