#pragma once
/// @file
/// Playback scheduling and incremental frame advancement for animated GIF and WebP
/// `<image>` elements.

#include <cstddef>
#include <cstdint>
#include <optional>

#include "donner/base/EcsRegistry.h"

namespace donner::svg {
class ImageAnimation;
}  // namespace donner::svg

namespace donner::svg::components {

/// Default maximum decode work per draw call while catching up an animated image, counted by
/// \ref ImageAnimation::frameWorkBytes.
inline constexpr std::size_t kDefaultMaxGifDecodeBytesPerDraw = 64u * 1024u * 1024u;

/**
 * Convert a document timestamp in seconds to elapsed whole milliseconds using exact boundary
 * rounding, so `static_cast<double>(ms) / 1000.0` always maps back to at least `ms`.
 * Negative and non-finite timestamps map to 0.
 *
 * @param seconds Document time in seconds.
 * @return Elapsed whole milliseconds.
 */
std::uint64_t ElapsedGifMilliseconds(double seconds);

/**
 * Select the frame index of \p animation that should be displayed at \p seconds, considering only
 * the first \p playableFrameCount frames.
 *
 * Positive Netscape loop count `N` plays `N + 1` times and holds the last playable frame; `0`
 * loops forever; absent loop count plays once and holds the last playable frame.
 *
 * @param animation Indexed animation.
 * @param playableFrameCount Number of playable frames (`<= animation.frameCount()`).
 * @param seconds Document time in seconds.
 * @return Zero-based frame index to display.
 */
std::size_t SelectGifFrame(const ImageAnimation& animation, std::size_t playableFrameCount,
                           double seconds);

/**
 * Return the next strictly future document time in seconds when \p animation changes frame, or
 * `std::nullopt` when the animation is static or has reached its final held frame.
 *
 * @param animation Indexed animation.
 * @param playableFrameCount Number of playable frames (`<= animation.frameCount()`).
 * @param seconds Current document time in seconds.
 * @return Next transition timestamp in seconds, or `std::nullopt`.
 */
std::optional<double> NextGifFrameTime(const ImageAnimation& animation,
                                       std::size_t playableFrameCount, double seconds);

/**
 * Mark `DirtyFlagsComponent::ContentFrame` on every attached animated `<image>` whose target frame
 * at \p seconds differs from its currently displayed frame or that has not yet caught up.
 * Performs no pixel decoding and allocates no decoder.
 *
 * @param registry Document ECS registry.
 * @param seconds Document time in seconds.
 */
void MarkAnimatedImagesAtTime(Registry& registry, double seconds);

/**
 * Mark `DirtyFlagsComponent::ContentFrame` on every attached animated `<image>` that is not
 * currently displaying frame 0, after restarting document animations to time zero.
 *
 * @param registry Document ECS registry.
 */
void RestartAnimatedImages(Registry& registry);

/**
 * Advance every attached animated `<image>` toward its target frame at \p seconds, bounding the
 * decode work per image in this draw to \p maxDecodeBytesPerDraw while guaranteeing at least one
 * frame of progress per uncaught image.
 *
 * Images whose displayed pixels change are updated via `registry.patch<LoadedImageComponent>` so
 * renderer caches and GPU resident textures invalidate automatically.
 *
 * @param registry Document ECS registry.
 * @param seconds Current document time in seconds.
 * @param maxDecodeBytesPerDraw Per-image decode budget for this draw, counted by
 *   \ref ImageAnimation::frameWorkBytes.
 * @param markContentFrameDirty Whether to mark `DirtyFlagsComponent::ContentFrame` on changed
 *   images.
 * @return True if any image's pixels changed during this call.
 */
bool AdvanceAnimatedImagesForDraw(
    Registry& registry, double seconds,
    std::size_t maxDecodeBytesPerDraw = kDefaultMaxGifDecodeBytesPerDraw,
    bool markContentFrameDirty = true);

/**
 * Re-mark `DirtyFlagsComponent::ContentFrame` on any attached animated `<image>` whose per-draw
 * decode budget stopped before reaching its target frame, so callers see pending invalidation for
 * the next catch-up draw.
 *
 * @param registry Document ECS registry.
 */
void ReMarkUncaughtAnimatedImages(Registry& registry);

/**
 * Return the earliest next change time in seconds across all attached animated `<image>` elements.
 * Returns \p seconds immediately if any attached animated image is still catching up across draws.
 *
 * @param registry Document ECS registry.
 * @param seconds Current document time in seconds.
 * @return Next change time in seconds, or `std::nullopt` if no animated image will change.
 */
std::optional<double> NextAnimatedImageFrameTime(const Registry& registry, double seconds);

}  // namespace donner::svg::components
