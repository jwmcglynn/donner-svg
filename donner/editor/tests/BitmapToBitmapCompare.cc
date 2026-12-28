#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <format>
#include <source_location>
#include <string>
#include <string_view>
#include <vector>

#include "donner/editor/tests/BitmapCompareCommon.h"
#include "donner/editor/tests/BitmapGoldenCompare.h"
#include "donner/svg/renderer/RendererImageIO.h"
#include "gtest/gtest.h"
#include "tools/svg_suite/ImageCompare.h"

namespace donner::editor::tests {

namespace {

/// Returns why the buffer of \p bitmap does not match its dimensions and row stride, or an empty
/// string when it does. \p name says in the message which bitmap it is.
std::string LayoutError(const svg::RendererBitmap& bitmap, std::string_view name) {
  if (bitmap.empty()) {
    return std::format("{} bitmap is empty", name);
  }
  const auto width = static_cast<std::size_t>(bitmap.dimensions.x);
  const auto height = static_cast<std::size_t>(bitmap.dimensions.y);
  if (bitmap.rowBytes % 4u != 0u) {
    return std::format("{} rowBytes must be RGBA-aligned, but is {}", name, bitmap.rowBytes);
  }
  if (bitmap.rowBytes / 4u < width) {
    return std::format("{} rowBytes is shorter than its width ({} bytes for {} pixels)", name,
                       bitmap.rowBytes, width);
  }
  if (bitmap.pixels.size() != bitmap.rowBytes * height) {
    return std::format(
        "{} bitmap size is inconsistent with rowBytes x height ({} bytes, not {} x {})", name,
        bitmap.pixels.size(), bitmap.rowBytes, height);
  }
  return {};
}

/// Returns the first \ref LayoutError of the two bitmaps, or an empty string when there is none.
std::string LayoutError(const svg::RendererBitmap& actual, const svg::RendererBitmap& expected) {
  std::string error = LayoutError(actual, "actual");
  return error.empty() ? LayoutError(expected, "expected") : error;
}

/// Compares two bitmaps of the same size, each without a \ref LayoutError, under \p params.
svg_suite::ComparisonResult ComparePixels(const svg::RendererBitmap& actual,
                                          const svg::RendererBitmap& expected,
                                          const BitmapGoldenCompareParams& params) {
  return svg_suite::CompareImages(
      {expected.dimensions.x, expected.dimensions.y, expected.rowBytes / 4u, expected.pixels},
      {actual.dimensions.x, actual.dimensions.y, actual.rowBytes / 4u, actual.pixels},
      {params.threshold, params.maxMismatchedPixels, params.includeAntiAliasing});
}

/// Writes the images of a failed comparison to the undeclared outputs of the test, and returns a
/// sentence with their paths. Without a \p diff, as for bitmaps of different sizes, it writes only
/// the bitmaps.
std::string WriteComparisonImages(const svg::RendererBitmap& actual,
                                  const svg::RendererBitmap& expected, std::string_view testLabel,
                                  const svg_suite::Image* diff) {
  const int width = actual.dimensions.x;
  const int height = actual.dimensions.y;
  const int expectedWidth = expected.dimensions.x;
  const int expectedHeight = expected.dimensions.y;
  const std::size_t strideInPixels = actual.rowBytes / 4u;
  const std::size_t expectedStrideInPixels = expected.rowBytes / 4u;

  const std::filesystem::path outDir = detail::DiffOutputDir();
  const std::string flat = detail::Flatten(testLabel);
  const auto actualPath = outDir / ("actual_" + flat + ".png");
  const auto expectedPath = outDir / ("expected_" + flat + ".png");
  const auto diffPath = outDir / ("diff_" + flat + ".png");
  const auto sideBySidePath = outDir / ("side_by_side_" + flat + ".png");
  const auto sideBySide =
      detail::BuildSideBySide(expected.pixels, expectedWidth, expectedHeight,
                              expectedStrideInPixels, actual.pixels, width, height, strideInPixels);
  svg::RendererImageIO::writeRgbaPixelsToPngFile(actualPath.string().c_str(), actual.pixels, width,
                                                 height, strideInPixels);
  svg::RendererImageIO::writeRgbaPixelsToPngFile(expectedPath.string().c_str(), expected.pixels,
                                                 expectedWidth, expectedHeight,
                                                 expectedStrideInPixels);
  if (diff != nullptr) {
    svg::RendererImageIO::writeRgbaPixelsToPngFile(diffPath.string().c_str(), diff->data, width,
                                                   height, diff->strideInPixels);
  }
  svg::RendererImageIO::writeRgbaPixelsToPngFile(
      sideBySidePath.string().c_str(), sideBySide, expectedWidth + width,
      std::max(expectedHeight, height), static_cast<std::size_t>(expectedWidth + width));
  return std::format("Actual: {}. Expected: {}.{} Side-by-side: {}", actualPath.string(),
                     expectedPath.string(),
                     diff != nullptr ? std::format(" Diff: {}.", diffPath.string()) : std::string(),
                     sideBySidePath.string());
}

/// Compares two bitmaps by identity. Returns why they cannot be compared in the error of the
/// result, with \p testLabel in front.
svg_suite::ComparisonResult CompareIdentity(const svg::RendererBitmap& actual,
                                            const svg::RendererBitmap& expected,
                                            std::string_view testLabel) {
  svg_suite::ComparisonResult result;
  result.error = LayoutError(actual, expected);
  if (result.error.empty() && actual.dimensions != expected.dimensions) {
    result.error =
        std::format("dimensions mismatch (actual={}x{}, expected={}x{})", actual.dimensions.x,
                    actual.dimensions.y, expected.dimensions.x, expected.dimensions.y);
  }
  if (result.error.empty()) {
    result = ComparePixels(actual, expected, PixelmatchIdentityParams());
  }
  if (!result.error.empty()) {
    result.error = std::format("[{}] {}", testLabel, result.error);
  }
  return result;
}

}  // namespace

void CompareBitmapToBitmap(const svg::RendererBitmap& actual, const svg::RendererBitmap& expected,
                           std::string_view testLabel, const BitmapGoldenCompareParams& params,
                           int* mismatchedPixels) {
  if (mismatchedPixels != nullptr) {
    *mismatchedPixels = -1;
  }
  const std::string layoutError = LayoutError(actual, expected);
  ASSERT_TRUE(layoutError.empty()) << "[" << testLabel << "] " << layoutError;

  if (actual.dimensions != expected.dimensions) {
    ADD_FAILURE() << "[" << testLabel << "] dimensions mismatch (actual=" << actual.dimensions.x
                  << "x" << actual.dimensions.y << ", expected=" << expected.dimensions.x << "x"
                  << expected.dimensions.y << "). "
                  << WriteComparisonImages(actual, expected, testLabel, /*diff=*/nullptr);
    return;
  }
  const svg_suite::ComparisonResult comparison = ComparePixels(actual, expected, params);
  ASSERT_TRUE(comparison.error.empty()) << "[" << testLabel << "] " << comparison.error;
  ASSERT_TRUE(comparison.mismatchedPixels.has_value());
  const int mismatched = *comparison.mismatchedPixels;
  if (mismatchedPixels != nullptr) {
    *mismatchedPixels = mismatched;
  }

  if (mismatched > params.maxMismatchedPixels) {
    ADD_FAILURE() << "[" << testLabel << "] " << mismatched
                  << " pixels differ (max allowed: " << params.maxMismatchedPixels << "). "
                  << WriteComparisonImages(actual, expected, testLabel, &*comparison.diff);
  } else {
    std::fprintf(stderr, "[%s] PASS bitmap-to-bitmap (%d px differ, max %d)\n",
                 std::string(testLabel).c_str(), mismatched, params.maxMismatchedPixels);
  }
}

int IdentityMismatchCount(const svg::RendererBitmap& actual, const svg::RendererBitmap& expected,
                          std::string_view testLabel) {
  const svg_suite::ComparisonResult comparison = CompareIdentity(actual, expected, testLabel);
  if (!comparison.mismatchedPixels.has_value()) {
    ADD_FAILURE() << comparison.error;
    return -1;
  }
  return *comparison.mismatchedPixels;
}

void ExpectMismatchCountAbove(const svg::RendererBitmap& actual,
                              const svg::RendererBitmap& expected, std::string_view testLabel,
                              int pixels, std::source_location caller) {
  const svg_suite::ComparisonResult comparison = CompareIdentity(actual, expected, testLabel);
  if (!comparison.mismatchedPixels.has_value()) {
    ADD_FAILURE_AT(caller.file_name(), caller.line()) << comparison.error;
    return;
  }
  if (*comparison.mismatchedPixels <= pixels) {
    ADD_FAILURE_AT(caller.file_name(), caller.line())
        << "[" << testLabel << "] " << *comparison.mismatchedPixels
        << " pixels differ, but more than " << pixels << " must. "
        << WriteComparisonImages(actual, expected, testLabel, &*comparison.diff);
  }
}

}  // namespace donner::editor::tests
