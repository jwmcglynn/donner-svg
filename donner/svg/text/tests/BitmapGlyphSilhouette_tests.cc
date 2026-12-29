#include "donner/svg/text/BitmapGlyphSilhouette.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "donner/base/FillRule.h"
#include "donner/base/Path.h"
#include "donner/base/Vector2.h"

namespace donner::svg {
namespace {

using testing::ElementsAre;
using testing::ElementsAreArray;
using testing::Optional;
using testing::Property;

constexpr std::size_t kUnlimited = std::numeric_limits<std::size_t>::max();

/// A bitmap whose texels are '#' for opaque, '+' for the least visible alpha and '.' for fully
/// transparent.
TextBackend::BitmapGlyph Bitmap(const std::vector<std::string_view>& rows) {
  TextBackend::BitmapGlyph bitmap;
  bitmap.height = static_cast<int>(rows.size());
  bitmap.width = rows.empty() ? 0 : static_cast<int>(rows.front().size());
  for (const std::string_view row : rows) {
    for (const char texel : row) {
      const std::uint8_t alpha = texel == '#' ? 255 : texel == '+' ? 1 : 0;
      bitmap.rgbaPixels.insert(bitmap.rgbaPixels.end(), {0, 0, 0, alpha});
    }
  }
  return bitmap;
}

/// The texels of a \p width by \p height grid that \p path fills, in the notation of \ref Bitmap
/// with '#' for a filled texel. Tests texel centers exactly.
std::vector<std::string> FilledTexels(const Path& path, int width, int height, FillRule rule) {
  std::vector<std::string> rows;
  for (int y = 0; y < height; ++y) {
    std::string& row = rows.emplace_back();
    for (int x = 0; x < width; ++x) {
      row += path.isInside(Vector2d(x + 0.5, y + 0.5), rule, 0.0) ? '#' : '.';
    }
  }
  return rows;
}

auto HasPoints(const auto& matcher) {
  return Property("points", &Path::points, matcher);
}

TEST(BitmapGlyphSilhouetteTest, MergesStraightRunsIntoOneClockwiseLoop) {
  EXPECT_THAT(TraceBitmapGlyphSilhouette(Bitmap({"###", "###"}), kUnlimited),
              Optional(HasPoints(
                  ElementsAre(Vector2d(0, 0), Vector2d(3, 0), Vector2d(3, 2), Vector2d(0, 2)))));
}

TEST(BitmapGlyphSilhouetteTest, TracesHolesCounterclockwise) {
  EXPECT_THAT(TraceBitmapGlyphSilhouette(Bitmap({"###", "#.#", "###"}), kUnlimited),
              Optional(HasPoints(ElementsAre(Vector2d(0, 0), Vector2d(3, 0), Vector2d(3, 3),
                                             Vector2d(0, 3), Vector2d(1, 2), Vector2d(2, 2),
                                             Vector2d(2, 1), Vector2d(1, 1)))));
}

TEST(BitmapGlyphSilhouetteTest, KeepsTexelsThatTouchAtACornerInSeparateLoops) {
  EXPECT_THAT(TraceBitmapGlyphSilhouette(Bitmap({"#.", ".#"}), kUnlimited),
              Optional(HasPoints(ElementsAre(Vector2d(0, 0), Vector2d(1, 0), Vector2d(1, 1),
                                             Vector2d(0, 1), Vector2d(1, 1), Vector2d(2, 1),
                                             Vector2d(2, 2), Vector2d(1, 2)))));
}

TEST(BitmapGlyphSilhouetteTest, IncludesEveryTexelThatIsNotFullyTransparent) {
  EXPECT_THAT(TraceBitmapGlyphSilhouette(Bitmap({".+#"}), kUnlimited),
              Optional(HasPoints(
                  ElementsAre(Vector2d(1, 0), Vector2d(3, 0), Vector2d(3, 1), Vector2d(1, 1)))));
}

TEST(BitmapGlyphSilhouetteTest, BothFillRulesSelectTheInkedTexels) {
  const std::vector<std::string_view> rows = {
      "##..##.", "#.##.#.", ".#..#.#", ".#.#.##", "###.##.", "..#####",
  };
  const std::vector<std::string> expected(rows.begin(), rows.end());
  const auto silhouette = TraceBitmapGlyphSilhouette(Bitmap(rows), kUnlimited);
  ASSERT_THAT(silhouette, testing::Ne(std::nullopt));
  EXPECT_THAT(FilledTexels(*silhouette, 7, 6, FillRule::NonZero), ElementsAreArray(expected));
  EXPECT_THAT(FilledTexels(*silhouette, 7, 6, FillRule::EvenOdd), ElementsAreArray(expected));
}

TEST(BitmapGlyphSilhouetteTest, TransparentBitmapHasAnEmptySilhouette) {
  EXPECT_THAT(TraceBitmapGlyphSilhouette(Bitmap({"..", ".."}), kUnlimited),
              Optional(Property("empty", &Path::empty, testing::IsTrue())));
}

TEST(BitmapGlyphSilhouetteTest, RefusesASilhouetteOverThePointLimit) {
  // Two separate texels need four points each.
  const TextBackend::BitmapGlyph bitmap = Bitmap({"#.#"});
  EXPECT_THAT(TraceBitmapGlyphSilhouette(bitmap, 8), Optional(HasPoints(testing::SizeIs(8))));
  EXPECT_THAT(TraceBitmapGlyphSilhouette(bitmap, 7), testing::Eq(std::nullopt));
  EXPECT_THAT(TraceBitmapGlyphSilhouette(bitmap, 4), testing::Eq(std::nullopt));
  EXPECT_THAT(TraceBitmapGlyphSilhouette(bitmap, 0), testing::Eq(std::nullopt));
}

TEST(BitmapGlyphSilhouetteTest, RefusesPixelsThatDoNotMatchTheSize) {
  TextBackend::BitmapGlyph missingPixels = Bitmap({"##", "##"});
  missingPixels.rgbaPixels.clear();
  EXPECT_THAT(TraceBitmapGlyphSilhouette(missingPixels, kUnlimited), testing::Eq(std::nullopt));

  TextBackend::BitmapGlyph truncated = Bitmap({"##", "##"});
  truncated.rgbaPixels.pop_back();
  EXPECT_THAT(TraceBitmapGlyphSilhouette(truncated, kUnlimited), testing::Eq(std::nullopt));

  EXPECT_THAT(TraceBitmapGlyphSilhouette(TextBackend::BitmapGlyph(), kUnlimited),
              testing::Eq(std::nullopt));
}

}  // namespace
}  // namespace donner::svg
