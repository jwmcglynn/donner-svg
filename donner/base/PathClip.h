#pragma once
/// @file
/// Clip filled paths to a rectangle.

#include "donner/base/Box.h"
#include "donner/base/Path.h"

namespace donner {

/// Returns whether \p rect contains all points of \p path, so that \ref ClipPathToRect changes
/// nothing.
[[nodiscard]] bool RectContainsPath(const Box2d& rect, const Path& path);

/**
 * Clip a filled path to a rectangle.
 *
 * Inside the rectangle the result fills the same area as \p path, with either fill rule, and it
 * fills nothing outside. Where the path leaves the rectangle, the result follows the border. Curves
 * stay curves. Open subpaths are closed, as filling does, so do not stroke the result.
 *
 * The time and the size of the result grow linearly with the number of commands, unlike with
 * \ref ApplyPathBoolean.
 *
 * @param path Path to clip.
 * @param rect Rectangle to keep.
 * @return The clipped path, which is \p path itself if the rectangle contains all of its points,
 * and empty if nothing is left.
 */
[[nodiscard]] Path ClipPathToRect(const Path& path, const Box2d& rect);

}  // namespace donner
