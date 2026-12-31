#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "donner/base/ThreadingConfig.h"
#include "donner/base/tests/OptionalTestUtils.h"
#include "donner/svg/SVGRectElement.h"
#include "donner/svg/SVGSVGElement.h"
#include "donner/svg/SVGTextElement.h"
#include "donner/svg/components/paint/GradientComponent.h"
#include "donner/svg/components/paint/PatternComponent.h"
#include "donner/svg/components/text/ComputedTextComponent.h"
#include "donner/svg/parser/SVGParser.h"
#include "donner/svg/properties/PaintServer.h"
#include "donner/svg/renderer/PlacedTextGeometry.h"
#include "donner/svg/renderer/RendererDriver.h"
#include "donner/svg/renderer/tests/MockRendererInterface.h"
#include "donner/svg/resources/FontManager.h"
#include "donner/svg/tests/ParserTestUtils.h"
#include "donner/svg/text/OpenTypeSvgGlyph.h"
#include "donner/svg/text/TextEngine.h"
#include "donner/svg/text/tests/TextTierTestUtils.h"
#include "embed_resources/PublicSansFont.h"
#include "embed_resources/RobotoFont.h"

using ::testing::_;
using ::testing::AtLeast;

namespace donner::svg {
namespace {

using MockRendererInterface = tests::MockRendererInterface;

SVGDocument MakeDocument(std::string_view svg, Vector2i size = kTestSvgDefaultSize) {
  return instantiateSubtree(svg, parser::SVGParser::Options(), size);
}

std::optional<css::RGBA> SolidFillColor(const PaintParams& paint) {
  const auto* solid = std::get_if<PaintServer::Solid>(&paint.fill);
  if (solid == nullptr) {
    return std::nullopt;
  }

  return solid->color.resolve(paint.currentColor, paint.fillOpacity);
}

const components::PaintResolvedReference* PaintReference(
    const components::ResolvedPaintServer& paint) {
  return std::get_if<components::PaintResolvedReference>(&paint);
}

TEST(RendererSnapshotTests, ReplayingCapturedSnapshotIgnoresLaterDomMutations) {
  SVGDocument document = MakeDocument(R"svg(
    <rect x="1" y="2" width="8" height="6" fill="red" />
  )svg");

  ::testing::NiceMock<MockRendererInterface> renderer;
  RendererDriver driver(renderer);

  RenderSnapshot snapshot = driver.captureRenderSnapshot(document);
  ASSERT_GT(snapshot.commandCount(), 0u);
  EXPECT_GE(snapshot.estimatedCommandStorageBytes(), snapshot.commandCount());

  std::optional<SVGElement> maybeRect = document.querySelector("rect");
  ASSERT_TRUE(maybeRect.has_value());
  maybeRect->setAttribute("fill", "blue");

  std::vector<css::RGBA> replayedFills;
  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setPaint(_)).WillRepeatedly([&](const PaintParams& paint) {
    if (std::optional<css::RGBA> color = SolidFillColor(paint)) {
      replayedFills.push_back(*color);
    }
  });
  EXPECT_CALL(renderer, drawPath(_, _)).Times(AtLeast(1));

  driver.draw(snapshot);

  ASSERT_FALSE(replayedFills.empty());
  EXPECT_EQ(replayedFills.back(), css::RGBA(255, 0, 0, 255));
}

TEST(RendererSnapshotTests, LaterSnapshotObservesLaterDomRevision) {
  SVGDocument document = MakeDocument(R"svg(
    <rect x="1" y="2" width="8" height="6" fill="red" />
  )svg");

  ::testing::NiceMock<MockRendererInterface> renderer;
  RendererDriver driver(renderer);

  RenderSnapshot initialSnapshot = driver.captureRenderSnapshot(document);

  std::optional<SVGElement> maybeRect = document.querySelector("rect");
  ASSERT_TRUE(maybeRect.has_value());
  maybeRect->setAttribute("fill", "blue");

  RenderSnapshot laterSnapshot = driver.captureRenderSnapshot(document);
  EXPECT_GT(laterSnapshot.sourceRevision(), initialSnapshot.sourceRevision());

  std::vector<css::RGBA> replayedFills;
  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setPaint(_)).WillRepeatedly([&](const PaintParams& paint) {
    if (std::optional<css::RGBA> color = SolidFillColor(paint)) {
      replayedFills.push_back(*color);
    }
  });
  EXPECT_CALL(renderer, drawPath(_, _)).Times(AtLeast(1));

  driver.draw(laterSnapshot);

  ASSERT_FALSE(replayedFills.empty());
  EXPECT_EQ(replayedFills.back(), css::RGBA(0, 0, 255, 255));
}

TEST(RendererSnapshotTests, ReplayingSnapshotPreservesMaskType) {
  SVGDocument document = MakeDocument(R"svg(
    <defs>
      <mask id="alpha" style="mask-type: alpha">
        <rect width="8" height="8" fill="black" />
      </mask>
    </defs>
    <rect width="8" height="8" fill="green" mask="url(#alpha)" />
  )svg");

  ::testing::NiceMock<MockRendererInterface> renderer;
  RendererDriver driver(renderer);
  RenderSnapshot snapshot = driver.captureRenderSnapshot(document);

  EXPECT_CALL(renderer, pushMask(_, MaskType::Alpha)).Times(1);

  driver.draw(snapshot);
}

TEST(RendererSnapshotTests, ReplayingSnapshotPreservesMaskColorInterpolation) {
  SVGDocument document = MakeDocument(R"svg(
    <defs color-interpolation="linearRGB">
      <mask id="linear"><rect width="8" height="8" fill="#808080" /></mask>
    </defs>
    <rect width="8" height="8" fill="green" mask="url(#linear)" />
  )svg");
  ::testing::NiceMock<MockRendererInterface> renderer;
  RendererDriver driver(renderer);
  RenderSnapshot snapshot = driver.captureRenderSnapshot(document);
  EXPECT_CALL(renderer, pushMask(_, MaskType::Luminance, ColorInterpolation::LinearRGB)).Times(1);
  driver.draw(snapshot);
}

TEST(RendererSnapshotTests, ReplayingSnapshotPreservesMaskCompositeLayers) {
  SVGDocument document = MakeDocument(R"svg(
    <defs>
      <mask id="left" maskUnits="userSpaceOnUse" x="0" y="0" width="16" height="16">
        <rect x="0" y="0" width="12" height="16" fill="white" />
      </mask>
      <mask id="right" maskUnits="userSpaceOnUse" x="0" y="0" width="16" height="16">
        <rect x="4" y="0" width="12" height="16" fill="white" />
      </mask>
    </defs>
    <rect width="16" height="16" fill="green" style="mask: url(#left) exclude, url(#right)" />
  )svg");

  ::testing::NiceMock<MockRendererInterface> renderer;
  RendererDriver driver(renderer);
  RenderSnapshot snapshot = driver.captureRenderSnapshot(document);

  {
    ::testing::InSequence seq;
    EXPECT_CALL(renderer, pushMaskCompositeLayer(MaskComposite::Add)).Times(1);
    EXPECT_CALL(renderer, popMaskCompositeLayer()).Times(1);
    EXPECT_CALL(renderer, pushMaskCompositeLayer(MaskComposite::Exclude)).Times(1);
    EXPECT_CALL(renderer, popMaskCompositeLayer()).Times(1);
  }

  driver.draw(snapshot);
}

TEST(RendererSnapshotTests, ConcurrentDomMutationsCanCompleteWhileSnapshotReplays) {
  if (!kThreadingEnabled) {
    GTEST_SKIP() << "Documents have no locks without threading";
  }
  SVGDocument document = MakeDocument(R"svg(
    <rect x="1" y="2" width="8" height="6" fill="red" />
  )svg");
  std::optional<SVGElement> maybeRect = document.querySelector("rect");
  ASSERT_TRUE(maybeRect.has_value());
  SVGRectElement rect = maybeRect->cast<SVGRectElement>();
  SVGSVGElement root = document.svgElement();

  document.setThreadingMode(ThreadingMode::ConcurrentDom);

  ::testing::NiceMock<MockRendererInterface> renderer;
  RendererDriver driver(renderer);

  std::promise<void> replayStarted;
  std::promise<void> releaseReplay;
  std::shared_future<void> releaseReplayFuture = releaseReplay.get_future().share();
  std::atomic<bool> replayCallbackHadWriteAccess = false;

  EXPECT_CALL(renderer, beginFrame(_)).WillOnce([&](const RenderViewport&) {
    replayCallbackHadWriteAccess.store(document.handle()->currentThreadHasWriteAccess(),
                                       std::memory_order_relaxed);
    replayStarted.set_value();
    releaseReplayFuture.wait();
  });
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, drawPath(_, _)).Times(AtLeast(1));

  std::future<void> renderFinished =
      std::async(std::launch::async, [&]() { driver.draw(document); });

  ASSERT_EQ(replayStarted.get_future().wait_for(std::chrono::seconds(2)),
            std::future_status::ready);

  std::future<void> mutationFinished = std::async(std::launch::async, [&]() {
    rect.setX(Lengthd(42, Lengthd::Unit::None));
    SVGRectElement appended = SVGRectElement::Create(document);
    root.appendChild(appended);
    appended.remove();
  });

  EXPECT_EQ(mutationFinished.wait_for(std::chrono::seconds(2)), std::future_status::ready);
  releaseReplay.set_value();
  EXPECT_EQ(renderFinished.wait_for(std::chrono::seconds(2)), std::future_status::ready);
  EXPECT_FALSE(replayCallbackHadWriteAccess.load(std::memory_order_relaxed));
  rect.withReadAccess([rect](DocumentReadAccess&, EntityHandle) mutable {
    EXPECT_EQ(rect.x(), Lengthd(42, Lengthd::Unit::None));
  });
}

TEST(RendererSnapshotTests, GradientPaintReferencesAreSnapshotOwned) {
  SVGDocument document = MakeDocument(R"svg(
    <defs>
      <linearGradient id="g" x1="0" y1="0" x2="1" y2="0">
        <stop offset="0" stop-color="red" />
        <stop offset="1" stop-color="red" />
      </linearGradient>
    </defs>
    <rect x="1" y="2" width="8" height="6" fill="url(#g) blue" />
  )svg");

  ::testing::NiceMock<MockRendererInterface> renderer;
  RendererDriver driver(renderer);

  RenderSnapshot snapshot = driver.captureRenderSnapshot(document);
  EXPECT_EQ(snapshot.liveRegistryReferenceCountForTesting(document.registry()), 0u);

  std::optional<SVGElement> maybeGradient = document.querySelector("linearGradient");
  ASSERT_TRUE(maybeGradient.has_value());
  maybeGradient->remove();
  EXPECT_EQ(snapshot.liveRegistryReferenceCountForTesting(document.registry()), 0u);

  std::vector<components::PaintResolvedReference> replayedFillRefs;
  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setPaint(_)).WillRepeatedly([&](const PaintParams& paint) {
    if (const auto* ref = PaintReference(paint.fill)) {
      replayedFillRefs.push_back(*ref);
    }
  });
  EXPECT_CALL(renderer, drawPath(_, _)).Times(AtLeast(1));

  driver.draw(snapshot);

  ASSERT_FALSE(replayedFillRefs.empty());
  const components::PaintResolvedReference& ref = replayedFillRefs.back();
  EXPECT_NE(ref.reference.handle.registry(), &document.registry());

  const auto* gradient = ref.reference.handle.try_get<components::ComputedGradientComponent>();
  ASSERT_NE(gradient, nullptr);
  ASSERT_FALSE(gradient->stops.empty());
  EXPECT_EQ(gradient->stops.front().color.resolve(css::RGBA(0, 0, 0, 255),
                                                  gradient->stops.front().opacity),
            css::RGBA(255, 0, 0, 255));
}

TEST(RendererSnapshotTests, PatternPaintReferencesAreSnapshotOwned) {
  SVGDocument document = MakeDocument(R"svg(
    <defs>
      <pattern id="p" patternUnits="userSpaceOnUse" width="4" height="4">
        <rect width="4" height="4" fill="red" />
      </pattern>
    </defs>
    <rect x="1" y="2" width="8" height="6" fill="url(#p) green" />
  )svg");

  ::testing::NiceMock<MockRendererInterface> renderer;
  RendererDriver driver(renderer);

  RenderSnapshot snapshot = driver.captureRenderSnapshot(document);
  EXPECT_EQ(snapshot.liveRegistryReferenceCountForTesting(document.registry()), 0u);

  std::optional<SVGElement> maybePattern = document.querySelector("pattern");
  ASSERT_TRUE(maybePattern.has_value());
  maybePattern->remove();
  EXPECT_EQ(snapshot.liveRegistryReferenceCountForTesting(document.registry()), 0u);

  std::vector<components::PaintResolvedReference> replayedPatternRefs;
  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, setPaint(_)).WillRepeatedly([&](const PaintParams& paint) {
    if (const auto* ref = PaintReference(paint.fill);
        ref != nullptr &&
        ref->reference.handle.try_get<components::ComputedPatternComponent>() != nullptr) {
      replayedPatternRefs.push_back(*ref);
    }
  });
  EXPECT_CALL(renderer, drawPath(_, _)).Times(AtLeast(1));

  driver.draw(snapshot);

  ASSERT_FALSE(replayedPatternRefs.empty());
  const components::PaintResolvedReference& ref = replayedPatternRefs.back();
  EXPECT_NE(ref.reference.handle.registry(), &document.registry());
  EXPECT_NE(ref.reference.handle.try_get<components::ComputedPatternComponent>(), nullptr);
}

TEST(RendererSnapshotTests, RejectedPatternTileSkipsRecordedContentAndEndCommand) {
  SVGDocument document = MakeDocument(R"svg(
    <defs>
      <pattern id="p" patternUnits="userSpaceOnUse" width="4" height="4">
        <rect width="4" height="4" fill="red" />
      </pattern>
    </defs>
    <rect width="8" height="8" fill="url(#p)" />
  )svg");

  ::testing::NiceMock<MockRendererInterface> renderer;
  RendererDriver driver(renderer);
  RenderSnapshot snapshot = driver.captureRenderSnapshot(document);

  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, beginPatternTile(_, _)).WillOnce(::testing::Return(false));
  EXPECT_CALL(renderer, endPatternTile(_, _)).Times(0);
  EXPECT_CALL(renderer, drawPath(_, _)).Times(1);

  driver.draw(snapshot);
}

// A snapshot replays off the document thread, so no recorded command may hold a handle into the
// live registry. `ImageParams` carries one at capture time (backends key a converted-pixel cache
// off it), so the recorder has to clear it, and the reference audit has to look at it - an audit
// that skipped `DrawImageCommand` would report zero for a snapshot that does hold a live handle.
// No other case in this file draws an `<image>`, so this is the only coverage of either.
TEST(RendererSnapshotTests, ImageSourceEntityIsClearedBeforeReplay) {
  // A 2x2 solid red PNG as a data URI, so the image loads with no external resources.
  SVGDocument document = MakeDocument(R"svg(
    <image id="i" x="0" y="0" width="8" height="8"
           href="data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAIAAAACCAIAAAD91JpzAAAAEElEQVR4nGP4z8AARAwQCgAf7gP9i18U1AAAAABJRU5ErkJggg==" />
  )svg");

  ::testing::NiceMock<MockRendererInterface> renderer;
  RendererDriver driver(renderer);

  RenderSnapshot snapshot = driver.captureRenderSnapshot(document);
  EXPECT_EQ(snapshot.liveRegistryReferenceCountForTesting(document.registry()), 0u);

  std::optional<SVGElement> maybeImage = document.querySelector("image");
  ASSERT_TRUE(maybeImage.has_value());
  maybeImage->remove();
  EXPECT_EQ(snapshot.liveRegistryReferenceCountForTesting(document.registry()), 0u);

  std::vector<ImageParams> replayedImageParams;
  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, drawImage(_, _))
      .WillRepeatedly([&](const ImageResource&, const ImageParams& params) {
        replayedImageParams.push_back(params);
      });

  driver.draw(snapshot);

  ASSERT_FALSE(replayedImageParams.empty());
  EXPECT_FALSE(static_cast<bool>(replayedImageParams.back().sourceEntity))
      << "a replayed drawImage must not carry a handle into the live document registry";
}

TEST(RendererSnapshotTests, ClipSourceEntityIsClearedBeforeReplay) {
  SVGDocument document = MakeDocument(R"svg(
    <clipPath id="c"><circle cx="8" cy="8" r="6"/></clipPath>
    <rect width="16" height="16" fill="red" clip-path="url(#c)"/>
  )svg");

  ::testing::NiceMock<MockRendererInterface> renderer;
  RendererDriver driver(renderer);

  RenderSnapshot snapshot = driver.captureRenderSnapshot(document);
  EXPECT_THAT(snapshot.liveRegistryReferenceCountForTesting(document.registry()), testing::Eq(0u))
      << "a recorded clip must not keep a handle into the live document registry";

  std::vector<ResolvedClip> replayedClips;
  EXPECT_CALL(renderer, pushClip(_)).WillRepeatedly([&](const ResolvedClip& clip) {
    replayedClips.push_back(clip);
  });
  driver.draw(snapshot);

  ASSERT_THAT(replayedClips, testing::SizeIs(1));
  EXPECT_THAT(replayedClips.front().clipPaths, testing::SizeIs(1))
      << "Premise: the replayed clip carries its path";
  EXPECT_THAT(replayedClips.front().sourceEntity.entity(), testing::Eq(Entity(entt::null)))
      << "a replayed pushClip must not carry a handle into the live document registry";
}

TEST(RendererSnapshotTests, DecorationCopyRefusalDropsOnlyDecorations) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  using components::DocumentResourceFamilyBudget;
  using components::TextDecorationData;
  using components::TextDecorationOrigin;
  DocumentResourceFamilyBudget::Limits limits;
  limits.geometryBytes = sizeof(TextDecorationData) + sizeof(TextDecorationOrigin);
  auto family = std::make_shared<DocumentResourceFamilyBudget>(limits);
  std::array<TextDecorationOrigin, 1> origins{};
  origins[0].lines = TextDecoration::Underline;
  components::ComputedTextComponent text;
  text.spans.emplace_back();
  text.spans.back().text = "X";
  text.spans.back().end = 1;
  text.spans.back().textDecoration = TextDecoration::Underline;
  text.spans.back().decorations = TextDecorationData::Create(family, origins);
  ASSERT_THAT(text.spans.back().decorations, testing::NotNull());
  ::testing::NiceMock<MockRendererInterface> renderer;
  RenderSnapshot snapshot;
  RenderSnapshotRecorder recorder(snapshot, renderer, RenderSnapshot::kMaximumCapturedFontBytes, 0);
  Registry source;
  recorder.drawText(source, text, TextParams{});
  EXPECT_TRUE(snapshot.decorationPayloadLimitExceeded());
  EXPECT_FALSE(family->securityStats().rejected);
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillOnce([](Registry&, const components::ComputedTextComponent& replay, const TextParams&) {
        ASSERT_EQ(replay.spans.size(), 1u);
        EXPECT_EQ(replay.spans[0].textDecoration, TextDecoration::None);
        EXPECT_THAT(replay.spans[0].decorations, testing::IsNull());
        EXPECT_EQ(replay.spans[0].end, 1u);
      });
  RendererDriver driver(renderer);
  driver.draw(snapshot);
  text.spans.clear();
  EXPECT_EQ(family->retainedBytes(DocumentResourceFamilyBudget::Kind::Geometry), 0u);
}

/// The texts that a driver passed to its renderer.
struct DrawnTexts {
  /// Number of decorations of each text.
  std::vector<std::size_t> decorations;
  /// Bytes that a snapshot needs for the decorations of all texts.
  std::size_t decorationBytes = 0;
  /// For each text, whether it came from a snapshot. Only a direct drawing holds document access.
  std::vector<bool> fromSnapshot;
};

/// Whether a captured snapshot of \p document is over a limit of \p maximumBytes of decorations.
bool IsOverTheDecorationLimit(SVGDocument& document, std::size_t maximumBytes) {
  ::testing::NiceMock<MockRendererInterface> renderer;
  RendererDriver driver(renderer);
  driver.setMaximumSnapshotDecorationBytesForTesting(maximumBytes);
  return driver.captureRenderSnapshot(document).decorationPayloadLimitExceeded();
}

/// Draws \p document, and gives a snapshot room for \p maximumDecorationBytes of decorations.
DrawnTexts DrawTexts(SVGDocument& document, std::size_t maximumDecorationBytes,
                     bool drawWithViewport) {
  DrawnTexts drawn;
  ::testing::NiceMock<MockRendererInterface> renderer;
  ON_CALL(renderer, drawText(_, _, _))
      .WillByDefault(
          [&](Registry&, const components::ComputedTextComponent& text, const TextParams&) {
            std::size_t decorations = 0;
            for (const auto& span : text.spans) {
              if (span.decorations) {
                decorations += span.decorations->origins().size();
                drawn.decorationBytes +=
                    sizeof(components::TextDecorationData) +
                    span.decorations->origins().size() * sizeof(components::TextDecorationOrigin);
              }
            }
            drawn.decorations.push_back(decorations);
            drawn.fromSnapshot.push_back(!document.handle()->currentThreadHasWriteAccess());
          });
  RendererDriver driver(renderer);
  driver.setMaximumSnapshotDecorationBytesForTesting(maximumDecorationBytes);
  if (drawWithViewport) {
    driver.draw(document, RenderViewport{.size = Vector2d(64.0, 64.0), .devicePixelRatio = 1.0},
                Transform2d::Translate(4.0, 4.0));
  } else {
    driver.draw(document);
  }
  return drawn;
}

/// Text decorations count against a limit of a snapshot. A document over that limit draws
/// directly, with all of its decorations. A document that just fits draws from the snapshot.
TEST(RendererSnapshotTests, DocumentOverTheDecorationLimitDrawsDirectly) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = MakeDocument(R"svg(
    <text x="4" y="24" font-size="16" text-decoration="underline">A</text>
    <text x="4" y="48" font-size="16" text-decoration="underline">B</text>
  )svg");
  document.setThreadingMode(ThreadingMode::ConcurrentDom);

  for (const bool drawWithViewport : {false, true}) {
    SCOPED_TRACE(testing::Message() << "drawWithViewport=" << drawWithViewport);
    const DrawnTexts ordinary =
        DrawTexts(document, RenderSnapshot::kMaximumCapturedDecorationBytes, drawWithViewport);
    ASSERT_THAT(ordinary.decorations, testing::ElementsAre(1u, 1u));
    ASSERT_THAT(ordinary.fromSnapshot, testing::ElementsAre(true, true));

    const DrawnTexts atTheLimit = DrawTexts(document, ordinary.decorationBytes, drawWithViewport);
    EXPECT_THAT(atTheLimit.decorations, testing::ElementsAre(1u, 1u));
    EXPECT_THAT(atTheLimit.fromSnapshot, testing::ElementsAre(true, true));
    EXPECT_FALSE(IsOverTheDecorationLimit(document, ordinary.decorationBytes));

    const DrawnTexts overTheLimit =
        DrawTexts(document, ordinary.decorationBytes - 1u, drawWithViewport);
    EXPECT_THAT(overTheLimit.decorations, testing::ElementsAre(1u, 1u));
    EXPECT_THAT(overTheLimit.fromSnapshot, testing::ElementsAre(false, false));
    EXPECT_TRUE(IsOverTheDecorationLimit(document, ordinary.decorationBytes - 1u));
  }
}

TEST(RendererSnapshotTests, FirstLineBoxOfTextIsCapturedWithoutItsSourceEntity) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  Registry source;
  components::ComputedTextComponent text;
  text.spans.emplace_back();
  text.spans.back().text = "X";
  text.spans.back().end = 1;
  components::ComputedTextComponent::TextSpan box;
  box.sourceEntity = source.create();
  box.pseudoLineHeightPx = 30.0;
  const Entity boxEntity = box.sourceEntity;
  text.firstLineRootBox =
      std::make_shared<const components::ComputedTextComponent::TextSpan>(std::move(box));

  ::testing::NiceMock<MockRendererInterface> renderer;
  RenderSnapshot snapshot;
  RenderSnapshotRecorder recorder(snapshot, renderer);
  recorder.drawText(source, text, TextParams{});
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillOnce([](Registry&, const components::ComputedTextComponent& replay, const TextParams&) {
        ASSERT_THAT(replay.firstLineRootBox, testing::NotNull());
        EXPECT_THAT(replay.firstLineRootBox->sourceEntity, testing::Eq(Entity(entt::null)));
        EXPECT_THAT(replay.firstLineRootBox->pseudoLineHeightPx, testing::Optional(30.0));
      });
  RendererDriver driver(renderer);
  driver.draw(snapshot);
  EXPECT_EQ(text.firstLineRootBox->sourceEntity, boxEntity) << "the source text does not change";
}

TEST(RendererSnapshotTests, TextRootGlyphSelectionIsSharedOnlyWithinAFontDomain) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  // Two group draws of one text root share its SVG glyph selection when recorded. Replay shares a
  // rebuilt selection between them only when their faces were captured into a font domain;
  // without one, each draw replays in a temporary registry of its own.
  const auto replayedSelectors = [](std::size_t maximumCapturedFontBytes) {
    ::testing::NiceMock<MockRendererInterface> renderer;
    RenderSnapshot snapshot;
    {
      RenderSnapshotRecorder recorder(snapshot, renderer, maximumCapturedFontBytes);
      Registry source;
      components::ComputedTextComponent text;
      TextParams params;
      params.svgGlyphSelector = std::make_shared<OpenTypeSvgGlyphSelector>();
      recorder.drawText(source, text, params);
      recorder.drawText(source, text, params);
    }
    std::vector<std::shared_ptr<OpenTypeSvgGlyphSelector>> selectors;
    EXPECT_CALL(renderer, drawText(_, _, _))
        .Times(2)
        .WillRepeatedly(
            [&](Registry&, const components::ComputedTextComponent&, const TextParams& params) {
              selectors.push_back(params.svgGlyphSelector);
            });
    RendererDriver driver(renderer);
    driver.draw(snapshot);
    return selectors;
  };

  const auto captured = replayedSelectors(RenderSnapshot::kMaximumCapturedFontBytes);
  ASSERT_THAT(captured, testing::SizeIs(2));
  EXPECT_THAT(captured[0], testing::NotNull());
  EXPECT_THAT(captured[1], testing::Eq(captured[0]));

  const auto refused = replayedSelectors(0);
  ASSERT_THAT(refused, testing::SizeIs(2));
  EXPECT_THAT(refused[0], testing::IsNull());
  EXPECT_THAT(refused[1], testing::IsNull());
}

TEST(RendererSnapshotTests, DecorationMetadataReplaysConcurrentlyWithoutSourceBudget) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  auto sourceFamily = std::make_shared<components::DocumentResourceFamilyBudget>();
  RenderSnapshot snapshot;
  {
    std::array<components::TextDecorationOrigin, 1> origins{};
    origins[0].lines = TextDecoration::Underline;
    components::ComputedTextComponent text;
    text.spans.emplace_back();
    text.spans.back().textDecoration = TextDecoration::Underline;
    text.spans.back().decorations = components::TextDecorationData::Create(sourceFamily, origins);
    ::testing::NiceMock<MockRendererInterface> renderer;
    RenderSnapshotRecorder recorder(snapshot, renderer);
    Registry source;
    recorder.drawText(source, text, TextParams{});
  }
  EXPECT_EQ(sourceFamily->retainedBytes(components::DocumentResourceFamilyBudget::Kind::Geometry),
            0u);
  const auto replay = [&snapshot]() {
    ::testing::NiceMock<MockRendererInterface> renderer;
    std::size_t count = 0;
    EXPECT_CALL(renderer, drawText(_, _, _))
        .WillOnce([&](Registry&, const components::ComputedTextComponent& text, const TextParams&) {
          ASSERT_THAT(text.spans[0].decorations, testing::NotNull());
          count = text.spans[0].decorations->origins().size();
        });
    snapshot.replay(renderer);
    return count;
  };
  auto first = std::async(std::launch::async, replay);
  auto second = std::async(std::launch::async, replay);
  EXPECT_EQ(first.get(), 1u);
  EXPECT_EQ(second.get(), 1u);
  EXPECT_FALSE(sourceFamily->securityStats().rejected);
}

// The box of the text element, to which the tspan aligns, has the size after `font-size-adjust`. A
// draw that lays the text out itself, with no earlier measurement, places the tspan the same way.
TEST(RendererSnapshotTests, LineAlignedTextIsDrawnWhereItIsMeasured) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  const auto makeDocument = [](std::string_view adjust) {
    return MakeDocument("<text id='t' x='10' y='100' style='font-size:20px;font-size-adjust:" +
                        std::string(adjust) +
                        "'><tspan style='font-size:10px;font-size-adjust:none;vertical-align:top'>A"
                        "</tspan></text><use href='#t'/>");
  };
  const auto measuredBaseline = [&](std::string_view adjust) {
    SVGDocument document = makeDocument(adjust);
    const auto text = document.querySelector("#t")->cast<SVGTextElement>();
    return ValueOrTestFailure(text.getStartPositionOfChar(0)).y;
  };
  const double measured = measuredBaseline("1");
  ASSERT_THAT(measured, testing::Lt(measuredBaseline("none") - 1.0))
      << "the adjustment makes the box of the text element taller";

  ::testing::NiceMock<MockRendererInterface> renderer;
  std::vector<double> drawn;
  ON_CALL(renderer, drawText(_, _, _))
      .WillByDefault([&](Registry& registry, const components::ComputedTextComponent& text,
                         const TextParams& params) {
        const TextDrawGeometry geometry =
            PrepareTextDrawGeometry(registry, text, params, registry.ctx().get<TextEngine>());
        for (const TextRun& run : geometry.runs) {
          for (const TextGlyph& glyph : run.glyphs) {
            drawn.push_back(glyph.yPosition);
          }
        }
      });
  const auto isMeasured = testing::DoubleNear(measured, 1e-3);
  RendererDriver driver(renderer);
  {
    SVGDocument document = makeDocument("1");
    driver.draw(document);
    EXPECT_THAT(drawn, testing::ElementsAre(isMeasured, isMeasured)) << "the text and its copy";
  }

  SVGDocument document = makeDocument("1");
  const RenderSnapshot snapshot = driver.captureRenderSnapshot(document);
  drawn.clear();
  driver.draw(snapshot);
  EXPECT_THAT(drawn, testing::ElementsAre(isMeasured, isMeasured)) << "a replayed snapshot";
}

TEST(RendererSnapshotTests, PreparedTextRunsUseFontsFromReplayRegistry) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  ::testing::NiceMock<MockRendererInterface> renderer;
  RendererDriver driver(renderer);
  RenderSnapshot snapshot;
  {
    SVGDocument document = MakeDocument(R"svg(
      <defs><clipPath id="clip"><rect width="200" height="200"/></clipPath></defs>
      <text x="10" y="60" font-family="sans-serif" font-size="48"
            text-decoration="underline" style="text-decoration-thickness:4px">A<tspan clip-path="url(#clip)"
            style="text-decoration:underline;text-decoration-thickness:2px">B</tspan>C</text>
    )svg");
    snapshot = driver.captureRenderSnapshot(document);
    EXPECT_EQ(snapshot.liveRegistryReferenceCountForTesting(document.registry()), 0u);
  }

  std::size_t drawCount = 0;
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillRepeatedly([&](Registry& registry, const components::ComputedTextComponent& text,
                          const TextParams& params) {
        ++drawCount;
        ASSERT_THAT(params.preparedTextDraw, testing::NotNull());
        const auto& fonts = registry.ctx().get<FontManager>();
        for (const TextRun& run : params.preparedTextDraw->runs) {
          if (!run.glyphs.empty()) {
            EXPECT_THAT(fonts.fontData(run.font), testing::Not(testing::IsEmpty()));
          }
        }
        for (const auto& span : text.spans) {
          if (span.decorations) {
            for (const auto& origin : span.decorations->origins()) {
              if (origin.font) {
                EXPECT_THAT(fonts.fontData(origin.font->font), testing::Not(testing::IsEmpty()));
              }
            }
          }
        }
      });

  driver.draw(snapshot);
  EXPECT_GE(drawCount, 2u);
}

TEST(RendererSnapshotTests, PreparedFontsFromDistinctSourceRegistriesKeepSeparateReplayDomains) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  ::testing::NiceMock<MockRendererInterface> renderer;
  RenderSnapshot snapshot;
  {
    Registry first;
    Registry second;
    auto& firstManager = first.ctx().emplace<FontManager>(first);
    auto& secondManager = second.ctx().emplace<FontManager>(second);
    const FontHandle firstFont =
        firstManager.loadFontData(embedded::kPublicSansMediumOtf, FontDataTrust::Trusted);
    const FontHandle secondFont =
        secondManager.loadFontData(embedded::kRobotoRegularTtf, FontDataTrust::Trusted);
    ASSERT_TRUE(static_cast<bool>(firstFont));
    ASSERT_TRUE(static_cast<bool>(secondFont));
    EXPECT_EQ(firstFont.entity(), secondFont.entity());

    RenderSnapshotRecorder recorder(snapshot, renderer);
    const components::ComputedTextComponent text;
    for (const auto [registry, font] :
         {std::pair<Registry*, FontHandle>{&first, firstFont}, {&second, secondFont}}) {
      auto prepared = std::make_shared<PreparedTextDraw>();
      TextRun run;
      run.font = font;
      run.glyphs.push_back(TextGlyph{.glyphIndex = 1});
      prepared->runs.push_back(std::move(run));
      TextParams params;
      params.preparedTextDraw = std::move(prepared);
      recorder.drawText(*registry, text, params);
    }
  }

  EXPECT_FALSE(snapshot.fontPayloadLimitExceeded());
  Registry* firstReplayRegistry = nullptr;
  std::size_t drawCount = 0;
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillRepeatedly([&](Registry& registry, const components::ComputedTextComponent&,
                          const TextParams& params) {
        ASSERT_TRUE(params.preparedTextDraw);
        ASSERT_EQ(params.preparedTextDraw->runs.size(), 1u);
        if (drawCount == 0) {
          firstReplayRegistry = &registry;
        } else {
          EXPECT_NE(&registry, firstReplayRegistry);
        }
        const auto& fonts = registry.ctx().get<FontManager>();
        const auto bytes = fonts.fontData(params.preparedTextDraw->runs.front().font);
        const std::vector<uint8_t> actual(bytes.begin(), bytes.end());
        if (drawCount == 0) {
          EXPECT_EQ(actual, std::vector<uint8_t>(embedded::kPublicSansMediumOtf.begin(),
                                                 embedded::kPublicSansMediumOtf.end()));
        } else {
          EXPECT_EQ(actual, std::vector<uint8_t>(embedded::kRobotoRegularTtf.begin(),
                                                 embedded::kRobotoRegularTtf.end()));
        }
        ++drawCount;
      });

  snapshot.replay(renderer);
  EXPECT_EQ(drawCount, 2u);
}

TEST(RendererSnapshotTests, PreparedFallbackGlyphFontsUseFontsFromReplayRegistry) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  ::testing::NiceMock<MockRendererInterface> renderer;
  RenderSnapshot snapshot;
  {
    Registry source;
    auto& manager = source.ctx().emplace<FontManager>(source);
    const FontHandle primary =
        manager.loadFontData(embedded::kPublicSansMediumOtf, FontDataTrust::Trusted);
    const FontHandle fallback =
        manager.loadFontData(embedded::kRobotoRegularTtf, FontDataTrust::Trusted);
    ASSERT_TRUE(static_cast<bool>(primary));
    ASSERT_TRUE(static_cast<bool>(fallback));

    RenderSnapshotRecorder recorder(snapshot, renderer);
    const components::ComputedTextComponent text;
    auto prepared = std::make_shared<PreparedTextDraw>();
    TextRun run;
    run.font = primary;
    run.glyphs.push_back(TextGlyph{.glyphIndex = 1});
    run.glyphs.push_back(TextGlyph{.glyphIndex = 2, .font = fallback});
    prepared->runs.push_back(std::move(run));
    TextParams params;
    params.preparedTextDraw = std::move(prepared);
    recorder.drawText(source, text, params);
  }

  using Bytes = std::vector<uint8_t>;
  std::vector<Bytes> glyphFaces;
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillRepeatedly([&](Registry& registry, const components::ComputedTextComponent&,
                          const TextParams& params) {
        ASSERT_TRUE(params.preparedTextDraw);
        const auto& fonts = registry.ctx().get<FontManager>();
        for (const TextRun& run : params.preparedTextDraw->runs) {
          for (const TextGlyph& glyph : run.glyphs) {
            const auto bytes = fonts.fontData(GlyphFont(run, glyph));
            glyphFaces.emplace_back(bytes.begin(), bytes.end());
          }
        }
      });

  snapshot.replay(renderer);
  EXPECT_THAT(
      glyphFaces,
      testing::ElementsAre(
          Bytes(embedded::kPublicSansMediumOtf.begin(), embedded::kPublicSansMediumOtf.end()),
          Bytes(embedded::kRobotoRegularTtf.begin(), embedded::kRobotoRegularTtf.end())));
}

TEST(RendererSnapshotTests, FontPayloadLimitRejectsLaterFontWithoutRetainingItsBytes) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  ::testing::NiceMock<MockRendererInterface> renderer;
  RenderSnapshot snapshot;
  {
    Registry source;
    auto& fonts = source.ctx().emplace<FontManager>(source);
    const FontHandle first =
        fonts.loadFontData(embedded::kPublicSansMediumOtf, FontDataTrust::Trusted);
    const FontHandle second =
        fonts.loadFontData(embedded::kRobotoRegularTtf, FontDataTrust::Trusted);
    ASSERT_TRUE(static_cast<bool>(first));
    ASSERT_TRUE(static_cast<bool>(second));

    // Admit the first face plus its bounded identity/payload metadata, but not the second face.
    RenderSnapshotRecorder recorder(snapshot, renderer,
                                    embedded::kPublicSansMediumOtf.size() + 4096);
    const components::ComputedTextComponent text;
    for (const FontHandle font : {first, second}) {
      auto prepared = std::make_shared<PreparedTextDraw>();
      TextRun run;
      run.font = font;
      run.glyphs.push_back(TextGlyph{.glyphIndex = 1});
      // A fallback glyph whose face exceeds the payload limit has no face on replay.
      run.glyphs.push_back(TextGlyph{.glyphIndex = 2, .font = second});
      prepared->runs.push_back(std::move(run));
      TextParams params;
      params.preparedTextDraw = std::move(prepared);
      recorder.drawText(source, text, params);
    }
  }

  EXPECT_TRUE(snapshot.fontPayloadLimitExceeded());
  std::size_t drawCount = 0;
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillRepeatedly([&](Registry& registry, const components::ComputedTextComponent&,
                          const TextParams& params) {
        ASSERT_TRUE(params.preparedTextDraw);
        ASSERT_EQ(params.preparedTextDraw->runs.size(), 1u);
        const auto& fonts = registry.ctx().get<FontManager>();
        const auto bytes = fonts.fontData(params.preparedTextDraw->runs.front().font);
        EXPECT_EQ(bytes.empty(), drawCount == 1);
        // The glyph whose face was not retained is skipped like `.notdef` instead of drawing its
        // glyph id in the run's face.
        std::vector<int> glyphIndices;
        for (const TextGlyph& glyph : params.preparedTextDraw->runs.front().glyphs) {
          glyphIndices.push_back(glyph.glyphIndex);
        }
        EXPECT_THAT(glyphIndices, testing::ElementsAre(1, 0));
        ++drawCount;
      });
  snapshot.replay(renderer);
  EXPECT_EQ(drawCount, 2u);
}

TEST(RendererSnapshotTests, FeImageFragmentReferencesAreClearedBeforeReplay) {
  DONNER_SKIP_UNLESS_FILTERS_BUILT_IN();
  SVGDocument document = MakeDocument(R"svg(
    <defs>
      <filter id="f">
        <feImage href="#source" />
      </filter>
      <rect id="source" x="0" y="0" width="2" height="2" fill="red" />
    </defs>
    <rect x="1" y="2" width="8" height="6" filter="url(#f)" fill="blue" />
  )svg");

  ::testing::NiceMock<MockRendererInterface> renderer;
  RendererDriver driver(renderer);

  RenderSnapshot snapshot = driver.captureRenderSnapshot(document);
  EXPECT_EQ(snapshot.liveRegistryReferenceCountForTesting(document.registry()), 0u);

  std::vector<components::FilterGraph> replayedFilterGraphs;
  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, pushFilterLayer(_, _))
      .WillRepeatedly([&](const components::FilterGraph& filterGraph, const std::optional<Box2d>&) {
        replayedFilterGraphs.push_back(filterGraph);
      });
  EXPECT_CALL(renderer, drawPath(_, _)).Times(AtLeast(1));

  driver.draw(snapshot);

  ASSERT_FALSE(replayedFilterGraphs.empty());
  ASSERT_FALSE(replayedFilterGraphs.front().nodes.empty());
  const auto* image = std::get_if<components::filter_primitive::Image>(
      &replayedFilterGraphs.front().nodes.front().primitive);
  ASSERT_NE(image, nullptr);
  EXPECT_TRUE(image->fragmentId.empty());
  EXPECT_FALSE(image->svgSubDocument);
}

TEST(RendererSnapshotTests, TextPaintReferencesAreSnapshotOwned) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = MakeDocument(R"svg(
    <defs>
      <linearGradient id="g" x1="0" y1="0" x2="1" y2="0">
        <stop offset="0" stop-color="red" />
        <stop offset="1" stop-color="red" />
      </linearGradient>
    </defs>
    <text x="1" y="12" fill="url(#g) blue">Hello</text>
  )svg");

  ::testing::NiceMock<MockRendererInterface> renderer;
  RendererDriver driver(renderer);

  RenderSnapshot snapshot = driver.captureRenderSnapshot(document);
  EXPECT_EQ(snapshot.liveRegistryReferenceCountForTesting(document.registry()), 0u);

  std::optional<SVGElement> maybeGradient = document.querySelector("linearGradient");
  ASSERT_TRUE(maybeGradient.has_value());
  maybeGradient->remove();
  EXPECT_EQ(snapshot.liveRegistryReferenceCountForTesting(document.registry()), 0u);

  std::vector<components::PaintResolvedReference> replayedSpanFillRefs;
  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillRepeatedly([&](Registry& registry, const components::ComputedTextComponent& text,
                          const TextParams&) {
        EXPECT_NE(&registry, &document.registry());
        for (const auto& span : text.spans) {
          if (const auto* ref = PaintReference(span.resolvedFill)) {
            replayedSpanFillRefs.push_back(*ref);
          }
        }
      });

  driver.draw(snapshot);

  ASSERT_FALSE(replayedSpanFillRefs.empty());
  const components::PaintResolvedReference& ref = replayedSpanFillRefs.back();
  EXPECT_NE(ref.reference.handle.registry(), &document.registry());
  EXPECT_NE(ref.reference.handle.try_get<components::ComputedGradientComponent>(), nullptr);
}

TEST(RendererSnapshotTests, RepeatedUseInstancesShareSnapshotPathPayload) {
  SVGDocument document = MakeDocument(R"svg(
    <defs>
      <path id="shape" d="M 1 2 L 9 2 L 9 8 L 1 8 Z" />
    </defs>
    <use href="#shape" x="0" y="0" fill="red" />
    <use href="#shape" x="2" y="0" fill="green" />
    <use href="#shape" x="4" y="0" fill="blue" />
    <use href="#shape" x="6" y="0" fill="yellow" />
  )svg");

  ::testing::NiceMock<MockRendererInterface> renderer;
  RendererDriver driver(renderer);

  RenderSnapshot snapshot = driver.captureRenderSnapshot(document);
  EXPECT_EQ(snapshot.liveRegistryReferenceCountForTesting(document.registry()), 0u);

  std::optional<SVGElement> maybeShape = document.querySelector("#shape");
  ASSERT_TRUE(maybeShape.has_value());
  maybeShape->remove();

  std::vector<const Path*> replayedPathPointers;
  std::vector<std::string> replayedPathData;
  EXPECT_CALL(renderer, beginFrame(_)).Times(1);
  EXPECT_CALL(renderer, endFrame()).Times(1);
  EXPECT_CALL(renderer, drawPath(_, _))
      .WillRepeatedly([&](const PathShape& shape, const StrokeParams&) {
        ASSERT_NE(shape.path, nullptr);
        replayedPathPointers.push_back(shape.path);
        replayedPathData.push_back(std::string(shape.path->toSVGPathData()));
      });

  driver.draw(snapshot);

  ASSERT_EQ(replayedPathPointers.size(), 4u);
  for (std::size_t i = 1; i < replayedPathPointers.size(); ++i) {
    EXPECT_EQ(replayedPathPointers[i], replayedPathPointers.front());
    EXPECT_EQ(replayedPathData[i], replayedPathData.front());
  }
  EXPECT_EQ(replayedPathData.front(), "M 1 2 L 9 2 L 9 8 L 1 8 Z");
}

TEST(RendererSnapshotTests, DistinctPathsAtReusedAddressDoNotAlias) {
  ::testing::NiceMock<MockRendererInterface> renderer;
  RenderSnapshot snapshot;
  {
    RenderSnapshotRecorder recorder(snapshot, renderer);
    Path localPath =
        PathBuilder().moveTo({0, 0}).lineTo({10, 0}).lineTo({10, 10}).closePath().build();
    recorder.drawPath(PathShape{&localPath, FillRule::NonZero}, StrokeParams{});

    localPath = PathBuilder().moveTo({0, 0}).lineTo({20, 0}).lineTo({20, 20}).closePath().build();
    recorder.drawPath(PathShape{&localPath, FillRule::NonZero}, StrokeParams{});
  }

  std::vector<const Path*> replayedPathPointers;
  std::vector<std::string> replayedPathData;
  EXPECT_CALL(renderer, drawPath(_, _))
      .WillRepeatedly([&](const PathShape& shape, const StrokeParams&) {
        ASSERT_NE(shape.path, nullptr);
        replayedPathPointers.push_back(shape.path);
        replayedPathData.push_back(std::string(shape.path->toSVGPathData()));
      });

  snapshot.replay(renderer);

  ASSERT_EQ(replayedPathPointers.size(), 2u);
  EXPECT_NE(replayedPathPointers[0], replayedPathPointers[1]);
  EXPECT_EQ(replayedPathData[0], "M 0 0 L 10 0 L 10 10 Z");
  EXPECT_EQ(replayedPathData[1], "M 0 0 L 20 0 L 20 20 Z");
}

TEST(RendererSnapshotTests, CommandLimitExceededFailsClosedAndClearsRecordedCommands) {
  ::testing::NiceMock<MockRendererInterface> renderer;
  RenderSnapshot snapshot;
  {
    RenderSnapshotRecorder recorder(snapshot, renderer);
    recorder.setMaximumCommandCount(4u);
    for (int i = 0; i < 10; ++i) {
      recorder.drawRect(Box2d::FromXYWH(0.0, 0.0, 4.0, 4.0), StrokeParams{});
    }
  }

  EXPECT_TRUE(snapshot.commandLimitExceeded());
  EXPECT_EQ(snapshot.commandCount(), 0u);
  EXPECT_CALL(renderer, drawRect(_, _)).Times(0);
  snapshot.replay(renderer);
}

TEST(RendererSnapshotTests, RepeatedMaskImageSharesDeduplicatedSnapshotPayload) {
  SVGDocument document = MakeDocument(R"svg(
    <rect id="host" width="8" height="8" fill="green" />
  )svg");
  const auto host = document.querySelector("#host");
  ASSERT_TRUE(host.has_value());

  ImageResource raster;
  raster.width = 64;
  raster.height = 64;
  raster.data.assign(64u * 64u * 4u, 255u);

  ::testing::NiceMock<MockRendererInterface> renderer;
  RenderSnapshot snapshot;
  {
    RenderSnapshotRecorder recorder(snapshot, renderer);
    ImageParams params;
    params.targetRect = Box2d::FromXYWH(0.0, 0.0, 64.0, 64.0);
    params.sourceEntity = host->unsafeEntityHandle();
    for (int i = 0; i < 64; ++i) {
      recorder.drawImage(raster, params);
    }
  }

  EXPECT_FALSE(snapshot.commandLimitExceeded());
  EXPECT_FALSE(snapshot.imagePayloadLimitExceeded());
  EXPECT_EQ(snapshot.commandCount(), 64u);
  EXPECT_EQ(snapshot.capturedImagePayloadBytesForTesting(), raster.data.size());

  const std::uint8_t* firstReplayedData = nullptr;
  int replayCount = 0;
  EXPECT_CALL(renderer, drawImage(_, _))
      .Times(64)
      .WillRepeatedly([&](const ImageResource& replayed, const ImageParams&) {
        if (firstReplayedData == nullptr) {
          firstReplayedData = replayed.data.data();
        } else {
          EXPECT_EQ(replayed.data.data(), firstReplayedData);
        }
        ++replayCount;
      });
  snapshot.replay(renderer);
  EXPECT_EQ(replayCount, 64);
}

TEST(RendererSnapshotTests, SnapshotImagePayloadBudgetFailsClosedWhenExceeded) {
  ImageResource raster;
  raster.width = 32;
  raster.height = 32;
  raster.data.assign(32u * 32u * 4u, 255u);

  RendererCssMaskWorkBudget maskBudget;
  ::testing::NiceMock<MockRendererInterface> renderer;
  ON_CALL(renderer, cssMaskWorkBudget()).WillByDefault(::testing::Return(&maskBudget));

  RenderSnapshot snapshot;
  {
    RenderSnapshotRecorder recorder(snapshot, renderer);
    recorder.setMaximumCapturedImageBytesForTesting(raster.data.size() * 2u);
    ImageParams params;
    params.targetRect = Box2d::FromXYWH(0.0, 0.0, 32.0, 32.0);
    // Uncached draws charge each copy; the 3rd exceeds the 2x byte limit and fails closed.
    for (int i = 0; i < 5; ++i) {
      recorder.drawImage(raster, params);
    }
  }

  EXPECT_TRUE(snapshot.imagePayloadLimitExceeded());
  EXPECT_TRUE(snapshot.commandLimitExceeded());
  EXPECT_TRUE(maskBudget.maskCompositeExhausted);
  EXPECT_EQ(snapshot.commandCount(), 0u);
  EXPECT_CALL(renderer, drawImage(_, _)).Times(0);
  snapshot.replay(renderer);
}

TEST(RendererSnapshotTests, SnapshotTextPayloadBudgetFailsClosedWhenExceeded) {
  Registry registry;
  components::ComputedTextComponent text;
  components::ComputedTextComponent::TextSpan span;
  span.text = RcString(std::string(64, 'A'));
  span.start = 0;
  span.end = 64;
  text.spans.push_back(std::move(span));

  TextParams params;
  auto prepared = std::make_shared<PreparedTextDraw>();
  TextRun run;
  run.glyphs.resize(256);
  prepared->runs.push_back(std::move(run));
  params.preparedTextDraw = std::move(prepared);

  RendererCssMaskWorkBudget maskBudget;
  ::testing::NiceMock<MockRendererInterface> renderer;
  ON_CALL(renderer, cssMaskWorkBudget()).WillByDefault(::testing::Return(&maskBudget));

  // Measure one draw's payload size, then cap at 2x so the 3rd draw exceeds the budget.
  RenderSnapshot probeSnapshot;
  {
    RenderSnapshotRecorder probeRecorder(probeSnapshot, renderer);
    probeRecorder.drawText(registry, text, params);
  }
  const std::size_t singleDrawBytes = probeSnapshot.capturedTextPayloadBytesForTesting();
  ASSERT_GT(singleDrawBytes, 0u);

  RenderSnapshot snapshot;
  {
    RenderSnapshotRecorder recorder(snapshot, renderer);
    recorder.setMaximumCapturedTextBytesForTesting(singleDrawBytes * 2u);
    for (int i = 0; i < 6; ++i) {
      recorder.drawText(registry, text, params);
    }
  }

  EXPECT_TRUE(snapshot.textPayloadLimitExceeded());
  EXPECT_TRUE(snapshot.commandLimitExceeded());
  EXPECT_TRUE(maskBudget.maskCompositeExhausted);
  EXPECT_EQ(snapshot.commandCount(), 0u);
  EXPECT_CALL(renderer, drawText(_, _, _)).Times(0);
  snapshot.replay(renderer);
}

/// Bytes that a draw of \p text adds to the text payload of a new snapshot.
std::size_t CapturedTextPayloadBytes(const components::ComputedTextComponent& text,
                                     const TextParams& params = {}) {
  Registry registry;
  ::testing::NiceMock<MockRendererInterface> renderer;
  RenderSnapshot snapshot;
  RenderSnapshotRecorder recorder(snapshot, renderer);
  recorder.drawText(registry, text, params);
  return snapshot.capturedTextPayloadBytesForTesting();
}

/// Text with one span that owns no heap storage.
components::ComputedTextComponent MakeSingleSpanText() {
  components::ComputedTextComponent text;
  components::ComputedTextComponent::TextSpan span;
  span.text = RcString("A");
  span.start = 0;
  span.end = 1;
  text.spans.push_back(std::move(span));
  return text;
}

TEST(RendererSnapshotTests, SnapshotTextPayloadChargesPerCharacterPositions) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  constexpr std::size_t kCharacters = 512;
  SVGDocument document =
      MakeDocument("<text x=\"1\" y=\"12\">" + std::string(kCharacters, 'A') + "</text>");
  ::testing::NiceMock<MockRendererInterface> renderer;
  RendererDriver driver(renderer);
  (void)driver.captureRenderSnapshot(document);

  const auto view = document.registry().view<components::ComputedTextComponent>();
  ASSERT_NE(view.begin(), view.end());
  const auto& text = view.get<components::ComputedTextComponent>(*view.begin());
  ASSERT_EQ(text.spans.size(), 1u);
  ASSERT_EQ(text.spans[0].xList.size(), kCharacters);

  // The span and its characters fit, but the position and owner lists that the copy owns do not.
  const std::size_t spanAndTextBytes =
      sizeof(components::ComputedTextComponent::TextSpan) + kCharacters;
  const std::size_t positionBytes =
      4u * kCharacters * (sizeof(std::optional<Lengthd>) + sizeof(Entity));

  RenderSnapshot snapshot;
  {
    RenderSnapshotRecorder recorder(snapshot, renderer);
    recorder.setMaximumCapturedTextBytesForTesting(spanAndTextBytes + positionBytes - 1u);
    recorder.drawText(document.registry(), text, TextParams());
  }

  EXPECT_TRUE(snapshot.textPayloadLimitExceeded());
  EXPECT_EQ(snapshot.commandCount(), 0u);
}

TEST(RendererSnapshotTests, SnapshotTextPayloadChargesEveryListOfASpan) {
  using TextSpan = components::ComputedTextComponent::TextSpan;
  constexpr std::size_t kCount = 64;

  struct Member {
    std::string_view name;
    std::size_t elementBytes;
    void (*fill)(TextSpan& span);
  };
  const std::array kMembers{
      Member{"xList", sizeof(std::optional<Lengthd>), [](TextSpan& s) { s.xList.resize(kCount); }},
      Member{"yList", sizeof(std::optional<Lengthd>), [](TextSpan& s) { s.yList.resize(kCount); }},
      Member{"dxList", sizeof(std::optional<Lengthd>),
             [](TextSpan& s) { s.dxList.resize(kCount); }},
      Member{"dyList", sizeof(std::optional<Lengthd>),
             [](TextSpan& s) { s.dyList.resize(kCount); }},
      Member{"xListOwners", sizeof(Entity), [](TextSpan& s) { s.xListOwners.resize(kCount); }},
      Member{"yListOwners", sizeof(Entity), [](TextSpan& s) { s.yListOwners.resize(kCount); }},
      Member{"dxListOwners", sizeof(Entity), [](TextSpan& s) { s.dxListOwners.resize(kCount); }},
      Member{"dyListOwners", sizeof(Entity), [](TextSpan& s) { s.dyListOwners.resize(kCount); }},
      Member{"rotateList", sizeof(double), [](TextSpan& s) { s.rotateList.resize(kCount); }},
      Member{"ancestorBaselineShifts", sizeof(TextSpan::AncestorShift),
             [](TextSpan& s) { s.ancestorBaselineShifts.resize(kCount); }},
      Member{"bidiEmbeddings", sizeof(TextSpan::BidiEmbedding),
             [](TextSpan& s) { s.bidiEmbeddings.resize(kCount); }},
      Member{"pathSpline", sizeof(Path::Command) + sizeof(Vector2d),
             [](TextSpan& s) {
               PathBuilder builder;
               builder.moveTo(Vector2d());
               for (std::size_t i = 1; i < kCount; ++i) {
                 builder.lineTo(Vector2d(static_cast<double>(i), 0.0));
               }
               s.pathSpline = builder.build();
             }},
  };

  const std::size_t emptySpanBytes = CapturedTextPayloadBytes(MakeSingleSpanText());
  for (const Member& member : kMembers) {
    SCOPED_TRACE(member.name);
    components::ComputedTextComponent text = MakeSingleSpanText();
    member.fill(text.spans[0]);
    EXPECT_GE(CapturedTextPayloadBytes(text), emptySpanBytes + kCount * member.elementBytes);
  }
}

TEST(RendererSnapshotTests, SnapshotTextPayloadChargesTheFontListOfPseudoElements) {
  constexpr std::size_t kCount = 100;
  SmallVector<RcString, 1> families;
  for (std::size_t i = 0; i < kCount; ++i) {
    families.push_back(RcString("Family"));
  }
  components::ComputedTextComponent text = MakeSingleSpanText();
  text.spans[0].setFontFamilies(families);
  const std::size_t sharedListBytes = CapturedTextPayloadBytes(text);
  text.spans[0].hasFirstLinePseudoStyle = true;
  EXPECT_GE(CapturedTextPayloadBytes(text), sharedListBytes + kCount * sizeof(RcString));
}

TEST(RendererSnapshotTests, SnapshotTextPayloadChargesTheFontListOfTheFirstLineBox) {
  constexpr std::size_t kCount = 100;
  SmallVector<RcString, 1> families;
  for (std::size_t i = 0; i < kCount; ++i) {
    families.push_back(RcString("Family"));
  }
  components::ComputedTextComponent text = MakeSingleSpanText();
  components::ComputedTextComponent::TextSpan box{};
  box.setFontFamilies(families);
  text.firstLineRootBox = std::make_shared<const components::ComputedTextComponent::TextSpan>(box);
  const std::size_t sharedListBytes = CapturedTextPayloadBytes(text);
  box.hasFirstLinePseudoStyle = true;
  text.firstLineRootBox = std::make_shared<const components::ComputedTextComponent::TextSpan>(box);
  EXPECT_GE(CapturedTextPayloadBytes(text), sharedListBytes + kCount * sizeof(RcString));
}

TEST(RendererSnapshotTests, SnapshotTextPayloadChargesOwnerMapsAndDrawParameters) {
  constexpr std::size_t kCount = 64;
  const std::size_t emptyBytes = CapturedTextPayloadBytes(MakeSingleSpanText());

  components::ComputedTextComponent text = MakeSingleSpanText();
  for (std::size_t i = 0; i < kCount; ++i) {
    const auto owner = static_cast<Entity>(i);
    text.textLengthOwnerFontSizes[owner] = Lengthd();
    text.textLengthOwnerFontMetrics[owner] = nullptr;
    text.ownerSpanRanges[owner] = {};
  }
  EXPECT_GE(CapturedTextPayloadBytes(text),
            emptyBytes + kCount * (sizeof(decltype(text.textLengthOwnerFontSizes)::value_type) +
                                   sizeof(decltype(text.textLengthOwnerFontMetrics)::value_type) +
                                   sizeof(decltype(text.ownerSpanRanges)::value_type)));

  TextParams params;
  params.strokeParams.dashArray.assign(kCount, 1.0);
  params.fontFamilies.resize(kCount);
  EXPECT_GE(CapturedTextPayloadBytes(MakeSingleSpanText(), params),
            emptyBytes + kCount * (sizeof(double) + sizeof(RcString)));
}

/// The styles of `::first-line` and `::first-letter` count against the style limit of the document
/// for as long as they exist, so a snapshot that a host keeps must not keep them. Only the copy of
/// a `<use>` is laid out again at replay, and so only its draw has the box of the first line.
TEST(RendererSnapshotTests, SnapshotReleasesThePseudoElementStylesOfText) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  ::testing::NiceMock<MockRendererInterface> renderer;
  RenderSnapshot snapshot;
  std::vector<std::weak_ptr<const PropertyRegistry>> styles;
  {
    SVGDocument document = MakeDocument(R"svg(
      <style>
        text::first-line { fill: red; text-decoration: underline; }
        text::first-letter { fill: blue; text-decoration: overline; }
      </style>
      <text x="1" y="12">AB</text>
      <text id="tspans" x="1" y="24"><tspan>CD</tspan></text>
      <use href="#tspans" y="12"/>
    )svg");
    RendererDriver driver(renderer);
    snapshot = driver.captureRenderSnapshot(document);

    const auto view = document.registry().view<components::ComputedTextComponent>();
    for (const Entity entity : view) {
      const auto& text = view.get<components::ComputedTextComponent>(entity);
      ASSERT_THAT(text.firstLineRootBox, testing::NotNull());
      ASSERT_THAT(text.firstLineRootBox->pseudoStyle, testing::NotNull());
      styles.emplace_back(text.firstLineRootBox->pseudoStyle);
      for (const auto& span : text.spans) {
        for (const auto& style : {span.pseudoStyle, span.firstLineDecorationStyle.style,
                                  span.firstLetterDecorationStyle.style}) {
          if (style) {
            styles.emplace_back(style);
          }
        }
      }
    }
  }
  ASSERT_GT(snapshot.commandCount(), 0u);
  ASSERT_FALSE(styles.empty());
  std::size_t drawsWithBox = 0;
  ::testing::NiceMock<MockRendererInterface> replayRenderer;
  EXPECT_CALL(replayRenderer, drawText(_, _, _))
      .WillRepeatedly(
          [&](Registry&, const components::ComputedTextComponent& replay, const TextParams&) {
            drawsWithBox += replay.firstLineRootBox != nullptr ? 1 : 0;
          });
  snapshot.replay(replayRenderer);
  EXPECT_GT(drawsWithBox, 0u) << "no captured draw has the box of the first line";
  EXPECT_THAT(styles, ::testing::Each(::testing::ResultOf(
                          "expired", [](const auto& style) { return style.expired(); },
                          ::testing::IsTrue())));
}

/// The font list of a pseudo-element can be a part of its style, and then keeps all of the style.
/// A replay needs the list to lay out the text again, so the snapshot has a copy of it.
TEST(RendererSnapshotTests, SnapshotCopiesTheFontListOfPseudoElements) {
  using FontList = SmallVector<RcString, 1>;
  struct Style {
    FontList fontFamily{RcString("First"), RcString("Second")};
  };
  auto style = std::make_shared<const Style>();
  const std::weak_ptr<const Style> keptStyle = style;
  const auto elementList = std::make_shared<const FontList>(FontList{RcString("Element")});

  components::ComputedTextComponent text;
  text.spans.resize(4);
  text.spans[0].hasFirstLetterPseudoStyle = true;
  text.spans[1].hasFirstLinePseudoStyle = true;
  text.spans[2].hasFirstLinePseudoStyle = true;
  for (std::size_t i = 0; i < 3; ++i) {
    text.spans[i].fontFamilies =
        std::shared_ptr<const FontList>(style, std::addressof(style->fontFamily));
  }
  text.spans[3].fontFamilies = elementList;
  components::ComputedTextComponent::TextSpan box{};
  box.hasFirstLinePseudoStyle = true;
  box.fontFamilies = std::shared_ptr<const FontList>(style, std::addressof(style->fontFamily));
  text.firstLineRootBox =
      std::make_shared<const components::ComputedTextComponent::TextSpan>(std::move(box));

  ::testing::NiceMock<MockRendererInterface> renderer;
  RenderSnapshot snapshot;
  {
    RenderSnapshotRecorder recorder(snapshot, renderer, /*maximumCapturedFontBytes=*/0);
    Registry source;
    recorder.drawText(source, text, TextParams{});
  }
  text.spans.clear();
  text.firstLineRootBox.reset();
  style.reset();
  EXPECT_TRUE(keptStyle.expired()) << "the snapshot keeps the style of a pseudo-element";

  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillOnce([&](Registry&, const components::ComputedTextComponent& replay, const TextParams&) {
        ASSERT_THAT(replay.spans, testing::SizeIs(4));
        for (std::size_t i = 0; i < 3; ++i) {
          SCOPED_TRACE(testing::Message() << "span " << i);
          EXPECT_THAT(replay.spans[i].fontFamilyList(),
                      testing::ElementsAre(RcString("First"), RcString("Second")));
          EXPECT_THAT(replay.spans[i].fontFamilies, testing::Eq(replay.spans[0].fontFamilies))
              << "spans with the same list should share one copy";
        }
        EXPECT_THAT(replay.spans[3].fontFamilies, testing::Eq(elementList));
        ASSERT_THAT(replay.firstLineRootBox, testing::NotNull());
        EXPECT_THAT(replay.firstLineRootBox->fontFamilyList(),
                    testing::ElementsAre(RcString("First"), RcString("Second")));
        EXPECT_THAT(replay.firstLineRootBox->fontFamilies,
                    testing::Eq(replay.spans[0].fontFamilies))
            << "the box should share the copy of the first span";
      });
  RendererDriver driver(renderer);
  driver.draw(snapshot);
}

TEST(RendererSnapshotTests, SnapshotFilterPayloadBudgetFailsClosedWhenExceeded) {
  DONNER_SKIP_UNLESS_FILTERS_BUILT_IN();
  components::FilterGraph filterGraph;
  components::FilterNode node;
  components::filter_primitive::ConvolveMatrix convolve;
  convolve.orderX = 64;
  convolve.orderY = 64;
  convolve.kernelMatrix.assign(4096, 1.0);
  node.primitive = std::move(convolve);
  filterGraph.nodes.push_back(std::move(node));

  RendererCssMaskWorkBudget maskBudget;
  ::testing::NiceMock<MockRendererInterface> renderer;
  ON_CALL(renderer, cssMaskWorkBudget()).WillByDefault(::testing::Return(&maskBudget));

  RenderSnapshot probeSnapshot;
  {
    RenderSnapshotRecorder probeRecorder(probeSnapshot, renderer);
    probeRecorder.pushFilterLayer(filterGraph, std::nullopt);
  }
  const std::size_t singleFilterBytes = probeSnapshot.capturedFilterPayloadBytesForTesting();
  ASSERT_GE(singleFilterBytes, 4096u * sizeof(double));

  RenderSnapshot snapshot;
  {
    RenderSnapshotRecorder recorder(snapshot, renderer);
    recorder.setMaximumCapturedFilterBytesForTesting(singleFilterBytes * 2u);
    for (int i = 0; i < 6; ++i) {
      recorder.pushFilterLayer(filterGraph, std::nullopt);
      recorder.popFilterLayer();
    }
  }

  EXPECT_TRUE(snapshot.filterPayloadLimitExceeded());
  EXPECT_TRUE(snapshot.commandLimitExceeded());
  EXPECT_TRUE(maskBudget.maskCompositeExhausted);
  EXPECT_EQ(snapshot.commandCount(), 0u);
  EXPECT_CALL(renderer, pushFilterLayer(_, _)).Times(0);
  snapshot.replay(renderer);
}

TEST(RendererSnapshotTests, SupportsFilterLayersMatchesFilterRecording) {
  ::testing::NiceMock<MockRendererInterface> renderer;
  RenderSnapshot snapshot;
  RenderSnapshotRecorder recorder(snapshot, renderer);
  components::FilterGraph filterGraph;
  recorder.pushFilterLayer(filterGraph, std::nullopt);
  recorder.popFilterLayer();
  EXPECT_EQ(recorder.supportsFilterLayers(), snapshot.commandCount() == 2u);
}

TEST(RendererSnapshotTests, CustomEmphasisFallbackFontSurvivesSnapshotReplay) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  class FallbackEmphasisBackend final : public TextBackend {
  public:
    FontHandle primary;
    FontHandle fallback;

    FontVMetrics fontVMetrics(FontHandle) const override {
      return {.ascent = 800,
              .descent = -200,
              .lineGap = 0,
              .xHeight = 500,
              .capHeight = 714,
              .unitsPerEm = 1000};
    }
    float scaleForPixelHeight(FontHandle, float size) const override { return size / 1000.0f; }
    float scaleForEmToPixels(FontHandle, float size) const override { return size / 1000.0f; }
    std::optional<UnderlineMetrics> underlineMetrics(FontHandle) const override {
      return UnderlineMetrics{.position = -100, .thickness = 50};
    }
    std::optional<UnderlineMetrics> strikeoutMetrics(FontHandle) const override {
      return UnderlineMetrics{.position = 300, .thickness = 40};
    }
    std::optional<SubSuperMetrics> subSuperMetrics(FontHandle) const override {
      return std::nullopt;
    }
    Path glyphOutline(FontHandle font, int glyphIndex, float) const override {
      if (font == primary && glyphIndex == 10) {
        return PathBuilder().addRect(Box2d::FromXYWH(0, -8, 8, 8)).build();
      }
      if (font == fallback && glyphIndex == 11) {
        return PathBuilder().addRect(Box2d::FromXYWH(0, -6, 6, 6)).build();
      }
      return Path();
    }
    bool isBitmapOnly(FontHandle) const override { return false; }
    bool isCursive(uint32_t) const override { return false; }
    bool hasSmallCapsFeature(FontHandle) const override { return false; }
    std::optional<BitmapGlyph> bitmapGlyph(FontHandle, int, float) const override {
      return std::nullopt;
    }
    ShapedRun shapeRun(FontHandle font, float, std::string_view text, size_t begin, size_t length,
                       bool, FontVariant, bool) const override {
      ShapedRun run;
      const std::string_view slice = text.substr(begin, std::min(length, text.size() - begin));
      if (slice == "\xE2\x80\xBB") {
        run.glyphs.push_back(
            {.glyphIndex = font == fallback ? 11 : 0, .xAdvance = 10, .cluster = 0});
      } else {
        run.glyphs.push_back({.glyphIndex = 10, .xAdvance = 10, .cluster = 0});
      }
      return run;
    }
    double crossSpanKern(FontHandle, float, FontHandle, float, uint32_t, uint32_t,
                         bool) const override {
      return 0.0;
    }
  };

  ::testing::NiceMock<MockRendererInterface> renderer;
  RendererDriver driver(renderer);
  RenderSnapshot snapshot;
  {
    SVGDocument document = MakeDocument(R"svg(
      <text x="10" y="60" font-family="Primary, Fallback" font-size="32"
            style="text-emphasis-style:'※'">A</text>
    )svg");
    auto& registry = document.registry();
    auto& fonts = registry.ctx().emplace<FontManager>(registry);
    const auto addDataFont = [&](std::span<const uint8_t> bytes, std::string_view family) {
      auto data = std::make_shared<std::vector<uint8_t>>(bytes.begin(), bytes.end());
      css::FontFaceSource source;
      source.kind = css::FontFaceSource::Kind::Data;
      source.payload = std::move(data);
      source.trusted = true;
      css::FontFace face;
      face.familyName = RcString(family);
      face.sources.push_back(std::move(source));
      fonts.addFontFace(face);
      return fonts.findFont(RcString(family));
    };
    const FontHandle primary = addDataFont(embedded::kPublicSansMediumOtf, "Primary");
    const FontHandle fallback = addDataFont(embedded::kRobotoRegularTtf, "Fallback");
    ASSERT_TRUE(static_cast<bool>(primary));
    ASSERT_TRUE(static_cast<bool>(fallback));
    auto backend = std::make_unique<FallbackEmphasisBackend>();
    backend->primary = primary;
    backend->fallback = fallback;
    registry.ctx().emplace<TextEngine>(fonts, registry, std::move(backend));

    snapshot = driver.captureRenderSnapshot(document);
    EXPECT_EQ(snapshot.liveRegistryReferenceCountForTesting(registry), 0u);
  }

  bool sawFallbackFont = false;
  EXPECT_CALL(renderer, drawText(_, _, _))
      .WillRepeatedly([&](Registry& registry, const components::ComputedTextComponent& text,
                          const TextParams& params) {
        ASSERT_THAT(params.preparedTextDraw, testing::NotNull());
        const auto& fonts = registry.ctx().get<FontManager>();
        for (const auto& span : text.spans) {
          if (span.emphasis && span.emphasis->style.kind == TextEmphasisStyle::Kind::String) {
            ASSERT_TRUE(static_cast<bool>(span.emphasis->customMarkFont));
            EXPECT_THAT(fonts.fontData(span.emphasis->customMarkFont),
                        testing::ElementsAreArray(embedded::kRobotoRegularTtf));
            sawFallbackFont = true;
          }
        }
      });

  driver.draw(snapshot);
  EXPECT_TRUE(sawFallbackFont);
}

}  // namespace
}  // namespace donner::svg
