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

/// A page with \ref kIconsOnPage icons, each in two sizes and two colors.
std::string MakeIconPage() {
  std::ostringstream out;
  out << R"(<svg xmlns="http://www.w3.org/2000/svg" width="256" height="128">)";
  for (int icon = 0; icon < kIconsOnPage; ++icon) {
    for (int variant = 0; variant < 4; ++variant) {
      const int size = variant % 2 == 0 ? 16 : 24;
      const std::string_view color = variant < 2 ? "#333333" : "#0066cc";
      out << "<use href=\"" << kExternalResourceUrl << "#icon-"
          << icon * (kIconsInFile / kIconsOnPage) << "\" x=\"" << icon * 32 << "\" y=\""
          << variant * 32 << "\" width=\"" << size << "\" height=\"" << size << "\" fill=\""
          << color << "\" color=\"" << color << "\"/>";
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

// Reports the time without a limit for it. `layouts` counts how often a frame laid out the file.
TEST(ExternalUseSpriteWallclockTest, IconsInTwoSizesAndTwoColors) {
  for (const bool viewBox : {false, true}) {
    const std::string file = MakeIconFile(viewBox);
    std::optional<ExternalUseDocument> page = MakeExternalUseDocument(MakeIconPage(), file);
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
    const std::uint64_t layoutsPerFrame = (layouts() - layoutsBefore) / kIconMeasuredFrames;
    const FrameStats stats = Summarize(std::move(frameMs));
    const std::string scene = viewBox ? "viewBox" : "percentages";
    std::fprintf(stderr,
                 "[ExternalUseIcons] scene=%s symbols=%d bytes=%zu uses=%d frames=%d layouts=%s "
                 "median=%.3fms mean=%.3fms max=%.3fms\n",
                 scene.c_str(), kIconsInFile, file.size(), kIconsOnPage * 4, kIconMeasuredFrames,
                 std::to_string(layoutsPerFrame).c_str(), stats.medianMs, stats.meanMs,
                 stats.maxMs);
    RecordProperty(scene + "MedianMs", std::to_string(stats.medianMs));
    RecordProperty(scene + "LayoutsPerFrame", std::to_string(layoutsPerFrame));
  }
}

}  // namespace
}  // namespace donner::svg::tests
