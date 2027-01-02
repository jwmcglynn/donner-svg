#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "donner/base/ParseWarningSink.h"
#include "donner/engine/anim/Animator.h"
#include "donner/engine/anim/RigFormat.h"
#include "donner/engine/anim/RigPreviewRenderer.h"
#include "donner/engine/anim/TestCharacter.h"
#include "donner/svg/SVG.h"
#include "donner/svg/renderer/Renderer.h"
#include "tools/svg_suite/ImageCompare.h"

namespace donner::engine {
namespace {

using ::testing::Eq;
using ::testing::Gt;
using ::testing::SizeIs;

svg_suite::ImageView ToImageView(const svg::RendererBitmap& bitmap) {
  return svg_suite::ImageView{
      .width = bitmap.dimensions.x,
      .height = bitmap.dimensions.y,
      .strideInPixels = bitmap.rowBytes / 4u,
      .data = bitmap.pixels,
  };
}

svg::RendererBitmap CropHorizontalFrame(const svg::RendererBitmap& strip, int frameIndex,
                                        int frameWidth) {
  svg::RendererBitmap out;
  out.dimensions = Vector2i(frameWidth, strip.dimensions.y);
  out.rowBytes = static_cast<std::size_t>(frameWidth) * 4u;
  out.pixels.resize(out.rowBytes * static_cast<std::size_t>(out.dimensions.y), 0u);
  out.alphaType = strip.alphaType;
  const std::size_t srcXBytes =
      static_cast<std::size_t>(frameIndex) * static_cast<std::size_t>(frameWidth) * 4u;
  for (int y = 0; y < strip.dimensions.y; ++y) {
    const std::size_t srcOff = static_cast<std::size_t>(y) * strip.rowBytes + srcXBytes;
    const std::size_t dstOff = static_cast<std::size_t>(y) * out.rowBytes;
    std::memcpy(out.pixels.data() + dstOff, strip.pixels.data() + srcOff, out.rowBytes);
  }
  return out;
}

TEST(RigRenderTest, RestPoseMatchesUnmodifiedSvgRender) {
  ParseWarningSink warnings;
  auto plainParsed = svg::parser::SVGParser::ParseSVG(TestCharacterRigSvg(), warnings);
  ASSERT_FALSE(plainParsed.hasError());
  svg::SVGDocument plainDoc = std::move(plainParsed.result());
  plainDoc.setCanvasSize(128, 128);
  svg::Renderer plainRenderer;
  plainRenderer.draw(plainDoc);
  const svg::RendererBitmap plainBitmap = plainRenderer.takeSnapshot();
  ASSERT_FALSE(plainBitmap.empty());

  auto rigRes = LoadRigFromSvg(TestCharacterRigSvg());
  ASSERT_TRUE(rigRes.has_value()) << rigRes.error();
  rigRes->skeleton.resetToRestPose();
  rigRes->skeleton.applyToDocument(rigRes->document);
  auto rigBitmap = RenderRigPose(*rigRes, 128, 128);
  ASSERT_TRUE(rigBitmap.has_value()) << rigBitmap.error();

  const svg_suite::ComparisonResult cmp =
      svg_suite::CompareImages(ToImageView(plainBitmap), ToImageView(*rigBitmap));
  EXPECT_TRUE(cmp.passed) << "mismatchedPixels=" << cmp.mismatchedPixels.value_or(-1)
                          << " error=" << cmp.error;
}

TEST(RigRenderTest, AllSixClipsRenderDistinctPosesAndFireEventsOnce) {
  auto rigRes = LoadRigFromSvg(TestCharacterRigSvg());
  ASSERT_TRUE(rigRes.has_value()) << rigRes.error();

  for (const std::string_view clipName : {"idle", "walk", "jump", "throw", "hit", "fall"}) {
    EXPECT_NE(rigRes->findClip(clipName), nullptr) << "Missing clip: " << clipName;
  }

  rigRes->skeleton.resetToRestPose();
  rigRes->skeleton.applyToDocument(rigRes->document);
  auto restBitmap = RenderRigPose(*rigRes, 96, 96);
  ASSERT_TRUE(restBitmap.has_value()) << restBitmap.error();

  // Verify each major action clip produces a clearly visible pose change relative to rest.
  struct PoseCheck {
    std::string_view clipName;
    double sampleTime;
  };
  const std::vector<PoseCheck> checks = {
      {"walk", 0.2}, {"jump", 0.38}, {"throw", 0.32}, {"hit", 0.12}, {"fall", 0.65},
  };
  for (const PoseCheck& check : checks) {
    const Clip* clip = rigRes->findClip(check.clipName);
    ASSERT_NE(clip, nullptr);
    rigRes->skeleton.resetToRestPose();
    rigRes->skeleton.applyClipSample(clip->sample(check.sampleTime));
    rigRes->skeleton.evaluateWorldPoses();
    rigRes->skeleton.applyToDocument(rigRes->document);
    auto posedBitmap = RenderRigPose(*rigRes, 96, 96);
    ASSERT_TRUE(posedBitmap.has_value()) << posedBitmap.error();

    const svg_suite::ComparisonResult cmp =
        svg_suite::CompareImages(ToImageView(*restBitmap), ToImageView(*posedBitmap));
    ASSERT_TRUE(cmp.mismatchedPixels.has_value());
    EXPECT_THAT(*cmp.mismatchedPixels, Gt(50)) << "Clip " << check.clipName << " did not move art";
  }

  // Verify throw event fires exactly once even at a single large step.
  const Clip* throwClip = rigRes->findClip("throw");
  ASSERT_NE(throwClip, nullptr);
  Animator animator;
  animator.addLayer(AnimatorLayer{
      .name = "base",
      .defaultState = "throw",
      .states = {AnimatorState{.name = "throw", .clip = throwClip}},
  });
  std::vector<FiredEvent> fired;
  animator.advance(5.0, fired);
  ASSERT_THAT(fired, SizeIs(1));
  EXPECT_THAT(fired[0].event->name, Eq("release"));
}

TEST(RigRenderTest, SlotSwapColorVariableAndDrawOrderRenderVisibly) {
  auto rigRes = LoadRigFromSvg(TestCharacterRigSvg());
  ASSERT_TRUE(rigRes.has_value()) << rigRes.error();

  rigRes->skeleton.resetToRestPose();
  rigRes->skeleton.applyToDocument(rigRes->document);
  auto baseBitmap = RenderRigPose(*rigRes, 96, 96);
  ASSERT_TRUE(baseBitmap.has_value()) << baseBitmap.error();

  // Swap hat slot from beanie to crown.
  EXPECT_TRUE(rigRes->skeleton.setSlot("hat", "hat_crown"));
  rigRes->skeleton.applyToDocument(rigRes->document);
  auto crownBitmap = RenderRigPose(*rigRes, 96, 96);
  ASSERT_TRUE(crownBitmap.has_value()) << crownBitmap.error();
  const auto slotCmp =
      svg_suite::CompareImages(ToImageView(*baseBitmap), ToImageView(*crownBitmap));
  ASSERT_TRUE(slotCmp.mismatchedPixels.has_value());
  EXPECT_THAT(*slotCmp.mismatchedPixels, Gt(30));

  // Change primary color variable from blue to green.
  rigRes->skeleton.setColorVariable("primary", "#10b981");
  rigRes->skeleton.applyToDocument(rigRes->document);
  auto recoloredBitmap = RenderRigPose(*rigRes, 96, 96);
  ASSERT_TRUE(recoloredBitmap.has_value()) << recoloredBitmap.error();
  const auto colorCmp =
      svg_suite::CompareImages(ToImageView(*crownBitmap), ToImageView(*recoloredBitmap));
  ASSERT_TRUE(colorCmp.mismatchedPixels.has_value());
  EXPECT_THAT(*colorCmp.mismatchedPixels, Gt(80));

  // Draw-order swap matches an oracle SVG authored in the reordered stack.
  constexpr std::string_view kOverlapRig = R"(
    <svg xmlns="http://www.w3.org/2000/svg" xmlns:anim="urn:donner:anim:1" viewBox="0 0 64 64">
      <metadata><anim:rig version="1"><anim:bone id="root" length="10"/></anim:rig></metadata>
      <g id="stack">
        <rect id="red_sq" x="10" y="10" width="30" height="30" fill="#ef4444"/>
        <rect id="blue_sq" x="24" y="24" width="30" height="30" fill="#3b82f6"/>
      </g>
    </svg>
  )";
  constexpr std::string_view kOracleSvg = R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 64 64">
      <g id="stack">
        <rect id="blue_sq" x="24" y="24" width="30" height="30" fill="#3b82f6"/>
        <rect id="red_sq" x="10" y="10" width="30" height="30" fill="#ef4444"/>
      </g>
    </svg>
  )";
  auto overlapRig = LoadRigFromSvg(kOverlapRig);
  ASSERT_TRUE(overlapRig.has_value()) << overlapRig.error();
  overlapRig->skeleton.setDrawOrder({"blue_sq", "red_sq"});
  overlapRig->skeleton.applyToDocument(overlapRig->document);
  auto reorderedBitmap = RenderRigPose(*overlapRig, 64, 64);
  ASSERT_TRUE(reorderedBitmap.has_value()) << reorderedBitmap.error();

  ParseWarningSink warnings;
  auto oracleParsed = svg::parser::SVGParser::ParseSVG(kOracleSvg, warnings);
  ASSERT_FALSE(oracleParsed.hasError());
  svg::SVGDocument oracleDoc = std::move(oracleParsed.result());
  oracleDoc.setCanvasSize(64, 64);
  svg::Renderer oracleRenderer;
  oracleRenderer.draw(oracleDoc);
  const svg::RendererBitmap oracleBitmap = oracleRenderer.takeSnapshot();

  const auto orderCmp =
      svg_suite::CompareImages(ToImageView(oracleBitmap), ToImageView(*reorderedBitmap));
  EXPECT_TRUE(orderCmp.passed) << "mismatchedPixels=" << orderCmp.mismatchedPixels.value_or(-1);
}

TEST(RigRenderTest, RenderClipStripMatchesSingleFrameAndWritesValidPng) {
  auto rigRes = LoadRigFromSvg(TestCharacterRigSvg());
  ASSERT_TRUE(rigRes.has_value()) << rigRes.error();
  const Clip* walkClip = rigRes->findClip("walk");
  ASSERT_NE(walkClip, nullptr);

  StripRenderOptions opts;
  opts.frameCount = 4;
  opts.frameWidth = 64;
  opts.frameHeight = 64;
  opts.stepSprings = false;

  auto strip = RenderClipStrip(*rigRes, *walkClip, opts);
  ASSERT_TRUE(strip.has_value()) << strip.error();
  EXPECT_THAT(strip->dimensions.x, Eq(256));
  EXPECT_THAT(strip->dimensions.y, Eq(64));

  // Frame 0 in the strip must match rendering time=0 standalone pixel-for-pixel.
  rigRes->skeleton.resetToRestPose();
  rigRes->skeleton.applyClipSample(walkClip->sample(0.0));
  rigRes->skeleton.evaluateWorldPoses();
  rigRes->skeleton.applyToDocument(rigRes->document);
  auto frame0Solo = RenderRigPose(*rigRes, 64, 64);
  ASSERT_TRUE(frame0Solo.has_value()) << frame0Solo.error();

  const svg::RendererBitmap frame0FromStrip = CropHorizontalFrame(*strip, 0, 64);
  const auto stripCmp =
      svg_suite::CompareImages(ToImageView(*frame0Solo), ToImageView(frame0FromStrip));
  EXPECT_TRUE(stripCmp.passed) << "mismatchedPixels=" << stripCmp.mismatchedPixels.value_or(-1);

  const std::filesystem::path outPath =
      std::filesystem::path(::testing::TempDir()) / "rig_preview_strip_test.png";
  auto writeRes = WriteBitmapPng(outPath.string(), *strip);
  ASSERT_TRUE(writeRes.has_value()) << writeRes.error();

  std::ifstream pngFile(outPath, std::ios::binary);
  ASSERT_TRUE(pngFile.is_open());
  char header[8] = {};
  pngFile.read(header, 8);
  ASSERT_EQ(pngFile.gcount(), 8);
  EXPECT_EQ(static_cast<unsigned char>(header[0]), 0x89u);
  EXPECT_EQ(header[1], 'P');
  EXPECT_EQ(header[2], 'N');
  EXPECT_EQ(header[3], 'G');
}

}  // namespace
}  // namespace donner::engine
