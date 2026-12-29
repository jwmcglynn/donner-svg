#pragma once
/// @file
///
/// Tiny golden-image comparison helper for editor replay tests. Takes
/// a `RendererBitmap` (the format the render worker hands back) and
/// compares against a committed PNG on disk using `pixelmatch-cpp17`,
/// mirroring the threshold / diff conventions already in use by
/// `ImageComparisonTestFixture` in the renderer suite.
///
/// Supports the standard `UPDATE_GOLDEN_IMAGES_DIR=<workspace>` escape
/// hatch for regenerating goldens after intentional pixel-output
/// changes:
///
///   export UPDATE_GOLDEN_IMAGES_DIR=$(bazel info workspace)
///   bazel run //donner/editor/tests:rnr_replay_tests

#include <source_location>
#include <string_view>

#include "donner/svg/renderer/RendererImage.h"

namespace donner::editor::tests {

struct BitmapGoldenCompareParams {
  /// Per-pixel pixelmatch threshold (0.0 - 1.0). 0.02 matches the renderer suite's default.
  float threshold = 0.02f;
  /// Max number of pixels allowed to exceed `threshold` before the comparison fails.
  int maxMismatchedPixels = 100;
  /// When true, count AA pixels as mismatches (off by default, same
  /// as `ImageComparisonTestFixture`).
  bool includeAntiAliasing = false;
};

/// Strict identity pixelmatch parameters for new replay regressions.
[[nodiscard]] constexpr BitmapGoldenCompareParams PixelmatchIdentityParams() {
  return BitmapGoldenCompareParams{
      .threshold = 0.0f,
      .maxMismatchedPixels = 0,
      .includeAntiAliasing = true,
  };
}

/**
 * Explicitly-approved non-identity pixelmatch parameters.
 *
 * Use only for documented exceptions where identity comparison has
 * been reviewed and rejected.
 *
 * @param threshold Pixelmatch threshold.
 * @param maxMismatchedPixels Maximum number of mismatched pixels before failure.
 * @param includeAntiAliasing Whether anti-aliased pixels count as mismatches.
 */
[[nodiscard]] constexpr BitmapGoldenCompareParams ApprovedPixelToleranceParams(
    float threshold, int maxMismatchedPixels, bool includeAntiAliasing = false) {
  return BitmapGoldenCompareParams{
      .threshold = threshold,
      .maxMismatchedPixels = maxMismatchedPixels,
      .includeAntiAliasing = includeAntiAliasing,
  };
}

/// Compare `bitmap` to the PNG at `goldenPath`.
///
/// Adds gtest failures on size mismatch or too many divergent pixels.
/// When `UPDATE_GOLDEN_IMAGES_DIR` is set in the environment, writes
/// the current bitmap to `<UPDATE_GOLDEN_IMAGES_DIR>/<goldenPath>` and
/// returns without comparing.
///
/// `testLabel` appears in log output to distinguish checkpoints. On
/// mismatch, writes `actual_...`, `expected_...`, `diff_...`, and
/// `side_by_side_...` PNGs to `$TEST_UNDECLARED_OUTPUTS_DIR` (or `/tmp`)
/// so CI + local runs can inspect the divergence immediately.
void CompareBitmapToGolden(const svg::RendererBitmap& bitmap, std::string_view goldenPath,
                           std::string_view testLabel,
                           const BitmapGoldenCompareParams& params = {});

/// Compare two live bitmaps with pixelmatch. Use when the ground truth
/// comes from running another code path rather than a committed PNG.
///
/// On mismatch, writes `actual_<testLabel>.png`, `expected_<testLabel>.png`,
/// `diff_<testLabel>.png`, and `side_by_side_<testLabel>.png` to
/// `$TEST_UNDECLARED_OUTPUTS_DIR` (or `/tmp`) so a failing replay can
/// be inspected immediately. If `mismatchedPixels` is non-null, it receives the
/// pixelmatch count (-1 if bitmap dimensions or layout prevent comparison).
void CompareBitmapToBitmap(const svg::RendererBitmap& actual, const svg::RendererBitmap& expected,
                           std::string_view testLabel, const BitmapGoldenCompareParams& params = {},
                           int* mismatchedPixels = nullptr);

/// Counts the pixels in which \p actual and \p expected differ, by the comparison and parameters of
/// \ref PixelmatchIdentityParams. Use to require a difference, for example that an edit changes the
/// rendering: a difference is not a failure here, and no images are written for it.
///
/// Bitmaps that cannot be compared, because one is empty or inconsistent or their sizes differ,
/// add a gtest failure and return -1.
///
/// @param actual The bitmap under test.
/// @param expected The bitmap to compare it with.
/// @param testLabel Identifies the comparison in a failure message.
[[nodiscard]] int IdentityMismatchCount(const svg::RendererBitmap& actual,
                                        const svg::RendererBitmap& expected,
                                        std::string_view testLabel);

/// Requires more than \p pixels pixels to differ, by the count of \ref IdentityMismatchCount. Use
/// when a test requires a difference of some size. Fails at the caller's line if no more
/// than that differ, and then writes the images that \ref CompareBitmapToBitmap writes. Bitmaps
/// that cannot be compared fail as well, without images.
///
/// @param actual The bitmap under test.
/// @param expected The bitmap to compare it with.
/// @param testLabel Identifies the comparison in a failure message and in the image names.
/// @param pixels Number of differing pixels that is not enough.
/// @param caller Where the check was made; defaults to the call site.
void ExpectMismatchCountAbove(const svg::RendererBitmap& actual,
                              const svg::RendererBitmap& expected, std::string_view testLabel,
                              int pixels,
                              std::source_location caller = std::source_location::current());

/// Copies the \p size window of \p bitmap at \p origin, keeping its alpha convention. Use to
/// compare a render against the matching region of a larger oracle render.
/// @param bitmap Source bitmap; the window must lie inside it.
/// @param origin Top-left pixel of the window.
/// @param size Window size in pixels.
[[nodiscard]] svg::RendererBitmap CropBitmap(const svg::RendererBitmap& bitmap, Vector2i origin,
                                             Vector2i size);

}  // namespace donner::editor::tests
