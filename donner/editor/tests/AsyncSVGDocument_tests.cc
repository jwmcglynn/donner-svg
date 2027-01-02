#include "donner/editor/AsyncSVGDocument.h"

#include <gmock/gmock.h>

#include <array>
#include <future>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>

#include "donner/base/RcString.h"
#include "donner/base/ThreadingConfig.h"
#include "donner/base/encoding/Base64.h"
#include "donner/editor/EditorCommand.h"
#include "donner/editor/tests/BitmapGoldenCompare.h"
#include "donner/editor/tests/PreviewScriptTestUtils.h"
#include "donner/svg/DonnerController.h"
#include "donner/svg/SVGGraphicsElement.h"
#include "donner/svg/parser/SVGParser.h"
#include "donner/svg/renderer/GifEncoder.h"
#include "donner/svg/renderer/Renderer.h"
#include "donner/svg/renderer/RendererDriver.h"
#include "donner/svg/renderer/RenderingContext.h"
#include "donner/svg/renderer/tests/RgbaTestMatchers.h"
#include "gtest/gtest.h"

namespace donner::editor {
namespace {

using ::donner::svg::test::Rgba;
using ::testing::AllOf;
using ::testing::DoubleNear;
using ::testing::Field;
using ::testing::Gt;
using ::testing::Lt;

constexpr std::string_view kTrivialSvg =
    R"(<svg xmlns="http://www.w3.org/2000/svg" width="100" height="100">
         <rect id="r1" x="0" y="0" width="10" height="10" fill="red"/>
       </svg>)";

constexpr std::string_view kReplacementSvg =
    R"(<svg xmlns="http://www.w3.org/2000/svg" width="100" height="100">
         <rect id="r2" x="50" y="50" width="20" height="20" fill="blue"/>
       </svg>)";

std::array<std::uint8_t, 4> PixelAt(const svg::RendererBitmap& bitmap, int x, int y) {
  const std::size_t offset =
      static_cast<std::size_t>(y) * bitmap.rowBytes + static_cast<std::size_t>(x) * 4u;
  return {
      bitmap.pixels[offset + 0u],
      bitmap.pixels[offset + 1u],
      bitmap.pixels[offset + 2u],
      bitmap.pixels[offset + 3u],
  };
}

svg::RendererBitmap RenderDocument(svg::SVGDocument& document) {
  svg::Renderer renderer;
  renderer.draw(document);
  return renderer.takeSnapshot();
}

/// \p ascii as a UTF-16 file with a byte order mark.
std::string AsciiAsUtf16(std::string_view ascii) {
  std::string file = "\xFF\xFE";
  for (const char ch : ascii) {
    file.push_back(ch);
    file.push_back('\0');
  }
  return file;
}

MATCHER_P2(Vector2dNear, expected, tolerance, "") {
  return testing::ExplainMatchResult(
      testing::AllOf(Field("x", &Vector2d::x, DoubleNear(expected.x, tolerance)),
                     Field("y", &Vector2d::y, DoubleNear(expected.y, tolerance))),
      arg, result_listener);
}

TEST(AsyncSVGDocumentTest, EmptyByDefault) {
  AsyncSVGDocument doc;
  EXPECT_FALSE(doc.hasDocument());
  EXPECT_EQ(doc.currentFrameVersion(), 0u);
  EXPECT_FALSE(doc.flushFrame());
  EXPECT_EQ(doc.currentFrameVersion(), 0u);
  EXPECT_FALSE(doc.lastFlushResult().appliedCommands);
  EXPECT_TRUE(doc.parseDiagnostics().empty());
  EXPECT_EQ(doc.parseDiagnosticsRevision(), 0u);
}

TEST(AsyncSVGDocumentTest, LoadFromStringSucceedsAndBumpsVersion) {
  AsyncSVGDocument doc;
  ASSERT_TRUE(doc.loadFromString(kTrivialSvg));
  EXPECT_TRUE(doc.hasDocument());
  EXPECT_EQ(doc.currentFrameVersion(), 1u);

  auto rect = doc.document().querySelector("#r1");
  ASSERT_TRUE(rect.has_value());
}

TEST(AsyncSVGDocumentTest, AnimationClockPreservesSourceIdentityAndCommands) {
  AsyncSVGDocument doc;
  ASSERT_TRUE(doc.loadFromString(kTrivialSvg));
  const std::string source(doc.sourceText());
  const auto handle = doc.document().handle();
  const std::uint64_t generation = doc.documentGeneration();
  const std::uint64_t version = doc.currentFrameVersion();

  EXPECT_TRUE(doc.setAnimationTime(0.5));
  EXPECT_EQ(doc.document().currentTime(), 0.5);
  EXPECT_EQ(doc.currentFrameVersion(), version + 1);
  EXPECT_EQ(doc.documentGeneration(), generation);
  EXPECT_EQ(doc.document().handle(), handle);
  EXPECT_EQ(doc.sourceText(), source);
  EXPECT_FALSE(doc.hasPendingMutations());
  EXPECT_FALSE(doc.hasUnmirroredSourceDeltas());
  EXPECT_FALSE(doc.setAnimationTime(0.5));
  EXPECT_FALSE(doc.setAnimationTime(std::numeric_limits<double>::infinity()));
  EXPECT_EQ(doc.currentFrameVersion(), version + 1);
}

TEST(AsyncSVGDocumentTest, AnimationClockRetriesContendedDocumentAccess) {
  AsyncSVGDocument doc;
  ASSERT_TRUE(doc.loadFromString(kTrivialSvg));
  doc.document().setThreadingMode(svg::ThreadingMode::ConcurrentDom);
  std::promise<void> acquired;
  std::promise<void> release;
  auto released = release.get_future();
  std::jthread reader([&] {
    const auto access = doc.document().readAccess();
    acquired.set_value();
    released.wait();
  });
  acquired.get_future().wait();
  EXPECT_FALSE(doc.setAnimationTime(0.5));
  EXPECT_FALSE(doc.restartAnimations());
  release.set_value();
  reader.join();
  EXPECT_TRUE(doc.setAnimationTime(0.5));
  EXPECT_EQ(doc.document().currentTime(), 0.5);
}

TEST(AsyncSVGDocumentTest, EditOfTheDocumentTypeKeepsTheDocumentUrl) {
  constexpr std::string_view kSource =
      R"(<!DOCTYPE svg><svg xmlns="http://www.w3.org/2000/svg"><rect id="r1"/></svg>)";
  AsyncSVGDocument doc;
  ASSERT_TRUE(doc.loadFromString(kSource));
  ASSERT_TRUE(doc.setDocumentUrl("drawing.svg"));
  const svg::SVGDocumentHandle document = doc.document().handle();

  EXPECT_TRUE(doc.applySourceEdit({.start = kSource.find('>'),
                                   .end = kSource.find('>'),
                                   .replacement = R"( [<!ENTITY color "red">])",
                                   .expectedVersion = doc.sourceVersion()})
                  .applied);
  EXPECT_THAT(std::string(doc.sourceText()), testing::HasSubstr("<!ENTITY color"));
  EXPECT_EQ(doc.document().handle(), document);
  const auto named = doc.document().resolveFragment("drawing.svg#r1");
  ASSERT_THAT(named, testing::Ne(std::nullopt));
  EXPECT_EQ(named->id(), "r1");
}

/// An edit that is not valid can still change the document: it makes room for a draft that is.
TEST(AsyncSVGDocumentTest, AnAcceptedDraftMakesANewFrameAlthoughTheEditItselfIsNotValid) {
  constexpr std::string_view kSource =
      R"(<svg xmlns="http://www.w3.org/2000/svg"><circle/><g/></svg>)";
  svg::source::SourceView::Options options;
  options.maximumSourceSize = kSource.size() + 30;
  ParseWarningSink sink = ParseWarningSink::Disabled();
  auto opened = svg::source::SourceView::Open(kSource, sink, options);
  ASSERT_TRUE(opened.hasResult());
  AsyncSVGDocument doc;
  doc.setDocument(std::move(opened.result()));
  const auto replace = [&doc](std::string_view text, std::string_view replacement) {
    const std::size_t start = doc.paneText().find(text);
    return doc
        .applySourceEdit(
            {.start = start, .end = start + text.size(), .replacement = std::string(replacement)})
        .applied;
  };
  const std::string longWord(20, 'b');
  ASSERT_FALSE(replace("<circle", "<circle " + longWord));
  ASSERT_FALSE(replace("<g/>", R"(<g k="1234567890"/>)"));
  const svg::SVGElement group = doc.document().querySelector("g").value();
  ASSERT_FALSE(group.hasAttribute("k"));
  const std::uint64_t frame = doc.currentFrameVersion();
  const std::uint64_t geometry = doc.nonTransformRevision();

  ASSERT_FALSE(replace(longWord, "b"));
  ASSERT_TRUE(group.hasAttribute("k"));
  EXPECT_THAT(doc.currentFrameVersion(), Gt(frame));
  EXPECT_THAT(doc.nonTransformRevision(), Gt(geometry));
}

/// The limits of a render snapshot must hold for the document of the editor, and it must still draw
/// completely, also after edits and with text in the pane that the document did not accept.
TEST(AsyncSVGDocumentTest, DocumentOverTheSnapshotLimitDrawsAfterEditsAndWithADraft) {
  AsyncSVGDocument doc;
  ASSERT_TRUE(doc.loadFromString(kTrivialSvg));
  const auto rect = doc.document().querySelector("#r1");
  ASSERT_THAT(rect, testing::Ne(std::nullopt));
  doc.applyMutation(EditorCommand::SetAttributeCommand(*rect, "fill", "blue"));
  ASSERT_TRUE(doc.flushFrame());
  const std::size_t end = doc.sourceText().find("</svg>");
  std::ignore = doc.applySourceEdit(
      {.start = end, .end = end, .replacement = "<x y", .expectedVersion = doc.sourceVersion()});
  ASSERT_TRUE(doc.hasDrafts());

  const svg::RendererBitmap reference = RenderDocument(doc.document());
  ASSERT_THAT(PixelAt(reference, 5, 5), Rgba(0, 0, 255, 255));

  if (kThreadingEnabled) {
    doc.document().setThreadingMode(svg::ThreadingMode::ConcurrentDom);
  }
  svg::Renderer renderer;
  svg::RendererDriver driver(renderer);
  driver.setMaximumSnapshotCommandsForTesting(1u);
  EXPECT_TRUE(driver.captureRenderSnapshot(doc.document()).commandLimitExceeded());
  driver.draw(doc.document());
  tests::CompareBitmapToBitmap(renderer.takeSnapshot(), reference, "async_document_snapshot_limit",
                               tests::PixelmatchIdentityParams());
}

TEST(AsyncSVGDocumentTest, DocumentUrlWaitsForContendedDocumentAccess) {
  AsyncSVGDocument doc;
  ASSERT_TRUE(doc.loadFromString(kTrivialSvg));
  doc.document().setThreadingMode(svg::ThreadingMode::ConcurrentDom);
  const std::uint64_t version = doc.currentFrameVersion();
  const auto idNamedByFileName = [&doc] {
    const auto element = doc.document().resolveFragment("drawing.svg#r1");
    return element.has_value() ? element->id().str() : std::string();
  };
  std::promise<void> acquired;
  std::promise<void> release;
  auto released = release.get_future();
  std::jthread reader([&] {
    const auto access = doc.document().readAccess();
    acquired.set_value();
    released.wait();
  });
  acquired.get_future().wait();
  EXPECT_FALSE(doc.setDocumentUrl("drawing.svg"));
  EXPECT_FALSE(doc.applyPendingDocumentUrl());
  release.set_value();
  reader.join();
  EXPECT_EQ(doc.currentFrameVersion(), version);
  EXPECT_EQ(idNamedByFileName(), "");

  EXPECT_TRUE(doc.applyPendingDocumentUrl());
  EXPECT_EQ(doc.currentFrameVersion(), version + 1);
  EXPECT_EQ(idNamedByFileName(), "r1");
  EXPECT_FALSE(doc.applyPendingDocumentUrl());
  EXPECT_FALSE(doc.setDocumentUrl("./drawing.svg")) << "the same URL";
  EXPECT_EQ(doc.currentFrameVersion(), version + 1);
}

TEST(AsyncSVGDocumentTest, NextAnimationFrameScheduleReportsBoundariesAndContention) {
  const auto scheduleIs = [](bool available, double currentTime,
                             testing::Matcher<std::optional<double>> nextFrameMatcher) {
    return testing::AllOf(
        testing::Field("available", &AsyncSVGDocument::AnimationFrameSchedule::available,
                       available),
        testing::Field("currentTime", &AsyncSVGDocument::AnimationFrameSchedule::currentTime,
                       testing::DoubleEq(currentTime)),
        testing::Field("nextFrameTime", &AsyncSVGDocument::AnimationFrameSchedule::nextFrameTime,
                       std::move(nextFrameMatcher)));
  };

  AsyncSVGDocument staticDoc;
  ASSERT_TRUE(staticDoc.loadFromString(kTrivialSvg));
  EXPECT_THAT(staticDoc.nextAnimationFrameSchedule(),
              scheduleIs(true, 0.0, testing::Eq(std::nullopt)));

  svg::GifEncoder encoder({.width = 4, .height = 4, .loopCount = 1});
  const std::vector<std::uint8_t> red(4u * 4u * 4u, 255u);
  std::vector<std::uint8_t> blue(4u * 4u * 4u, 0u);
  for (std::size_t i = 0; i < blue.size(); i += 4u) {
    blue[i + 2u] = 255u;
    blue[i + 3u] = 255u;
  }
  encoder.addFrame(red, /*strideInPixels=*/4, /*delayCentiseconds=*/10);
  encoder.addFrame(blue, /*strideInPixels=*/4, /*delayCentiseconds=*/10);
  const std::string gifSvg =
      "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"4\" height=\"4\">"
      "<image width=\"4\" height=\"4\" href=\"data:image/gif;base64," +
      std::string(EncodeBase64Data(encoder.finish())) + "\"/></svg>";

  AsyncSVGDocument gifDoc;
  ASSERT_TRUE(gifDoc.loadFromString(gifSvg));
  // UI-thread schedule queries must not decode inline images before the render worker draws.
  EXPECT_THAT(gifDoc.nextAnimationFrameSchedule(),
              scheduleIs(true, 0.0, testing::Eq(std::nullopt)));

  svg::Renderer renderer;
  renderer.draw(gifDoc.document());
  EXPECT_THAT(gifDoc.nextAnimationFrameSchedule(),
              scheduleIs(true, 0.0, testing::Optional(testing::DoubleEq(0.1))));

  ASSERT_TRUE(gifDoc.setAnimationTime(0.3));
  renderer.draw(gifDoc.document());
  EXPECT_THAT(gifDoc.nextAnimationFrameSchedule(),
              scheduleIs(true, 0.3, testing::Eq(std::nullopt)));

  gifDoc.document().setThreadingMode(svg::ThreadingMode::ConcurrentDom);
  std::promise<void> acquired;
  std::promise<void> release;
  auto released = release.get_future();
  std::jthread reader([&] {
    const auto access = gifDoc.document().readAccess();
    acquired.set_value();
    released.wait();
  });
  acquired.get_future().wait();
  EXPECT_FALSE(gifDoc.nextAnimationFrameSchedule().available);
  release.set_value();
  reader.join();
  EXPECT_TRUE(gifDoc.nextAnimationFrameSchedule().available);

  // The schedule query does not load an inline data:image/svg+xml, which is static. The image
  // must still render cleanly afterward.
  AsyncSVGDocument svgImageDoc;
  ASSERT_TRUE(svgImageDoc.loadFromString(
      R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="8" height="8">
        <image width="8" height="8"
               href="data:image/svg+xml;utf8,%3Csvg%20xmlns='http://www.w3.org/2000/svg'%20width='4'%20height='4'%3E%3Crect%20width='4'%20height='4'%20fill='green'/%3E%3C/svg%3E"/>
      </svg>)svg"));
  svgImageDoc.document().setThreadingMode(svg::ThreadingMode::ConcurrentDom);
  EXPECT_THAT(svgImageDoc.nextAnimationFrameSchedule(),
              scheduleIs(true, 0.0, testing::Eq(std::nullopt)));
  svgImageDoc.document().setThreadingMode(svg::ThreadingMode::SingleThreaded);
  renderer.draw(svgImageDoc.document());
  const auto snapshot = renderer.takeSnapshot();
  ASSERT_GE(snapshot.pixels.size(), 4u);
  EXPECT_EQ(snapshot.pixels[0], 0u);
  EXPECT_GT(snapshot.pixels[1], 100u);
  EXPECT_EQ(snapshot.pixels[2], 0u);
  EXPECT_EQ(snapshot.pixels[3], 255u);
}

TEST(AsyncSVGDocumentTest, NewPlaybackSessionRestartsNeverAnimation) {
  constexpr std::string_view kAnimation = R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" width="16" height="16">
      <rect width="4" height="16" fill="red">
        <animate attributeName="width" from="4" to="12" dur="1s"
                 restart="never" fill="freeze"/>
      </rect>
    </svg>)svg";
  AsyncSVGDocument doc;
  ASSERT_TRUE(doc.loadFromString(kAnimation));
  const auto handle = doc.document().handle();
  const std::string source(doc.sourceText());
  EXPECT_THAT(PixelAt(RenderDocument(doc.document()), 8, 8), Rgba(0, 0, 0, 0));
  EXPECT_TRUE(doc.setAnimationTime(2.0));
  EXPECT_THAT(PixelAt(RenderDocument(doc.document()), 8, 8), Rgba(255, 0, 0, 255));
  EXPECT_TRUE(doc.restartAnimations());
  EXPECT_EQ(doc.document().currentTime(), 0.0);
  EXPECT_THAT(PixelAt(RenderDocument(doc.document()), 8, 8), Rgba(0, 0, 0, 0));
  EXPECT_TRUE(doc.setAnimationTime(2.0));
  EXPECT_THAT(PixelAt(RenderDocument(doc.document()), 8, 8), Rgba(255, 0, 0, 255));
  EXPECT_EQ(doc.document().handle(), handle);
  EXPECT_EQ(doc.sourceText(), source);
}

TEST(AsyncSVGDocumentTest, MouseHoverAndPressEffectsPreserveAuthoredSource) {
  constexpr std::string_view source = R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" width="16" height="16">
      <rect id="pad" width="16" height="16" fill="red">
        <set attributeName="fill" to="blue" begin="mouseover" end="mouseout"/>
        <set attributeName="fill" to="lime" begin="mousedown" end="mouseup;mouseout"/>
      </rect>
    </svg>)svg";
  AsyncSVGDocument doc;
  ASSERT_TRUE(doc.loadFromString(source));
  const auto target = doc.document().querySelector("#pad");
  ASSERT_TRUE(target.has_value());
  EXPECT_THAT(PixelAt(RenderDocument(doc.document()), 8, 8), Rgba(255, 0, 0, 255));
  EXPECT_TRUE(doc.dispatchMouseEvent(svg::EventType::MouseOver, *target));
  EXPECT_THAT(PixelAt(RenderDocument(doc.document()), 8, 8), Rgba(0, 0, 255, 255));
  EXPECT_TRUE(doc.dispatchMouseEvent(svg::EventType::MouseDown, *target));
  EXPECT_THAT(PixelAt(RenderDocument(doc.document()), 8, 8), Rgba(0, 255, 0, 255));
  EXPECT_TRUE(doc.dispatchMouseEvent(svg::EventType::MouseUp, *target));
  EXPECT_THAT(PixelAt(RenderDocument(doc.document()), 8, 8), Rgba(0, 0, 255, 255));
  EXPECT_TRUE(doc.dispatchMouseEvent(svg::EventType::MouseOut, *target));
  EXPECT_THAT(PixelAt(RenderDocument(doc.document()), 8, 8), Rgba(255, 0, 0, 255));
  EXPECT_EQ(doc.sourceText(), source);
  EXPECT_FALSE(doc.hasUnmirroredSourceDeltas());
}

TEST(AsyncSVGDocumentTest, MouseClickBubblesToNamedAnimationSourceAndRestarts) {
  constexpr std::string_view source = R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" width="16" height="16">
      <g id="button"><rect id="pad" width="2" height="2"/></g>
      <rect width="4" height="16" fill="red">
        <animate attributeName="width" from="4" to="12" begin="button.click" dur="1s" fill="freeze"/>
      </rect>
    </svg>)svg";
  AsyncSVGDocument doc;
  ASSERT_TRUE(doc.loadFromString(source));
  const auto target = doc.document().querySelector("#pad");
  ASSERT_TRUE(target.has_value());
  EXPECT_TRUE(doc.setAnimationTime(2.0));
  EXPECT_THAT(PixelAt(RenderDocument(doc.document()), 8, 8), Rgba(0, 0, 0, 0));
  EXPECT_TRUE(doc.dispatchMouseEvent(svg::EventType::Click, *target));
  EXPECT_TRUE(doc.setAnimationTime(3.0));
  EXPECT_THAT(PixelAt(RenderDocument(doc.document()), 8, 8), Rgba(255, 0, 0, 255));
  EXPECT_TRUE(doc.dispatchMouseEvent(svg::EventType::Click, *target));
  EXPECT_THAT(PixelAt(RenderDocument(doc.document()), 8, 8), Rgba(0, 0, 0, 0));
  EXPECT_EQ(doc.sourceText(), source);
}

TEST(AsyncSVGDocumentTest, MouseEndDoesNotRetargetAnAlreadyFrozenInterval) {
  constexpr std::string_view source = R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" width="16" height="16">
      <rect id="pad" width="4" height="16" fill="red">
        <animate attributeName="width" from="4" to="12" begin="click" end="mouseup" dur="4s" fill="freeze"/>
      </rect>
    </svg>)svg";
  AsyncSVGDocument doc;
  ASSERT_TRUE(doc.loadFromString(source));
  const auto target = doc.document().querySelector("#pad");
  ASSERT_TRUE(target.has_value());
  EXPECT_TRUE(doc.dispatchMouseEvent(svg::EventType::Click, *target));
  EXPECT_TRUE(doc.setAnimationTime(1.0));
  EXPECT_TRUE(doc.dispatchMouseEvent(svg::EventType::MouseUp, *target));
  EXPECT_THAT(PixelAt(RenderDocument(doc.document()), 8, 8), Rgba(0, 0, 0, 0));
  EXPECT_TRUE(doc.setAnimationTime(3.0));
  EXPECT_FALSE(doc.dispatchMouseEvent(svg::EventType::MouseUp, *target));
  EXPECT_THAT(PixelAt(RenderDocument(doc.document()), 8, 8), Rgba(0, 0, 0, 0));
}

TEST(AsyncSVGDocumentTest, MouseEventsRejectForeignTargetsAndSecureDocuments) {
  constexpr std::string_view source = R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" width="16" height="16">
      <rect id="pad" width="16" height="16"><set attributeName="fill" to="red" begin="click"/></rect>
    </svg>)svg";
  AsyncSVGDocument first;
  AsyncSVGDocument second;
  ASSERT_TRUE(first.loadFromString(source));
  ASSERT_TRUE(second.loadFromString(source));
  const auto foreignTarget = second.document().querySelector("#pad");
  ASSERT_TRUE(foreignTarget.has_value());
  EXPECT_FALSE(first.dispatchMouseEvent(svg::EventType::Click, *foreignTarget));
  ParseWarningSink sink = ParseWarningSink::Disabled();
  svg::parser::SVGParser::Options options;
  options.enableExperimental = true;
  auto parsed = svg::parser::SVGParser::ParseSVG(
      source, sink, options, {.processingMode = svg::ProcessingMode::SecureAnimated});
  ASSERT_FALSE(parsed.hasError());
  auto secure = std::move(parsed).result();
  const auto target = secure.querySelector("#pad");
  ASSERT_TRUE(target.has_value());
  EXPECT_FALSE(secure.dispatchMouseEvent(svg::EventType::Click, *target));
}

TEST(AsyncSVGDocumentTest, CapturedMouseTargetsStayWithTheirDisplayedGeometry) {
  constexpr std::string_view source = R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" width="16" height="16">
      <rect id="moving" width="4" height="16" fill="red">
        <animate attributeName="x" from="0" to="12" dur="1s" fill="freeze"/>
      </rect>
    </svg>)svg";
  AsyncSVGDocument doc;
  ASSERT_TRUE(doc.loadFromString(source));
  svg::DonnerController controller(doc.document());
  const auto oldFrame = controller.captureHitTest();
  ASSERT_TRUE(oldFrame->complete());
  const auto originalHit = oldFrame->findIntersecting(Vector2d(2, 8));
  ASSERT_TRUE(originalHit.has_value());
  EXPECT_TRUE(doc.setAnimationTime(1.0));
  const auto newFrame = controller.captureHitTest();
  EXPECT_EQ(newFrame->findIntersecting(Vector2d(2, 8)), std::nullopt);
  EXPECT_EQ(oldFrame->findIntersecting(Vector2d(2, 8)), originalHit);
  EXPECT_EQ(newFrame->findIntersecting(Vector2d(14, 8)), originalHit);
}

TEST(AsyncSVGDocumentTest, CapturedMouseBudgetRejectsTheWholeSnapshot) {
  AsyncSVGDocument doc;
  ASSERT_TRUE(doc.loadFromString(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" width="16" height="16">
      <rect width="16" height="16" fill="red"/>
      <circle cx="8" cy="8" r="4" fill="blue"/>
    </svg>)svg"));
  const auto access = doc.document().writeAccess();
  svg::components::RenderingContext context(access.registry());
  ASSERT_TRUE(context.captureHitGeometry().has_value());
  EXPECT_EQ(context.captureHitGeometry(1), std::nullopt);
  EXPECT_EQ(context.captureHitGeometry(65536, 0), std::nullopt);
}

TEST(AsyncSVGDocumentTest, SuccessfulParsePublishesWarnings) {
  constexpr std::string_view kSvgWithWarning = R"svg(
    <svg xmlns="http://www.w3.org/2000/svg">
      <rect undeclared:attr="1" width="10" height="10"/>
    </svg>)svg";
  AsyncSVGDocument doc;

  ASSERT_TRUE(doc.loadFromString(kSvgWithWarning));

  EXPECT_THAT(doc.parseDiagnostics(),
              testing::ElementsAre(testing::AllOf(
                  testing::Field(&ParseDiagnostic::severity, DiagnosticSeverity::Warning),
                  testing::Field(&ParseDiagnostic::reason,
                                 testing::HasSubstr("undeclared namespace prefix 'undeclared'")))));
  EXPECT_EQ(doc.lastParseError(), std::nullopt);
  EXPECT_GT(doc.parseDiagnosticsRevision(), 0u);
}

TEST(AsyncSVGDocumentTest, ParseDiagnosticsAdvanceAndClearOnNextSuccessfulParse) {
  AsyncSVGDocument doc;
  ASSERT_FALSE(doc.loadFromString("<svg"));
  const std::uint64_t failedRevision = doc.parseDiagnosticsRevision();
  ASSERT_EQ(doc.parseDiagnostics().size(), 1u);
  EXPECT_EQ(doc.parseDiagnostics().front().severity, DiagnosticSeverity::Error);

  ASSERT_TRUE(doc.loadFromString(kTrivialSvg));

  EXPECT_GT(doc.parseDiagnosticsRevision(), failedRevision);
  EXPECT_TRUE(doc.parseDiagnostics().empty());
  EXPECT_FALSE(doc.lastParseError().has_value());
}

TEST(AsyncSVGDocumentTest, TypedInvalidValueIsPublishedUntilItIsRepaired) {
  constexpr std::string_view kSvg =
      R"(<svg xmlns="http://www.w3.org/2000/svg"><g/><rect width="5"/></svg>)";
  AsyncSVGDocument doc;
  ASSERT_TRUE(doc.loadFromString(kSvg));
  const auto replace = [&doc](std::string_view needle, std::string_view replacement) {
    const std::size_t start = doc.paneText().find(needle);
    ASSERT_NE(start, std::string::npos) << needle;
    const svg::source::SourceEdit edit{
        .start = start,
        .end = start + needle.size(),
        .replacement = std::string(replacement),
    };
    EXPECT_TRUE(doc.applySourceEdit(edit).applied);
  };

  replace("\"5\"", "\"not-a-length\"");
  EXPECT_FALSE(doc.hasDrafts());
  ASSERT_THAT(doc.parseDiagnostics(),
              testing::ElementsAre(testing::Field(
                  &ParseDiagnostic::reason, testing::HasSubstr("Invalid length or percentage"))));
  const std::string_view attribute = "width=\"not-a-length\"";
  const std::size_t start = doc.sourceText().find(attribute);
  EXPECT_THAT(doc.parseDiagnostics().front().range,
              testing::Eq(SourceRange{FileOffset::Offset(start),
                                      FileOffset::Offset(start + attribute.size())}));

  replace("\"not-a-length\"", "\"5\"");
  EXPECT_THAT(doc.parseDiagnostics(), testing::IsEmpty());
  EXPECT_THAT(doc.sourceText(), testing::Eq(kSvg));
}

TEST(AsyncSVGDocumentTest, FlushAppliesQueuedSetTransform) {
  AsyncSVGDocument doc;
  ASSERT_TRUE(doc.loadFromString(kTrivialSvg));
  const auto initialVersion = doc.currentFrameVersion();

  auto rect = doc.document().querySelector("#r1");
  ASSERT_TRUE(rect.has_value());

  const Transform2d translateBy = Transform2d::Translate(Vector2d(7.0, 11.0));
  doc.applyMutation(EditorCommand::SetTransformCommand(*rect, translateBy));

  EXPECT_TRUE(doc.flushFrame());
  EXPECT_GT(doc.currentFrameVersion(), initialVersion);

  auto graphicsElement = rect->cast<svg::SVGGraphicsElement>();
  const Transform2d after = graphicsElement.transform();
  EXPECT_THAT(after.translation(), Vector2dNear(Vector2d(7.0, 11.0), 1e-9));
}

TEST(AsyncSVGDocumentTest, MultipleSetTransformsCoalesceAtFlush) {
  AsyncSVGDocument doc;
  ASSERT_TRUE(doc.loadFromString(kTrivialSvg));

  auto rect = doc.document().querySelector("#r1");
  ASSERT_TRUE(rect.has_value());

  // Three writes, only the last should apply.
  doc.applyMutation(
      EditorCommand::SetTransformCommand(*rect, Transform2d::Translate(Vector2d(1.0, 0.0))));
  doc.applyMutation(
      EditorCommand::SetTransformCommand(*rect, Transform2d::Translate(Vector2d(2.0, 0.0))));
  doc.applyMutation(
      EditorCommand::SetTransformCommand(*rect, Transform2d::Translate(Vector2d(3.0, 0.0))));
  EXPECT_EQ(doc.queue().size(), 3u);

  EXPECT_TRUE(doc.flushFrame());

  auto graphicsElement = rect->cast<svg::SVGGraphicsElement>();
  EXPECT_THAT(graphicsElement.transform().translation(), Vector2dNear(Vector2d(3.0, 0.0), 1e-9));
}

TEST(AsyncSVGDocumentTest, ReplaceDocumentSwapsTheTreeAndDropsPriorMutations) {
  AsyncSVGDocument doc;
  ASSERT_TRUE(doc.loadFromString(kTrivialSvg));
  ASSERT_TRUE(doc.document().querySelector("#r1").has_value());

  auto rect = doc.document().querySelector("#r1");
  ASSERT_TRUE(rect.has_value());

  // Queue a SetTransform, then a ReplaceDocument. The SetTransform must
  // be dropped because its target entity belongs to the doomed document.
  doc.applyMutation(
      EditorCommand::SetTransformCommand(*rect, Transform2d::Translate(Vector2d(99.0, 99.0))));
  doc.applyMutation(EditorCommand::ReplaceDocumentCommand(std::string(kReplacementSvg)));

  EXPECT_TRUE(doc.flushFrame());
  EXPECT_TRUE(doc.lastFlushResult().replacedDocument);

  EXPECT_FALSE(doc.document().querySelector("#r1").has_value());
  EXPECT_TRUE(doc.document().querySelector("#r2").has_value());
}

TEST(AsyncSVGDocumentTest, ReplaceDocumentReadsTheDecodedTextOfAUtf16File) {
  const std::string declaration = "<?xml version=\"1.0\" encoding=\"UTF-16\"?>";
  AsyncSVGDocument doc;
  ASSERT_THAT(doc.loadFromString(AsciiAsUtf16(declaration + std::string(kTrivialSvg))),
              testing::IsTrue());

  doc.applyMutation(
      EditorCommand::ReplaceDocumentCommand(declaration + std::string(kReplacementSvg)));

  EXPECT_THAT(doc.flushFrame(), testing::IsTrue());
  EXPECT_THAT(doc.lastParseError(), testing::Eq(std::nullopt));
  EXPECT_THAT(doc.document().querySelector("#r2"), testing::Ne(std::nullopt));
}

/// Change the whole text of the source pane to \p source with one edit.
void EditWholeSource(AsyncSVGDocument& document, std::string_view source) {
  EXPECT_THAT(
      document
          .applySourceEdit(
              {.start = 0, .end = document.paneText().size(), .replacement = std::string(source)})
          .applied,
      testing::IsTrue());
}

TEST(AsyncSVGDocumentTest, SourceEditOfTheSizeKeepsAutomaticCanvasSizing) {
  constexpr std::string_view first =
      R"(<svg xmlns="http://www.w3.org/2000/svg" width="400" height="100"><rect id="r1" width="50%" height="50%" fill="red"/></svg>)";
  constexpr std::string_view restyled =
      R"(<svg xmlns="http://www.w3.org/2000/svg" width="400" height="100"><rect id="r1" width="50%" height="50%" fill="blue"/></svg>)";
  constexpr std::string_view resized =
      R"(<svg xmlns="http://www.w3.org/2000/svg" width="800" height="200"><rect id="r1" width="50%" height="50%" fill="blue"/></svg>)";
  AsyncSVGDocument doc;
  ASSERT_TRUE(doc.loadFromString(first));
  EXPECT_EQ(doc.document().canvasSize(), Vector2i(400, 100));
  for (const auto source : {restyled, resized}) {
    EditWholeSource(doc, source);
  }
  EXPECT_EQ(doc.document().canvasSize(), Vector2i(800, 200));
  const auto rendered = RenderDocument(doc.document());
  EXPECT_EQ(rendered.dimensions, Vector2i(800, 200));
  EXPECT_THAT(PixelAt(rendered, 350, 50), Rgba(Lt(40), Lt(40), Gt(200), Gt(200)));
}

TEST(AsyncSVGDocumentTest, SourceEditOfTheSizePreservesExplicitCanvasBounds) {
  constexpr std::string_view first =
      R"(<svg xmlns="http://www.w3.org/2000/svg" width="400" height="100"><rect id="r1" width="50%" height="50%"/></svg>)";
  constexpr std::string_view resized =
      R"(<svg xmlns="http://www.w3.org/2000/svg" width="100" height="400"><rect id="r1" width="50%" height="50%"/></svg>)";
  AsyncSVGDocument doc;
  ASSERT_TRUE(doc.loadFromString(first));
  doc.document().setCanvasSize(200, 200);
  ASSERT_EQ(doc.document().canvasSize(), Vector2i(200, 50));
  EditWholeSource(doc, resized);
  EXPECT_EQ(doc.document().canvasSize(), Vector2i(50, 200));
}

TEST(AsyncSVGDocumentTest, FlushIsNoOpWhenQueueIsEmpty) {
  AsyncSVGDocument doc;
  ASSERT_TRUE(doc.loadFromString(kTrivialSvg));
  const auto versionAfterLoad = doc.currentFrameVersion();

  EXPECT_FALSE(doc.flushFrame());
  EXPECT_EQ(doc.currentFrameVersion(), versionAfterLoad);
}

TEST(AsyncSVGDocumentTest, FailedLoadStashesParseErrorAndKeepsOldDocument) {
  AsyncSVGDocument doc;
  ASSERT_TRUE(doc.loadFromString(kTrivialSvg));
  EXPECT_FALSE(doc.lastParseError().has_value());

  // Truly malformed XML - unclosed tag, no '>'.
  EXPECT_FALSE(doc.loadFromString("<svg xmlns=\"http://www.w3.org/2000/svg\""));
  ASSERT_TRUE(doc.lastParseError().has_value());

  // The original document is still intact and queryable so the user can
  // keep editing on top of the prior valid state.
  EXPECT_TRUE(doc.hasDocument());
  EXPECT_TRUE(doc.document().querySelector("#r1").has_value());
}

TEST(AsyncSVGDocumentTest, RefusedPasteReportsItsReasonForOneFlush) {
  AsyncSVGDocument doc;
  ASSERT_TRUE(doc.loadFromString(kTrivialSvg));
  ShapeClipboardPayload payload;
  payload.svgFragment = R"svg(<rect id="copy" fill="url(#gone)" width="10" height="10"/>)svg";
  payload.sourceElementIds = {"copy"};
  doc.applyMutation(EditorCommand::PasteShapesCommand(payload, /*inFront=*/false, std::nullopt));

  EXPECT_FALSE(doc.flushFrame());
  EXPECT_THAT(doc.lastFlushResult().pasteError, testing::HasSubstr("'#gone'"));
  EXPECT_FALSE(doc.flushFrame());
  EXPECT_THAT(doc.lastFlushResult().pasteError, testing::IsEmpty());
}

TEST(AsyncSVGDocumentTest, RefusedPasteReportsItsReasonNextToAnAppliedEdit) {
  AsyncSVGDocument doc;
  ASSERT_TRUE(doc.loadFromString(kTrivialSvg));
  ShapeClipboardPayload payload;
  payload.svgFragment = R"svg(<rect id="copy" fill="url(#gone)" width="10" height="10"/>)svg";
  payload.sourceElementIds = {"copy"};
  const auto rect = doc.document().querySelector("#r1");
  ASSERT_THAT(rect, testing::Ne(std::nullopt));
  doc.applyMutation(EditorCommand::PasteShapesCommand(payload, /*inFront=*/false, std::nullopt));
  doc.applyMutation(EditorCommand::SetAttributeCommand(*rect, "fill", "blue"));

  EXPECT_TRUE(doc.flushFrame());
  EXPECT_THAT(rect->getAttribute("fill"), testing::Optional(RcString("blue")));
  EXPECT_THAT(doc.lastFlushResult().pasteError, testing::HasSubstr("'#gone'"));
}

TEST(AsyncSVGDocumentTest, SuccessfulReloadClearsParseError) {
  AsyncSVGDocument doc;
  EXPECT_FALSE(doc.loadFromString("<svg xmlns=\"http://www.w3.org/2000/svg\""));
  ASSERT_TRUE(doc.lastParseError().has_value());

  ASSERT_TRUE(doc.loadFromString(kTrivialSvg));
  EXPECT_FALSE(doc.lastParseError().has_value());
}

TEST(AsyncSVGDocumentTest,
     SetTextContentWithSpansPatchesExactSpanAndRejectsInvalidBatchAtomically) {
  AsyncSVGDocument doc;
  constexpr std::string_view kStyleSvg =
      "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"100\" height=\"100\">\n"
      "  <style><![CDATA[#a > .c { fill: red; }]]></style>\n"
      "</svg>";
  ASSERT_TRUE(doc.loadFromString(std::string(kStyleSvg)));
  const auto style = doc.document().querySelector("style");
  ASSERT_TRUE(style.has_value());

  // Valid span edit patches `#a` to `#b` while preserving CDATA and `>`.
  doc.applyMutation(EditorCommand::SetTextContentWithSpansCommand(
      *style, "#b > .c { fill: red; }",
      {EditorCommand::TextSpanEdit{.startOffset = 10u, .endOffset = 11u, .replacement = "b"}}));
  ASSERT_TRUE(doc.flushFrame());
  EXPECT_THAT(std::string(doc.sourceText()),
              ::testing::HasSubstr("<![CDATA[#b > .c { fill: red; }]]>"));

  // A multi-span batch with one out-of-range edit must reject before applying any span edit,
  // falling back cleanly to full text replacement instead of leaving a partial span mutation.
  doc.applyMutation(EditorCommand::SetTextContentWithSpansCommand(
      *style, "#fallback { fill: blue; }",
      {EditorCommand::TextSpanEdit{.startOffset = 10u, .endOffset = 11u, .replacement = "c"},
       EditorCommand::TextSpanEdit{
           .startOffset = 9999u, .endOffset = 10000u, .replacement = "bad"}}));
  ASSERT_TRUE(doc.flushFrame());
  EXPECT_THAT(std::string(doc.sourceText()), ::testing::HasSubstr("#fallback { fill: blue; }"));
}

TEST(AsyncSVGDocumentTest, FlushFrameBatchesConsecutiveDeleteElementsIntoSingleSourcePass) {
  std::string svg = "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"200\" height=\"200\">\n";
  svg += "  <g id=\"grp\"><rect id=\"nested\" x=\"0\" y=\"0\" width=\"5\" height=\"5\"/></g>\n";
  constexpr int kDeleteCount = 40;
  for (int i = 0; i < kDeleteCount; ++i) {
    svg += "  <rect id=\"d" + std::to_string(i) + "\" x=\"1\" y=\"1\" width=\"2\" height=\"2\"/>\n";
  }
  svg += "  <rect id=\"keep\" x=\"10\" y=\"10\" width=\"20\" height=\"20\"/>\n";
  svg += "</svg>";

  AsyncSVGDocument doc;
  ASSERT_TRUE(doc.loadFromString(svg));
  const std::string originalSource(doc.sourceText());
  const std::uint64_t versionBefore = doc.sourceVersion();

  // Queue contiguous DeleteElement commands including a group and its nested child.
  auto grp = doc.document().querySelector("#grp");
  auto nested = doc.document().querySelector("#nested");
  ASSERT_THAT(grp, ::testing::Optional(::testing::_));
  ASSERT_THAT(nested, ::testing::Optional(::testing::_));
  doc.applyMutation(EditorCommand::DeleteElementCommand(*grp));
  doc.applyMutation(EditorCommand::DeleteElementCommand(*nested));
  for (int i = 0; i < kDeleteCount; ++i) {
    auto el = doc.document().querySelector("#d" + std::to_string(i));
    ASSERT_THAT(el, ::testing::Optional(::testing::_));
    doc.applyMutation(EditorCommand::DeleteElementCommand(*el));
  }

  ASSERT_TRUE(doc.flushFrame());
  EXPECT_TRUE(doc.lastFlushResult().appliedCommands);
  EXPECT_TRUE(doc.lastFlushResult().removedElements);
  EXPECT_FALSE(doc.lastFlushResult().onlyTransformCommands);

  // Entire multi-element delete executed in one single SourceView update pass.
  EXPECT_EQ(doc.sourceVersion(), versionBefore + 1);
  EXPECT_TRUE(doc.sourceView().verifyLengthSumsForTesting());

  // Surviving element remains; deleted elements and nested child are gone.
  EXPECT_THAT(doc.document().querySelector("#keep"), ::testing::Optional(::testing::_));
  EXPECT_THAT(doc.document().querySelector("#grp"), ::testing::Eq(std::nullopt));
  EXPECT_THAT(doc.document().querySelector("#nested"), ::testing::Eq(std::nullopt));
  for (int i = 0; i < kDeleteCount; ++i) {
    EXPECT_THAT(doc.document().querySelector("#d" + std::to_string(i)),
                ::testing::Eq(std::nullopt));
  }

  // Replaying emitted sourceDeltas against the pre-flush source reproduces the exact post-flush
  // source.
  std::string replayed = originalSource;
  for (const svg::source::SourceByteDelta& delta : doc.lastFlushResult().sourceDeltas) {
    ASSERT_LE(delta.start + delta.oldLength, replayed.size());
    EXPECT_EQ(delta.newText, "");
    replayed.erase(delta.start, delta.oldLength);
  }
  EXPECT_EQ(replayed, doc.sourceText());
}

TEST(AsyncSVGDocumentTest, FlushFrameBatchedDeleteSkipsLockedElements) {
  constexpr std::string_view kLockedSvg =
      "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"100\" height=\"100\">\n"
      "  <rect id=\"a\" x=\"0\" y=\"0\" width=\"10\" height=\"10\"/>\n"
      "  <rect id=\"locked\" data-donner-locked=\"true\" x=\"20\" y=\"0\" width=\"10\" "
      "height=\"10\"/>\n"
      "  <rect id=\"b\" x=\"40\" y=\"0\" width=\"10\" height=\"10\"/>\n"
      "</svg>";

  AsyncSVGDocument doc;
  ASSERT_TRUE(doc.loadFromString(std::string(kLockedSvg)));
  const std::uint64_t versionBefore = doc.sourceVersion();

  auto a = doc.document().querySelector("#a");
  auto locked = doc.document().querySelector("#locked");
  auto b = doc.document().querySelector("#b");
  ASSERT_THAT(a, ::testing::Optional(::testing::_));
  ASSERT_THAT(locked, ::testing::Optional(::testing::_));
  ASSERT_THAT(b, ::testing::Optional(::testing::_));

  doc.applyMutation(EditorCommand::DeleteElementCommand(*a));
  EditorCommand lockedDelete = EditorCommand::DeleteElementCommand(*locked);
  lockedDelete.deferLayerLockCheck = true;
  doc.applyMutation(std::move(lockedDelete));
  doc.applyMutation(EditorCommand::DeleteElementCommand(*b));

  ASSERT_TRUE(doc.flushFrame());
  EXPECT_EQ(doc.sourceVersion(), versionBefore + 1);
  EXPECT_THAT(doc.document().querySelector("#a"), ::testing::Eq(std::nullopt));
  EXPECT_THAT(doc.document().querySelector("#locked"), ::testing::Optional(::testing::_));
  EXPECT_THAT(doc.document().querySelector("#b"), ::testing::Eq(std::nullopt));

  // Re-queuing already-detached `#a` alongside attached `#locked` (unlocked delete) removes the
  // surviving attached element without failing the batch.
  doc.applyMutation(EditorCommand::DeleteElementCommand(*a));
  doc.applyMutation(EditorCommand::DeleteElementCommand(*locked));
  ASSERT_TRUE(doc.flushFrame());
  EXPECT_THAT(doc.document().querySelector("#locked"), ::testing::Eq(std::nullopt));

  // Deleting a group, then later batch-deleting its descendant alongside a still-attached sibling
  // must skip the descendant of the detached subtree and still delete the attached sibling.
  ASSERT_TRUE(doc.loadFromString(
      "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"100\" height=\"100\">\n"
      "  <g id=\"grp\"><rect id=\"c\" x=\"0\" y=\"0\" width=\"5\" height=\"5\"/></g>\n"
      "  <rect id=\"b\" x=\"10\" y=\"0\" width=\"5\" height=\"5\"/>\n"
      "</svg>"));
  auto grp = doc.document().querySelector("#grp");
  auto child = doc.document().querySelector("#c");
  auto sibling = doc.document().querySelector("#b");
  ASSERT_THAT(grp, ::testing::Optional(::testing::_));
  ASSERT_THAT(child, ::testing::Optional(::testing::_));
  ASSERT_THAT(sibling, ::testing::Optional(::testing::_));

  doc.applyMutation(EditorCommand::DeleteElementCommand(*grp));
  ASSERT_TRUE(doc.flushFrame());
  EXPECT_THAT(doc.document().querySelector("#grp"), ::testing::Eq(std::nullopt));

  doc.applyMutation(EditorCommand::DeleteElementCommand(*child));
  doc.applyMutation(EditorCommand::DeleteElementCommand(*sibling));
  ASSERT_TRUE(doc.flushFrame());
  EXPECT_THAT(doc.document().querySelector("#b"), ::testing::Eq(std::nullopt));
}

constexpr std::string_view kScriptedSource = R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" width="100" height="100">
      <rect id="r" width="100" height="100" onclick="this.setAttribute('fill', 'blue')"/>
      <script>
        const rect = document.getElementById('r');
        rect.setAttribute('x', '1');
        setTimeout(() => rect.setAttribute('x', '2'), 500);
      </script>
    </svg>)svg";

TEST(AsyncSVGDocumentTest, PreviewRunsScriptsInACopy) {
  AsyncSVGDocument doc;
  ASSERT_TRUE(doc.loadFromString(kScriptedSource));
  const std::string source(doc.sourceText());
  const std::uint64_t generation = doc.documentGeneration();
  const auto presented = [&doc](std::string_view name) {
    return doc.presentedDocument().querySelector("#r")->getAttribute(name);
  };

  doc.setPreviewScriptLimits(PreviewScriptTestLimits());
  doc.startPreview();
  ASSERT_TRUE(doc.isPreviewCopyPresented());
  EXPECT_NE(doc.documentGeneration(), generation);
  EXPECT_THAT(presented("x"), testing::Optional(testing::Eq("1")));
  EXPECT_THAT(doc.nextAnimationFrameSchedule().nextFrameTime, testing::Optional(0.5));

  EXPECT_TRUE(doc.setAnimationTime(0.5));
  EXPECT_THAT(presented("x"), testing::Optional(testing::Eq("2")));
  EXPECT_THAT(doc.nextAnimationFrameSchedule().nextFrameTime, testing::Eq(std::nullopt));

  using Action = svg::DonnerController::PointerAction;
  const std::uint64_t version = doc.currentFrameVersion();
  const svg::DonnerController::PointerTarget target{
      .element = doc.presentedDocument().querySelector("#r")->cast<svg::SVGGraphicsElement>(),
      .instancePath = {}};
  doc.dispatchPreviewPointer(Action::Move, Vector2d(50, 50), {}, target);
  EXPECT_EQ(doc.currentFrameVersion(), version) << "Nothing changed";
  doc.dispatchPreviewPointer(Action::Down, Vector2d(50, 50), {}, target);
  doc.dispatchPreviewPointer(Action::Up, Vector2d(50, 50), {}, target);
  EXPECT_THAT(presented("fill"), testing::Optional(testing::Eq("blue")));
  EXPECT_GT(doc.currentFrameVersion(), version);

  const std::uint64_t previewGeneration = doc.documentGeneration();
  doc.endPreview();
  EXPECT_FALSE(doc.isPreviewCopyPresented());
  EXPECT_NE(doc.documentGeneration(), previewGeneration);
  EXPECT_THAT(presented("x"), testing::Eq(std::nullopt));
  EXPECT_EQ(doc.sourceText(), source);
}

TEST(AsyncSVGDocumentTest, PreviewEndsScriptsAtTheLimitThatIsSet) {
  AsyncSVGDocument doc;
  ASSERT_TRUE(doc.loadFromString(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg">
      <script>
        const root = document.documentElement;
        root.setAttribute('class', 'started');
        for (let i = 1e6; i > 0; --i) {}
        root.setAttribute('class', 'finished');
      </script>
    </svg>)svg"));
  const auto classWithChecks = [&doc](std::uint64_t timeChecks) {
    script::ScriptLimits limits = PreviewScriptTestLimits();
    limits.timeChecks = timeChecks;
    doc.setPreviewScriptLimits(limits);
    doc.startPreview();
    return doc.presentedDocument().svgElement().getAttribute("class");
  };

  EXPECT_THAT(classWithChecks(1'000'000), testing::Optional(testing::Eq("finished")));
  EXPECT_THAT(classWithChecks(500), testing::Optional(testing::Eq("started")));
}

/// Matches an optional diagnostic about scripts with this kind and a part of its text.
auto ScriptDiagnosticIs(DiagnosticKind kind, std::string_view text) {
  return testing::Optional(
      AllOf(Field("kind", &ParseDiagnostic::kind, kind),
            Field("reason", &ParseDiagnostic::reason,
                  testing::ResultOf([](const RcString& reason) { return std::string(reason); },
                                    testing::HasSubstr(std::string(text))))));
}

TEST(AsyncSVGDocumentTest, PreviewKeepsTheLastScriptErrorUntilItEnds) {
  AsyncSVGDocument doc;
  ASSERT_TRUE(doc.loadFromString(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" width="100" height="100">
      <rect id="r" width="100" height="100" onmousedown="for (;;) {}"/>
      <script>
        setTimeout(() => { throw new Error('later'); }, 500);
        throw new Error('at the start');
      </script>
    </svg>)svg"));
  doc.setPreviewScriptLimits(PreviewScriptTestLimits());
  EXPECT_THAT(doc.previewScriptError(), testing::Eq(std::nullopt));

  doc.startPreview();
  EXPECT_THAT(doc.previewScriptError(),
              ScriptDiagnosticIs(DiagnosticKind::ScriptError, "Error: at the start"));

  EXPECT_TRUE(doc.setAnimationTime(0.5));
  EXPECT_THAT(doc.previewScriptError(),
              ScriptDiagnosticIs(DiagnosticKind::ScriptError, "Error: later"));

  const svg::DonnerController::PointerTarget target{
      .element = doc.presentedDocument().querySelector("#r")->cast<svg::SVGGraphicsElement>(),
      .instancePath = {}};
  doc.dispatchPreviewPointer(svg::DonnerController::PointerAction::Down, Vector2d(50, 50), {},
                             target);
  EXPECT_THAT(doc.previewScriptError(),
              ScriptDiagnosticIs(DiagnosticKind::ScriptsStopped, "takes too long"));

  doc.endPreview();
  EXPECT_THAT(doc.previewScriptError(), testing::Eq(std::nullopt));
}

TEST(AsyncSVGDocumentTest, PreviewErrorThatStoppedTheScriptsStays) {
  AsyncSVGDocument doc;
  ASSERT_TRUE(doc.loadFromString(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg">
      <script>for (;;) {}</script>
      <script type="module">0</script>
    </svg>)svg"));
  doc.setPreviewScriptLimits(PreviewScriptTestLimits());

  doc.startPreview();
  EXPECT_THAT(doc.previewScriptError(),
              ScriptDiagnosticIs(DiagnosticKind::ScriptsStopped, "takes too long"))
      << "The second script is not supported, but that is less important";

  ASSERT_TRUE(doc.loadFromString(kTrivialSvg));
  EXPECT_THAT(doc.previewScriptError(), testing::Eq(std::nullopt)) << "This is another document";
}

TEST(AsyncSVGDocumentTest, PreviewSaysWhyScriptsStoppedInAFileWithManyWarnings) {
  std::string source = "<svg xmlns='http://www.w3.org/2000/svg'><style>";
  for (std::size_t i = 0; i <= ParseWarningSink::kMaximumWarnings; ++i) {
    source += "@import 'hidden.css' supports(!);";
  }
  source += "</style><script>for (;;) {}</script></svg>";
  AsyncSVGDocument doc;
  ASSERT_TRUE(doc.loadFromString(source));
  doc.setPreviewScriptLimits(PreviewScriptTestLimits());

  doc.startPreview();
  EXPECT_THAT(doc.previewScriptError(),
              ScriptDiagnosticIs(DiagnosticKind::ScriptsStopped, "takes too long"));
}

TEST(AsyncSVGDocumentTest, PreviewSaysThatScriptsCannotStart) {
  AsyncSVGDocument doc;
  ASSERT_TRUE(doc.loadFromString(kScriptedSource));
  script::ScriptLimits limits = PreviewScriptTestLimits();
  limits.memoryBytes = 1024;
  doc.setPreviewScriptLimits(limits);

  doc.startPreview();
  EXPECT_FALSE(doc.isPreviewCopyPresented());
  EXPECT_THAT(doc.previewScriptError(),
              ScriptDiagnosticIs(DiagnosticKind::ScriptsStopped, "to start"));

  doc.endPreview();
  EXPECT_THAT(doc.previewScriptError(), testing::Eq(std::nullopt));
}

TEST(AsyncSVGDocumentTest, PreviewRunsTheScriptsOfAUtf16File) {
  const std::string declaration = "<?xml version=\"1.0\" encoding=\"UTF-16\"?>";
  const std::string element(kScriptedSource.substr(kScriptedSource.find('<')));
  AsyncSVGDocument doc;
  ASSERT_THAT(doc.loadFromString(AsciiAsUtf16(declaration + element)), testing::IsTrue());

  doc.setPreviewScriptLimits(PreviewScriptTestLimits());
  doc.startPreview();

  ASSERT_THAT(doc.isPreviewCopyPresented(), testing::IsTrue());
  EXPECT_THAT(doc.presentedDocument().querySelector("#r")->getAttribute("x"),
              testing::Optional(testing::Eq("1")));
}

TEST(AsyncSVGDocumentTest, PreviewWithoutScriptsKeepsTheDocument) {
  AsyncSVGDocument doc;
  doc.startPreview();
  EXPECT_FALSE(doc.isPreviewCopyPresented());
  ASSERT_TRUE(doc.loadFromString(kTrivialSvg));
  const std::uint64_t generation = doc.documentGeneration();
  doc.startPreview();
  EXPECT_FALSE(doc.isPreviewCopyPresented());
  doc.endPreview();
  EXPECT_EQ(doc.documentGeneration(), generation);
}

TEST(AsyncSVGDocumentTest, ReplacingTheDocumentEndsThePreviewCopy) {
  AsyncSVGDocument doc;
  ASSERT_TRUE(doc.loadFromString(kScriptedSource));
  doc.setPreviewScriptLimits(PreviewScriptTestLimits());
  doc.startPreview();
  ASSERT_TRUE(doc.isPreviewCopyPresented());
  ASSERT_TRUE(doc.loadFromString(kTrivialSvg));
  EXPECT_FALSE(doc.isPreviewCopyPresented());
}

}  // namespace
}  // namespace donner::editor
