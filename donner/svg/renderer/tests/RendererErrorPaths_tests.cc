/**
 * Tests for renderer error and edge-case paths.
 *
 * Exercises failure modes: empty snapshots, invalid file paths, broken SVG references,
 * degenerate geometry, and RendererImageIO edge cases.
 */

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "donner/base/ParseWarningSink.h"
#include "donner/base/tests/StackUseTestUtils.h"
#include "donner/base/xml/XMLDocument.h"
#include "donner/base/xml/XMLNode.h"
#include "donner/base/xml/components/XMLDocumentContext.h"
#include "donner/svg/SVG.h"
#include "donner/svg/SVGDefsElement.h"
#include "donner/svg/SVGGElement.h"
#include "donner/svg/SVGPatternElement.h"
#include "donner/svg/SVGRectElement.h"
#include "donner/svg/SVGStyleElement.h"
#include "donner/svg/SVGTSpanElement.h"
#include "donner/svg/SVGTextElement.h"
#include "donner/svg/SVGUseElement.h"
#include "donner/svg/components/IdComponent.h"
#include "donner/svg/components/shadow/OffscreenShadowTreeComponent.h"
#include "donner/svg/components/shadow/ShadowBranch.h"
#include "donner/svg/components/shadow/ShadowEntityComponent.h"
#include "donner/svg/renderer/Renderer.h"
#include "donner/svg/renderer/RendererImageIO.h"
#include "donner/svg/renderer/RendererUtils.h"
#include "donner/svg/renderer/tests/RgbaTestMatchers.h"

namespace donner::svg {
namespace {

MATCHER(PngSignaturePrefix, "") {
  constexpr std::array<uint8_t, 8> kPngSignature = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
  if (arg.size() < kPngSignature.size()) {
    *result_listener << "whose size is " << arg.size();
    return false;
  }

  for (std::size_t index = 0; index < kPngSignature.size(); ++index) {
    if (arg[index] != kPngSignature[index]) {
      *result_listener << "whose byte " << index << " is " << static_cast<int>(arg[index]);
      return false;
    }
  }

  return true;
}

SVGDocument ParseDocument(std::string_view svgSource) {
  parser::SVGParser::Options options;
  ParseWarningSink parseSink;
  ParseResult<SVGDocument> maybeDocument =
      parser::SVGParser::ParseSVG(svgSource, parseSink, options);
  EXPECT_FALSE(maybeDocument.hasError());
  return std::move(maybeDocument.result());
}

// --- Renderer save/snapshot error paths ---

TEST(RendererErrorPathsTest, SaveBeforeDrawReturnsFalse) {
  Renderer renderer;
  // No draw() called → snapshot is empty → save returns false.
  const std::filesystem::path outputPath =
      std::filesystem::path(::testing::TempDir()) / "no_draw.png";
  EXPECT_FALSE(renderer.save(outputPath.c_str()));
}

TEST(RendererErrorPathsTest, SnapshotBeforeDrawIsEmpty) {
  Renderer renderer;
  const RendererBitmap snapshot = renderer.takeSnapshot();
  EXPECT_TRUE(snapshot.empty());
}

TEST(RendererErrorPathsTest, SaveToInvalidPathReturnsFalse) {
  SVGDocument document = ParseDocument(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" width="4" height="4">
      <rect width="4" height="4" fill="red"/>
    </svg>
  )svg");

  Renderer renderer;
  renderer.draw(document);

  // Write to a path that doesn't exist.
  EXPECT_FALSE(renderer.save("/nonexistent/directory/output.png"));
}

// --- RendererImageIO error paths ---

TEST(RendererImageIOTest, WritePngToInvalidPath) {
  std::vector<uint8_t> pixels(4 * 4 * 4, 128);  // 4x4 RGBA
  EXPECT_FALSE(RendererImageIO::writeRgbaPixelsToPngFile("/no/such/dir/test.png", pixels, 4, 4, 0));
}

TEST(RendererImageIOTest, WritePngToMemory) {
  std::vector<uint8_t> pixels(2 * 2 * 4, 255);  // 2x2 white RGBA
  std::vector<uint8_t> encoded = RendererImageIO::writeRgbaPixelsToPngMemory(pixels, 2, 2, 0);
  EXPECT_FALSE(encoded.empty());
  EXPECT_THAT(encoded, PngSignaturePrefix());
}

TEST(RendererImageIOTest, WritePngToFileAndVerify) {
  const std::filesystem::path outputPath =
      std::filesystem::path(::testing::TempDir()) / "image_io_test.png";
  std::vector<uint8_t> pixels(3 * 3 * 4, 100);  // 3x3 grey RGBA
  EXPECT_TRUE(RendererImageIO::writeRgbaPixelsToPngFile(outputPath.c_str(), pixels, 3, 3, 0));
  ASSERT_TRUE(std::filesystem::exists(outputPath));
  EXPECT_GT(std::filesystem::file_size(outputPath), 0u);
}

TEST(RendererImageIOTest, WritePngWithCustomStride) {
  // 2x2 image with stride equal to width (no extra padding).
  // The API asserts that rgbaPixels.size() == width * height * 4.
  std::vector<uint8_t> pixels(2 * 2 * 4, 200);  // 2 pixels per row × 2 rows × 4 bytes/pixel
  std::vector<uint8_t> encoded = RendererImageIO::writeRgbaPixelsToPngMemory(pixels, 2, 2, 2);
  EXPECT_FALSE(encoded.empty());
}

// --- Rendering broken/degenerate SVGs ---

TEST(RendererErrorPathsTest, EmptySvgDocument) {
  SVGDocument document = ParseDocument(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" width="8" height="8"/>
  )svg");

  Renderer renderer;
  renderer.draw(document);

  const RendererBitmap snapshot = renderer.takeSnapshot();
  // Empty document should still produce a valid (transparent) bitmap.
  EXPECT_FALSE(snapshot.empty());
  EXPECT_EQ(snapshot.dimensions, Vector2i(8, 8));
}

TEST(RendererErrorPathsTest, BrokenGradientReference) {
  // fill references a gradient that doesn't exist.
  SVGDocument document = ParseDocument(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" width="8" height="8">
      <rect width="8" height="8" fill="url(#nonexistent)"/>
    </svg>
  )svg");

  Renderer renderer;
  renderer.draw(document);

  const RendererBitmap snapshot = renderer.takeSnapshot();
  EXPECT_FALSE(snapshot.empty());
}

TEST(RendererErrorPathsTest, EmptyFilterPrimitive) {
  // Filter with no primitives.
  SVGDocument document = ParseDocument(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" width="8" height="8">
      <defs>
        <filter id="empty"/>
      </defs>
      <rect width="8" height="8" fill="green" filter="url(#empty)"/>
    </svg>
  )svg");

  Renderer renderer;
  renderer.draw(document);

  const RendererBitmap snapshot = renderer.takeSnapshot();
  EXPECT_FALSE(snapshot.empty());
}

TEST(RendererErrorPathsTest, ZeroDimensionViewBox) {
  SVGDocument document = ParseDocument(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" width="8" height="8" viewBox="0 0 0 0">
      <rect width="8" height="8" fill="blue"/>
    </svg>
  )svg");

  Renderer renderer;
  renderer.draw(document);

  const RendererBitmap snapshot = renderer.takeSnapshot();
  EXPECT_FALSE(snapshot.empty());
}

TEST(RendererErrorPathsTest, GradientWithNoStops) {
  SVGDocument document = ParseDocument(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" width="8" height="8">
      <defs>
        <linearGradient id="empty-grad"/>
      </defs>
      <rect width="8" height="8" fill="url(#empty-grad)"/>
    </svg>
  )svg");

  Renderer renderer;
  renderer.draw(document);

  const RendererBitmap snapshot = renderer.takeSnapshot();
  EXPECT_FALSE(snapshot.empty());
}

TEST(RendererErrorPathsTest, SelfReferencingClipPath) {
  // Clip path that references itself - should be handled gracefully.
  SVGDocument document = ParseDocument(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" width="8" height="8">
      <defs>
        <clipPath id="selfref" clip-path="url(#selfref)">
          <rect width="4" height="4"/>
        </clipPath>
      </defs>
      <rect width="8" height="8" fill="red" clip-path="url(#selfref)"/>
    </svg>
  )svg");

  Renderer renderer;
  renderer.draw(document);

  const RendererBitmap snapshot = renderer.takeSnapshot();
  EXPECT_FALSE(snapshot.empty());
}

TEST(RendererErrorPathsTest, ZeroSizeRect) {
  SVGDocument document = ParseDocument(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" width="8" height="8">
      <rect width="0" height="0" fill="red"/>
    </svg>
  )svg");

  Renderer renderer;
  renderer.draw(document);

  const RendererBitmap snapshot = renderer.takeSnapshot();
  EXPECT_FALSE(snapshot.empty());
}

TEST(RendererErrorPathsTest, NegativeRadiiEllipse) {
  // Negative radii should be treated as invalid/zero.
  SVGDocument document = ParseDocument(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" width="8" height="8">
      <ellipse cx="4" cy="4" rx="-2" ry="-2" fill="green"/>
    </svg>
  )svg");

  Renderer renderer;
  renderer.draw(document);

  const RendererBitmap snapshot = renderer.takeSnapshot();
  EXPECT_FALSE(snapshot.empty());
}

TEST(RendererErrorPathsTest, PatternWithZeroSize) {
  SVGDocument document = ParseDocument(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" width="8" height="8">
      <defs>
        <pattern id="zero-pat" width="0" height="0">
          <rect width="1" height="1" fill="blue"/>
        </pattern>
      </defs>
      <rect width="8" height="8" fill="url(#zero-pat)"/>
    </svg>
  )svg");

  Renderer renderer;
  renderer.draw(document);

  const RendererBitmap snapshot = renderer.takeSnapshot();
  EXPECT_FALSE(snapshot.empty());
}

TEST(RendererErrorPathsTest, MaskWithNoContent) {
  SVGDocument document = ParseDocument(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" width="8" height="8">
      <defs>
        <mask id="empty-mask"/>
      </defs>
      <rect width="8" height="8" fill="red" mask="url(#empty-mask)"/>
    </svg>
  )svg");

  Renderer renderer;
  renderer.draw(document);

  const RendererBitmap snapshot = renderer.takeSnapshot();
  EXPECT_FALSE(snapshot.empty());
}

TEST(RendererErrorPathsTest, DisplayNoneElement) {
  SVGDocument document = ParseDocument(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" width="8" height="8">
      <rect width="8" height="8" fill="red" style="display: none"/>
    </svg>
  )svg");

  Renderer renderer;
  renderer.draw(document);

  const RendererBitmap snapshot = renderer.takeSnapshot();
  EXPECT_FALSE(snapshot.empty());
}

TEST(RendererErrorPathsTest, VisibilityHiddenElement) {
  SVGDocument document = ParseDocument(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" width="8" height="8">
      <rect width="8" height="8" fill="red" style="visibility: hidden"/>
    </svg>
  )svg");

  Renderer renderer;
  renderer.draw(document);

  const RendererBitmap snapshot = renderer.takeSnapshot();
  EXPECT_FALSE(snapshot.empty());
}

TEST(RendererErrorPathsTest, ZeroOpacityElement) {
  SVGDocument document = ParseDocument(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" width="8" height="8">
      <rect width="8" height="8" fill="red" opacity="0"/>
    </svg>
  )svg");

  Renderer renderer;
  renderer.draw(document);

  const RendererBitmap snapshot = renderer.takeSnapshot();
  EXPECT_FALSE(snapshot.empty());
}

TEST(RendererErrorPathsTest, StrokeWithZeroWidth) {
  SVGDocument document = ParseDocument(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" width="8" height="8">
      <rect width="6" height="6" x="1" y="1" fill="none" stroke="red" stroke-width="0"/>
    </svg>
  )svg");

  Renderer renderer;
  renderer.draw(document);

  const RendererBitmap snapshot = renderer.takeSnapshot();
  EXPECT_FALSE(snapshot.empty());
}

TEST(RendererErrorPathsTest, FillNone) {
  SVGDocument document = ParseDocument(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" width="8" height="8">
      <rect width="8" height="8" fill="none"/>
    </svg>
  )svg");

  Renderer renderer;
  renderer.draw(document);

  const RendererBitmap snapshot = renderer.takeSnapshot();
  EXPECT_FALSE(snapshot.empty());
}

xml::XMLNode BuildDeeplyNestedAnchorChain(xml::XMLDocument& xmlDocument, int nestingDepth) {
  // Build top-down so each appendChild attaches a single leaf node instead of walking a growing
  // detached subtree in MarkDirtySubtree and AdoptParentLifetime.
  xml::XMLNode outermost = xml::XMLNode::CreateElementNode(xmlDocument, "a");
  outermost.setAttribute("fill", "#00ff00");
  xml::XMLNode current = outermost;
  for (int i = 1; i < nestingDepth; ++i) {
    xml::XMLNode next = xml::XMLNode::CreateElementNode(xmlDocument, "a");
    current.appendChild(next);
    current = next;
  }

  xml::XMLNode leafRect = xml::XMLNode::CreateElementNode(xmlDocument, "rect");
  leafRect.setAttribute("width", "4");
  leafRect.setAttribute("height", "4");
  current.appendChild(leafRect);
  return outermost;
}

TEST(RendererErrorPathsTest, DeeplyNestedDomElementsDrawWithoutCrash) {
  // Regression test for issue #3493: inserting a DOM chain deeper than the default 256-level
  // source-edit depth limit must draw without crashing, omitting the leaf beyond the projection
  // limit.
  SVGDocument document = ParseDocument(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" width="4" height="4">
      <g id="host"/>
    </svg>
  )svg");

  const std::optional<SVGElement> host = document.querySelector("#host");
  ASSERT_TRUE(host.has_value());
  xml::XMLDocument xmlDocument = document.xmlDocument();
  std::optional<xml::XMLNode> hostNode = xml::XMLNode::TryCast(host->unsafeEntityHandle());
  ASSERT_TRUE(hostNode.has_value());

  constexpr int kNestingDepth = 270;
  hostNode->appendChild(BuildDeeplyNestedAnchorChain(xmlDocument, kNestingDepth));

  Renderer renderer;
  renderer.draw(document);

  const RendererBitmap snapshot = renderer.takeSnapshot();
  ASSERT_TRUE(test::ExpectSnapshotHasPixels(snapshot));
  EXPECT_THAT(test::PixelAt(snapshot, 2, 2), test::IsTransparent());
}

TEST(RendererErrorPathsTest, DeeplyNestedTypedDomElementsDrawWithoutCrash) {
  // Regression test for issue #3493: when the source-edit depth limit admits all 5,000 nested
  // <a> elements and the leaf <rect>, iterative style cascade and render-tree traversal must draw
  // the inherited fill without overflowing the call stack.
  SVGDocument document = ParseDocument(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" width="4" height="4">
      <g id="host"/>
    </svg>
  )svg");

  constexpr int kNestingDepth = 5000;
  document.registry().ctx().get<xml::components::XMLDocumentContext>().maximumSourceEditTreeDepth =
      kNestingDepth + 10;

  const std::optional<SVGElement> host = document.querySelector("#host");
  ASSERT_TRUE(host.has_value());
  xml::XMLDocument xmlDocument = document.xmlDocument();
  std::optional<xml::XMLNode> hostNode = xml::XMLNode::TryCast(host->unsafeEntityHandle());
  ASSERT_TRUE(hostNode.has_value());

  hostNode->appendChild(BuildDeeplyNestedAnchorChain(xmlDocument, kNestingDepth));

  Renderer renderer;
  renderer.draw(document);

  const RendererBitmap snapshot = renderer.takeSnapshot();
  ASSERT_TRUE(test::ExpectSnapshotHasPixels(snapshot));
  EXPECT_THAT(test::PixelAt(snapshot, 2, 2), test::RgbaEq(0, 255, 0, 255));
}

/// The stack that drawing a parsed document needs after \p levels nested `<a>` elements are added
/// to it. Elements deeper than the default nesting limit have no SVG type.
std::size_t StackBytesUsedToDrawNestedAnchors(int levels) {
  return StackBytesUsedBy([levels](MeasuredStack& stack) {
    SVGDocument document = ParseDocument(R"svg(
      <svg xmlns="http://www.w3.org/2000/svg" width="4" height="4">
        <rect width="4" height="4" fill="#00ff00"/>
        <g id="host"/>
      </svg>
    )svg");
    xml::XMLDocument xmlDocument = document.xmlDocument();
    const std::optional<SVGElement> host = document.querySelector("#host");
    ASSERT_TRUE(host.has_value());
    std::optional<xml::XMLNode> hostNode = xml::XMLNode::TryCast(host->unsafeEntityHandle());
    ASSERT_TRUE(hostNode.has_value());
    hostNode->appendChild(BuildDeeplyNestedAnchorChain(xmlDocument, levels));

    // INVARIANT: Drawing runs on the measured thread alone, at each number of levels.
    Renderer renderer(RendererOptions{.threading = RendererThreading::Serial});
    stack.restart();
    renderer.draw(document);
    const RendererBitmap drawing = renderer.takeSnapshot();
    ASSERT_TRUE(test::ExpectSnapshotHasPixels(drawing));
    EXPECT_THAT(test::PixelAt(drawing, 2, 2), test::RgbaEq(0, 255, 0, 255));
  });
}

/// The stack that drawing \p levels nested `<g>` elements needs, first as part of the document and
/// then with \ref Renderer::renderElement.
std::size_t StackBytesUsedToRenderNestedGroups(int levels) {
  return StackBytesUsedBy([levels](MeasuredStack& stack) {
    SVGDocument document;
    document.setCanvasSize(4, 4);
    const SVGGElement outer = SVGGElement::Create(document);
    SVGElement parent = outer;
    for (int i = 1; i < levels; ++i) {
      const SVGGElement child = SVGGElement::Create(document);
      EXPECT_TRUE(parent.appendChild(child).has_value());
      parent = child;
    }
    SVGRectElement leaf = SVGRectElement::Create(document);
    leaf.setWidth(Lengthd(4));
    leaf.setHeight(Lengthd(4));
    leaf.setAttribute("fill", "#00ff00");
    EXPECT_TRUE(parent.appendChild(leaf).has_value());
    EXPECT_TRUE(document.svgElement().appendChild(outer).has_value());

    // INVARIANT: Drawing runs on the measured thread alone, at each number of levels.
    Renderer renderer(RendererOptions{.threading = RendererThreading::Serial});
    stack.restart();
    renderer.draw(document);
    const RendererBitmap drawing = renderer.takeSnapshot();
    ASSERT_TRUE(test::ExpectSnapshotHasPixels(drawing));
    EXPECT_THAT(test::PixelAt(drawing, 2, 2), test::RgbaEq(0, 255, 0, 255));

    const RendererBitmap element = renderer.renderElement(outer, Vector2i(4, 4)).bitmap();
    ASSERT_TRUE(test::ExpectSnapshotHasPixels(element));
    EXPECT_THAT(test::PixelAt(element, 2, 2), test::RgbaEq(0, 255, 0, 255));
  });
}

/// The ids of the elements whose `<use>` copies fill their first letter with a pattern.
std::vector<std::string> IdsWithFirstLetterPattern(SVGDocument& document) {
  std::vector<std::string> ids;
  Registry& registry = document.registry();
  for (auto view = registry.view<const components::ShadowEntityComponent,
                                 const components::OffscreenShadowTreeComponent>();
       const Entity entity : view) {
    if (!view.get<const components::OffscreenShadowTreeComponent>(entity).branches().contains(
            components::ShadowBranchType::OffscreenFirstLetterFill)) {
      continue;
    }
    const Entity source = view.get<const components::ShadowEntityComponent>(entity).lightEntity;
    const auto* id = registry.try_get<components::IdComponent>(source);
    ids.push_back(id != nullptr ? id->id().str() : std::string("(no id)"));
  }
  return ids;
}

/// The stack that preparing a `<use>` of the innermost of \p levels nested `<tspan>` elements
/// needs, when `::first-letter` fills the text with a pattern.
std::size_t StackBytesUsedToPrepareUseOfNestedSpan(int levels) {
  return StackBytesUsedBy([levels](MeasuredStack& stack) {
    SVGDocument document;
    document.setCanvasSize(4, 4);
    SVGStyleElement style = SVGStyleElement::Create(document);
    style.setContents("text::first-letter { fill: url(#p); }");
    EXPECT_TRUE(document.svgElement().appendChild(style).has_value());

    SVGDefsElement defs = SVGDefsElement::Create(document);
    SVGPatternElement pattern = SVGPatternElement::Create(document);
    pattern.setId("p");
    EXPECT_TRUE(defs.appendChild(pattern).has_value());
    SVGTextElement text = SVGTextElement::Create(document);
    SVGElement parent = text;
    for (int i = 1; i < levels; ++i) {
      const SVGTSpanElement child = SVGTSpanElement::Create(document);
      EXPECT_TRUE(parent.appendChild(child).has_value());
      parent = child;
    }
    SVGTSpanElement innermost = SVGTSpanElement::Create(document);
    innermost.setId("innermost");
    innermost.appendText("A");
    EXPECT_TRUE(parent.appendChild(innermost).has_value());
    EXPECT_TRUE(defs.appendChild(text).has_value());
    EXPECT_TRUE(document.svgElement().appendChild(defs).has_value());

    SVGUseElement use = SVGUseElement::Create(document);
    use.setHref("#innermost");
    EXPECT_TRUE(document.svgElement().appendChild(use).has_value());

    ParseWarningSink warnings;
    stack.restart();
    RendererUtils::prepareDocumentForRendering(document, /*verbose=*/false, warnings);
    EXPECT_THAT(IdsWithFirstLetterPattern(document), testing::ElementsAre("innermost"));
  });
}

/// Expect that \p stackBytesForLevels gives about the same for 1,000 levels as for a few.
void ExpectSameStackUseAtEachDepth(std::size_t (*stackBytesForLevels)(int levels)) {
  // The first drawing can also initialize what later ones reuse.
  (void)stackBytesForLevels(10);
  const std::size_t shallowBytes = stackBytesForLevels(10);
  EXPECT_THAT(stackBytesForLevels(1000), testing::Le(shallowBytes + MeasuredStack::kPageBytes));
}

// The steps of issue #3493, with fewer levels.
TEST(RendererErrorPathsTest, StackUseDoesNotGrowWithNestedAnchors) {
  ExpectSameStackUseAtEachDepth(&StackBytesUsedToDrawNestedAnchors);
}

TEST(RendererErrorPathsTest, StackUseDoesNotGrowWithNestedGroups) {
  ExpectSameStackUseAtEachDepth(&StackBytesUsedToRenderNestedGroups);
}

TEST(RendererErrorPathsTest, StackUseDoesNotGrowWithNestedSpansAroundUsedSpan) {
  ExpectSameStackUseAtEachDepth(&StackBytesUsedToPrepareUseOfNestedSpan);
}

// The first letter with its leading punctuation can cover parts of several elements. Text before,
// between and after child elements counts in document order.
TEST(RendererErrorPathsTest, FirstLetterPatternOfUsedTextFollowsDocumentOrder) {
  SVGDocument document = ParseDocument(
      R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="4" height="4">)svg"
      R"svg(<style>text::first-letter { fill: url(#p); }</style>)svg"
      R"svg(<defs><pattern id="p" width="4" height="4" patternUnits="userSpaceOnUse"/>)svg"
      R"svg(<text id="text"><tspan id="hidden" display="none">X</tspan>)svg"
      R"svg(<tspan id="outer"><tspan id="open">(</tspan>A<tspan id="late">B</tspan></tspan>)svg"
      R"svg(<tspan id="next">C</tspan></text></defs><use href="#text"/></svg>)svg");

  ParseWarningSink warnings;
  RendererUtils::prepareDocumentForRendering(document, /*verbose=*/false, warnings);

  EXPECT_THAT(IdsWithFirstLetterPattern(document), testing::UnorderedElementsAre("open", "outer"));
}

}  // namespace
}  // namespace donner::svg
