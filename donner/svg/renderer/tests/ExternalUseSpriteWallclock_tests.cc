/// @file
/// Wall-clock cost of an animated external-use sprite: per-frame draw time with bitmap sprites
/// versus vector sprites from the same kind of sprite sheet, through the configured backend. Also
/// the draw time of a page that uses icons of one file in several sizes and colors.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "donner/svg/SVGDocument.h"
#include "donner/svg/components/DirtyFlagsComponent.h"
#include "donner/svg/renderer/Renderer.h"
#include "donner/svg/renderer/tests/ExternalUseSpriteScene.h"

namespace donner::svg::tests {
namespace {

constexpr int kWarmupFrames = 2 * kFramesPerSpriteChange * kSpriteSheetSpriteCount;
constexpr int kMeasuredFrames = 240;

/// Vector sprites stay within this multiple of the bitmap sprites' median frame time. The scene's
/// vector sheet holds 540 paths; a frame draws two sprites of 45 paths each.
constexpr double kMaximumVectorToBitmapRatio = 3.0;

struct FrameStats {
  double medianMs = 0.0;
  double meanMs = 0.0;
  double maxMs = 0.0;
};

/// Summarizes \p frameMs, which is not empty.
FrameStats Summarize(std::vector<double> frameMs) {
  FrameStats stats;
  for (double ms : frameMs) {
    stats.meanMs += ms / frameMs.size();
    stats.maxMs = std::max(stats.maxMs, ms);
  }
  std::nth_element(frameMs.begin(), frameMs.begin() + frameMs.size() / 2, frameMs.end());
  stats.medianMs = frameMs[frameMs.size() / 2];
  return stats;
}

FrameStats MeasureFrames(SpriteKind kind) {
  std::optional<ExternalUseSpriteScene> scene = MakeExternalUseSpriteScene(kind);
  if (!scene) {
    return {};
  }
  Renderer renderer;
  for (int frame = 0; frame < kWarmupFrames; ++frame) {
    AdvanceExternalUseSpriteFrame(*scene, frame);
    renderer.draw(scene->host.document);
  }

  std::vector<double> frameMs;
  frameMs.reserve(kMeasuredFrames);
  for (int frame = kWarmupFrames; frame < kWarmupFrames + kMeasuredFrames; ++frame) {
    const auto start = std::chrono::steady_clock::now();
    AdvanceExternalUseSpriteFrame(*scene, frame);
    renderer.draw(scene->host.document);
    frameMs.push_back(
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start)
            .count());
  }
  return Summarize(std::move(frameMs));
}

constexpr int kIconsInFile = 200;
constexpr int kIconsOnPage = 8;
constexpr int kUsesOfAnIcon = 4;
constexpr int kIconWarmupFrames = 5;
constexpr int kIconMeasuredFrames = 40;

/// A file with \ref kIconsInFile symbols of one path and three basic shapes each. With \p viewBox,
/// the symbols have one and use its units. Otherwise the basic shapes are in percentages.
std::string MakeIconFile(bool viewBox) {
  std::ostringstream out;
  out << R"(<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24">)";
  for (int icon = 0; icon < kIconsInFile; ++icon) {
    out << "<symbol id=\"icon-" << icon << '"' << (viewBox ? R"( viewBox="0 0 24 24")" : "")
        << R"(><path d="M12 2)";
    for (int i = 0; i < 8; ++i) {
      out << 'C' << (icon * 7 + i * 5) % 24 << ' ' << (icon * 3 + i * 11) % 24 << ' '
          << (icon * 5 + i * 7) % 24 << ' ' << (icon + i * 13) % 24 << ' ' << (icon + i * 17) % 24
          << ' ' << (icon * 11 + i * 3) % 24;
    }
    out << R"(Z"/><g fill="none" stroke="currentColor">)"
        << (viewBox ? R"(<circle cx="12" cy="12" r="9"/><rect x="6" y="6" width="12" height="3"/>
<line x1="6" y1="18" x2="18" y2="18"/>)"
                    : R"(<circle cx="50%" cy="50%" r="37.5%"/>
<rect x="25%" y="25%" width="50%" height="12.5%"/><line x1="25%" y1="75%" x2="75%" y2="75%"/>)")
        << "</g></symbol>\n";
  }
  out << "</svg>";
  return out.str();
}

/// What two uses of one icon on a page differ in.
enum class IconDifference : std::uint8_t { Size, Color };

/// A page with \ref kIconsOnPage icons. The \ref kUsesOfAnIcon uses of each one alternate between
/// two sizes or two colors.
std::string MakeIconPage(IconDifference difference) {
  std::ostringstream out;
  out << R"(<svg xmlns="http://www.w3.org/2000/svg" width="256" height="128">)";
  for (int icon = 0; icon < kIconsOnPage; ++icon) {
    for (int use = 0; use < kUsesOfAnIcon; ++use) {
      const bool second = use % 2 == 1;
      const int size = second && difference == IconDifference::Size ? 16 : 24;
      const std::string_view color =
          second && difference == IconDifference::Color ? "#0066cc" : "#333333";
      out << "<use href=\"" << kExternalResourceUrl << "#icon-"
          << icon * (kIconsInFile / kIconsOnPage) << "\" x=\"" << icon * 32 << "\" y=\"" << use * 32
          << "\" width=\"" << size << "\" height=\"" << size << "\" fill=\"" << color
          << "\" color=\"" << color << "\"/>";
    }
  }
  out << "</svg>";
  return out.str();
}

TEST(ExternalUseSpriteWallclockTest, VectorSpritesCostComparableToBitmapSprites) {
  const FrameStats bitmap = MeasureFrames(SpriteKind::Bitmap);
  const FrameStats vector = MeasureFrames(SpriteKind::Vector);
  std::fprintf(stderr,
               "[ExternalUseSprite] bitmap median=%.3fms mean=%.3fms max=%.3fms | "
               "vector median=%.3fms mean=%.3fms max=%.3fms\n",
               bitmap.medianMs, bitmap.meanMs, bitmap.maxMs, vector.medianMs, vector.meanMs,
               vector.maxMs);
  RecordProperty("bitmapMedianMs", std::to_string(bitmap.medianMs));
  RecordProperty("vectorMedianMs", std::to_string(vector.medianMs));
  EXPECT_LT(vector.medianMs, bitmap.medianMs * kMaximumVectorToBitmapRatio);
}

/// Draws the icons of a file with or without a `viewBox` and prints the frame time. `layouts`
/// counts how often a frame laid out the file.
void ReportIconFrames(bool viewBox, IconDifference difference) {
  const std::string file = MakeIconFile(viewBox);
  std::optional<ExternalUseDocument> page = MakeExternalUseDocument(MakeIconPage(difference), file);
  ASSERT_THAT(page, testing::Optional(testing::_));
  Renderer renderer;
  for (int frame = 0; frame < kIconWarmupFrames; ++frame) {
    renderer.draw(page->document);
  }
  SVGDocument icons = SVGDocument::CreateFromHandle(*page->resource);
  const auto layouts = [&]() {
    return icons.unsafeRegistry().ctx().get<components::RenderTreeState>().counters.fullRebuilds;
  };
  const std::uint64_t layoutsBefore = layouts();
  std::vector<double> frameMs;
  frameMs.reserve(kIconMeasuredFrames);
  for (int frame = 0; frame < kIconMeasuredFrames; ++frame) {
    const auto start = std::chrono::steady_clock::now();
    renderer.draw(page->document);
    frameMs.push_back(
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start)
            .count());
  }
  const std::string layoutsPerFrame =
      std::to_string((layouts() - layoutsBefore) / kIconMeasuredFrames);
  const FrameStats stats = Summarize(std::move(frameMs));
  const std::string scene = std::string(viewBox ? "viewBox" : "percentages") +
                            (difference == IconDifference::Size ? "Sizes" : "Colors");
  std::fprintf(stderr,
               "[ExternalUseIcons] scene=%s symbols=%d bytes=%zu uses=%d frames=%d layouts=%s "
               "median=%.3fms mean=%.3fms max=%.3fms\n",
               scene.c_str(), kIconsInFile, file.size(), kIconsOnPage * kUsesOfAnIcon,
               kIconMeasuredFrames, layoutsPerFrame.c_str(), stats.medianMs, stats.meanMs,
               stats.maxMs);
  testing::Test::RecordProperty(scene + "MedianMs", std::to_string(stats.medianMs));
  testing::Test::RecordProperty(scene + "LayoutsPerFrame", layoutsPerFrame);
}

// Reports the times without a limit for them.
TEST(ExternalUseSpriteWallclockTest, IconsInTwoSizesOrTwoColors) {
  for (const bool viewBox : {false, true}) {
    ReportIconFrames(viewBox, IconDifference::Size);
    ReportIconFrames(viewBox, IconDifference::Color);
  }
}

}  // namespace
}  // namespace donner::svg::tests
