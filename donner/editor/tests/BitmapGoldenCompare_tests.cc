/// @file
/// Tests for the shared pixelmatch bitmap comparison helpers.

#include "donner/editor/tests/BitmapGoldenCompare.h"

#include <gmock/gmock.h>
#include <gtest/gtest-spi.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <filesystem>
#include <string>
#include <vector>

#include "donner/base/tests/ScopedEnvironmentVariable.h"
#include "donner/base/tests/TestTempDir.h"
#include "donner/editor/tests/BitmapCompareCommon.h"
#include "donner/svg/renderer/RendererInterface.h"

namespace donner::editor::tests {
namespace {

svg::RendererBitmap OpaqueWhiteBitmap() {
  svg::RendererBitmap bitmap;
  bitmap.dimensions = Vector2i(4, 4);
  bitmap.rowBytes = 4u * 4u;
  bitmap.pixels.assign(bitmap.rowBytes * 4u, 255u);
  bitmap.alphaType = svg::AlphaType::Unpremultiplied;
  return bitmap;
}

/// \ref OpaqueWhiteBitmap with two pixels in another color.
svg::RendererBitmap BitmapWithTwoChangedPixels() {
  svg::RendererBitmap bitmap = OpaqueWhiteBitmap();
  bitmap.pixels[0] = 0;
  bitmap.pixels[bitmap.rowBytes] = 0;
  return bitmap;
}

/// Points the undeclared outputs of a test at an empty directory of its own.
class BitmapCompareArtifactTest : public testing::Test {
protected:
  void SetUp() override {
    std::filesystem::remove_all(directory_);
    std::filesystem::create_directories(directory_);
  }

  /// Names of the files the comparisons of this test have written.
  std::vector<std::string> artifacts() const {
    std::vector<std::string> names;
    for (const auto& entry : std::filesystem::directory_iterator(directory_)) {
      names.push_back(entry.path().filename().string());
    }
    return names;
  }

private:
  std::filesystem::path directory_ =
      TestTempDir() / testing::UnitTest::GetInstance()->current_test_info()->name();
  ScopedEnvironmentVariable outputs_{"TEST_UNDECLARED_OUTPUTS_DIR", directory_.string().c_str()};
};

/// A bitmap whose buffer holds one row fewer than its dimensions and row stride describe.
svg::RendererBitmap TruncatedBitmap() {
  svg::RendererBitmap bitmap = OpaqueWhiteBitmap();
  bitmap.pixels.resize(bitmap.rowBytes * 3u);
  return bitmap;
}

/// A bitmap whose row stride holds two of its four pixels, with a buffer sized to that stride.
svg::RendererBitmap ShortStrideBitmap() {
  svg::RendererBitmap bitmap = OpaqueWhiteBitmap();
  bitmap.rowBytes = 2u * 4u;
  bitmap.pixels.resize(bitmap.rowBytes * 4u);
  return bitmap;
}

void CompareTruncatedActual() {
  CompareBitmapToBitmap(TruncatedBitmap(), OpaqueWhiteBitmap(), "truncated_actual",
                        PixelmatchIdentityParams());
}

void CompareTruncatedExpected() {
  CompareBitmapToBitmap(OpaqueWhiteBitmap(), TruncatedBitmap(), "truncated_expected",
                        PixelmatchIdentityParams());
}

void CompareShortStride() {
  CompareBitmapToBitmap(ShortStrideBitmap(), ShortStrideBitmap(), "short_stride",
                        PixelmatchIdentityParams());
}

TEST(BitmapGoldenCompareTest, IdenticalBitmapsReportNoMismatchedPixels) {
  int mismatched = -2;
  CompareBitmapToBitmap(OpaqueWhiteBitmap(), OpaqueWhiteBitmap(), "identical",
                        PixelmatchIdentityParams(), &mismatched);
  EXPECT_EQ(mismatched, 0);
}

// A test that requires a difference passes with it, so images of it would only cost every passing
// run their encoding, and the test runner the work it does for each undeclared output.
TEST_F(BitmapCompareArtifactTest, AnExpectedDifferenceIsCountedWithoutWritingImages) {
  EXPECT_THAT(IdentityMismatchCount(BitmapWithTwoChangedPixels(), OpaqueWhiteBitmap(), "changed"),
              testing::Eq(2));
  EXPECT_THAT(artifacts(), testing::IsEmpty());
}

TEST_F(BitmapCompareArtifactTest, AnUnexpectedDifferenceKeepsItsImages) {
  EXPECT_NONFATAL_FAILURE(CompareBitmapToBitmap(BitmapWithTwoChangedPixels(), OpaqueWhiteBitmap(),
                                                "changed", PixelmatchIdentityParams()),
                          "[changed] 2 pixels differ");
  EXPECT_THAT(artifacts(),
              testing::UnorderedElementsAre("actual_changed.png", "expected_changed.png",
                                            "diff_changed.png", "side_by_side_changed.png"));
}

TEST_F(BitmapCompareArtifactTest, ALargeEnoughDifferenceWritesNoImages) {
  ExpectMismatchCountAbove(BitmapWithTwoChangedPixels(), OpaqueWhiteBitmap(), "changed", 1);
  EXPECT_THAT(artifacts(), testing::IsEmpty());
}

TEST_F(BitmapCompareArtifactTest, ATooSmallDifferenceKeepsItsImages) {
  EXPECT_NONFATAL_FAILURE(
      ExpectMismatchCountAbove(BitmapWithTwoChangedPixels(), OpaqueWhiteBitmap(), "changed", 2),
      "[changed] 2 pixels differ, but more than 2 must");
  EXPECT_THAT(artifacts(),
              testing::UnorderedElementsAre("actual_changed.png", "expected_changed.png",
                                            "diff_changed.png", "side_by_side_changed.png"));
}

// A bitmap whose buffer or row stride does not match its dimensions cannot be compared, so the
// comparison must fail rather than report fewer mismatched pixels than the limit.
TEST(BitmapGoldenCompareTest, BitmapToBitmapFailsForATruncatedActualBitmap) {
  EXPECT_FATAL_FAILURE(CompareTruncatedActual(),
                       "[truncated_actual] actual bitmap size is inconsistent with rowBytes");
}

TEST(BitmapGoldenCompareTest, BitmapToBitmapFailsForATruncatedExpectedBitmap) {
  EXPECT_FATAL_FAILURE(CompareTruncatedExpected(),
                       "[truncated_expected] expected bitmap size is inconsistent with rowBytes");
}

TEST(BitmapGoldenCompareTest, BitmapToBitmapFailsForARowStrideShorterThanTheWidth) {
  EXPECT_FATAL_FAILURE(CompareShortStride(),
                       "[short_stride] actual rowBytes is shorter than its width");
}

// A test that requires a difference must not pass because one side cannot be compared.
TEST(BitmapGoldenCompareTest, IdentityMismatchCountFailsForBitmapsItCannotCompare) {
  int count = 0;
  EXPECT_NONFATAL_FAILURE(
      count = IdentityMismatchCount(TruncatedBitmap(), OpaqueWhiteBitmap(), "truncated"),
      "[truncated] actual bitmap size is inconsistent with rowBytes");
  EXPECT_THAT(count, testing::Eq(-1));

  EXPECT_NONFATAL_FAILURE(
      count = IdentityMismatchCount(OpaqueWhiteBitmap(), svg::RendererBitmap(), "empty"),
      "[empty] expected bitmap is empty");
  EXPECT_THAT(count, testing::Eq(-1));

  svg::RendererBitmap shorter = TruncatedBitmap();
  shorter.dimensions.y = 3;
  EXPECT_NONFATAL_FAILURE(count = IdentityMismatchCount(OpaqueWhiteBitmap(), shorter, "sizes"),
                          "[sizes] dimensions mismatch (actual=4x4, expected=4x3)");
  EXPECT_THAT(count, testing::Eq(-1));
}

TEST(BitmapGoldenCompareTest, ExpectMismatchCountAboveFailsForBitmapsItCannotCompare) {
  EXPECT_NONFATAL_FAILURE(
      ExpectMismatchCountAbove(OpaqueWhiteBitmap(), svg::RendererBitmap(), "empty", 0),
      "[empty] expected bitmap is empty");
}

TEST(BitmapGoldenCompareTest, FlattenSanitizesDisallowedArtifactCharactersAndCapsLength) {
  EXPECT_EQ(detail::Flatten(""), "");
  EXPECT_EQ(detail::Flatten("dir/sub\\case.png"), "dir_sub_case.png");
  EXPECT_EQ(detail::Flatten("normal_case-1.2.png"), "normal_case-1.2.png");
  EXPECT_EQ(detail::Flatten(R"(<svg id="s" width="30:10" | * ? >)"
                            "\r\n"),
            "_svg_id__s__width__30_10___________");
  EXPECT_EQ(detail::Flatten(std::string_view("\x80\xff", 2)), "__");

  const std::string exact(128, 'a');
  EXPECT_EQ(detail::Flatten(exact), exact);

  const std::string overByOne = std::string(125, 'a') + ".png";
  const std::string truncated = detail::Flatten(overByOne);
  EXPECT_EQ(truncated.size(), 128u);
  EXPECT_THAT(truncated, testing::EndsWith(".png"));
  EXPECT_EQ(truncated, detail::Flatten(overByOne));

  const std::string sharedTail = std::string(140, 'x') + ".png";
  const std::string first = detail::Flatten("a" + sharedTail);
  const std::string second = detail::Flatten("b" + sharedTail);
  EXPECT_EQ(first.size(), 128u);
  EXPECT_EQ(second.size(), 128u);
  EXPECT_THAT(first, testing::EndsWith(".png"));
  EXPECT_THAT(second, testing::EndsWith(".png"));
  EXPECT_NE(first, second);
}

}  // namespace
}  // namespace donner::editor::tests
