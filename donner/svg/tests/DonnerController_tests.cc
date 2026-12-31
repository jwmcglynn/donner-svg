/**
 * Tests for DonnerController::hitTestLink: resolving the enclosing `<a>` hyperlink at a point, for
 * both click activation and hover affordances. Link hit-testing is DOM/geometry only, so it is
 * exercised identically across renderer variants.
 */

#include "donner/svg/DonnerController.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cmath>
#include <map>
#include <string>
#include <utility>

#include "donner/base/MathUtils.h"
#include "donner/base/ParseWarningSink.h"
#include "donner/base/tests/BaseTestUtils.h"
#include "donner/base/tests/OptionalTestUtils.h"
#include "donner/base/tests/ParseResultTestUtils.h"
#include "donner/svg/SVGTextContentElement.h"
#include "donner/svg/components/style/StyleSystem.h"
#include "donner/svg/parser/SVGParser.h"
#include "donner/svg/renderer/Renderer.h"
#include "donner/svg/resources/ResourceLoaderInterface.h"
#include "donner/svg/text/tests/TextTierTestUtils.h"

using testing::ElementsAre;
using testing::Eq;
using testing::IsFalse;
using testing::IsTrue;
using testing::Optional;

namespace donner::svg {

namespace {

/// Matches an element with the given `id`.
MATCHER_P(ElementIdEq, id, "") {
  return arg.id() == id;
}

}  // namespace

class DonnerControllerTest : public ::testing::Test {
protected:
  SVGDocument ParseSVG(std::string_view input) {
    ParseWarningSink parseSink;
    auto maybeResult = parser::SVGParser::ParseSVG(input, parseSink);
    EXPECT_THAT(maybeResult, NoParseError());
    return std::move(maybeResult).result();
  }
};

// --- Click activation ---

/// @test A click directly on the painted child of an `<a>` resolves to that link, and reports both
/// the enclosing `<a>` and the concrete element hit.
TEST_F(DonnerControllerTest, ClickInsideLinkDirectChild) {
  SVGDocument document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <a href="https://example.com/">
        <rect id="r" x="10" y="10" width="80" height="80" fill="red"/>
      </a>
    </svg>
  )");
  DonnerController controller(document);

  std::optional<DonnerController::LinkHit> link = controller.hitTestLink(Vector2d(50, 50));
  ASSERT_TRUE(link.has_value());
  EXPECT_THAT(link->href, Eq(RcString("https://example.com/")));
  EXPECT_THAT(link->linkElement.href(), Optional(RcString("https://example.com/")));
  // The concrete element under the point is the nested <rect>, not the <a> container.
  EXPECT_THAT(link->hitElement.id(), Eq(RcString("r")));
  EXPECT_EQ(link->hitElement, *document.querySelector("#r"));
}

/// @test A click on a shape nested several levels below an `<a>` (through a `<g>`) still resolves
/// to the enclosing link (SVG enclosing-`<a>` semantics: the whole subtree of a link is clickable).
TEST_F(DonnerControllerTest, ClickOnNestedDescendant) {
  SVGDocument document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <a href="#target">
        <g>
          <g>
            <circle id="c" cx="50" cy="50" r="40" fill="blue"/>
          </g>
        </g>
      </a>
    </svg>
  )");
  DonnerController controller(document);

  std::optional<DonnerController::LinkHit> link = controller.hitTestLink(Vector2d(50, 50));
  ASSERT_TRUE(link.has_value());
  EXPECT_THAT(link->href, Eq(RcString("#target")));
  EXPECT_THAT(link->hitElement.id(), Eq(RcString("c")));
}

/// @test A click on a painted element that is not inside any `<a>` returns no link.
TEST_F(DonnerControllerTest, ClickOutsideAnyLink) {
  SVGDocument document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <rect x="10" y="10" width="80" height="80" fill="green"/>
    </svg>
  )");
  DonnerController controller(document);

  EXPECT_THAT(controller.hitTestLink(Vector2d(50, 50)), Eq(std::nullopt));
}

/// @test A click on empty canvas (no painted element) returns no link.
TEST_F(DonnerControllerTest, ClickOnEmptyArea) {
  SVGDocument document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <a href="https://example.com/">
        <rect x="10" y="10" width="20" height="20" fill="red"/>
      </a>
    </svg>
  )");
  DonnerController controller(document);

  // (90, 90) is outside the small rect.
  EXPECT_THAT(controller.hitTestLink(Vector2d(90, 90)), Eq(std::nullopt));
}

// --- Overlap / z-order ---

/// @test When a linked shape is painted on top of another shape, the click resolves to the top
/// link.
TEST_F(DonnerControllerTest, OverlappingTopLinkWins) {
  SVGDocument document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <rect x="0" y="0" width="100" height="100" fill="green"/>
      <a href="#top">
        <rect id="top" x="20" y="20" width="60" height="60" fill="red"/>
      </a>
    </svg>
  )");
  DonnerController controller(document);

  std::optional<DonnerController::LinkHit> link = controller.hitTestLink(Vector2d(50, 50));
  ASSERT_TRUE(link.has_value());
  EXPECT_THAT(link->href, Eq(RcString("#top")));
  EXPECT_THAT(link->hitElement.id(), Eq(RcString("top")));
}

/// @test An unlinked shape painted on top of a linked shape occludes the link: the topmost element
/// wins, and since it is not inside an `<a>`, no link is returned.
TEST_F(DonnerControllerTest, TopUnlinkedShapeOccludesLink) {
  SVGDocument document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <a href="#below">
        <rect x="0" y="0" width="100" height="100" fill="green"/>
      </a>
      <rect x="20" y="20" width="60" height="60" fill="red"/>
    </svg>
  )");
  DonnerController controller(document);

  // Inside the top unlinked rect: occluded, no link.
  EXPECT_THAT(controller.hitTestLink(Vector2d(50, 50)), Eq(std::nullopt));
  // Outside the top rect but still over the linked full-canvas rect: link resolves.
  std::optional<DonnerController::LinkHit> edge = controller.hitTestLink(Vector2d(5, 5));
  ASSERT_TRUE(edge.has_value());
  EXPECT_THAT(edge->href, Eq(RcString("#below")));
}

// --- Transformed coordinates ---

/// @test Link hit-testing accounts for transforms on the link subtree: the query point is in canvas
/// coordinates, and a shape moved by a transform is hit at its transformed location.
TEST_F(DonnerControllerTest, TransformedCoordinates) {
  SVGDocument document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 200 200">
      <a href="#moved">
        <rect id="m" x="0" y="0" width="40" height="40" transform="translate(100, 100)" fill="red"/>
      </a>
    </svg>
  )svg");
  DonnerController controller(document);

  // The rect's local (0..40) box is translated to canvas (100..140).
  EXPECT_THAT(controller.hitTestLink(Vector2d(20, 20)), Eq(std::nullopt));
  std::optional<DonnerController::LinkHit> link = controller.hitTestLink(Vector2d(120, 120));
  ASSERT_TRUE(link.has_value());
  EXPECT_THAT(link->href, Eq(RcString("#moved")));
  EXPECT_THAT(link->hitElement.id(), Eq(RcString("m")));
}

// --- href resolution: the raw target is returned verbatim; the app resolves navigation ---

/// @test A fragment target is returned raw.
TEST_F(DonnerControllerTest, HrefFragmentReturnedRaw) {
  SVGDocument document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <a href="#section-2"><rect x="0" y="0" width="100" height="100"/></a>
    </svg>
  )");
  DonnerController controller(document);
  EXPECT_THAT(controller.hitTestLink(Vector2d(50, 50))->href, Eq(RcString("#section-2")));
}

/// @test A relative target is returned raw (Donner does not resolve it against the base URL).
TEST_F(DonnerControllerTest, HrefRelativeReturnedRaw) {
  SVGDocument document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <a href="../pages/other.svg"><rect x="0" y="0" width="100" height="100"/></a>
    </svg>
  )");
  DonnerController controller(document);
  EXPECT_THAT(controller.hitTestLink(Vector2d(50, 50))->href, Eq(RcString("../pages/other.svg")));
}

/// @test An absolute target is returned raw, including via the legacy `xlink:href` alias.
TEST_F(DonnerControllerTest, HrefAbsoluteViaXlinkReturnedRaw) {
  SVGDocument document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink"
         viewBox="0 0 100 100">
      <a xlink:href="https://example.com/path?q=1"><rect x="0" y="0" width="100" height="100"/></a>
    </svg>
  )");
  DonnerController controller(document);
  EXPECT_THAT(controller.hitTestLink(Vector2d(50, 50))->href,
              Eq(RcString("https://example.com/path?q=1")));
}

/// @test An `<a>` with no target is not a link: a hit inside it returns no link.
TEST_F(DonnerControllerTest, LinkWithoutHrefIsNotALink) {
  SVGDocument document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <a><rect x="0" y="0" width="100" height="100" fill="red"/></a>
    </svg>
  )");
  DonnerController controller(document);
  EXPECT_THAT(controller.hitTestLink(Vector2d(50, 50)), Eq(std::nullopt));
}

/// @test An `<a>` with an empty href (`href=""`) is not a link, matching `SVGAElement::href()`
/// reporting no target for an empty string.
TEST_F(DonnerControllerTest, EmptyHrefIsNotALink) {
  SVGDocument document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <a href=""><rect x="0" y="0" width="100" height="100" fill="red"/></a>
    </svg>
  )");
  DonnerController controller(document);
  EXPECT_THAT(controller.hitTestLink(Vector2d(50, 50)), Eq(std::nullopt));
}

/// @test Nested `<a>` elements resolve to the innermost enclosing link with a target (nearest
/// ancestor wins).
TEST_F(DonnerControllerTest, NestedLinksResolveToInnermost) {
  SVGDocument document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <a href="#outer">
        <a href="#inner">
          <rect x="0" y="0" width="100" height="100" fill="red"/>
        </a>
      </a>
    </svg>
  )");
  DonnerController controller(document);
  std::optional<DonnerController::LinkHit> link = controller.hitTestLink(Vector2d(50, 50));
  ASSERT_TRUE(link.has_value());
  EXPECT_THAT(link->href, Eq(RcString("#inner")));
}

/// @test An outer `<a>` still resolves when an inner `<a>` has no target: the walk skips the
/// targetless inner link and climbs to the outer one.
TEST_F(DonnerControllerTest, TargetlessInnerLinkFallsThroughToOuter) {
  SVGDocument document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <a href="#outer">
        <a>
          <rect x="0" y="0" width="100" height="100" fill="red"/>
        </a>
      </a>
    </svg>
  )");
  DonnerController controller(document);
  std::optional<DonnerController::LinkHit> link = controller.hitTestLink(Vector2d(50, 50));
  ASSERT_TRUE(link.has_value());
  EXPECT_THAT(link->href, Eq(RcString("#outer")));
}

/// @test `display: none` on the linked shape removes it from the render tree, so it is not
/// hit-tested and no link is returned.
TEST_F(DonnerControllerTest, DisplayNoneSuppressesLink) {
  SVGDocument document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <a href="#x">
        <rect x="0" y="0" width="100" height="100" fill="red" display="none"/>
      </a>
    </svg>
  )");
  DonnerController controller(document);
  EXPECT_THAT(controller.hitTestLink(Vector2d(50, 50)), Eq(std::nullopt));
}

/// @test `pointer-events: none` on the linked shape makes it non-interactive, so no link is
/// returned even though the point is geometrically inside it.
TEST_F(DonnerControllerTest, PointerEventsNoneSuppressesLink) {
  SVGDocument document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <a href="#x">
        <rect x="0" y="0" width="100" height="100" fill="red" pointer-events="none"/>
      </a>
    </svg>
  )");
  DonnerController controller(document);
  EXPECT_THAT(controller.hitTestLink(Vector2d(50, 50)), Eq(std::nullopt));
}

TEST_F(DonnerControllerTest, CursorAtReturnsInheritedTypedValue) {
  SVGDocument document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <g style="cursor: url(primary.cur) 3 4, copy">
        <rect x="10" y="10" width="35" height="80" fill="red"/>
      </g>
      <rect x="55" y="10" width="35" height="80" fill="blue"/>
    </svg>
  )");
  DonnerController controller(document);

  const std::optional<Cursor> inherited = controller.cursorAt(Vector2d(25, 50));
  ASSERT_TRUE(inherited.has_value());
  ASSERT_EQ(inherited->images.size(), 1u);
  EXPECT_EQ(inherited->images[0], (CursorImage{RcString("primary.cur"), Vector2d(3.0, 4.0)}));
  EXPECT_EQ(inherited->fallback, CursorType::Copy);

  const std::optional<Cursor> initial = controller.cursorAt(Vector2d(75, 50));
  ASSERT_TRUE(initial.has_value());
  EXPECT_TRUE(initial->images.empty());
  EXPECT_EQ(initial->fallback, CursorType::Auto);
  EXPECT_EQ(controller.cursorAt(Vector2d(5, 5)), std::nullopt);
}

/// @test An `image-set()` cursor reaches the host with every option, through inheritance and
/// `var()`.
TEST_F(DonnerControllerTest, CursorAtReturnsImageSetOptions) {
  SVGDocument document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <style>
        g { --large: url(large.png) 2x; cursor: image-set("small.png" 1x, var(--large)) 3 4, copy }
      </style>
      <g><rect x="10" y="10" width="80" height="80" fill="red"/></g>
    </svg>
  )");
  DonnerController controller(document);

  const Cursor expected{
      .images = {{.hotspot = Vector2d(3.0, 4.0),
                  .imageSet = {{.url = RcString("small.png"), .resolution = 1.0},
                               {.url = RcString("large.png"), .resolution = 2.0}}}},
      .fallback = CursorType::Copy};
  EXPECT_THAT(controller.cursorAt(Vector2d(50, 50)), Optional(expected));
}

TEST_F(DonnerControllerTest, CursorAtResolvesRelativeUrlsAgainstDocumentAndStylesheet) {
  class StylesheetLoader final : public ResourceLoaderInterface {
  public:
    std::variant<std::vector<uint8_t>, ResourceLoaderError> fetchExternalResource(
        std::string_view url) override {
      if (url == "css/theme.css") {
        const std::string_view css =
            "rect.sheet { cursor: url(hand.cur) 2 3, image-set(\"hi.png\" 2x), pointer; }"
            "rect.var { --cur: url(var-hand.cur); cursor: var(--cur), pointer; }";
        return std::vector<uint8_t>(css.begin(), css.end());
      }
      return ResourceLoaderError::NotFound;
    }
  };

  SVGDocument::Settings settings;
  settings.documentUrl = "https://example.test/app/drawing.svg";
  settings.resourceLoader = std::make_unique<StylesheetLoader>();
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  auto parsed = parser::SVGParser::ParseSVG(
      R"svg(
        <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 150 100">
          <style>@import "css/theme.css";</style>
          <rect x="0" y="0" width="40" height="40" style="cursor: url(local.cur), crosshair"/>
          <rect class="sheet" x="50" y="0" width="40" height="40"/>
          <rect class="var" x="100" y="0" width="40" height="40"/>
        </svg>
      )svg",
      warnings, parser::SVGParser::Options(), std::move(settings));
  ASSERT_THAT(parsed, NoParseError());
  SVGDocument document = std::move(parsed).result();
  Renderer renderer;
  renderer.draw(document);

  DonnerController controller(document);
  const std::optional<Cursor> local = controller.cursorAt(Vector2d(20, 20));
  ASSERT_THAT(local.has_value(), IsTrue());
  EXPECT_THAT(local->images,
              ElementsAre(CursorImage{RcString("https://example.test/app/local.cur")}));

  const std::optional<Cursor> sheet = controller.cursorAt(Vector2d(70, 20));
  ASSERT_THAT(sheet.has_value(), IsTrue());
  EXPECT_THAT(
      sheet->images,
      ElementsAre(CursorImage{.url = RcString("https://example.test/app/css/hand.cur"),
                              .hotspot = Vector2d(2.0, 3.0)},
                  CursorImage{.imageSet = {{.url = RcString("https://example.test/app/css/hi.png"),
                                            .resolution = 2.0}}}));

  EXPECT_THAT(
      controller.cursorAt(Vector2d(120, 20)),
      Optional(testing::Field(
          "images", &Cursor::images,
          ElementsAre(CursorImage{RcString("https://example.test/app/css/var-hand.cur")}))));
}

TEST_F(DonnerControllerTest, CursorAtClearsRelativeUrlsForNonHierarchicalDocumentUrl) {
  SVGDocument::Settings settings;
  settings.documentUrl = "data:image/svg+xml,<svg/>";
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  auto parsed = parser::SVGParser::ParseSVG(
      R"svg(
        <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
          <rect x="0" y="0" width="100" height="100"
                style="cursor: url(rel.cur), url(https://cdn.example/abs.cur), move"/>
        </svg>
      )svg",
      warnings, parser::SVGParser::Options(), std::move(settings));
  ASSERT_THAT(parsed, NoParseError());
  SVGDocument document = std::move(parsed).result();
  DonnerController controller(document);
  const std::optional<Cursor> cursor = controller.cursorAt(Vector2d(50, 50));
  ASSERT_THAT(cursor.has_value(), IsTrue());
  EXPECT_THAT(cursor->images,
              ElementsAre(CursorImage{.url = RcString("")},
                          CursorImage{.url = RcString("https://cdn.example/abs.cur")}));
}

TEST_F(DonnerControllerTest, ResolveCursorAtEnforcesSecureModeAndLoadsDataUrl) {
  static constexpr std::string_view kOneByOneGifDataUrl =
      "data:image/gif;base64,R0lGODlhAQABAIAAAAAAAP///yH5BAEAAAAALAAAAAABAAEAAAIBRAA7";

  class CountingLoader final : public ResourceLoaderInterface {
  public:
    explicit CountingLoader(int* calls) : calls_(calls) {}
    std::variant<std::vector<uint8_t>, ResourceLoaderError> fetchExternalResource(
        std::string_view) override {
      ++(*calls_);
      return ResourceLoaderError::NotFound;
    }

  private:
    int* calls_;
  };

  int loaderCalls = 0;
  SVGDocument::Settings settings;
  settings.documentUrl = "https://example.test/doc.svg";
  settings.processingMode = ProcessingMode::SecureStatic;
  settings.resourceLoader = std::make_unique<CountingLoader>(&loaderCalls);
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  auto parsed = parser::SVGParser::ParseSVG(
      std::string(R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">)svg") +
          R"svg(<rect x="0" y="0" width="100" height="100" style="cursor: url(ext.gif), url()svg" +
          std::string(kOneByOneGifDataUrl) + R"svg() 5 6, pointer"/></svg>)svg",
      warnings, parser::SVGParser::Options(), std::move(settings));
  ASSERT_THAT(parsed, NoParseError());
  SVGDocument document = std::move(parsed).result();
  DonnerController controller(document);

  EXPECT_THAT(
      controller.resolveCursorAt(Vector2d(50, 50)),
      Optional(testing::AllOf(
          testing::Field(
              "image", &ResolvedCursor::image,
              Optional(testing::AllOf(
                  testing::Field(
                      "pixels", &ResolvedCursorImage::pixels,
                      testing::AllOf(testing::Field("width", &ImageResource::width, 1),
                                     testing::Field("height", &ImageResource::height, 1))),
                  testing::Field("hotspot", &ResolvedCursorImage::hotspot, Vector2d(0.0, 0.0))))),
          testing::Field("fallback", &ResolvedCursor::fallback, CursorType::Pointer),
          testing::Field("platformCursor", &ResolvedCursor::platformCursor,
                         PlatformCursor::PointingHand))));
  EXPECT_EQ(loaderCalls, 0);
  EXPECT_THAT(controller.resolveCursorAt(Vector2d(150, 150)), testing::Eq(std::nullopt));
}

// --- Hover affordances: the app drives the same query on pointer-move ---

/// @test Hovering inside a link reports it (same query as click), so the app can show a pointer
/// cursor or hover highlight.
TEST_F(DonnerControllerTest, HoverInsideLink) {
  SVGDocument document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <a href="https://hover.example/">
        <rect x="10" y="10" width="80" height="80" fill="red"/>
      </a>
    </svg>
  )");
  DonnerController controller(document);
  std::optional<DonnerController::LinkHit> hover = controller.hitTestLink(Vector2d(50, 50));
  ASSERT_TRUE(hover.has_value());
  EXPECT_THAT(hover->href, Eq(RcString("https://hover.example/")));
}

/// @test Hovering over a nested descendant of a link reports the enclosing link, so the whole link
/// region shows the hover affordance.
TEST_F(DonnerControllerTest, HoverOnNestedDescendant) {
  SVGDocument document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <a href="#deep">
        <g><rect id="r" x="10" y="10" width="80" height="80" fill="red"/></g>
      </a>
    </svg>
  )");
  DonnerController controller(document);
  std::optional<DonnerController::LinkHit> hover = controller.hitTestLink(Vector2d(50, 50));
  ASSERT_TRUE(hover.has_value());
  EXPECT_THAT(hover->href, Eq(RcString("#deep")));
  EXPECT_THAT(hover->hitElement.id(), Eq(RcString("r")));
}

/// @test As the pointer leaves the link's painted region, the query stops reporting the link, so
/// the app clears the hover affordance.
TEST_F(DonnerControllerTest, HoverLeavingLink) {
  SVGDocument document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <a href="#l">
        <rect x="10" y="10" width="30" height="30" fill="red"/>
      </a>
    </svg>
  )");
  DonnerController controller(document);
  // Inside the small rect: link present.
  ASSERT_TRUE(controller.hitTestLink(Vector2d(20, 20)).has_value());
  // Moved outside the rect: link cleared.
  EXPECT_THAT(controller.hitTestLink(Vector2d(80, 80)), Eq(std::nullopt));
}

/// @test Hovering over an area with no link (an unlinked shape) reports nothing.
TEST_F(DonnerControllerTest, HoverWithNoLink) {
  SVGDocument document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <rect x="10" y="10" width="80" height="80" fill="green"/>
    </svg>
  )");
  DonnerController controller(document);
  EXPECT_THAT(controller.hitTestLink(Vector2d(50, 50)), Eq(std::nullopt));
}

// --- <use> instances: hits resolve to the <use> element in the document tree ---

constexpr std::string_view kUseDocument = R"(
  <svg xmlns="http://www.w3.org/2000/svg" width="16" height="16">
    <defs><rect id="r" width="10" height="10" fill="blue"/></defs>
    <rect id="base" width="16" height="16" fill="green"/>
    <use id="u" href="#r"/>
  </svg>
)";

/// @test A captured hit snapshot over `<use>` content reports the `<use>` element, not the
/// instantiated shadow content (SVG 2 retargets events on `<use>` instances to the `<use>`).
TEST_F(DonnerControllerTest, CapturedHitOverUseTargetsTheUseElement) {
  SVGDocument document = ParseSVG(kUseDocument);
  DonnerController controller(document);
  const auto snapshot = controller.captureHitTest();
  ASSERT_TRUE(snapshot->complete());
  EXPECT_THAT(snapshot->findIntersecting(Vector2d(5, 5)), Optional(*document.querySelector("#u")));
  EXPECT_THAT(snapshot->findIntersecting(Vector2d(13, 13)),
              Optional(*document.querySelector("#base")));
}

/// @test The live point queries resolve `<use>` content to the `<use>` element, front to back.
TEST_F(DonnerControllerTest, FindIntersectingOverUseTargetsTheUseElement) {
  SVGDocument document = ParseSVG(kUseDocument);
  DonnerController controller(document);
  const SVGElement use = *document.querySelector("#u");
  const SVGElement base = *document.querySelector("#base");
  EXPECT_THAT(controller.findIntersecting(Vector2d(5, 5)), Optional(use));
  EXPECT_THAT(controller.findIntersecting(Vector2d(5, 5), HitTestMode::EditorSelection),
              Optional(use));
  EXPECT_THAT(controller.findAllIntersecting(Vector2d(5, 5)), ElementsAre(use, base));
}

/// @test Content that a zero-size `viewBox` disables is not hit, and is hit again without one.
TEST_F(DonnerControllerTest, FindIntersectingSkipsContentUnderZeroSizeViewBox) {
  SVGDocument document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" width="16" height="16">
      <rect id="base" width="16" height="16" fill="green"/>
      <svg id="inner" width="16" height="16" viewBox="0 0 0 16">
        <rect id="content" width="16" height="16" fill="blue"/>
      </svg>
    </svg>
  )");
  DonnerController controller(document);
  const SVGElement base = *document.querySelector("#base");
  const SVGElement content = *document.querySelector("#content");
  EXPECT_THAT(controller.findAllIntersecting(Vector2d(5, 5)), ElementsAre(base));

  document.querySelector("#inner")->setAttribute("viewBox", "0 0 16 16");
  EXPECT_THAT(controller.findAllIntersecting(Vector2d(5, 5)), ElementsAre(content, base));

  document.svgElement().setAttribute("viewBox", "0 0 16 0");
  EXPECT_THAT(controller.findIntersecting(Vector2d(5, 5)), Eq(std::nullopt));
}

/// @test Overlapping shapes instantiated by one `<use>` report that `<use>` element once.
TEST_F(DonnerControllerTest, FindAllIntersectingReportsAUseElementOnce) {
  SVGDocument document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" width="16" height="16">
      <defs><g id="pair">
        <rect width="10" height="10" fill="blue"/><rect width="8" height="8" fill="red"/>
      </g></defs>
      <rect id="base" width="16" height="16" fill="green"/>
      <use id="u" href="#pair"/>
    </svg>
  )");
  DonnerController controller(document);
  EXPECT_THAT(controller.findAllIntersecting(Vector2d(5, 5)),
              ElementsAre(*document.querySelector("#u"), *document.querySelector("#base")));
}

/// @test Content reached through nested `<use>` elements resolves to the outermost `<use>` in the
/// document tree.
TEST_F(DonnerControllerTest, NestedUseTargetsTheOutermostUseElement) {
  SVGDocument document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" width="16" height="16">
      <defs>
        <rect id="r" width="10" height="10" fill="blue"/>
        <g id="inner-group"><use id="inner" href="#r"/></g>
      </defs>
      <use id="outer" href="#inner-group"/>
    </svg>
  )");
  DonnerController controller(document);
  const SVGElement outer = *document.querySelector("#outer");
  EXPECT_THAT(controller.findIntersecting(Vector2d(5, 5)), Optional(outer));
  EXPECT_THAT(controller.captureHitTest()->findIntersecting(Vector2d(5, 5)), Optional(outer));
}

/// @test Rebuilding the render tree (as every animation tick does) recreates `<use>` shadow content
/// but the hit target stays the same document element.
TEST_F(DonnerControllerTest, UseTargetIsStableAcrossAnimationTicks) {
  SVGDocument document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" width="16" height="16">
      <defs><rect id="r" width="10" height="10" fill="blue">
        <animate attributeName="width" from="10" to="16" dur="1s" repeatCount="indefinite"/>
      </rect></defs>
      <use id="u" href="#r"/>
    </svg>
  )");
  DonnerController controller(document);
  Renderer renderer;
  const SVGElement use = *document.querySelector("#u");
  for (const double time : {0.0, 0.25, 0.5}) {
    SCOPED_TRACE(time);
    document.setTime(time);
    renderer.draw(document);
    const auto snapshot = controller.captureHitTest();
    ASSERT_TRUE(snapshot->complete());
    EXPECT_THAT(snapshot->findIntersecting(Vector2d(5, 5)), Optional(use));
  }
}

/// @test A link enclosing a `<use>` is found through the `<use>` element, which is the hit element.
TEST_F(DonnerControllerTest, LinkEnclosingUseResolvesThroughTheUseElement) {
  SVGDocument document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" width="16" height="16">
      <defs><rect id="r" width="10" height="10" fill="blue"/></defs>
      <a href="#target"><use id="u" href="#r"/></a>
    </svg>
  )");
  DonnerController controller(document);
  const std::optional<DonnerController::LinkHit> link = controller.hitTestLink(Vector2d(5, 5));
  ASSERT_TRUE(link.has_value());
  EXPECT_THAT(link->href, Eq(RcString("#target")));
  EXPECT_EQ(link->hitElement, *document.querySelector("#u"));
}

TEST_F(DonnerControllerTest, LinkInsideUseWinsOverLinkWrappingUse) {
  SVGDocument document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" width="100" height="100">
      <defs><g id="content">
        <a id="inside" href="#inner"><rect width="10" height="10"/></a>
        <rect x="20" width="10" height="10"/>
      </g></defs>
      <a href="#outer"><use id="instance" href="#content" x="40"/></a>
    </svg>)svg");
  DonnerController controller(document);
  const auto inside = controller.hitTestLink(Vector2d(45, 5));
  ASSERT_THAT(inside, testing::Ne(std::nullopt));
  EXPECT_THAT(inside->href, Eq(RcString("#inner")));
  EXPECT_EQ(inside->linkElement, *document.querySelector("#inside"));
  EXPECT_EQ(inside->hitElement, *document.querySelector("#instance"));

  const auto outside = controller.hitTestLink(Vector2d(65, 5));
  ASSERT_THAT(outside, testing::Ne(std::nullopt));
  EXPECT_THAT(outside->href, Eq(RcString("#outer")));
}

/// @test The cursor over `<use>` content comes from the instantiated content's own style.
TEST_F(DonnerControllerTest, CursorOverUseUsesTheInstanceStyle) {
  SVGDocument document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" width="16" height="16">
      <defs><rect id="r" width="10" height="10" fill="blue" style="cursor: copy"/></defs>
      <use href="#r" style="cursor: move"/>
    </svg>
  )");
  DonnerController controller(document);
  const std::optional<Cursor> cursor = controller.cursorAt(Vector2d(5, 5));
  ASSERT_TRUE(cursor.has_value());
  EXPECT_EQ(cursor->fallback, CursorType::Copy);
}

/// @test Pattern and marker content is painted as part of its referencing element and is never a
/// hit target itself; the referencing element is hit by its own geometry.
TEST_F(DonnerControllerTest, PatternAndMarkerContentIsNotAHitTarget) {
  SVGDocument document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" width="100" height="100">
      <defs>
        <pattern id="p" width="20" height="20" patternUnits="userSpaceOnUse">
          <rect width="20" height="20" fill="blue"/>
        </pattern>
        <marker id="m" markerWidth="20" markerHeight="20" markerUnits="userSpaceOnUse"
                overflow="visible">
          <rect width="20" height="20" fill="red"/>
        </marker>
      </defs>
      <rect id="filled" width="20" height="20" fill="url(#p)"/>
      <path id="line" d="M 50 50 L 90 50" stroke="black" marker-start="url(#m)"/>
    </svg>
  )svg");
  DonnerController controller(document);
  const SVGElement filled = *document.querySelector("#filled");
  EXPECT_THAT(controller.findAllIntersecting(Vector2d(5, 5)), ElementsAre(filled));
  EXPECT_THAT(controller.findIntersecting(Vector2d(60, 60)), Eq(std::nullopt));
  const auto snapshot = controller.captureHitTest();
  ASSERT_TRUE(snapshot->complete());
  EXPECT_THAT(snapshot->findIntersecting(Vector2d(5, 5)), Optional(filled));
  EXPECT_THAT(snapshot->findIntersecting(Vector2d(60, 60)), Eq(std::nullopt));
}

/// @test Raster `<image>` elements participate in default, editor, and snapshot hit-testing using
/// their transformed local rectangle rather than a loose axis-aligned world box.
TEST_F(DonnerControllerTest, FindIntersectingHitsImageInDefaultAndEditorModes) {
  constexpr std::string_view kSvg = R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" width="120" height="100">
      <rect id="bg" width="120" height="100" fill="#141820"/>
      <image id="img" x="20" y="24" width="48" height="48"
             href="data:image/gif;base64,R0lGODlhAQABAIABAP8AAP///yH5BAEAAAEALAAAAAABAAEAAAICTAEAOw=="/>
      <image id="rotated" x="70" y="40" width="40" height="20" transform="rotate(90 90 50)"
             href="data:image/gif;base64,R0lGODlhAQABAIABAP8AAP///yH5BAEAAAEALAAAAAABAAEAAAICTAEAOw=="/>
      <image id="broken" x="0" y="0" width="16" height="16" href="data:image/png;base64,invalid"/>
    </svg>
  )svg";
  SVGDocument document = ParseSVG(kSvg);
  DonnerController controller(document);
  const SVGElement bg = *document.querySelector("#bg");
  const SVGElement img = *document.querySelector("#img");
  const SVGElement rotated = *document.querySelector("#rotated");
  const SVGElement broken = *document.querySelector("#broken");

  EXPECT_THAT(controller.findIntersecting(Vector2d(44, 48)), Optional(img));
  EXPECT_THAT(controller.findIntersecting(Vector2d(44, 48), HitTestMode::EditorSelection),
              Optional(img));
  const auto snapshot = controller.captureHitTest();
  ASSERT_TRUE(snapshot->complete());
  EXPECT_THAT(snapshot->findIntersecting(Vector2d(44, 48)), Optional(img));

  // #rotated occupies [70..110] x [40..60] locally; rotated 90 deg around (90, 50) it covers
  // [80..100] x [30..70].
  EXPECT_THAT(controller.findIntersecting(Vector2d(90, 35)), Optional(rotated));
  EXPECT_THAT(controller.findIntersecting(Vector2d(75, 50)), Optional(bg));

  // Unloaded <image> does not intercept default pointer events, but remains selectable in editor
  // mode by its layout box.
  EXPECT_THAT(controller.findIntersecting(Vector2d(8, 8)), Optional(bg));
  EXPECT_THAT(controller.findIntersecting(Vector2d(8, 8), HitTestMode::EditorSelection),
              Optional(broken));
}

/// @test A captured snapshot applies the caller's stroke tolerance as the live query does.
TEST_F(DonnerControllerTest, CapturedHitAppliesTheStrokeTolerance) {
  SVGDocument document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" width="100" height="100">
      <line id="hairline" x1="10" y1="50" x2="90" y2="50" stroke="black" stroke-width="1"/>
    </svg>
  )svg");
  DonnerController controller(document);
  const auto snapshot = controller.captureHitTest();
  ASSERT_TRUE(snapshot->complete());
  const SVGElement hairline = *document.querySelector("#hairline");
  EXPECT_THAT(snapshot->findIntersecting(Vector2d(50, 52)), Eq(std::nullopt));
  EXPECT_THAT(snapshot->findIntersecting(Vector2d(50, 52), 2.0), Optional(hairline));
  EXPECT_THAT(snapshot->findIntersecting(Vector2d(50, 53), 2.0), Eq(std::nullopt));
}

/// @test Hit testing resolves unit-bearing `stroke-width` values (such as `em`) rather than
/// using the raw numeric value.
TEST_F(DonnerControllerTest, HitTestResolvesUnitBearingStrokeWidth) {
  constexpr std::string_view kSvg = R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" width="100" height="100" viewBox="0 0 100 100">
      <rect id="target" x="30" y="30" width="40" height="40"
            fill="none" stroke="black" font-size="10" stroke-width="2em"/>
    </svg>
  )svg";
  SVGDocument document = ParseSVG(kSvg);
  DonnerController controller(document);
  const SVGElement target = *document.querySelector("#target");

  // 2em at font-size 10px resolves to 20px, whereas raw numeric value 2 only reaches x = 28.
  EXPECT_THAT(controller.findIntersecting(Vector2d(22, 50)), Optional(target));
  EXPECT_THAT(controller.findIntersecting(Vector2d(8, 50)), Eq(std::nullopt));

  const auto snapshot = controller.captureHitTest();
  ASSERT_TRUE(snapshot->complete());
  EXPECT_THAT(snapshot->findIntersecting(Vector2d(22, 50)), Optional(target));
  EXPECT_THAT(snapshot->findIntersecting(Vector2d(8, 50)), Eq(std::nullopt));
}

/// @test A hit reports the `target` of the link that supplies the href, both for a link around the
/// hit content and for one inside a `<use>` instance.
TEST_F(DonnerControllerTest, LinkHitReportsTarget) {
  SVGDocument document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <defs>
        <a id="inner" href="#inner-link" target="help"><rect width="20" height="20"/></a>
      </defs>
      <a href="#blank" target="_blank"><rect width="20" height="20"/></a>
      <a href="#none"><rect x="40" width="20" height="20"/></a>
      <a href="#outer" target="_top"><use href="#inner" y="40"/></a>
    </svg>
  )");
  DonnerController controller(document);
  const auto targetAt = [&controller](double x, double y) {
    const auto link = controller.hitTestLink(Vector2d(x, y));
    EXPECT_THAT(link, testing::Ne(std::nullopt));
    return link ? link->target : std::nullopt;
  };

  EXPECT_THAT(targetAt(10, 10), Optional(RcString("_blank")));
  EXPECT_THAT(targetAt(50, 10), Eq(std::nullopt));
  EXPECT_THAT(targetAt(10, 50), Optional(RcString("help")));
}

/// @test A snapshot reports the bounds of text and `foreignObject` where they are, as those of a
/// shape, and those of the group around them. Content that is scaled to nothing has finite bounds.
TEST_F(DonnerControllerTest, CapturedHitSnapshotReportsTheBoundsOfEmbeddedContent) {
  SVGDocument document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 200 200">
      <g id="group" transform="translate(100 100)">
        <foreignObject id="foreign" x="10" y="10" width="20" height="20"/>
        <foreignObject id="collapsed" width="20" height="20" transform="scale(0)"/>
        <text id="text" x="10" y="60" font-size="20">H</text>
      </g>
    </svg>)svg");
  DonnerController controller(document);
  std::map<std::string, Box2d> bounds;
  controller.captureHitTest()->visitTargetBounds(
      [&](const SVGGraphicsElement& element, const Box2d& box) {
        bounds.emplace(std::string(element.id()), box);
      });
  EXPECT_THAT(bounds, testing::Contains(testing::Pair(
                          "foreign", Eq(Box2d(Vector2d(110, 110), Vector2d(130, 130))))));
  EXPECT_THAT(bounds, testing::Contains(testing::Pair(
                          "collapsed", Eq(Box2d(Vector2d(100, 100), Vector2d(100, 100))))));
  EXPECT_THAT(bounds, testing::Contains(testing::Key("group")));
  if (const auto text = bounds.find("text"); text != bounds.end()) {
    EXPECT_THAT(text->second.topLeft.x, testing::AllOf(testing::Gt(105.0), testing::Lt(125.0)));
    EXPECT_THAT(text->second.bottomRight.y, testing::AllOf(testing::Gt(155.0), testing::Lt(170.0)));
  } else {
    DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
    ADD_FAILURE() << "The snapshot has no text";
  }
}

/// @test A captured hit snapshot retains immutable clip-path and ancestor overflow clips.
TEST_F(DonnerControllerTest, CapturedHitSnapshotRespectsClipPathAndAncestorOverflow) {
  SVGDocument document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <defs>
        <clipPath id="cp"><rect id="cpRect" x="0" y="0" width="40" height="40"/></clipPath>
      </defs>
      <rect id="bg" x="0" y="0" width="100" height="100" fill="gray"/>
      <g clip-path="url(#cp)">
        <rect id="target" x="0" y="0" width="80" height="80" fill="red"/>
      </g>
      <svg x="60" y="10" width="25" height="25" overflow="hidden">
        <rect id="nested" x="0" y="0" width="50" height="50" fill="blue"/>
      </svg>
    </svg>
  )svg");
  DonnerController controller(document);
  const SVGElement bg = *document.querySelector("#bg");
  const SVGElement target = *document.querySelector("#target");
  const SVGElement nested = *document.querySelector("#nested");

  const auto snapshot = controller.captureHitTest();
  ASSERT_TRUE(snapshot->complete());
  EXPECT_THAT(snapshot->findIntersecting(Vector2d(20, 20)), Optional(target));
  EXPECT_THAT(snapshot->findIntersecting(Vector2d(50, 20)), Optional(bg));
  EXPECT_THAT(snapshot->findIntersecting(Vector2d(70, 20)), Optional(nested));
  EXPECT_THAT(snapshot->findIntersecting(Vector2d(90, 20)), Optional(bg));

  // Mutating the clip path after capture does not change the immutable snapshot.
  document.querySelector("#cpRect")->setAttribute("width", "10");
  EXPECT_THAT(snapshot->findIntersecting(Vector2d(20, 20)), Optional(target));
  EXPECT_THAT(controller.findIntersecting(Vector2d(20, 20)), Optional(bg));
}

/// @test The `clip-path` of a `<use>` in a `<clipPath>` also limits where the clipped element is
/// hit.
TEST_F(DonnerControllerTest, HitTestRespectsTheClipOfAUseInAClipPath) {
  SVGDocument document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <defs>
        <clipPath id="left"><rect width="40" height="100"/></clipPath>
        <rect id="shape" width="80" height="80"/>
        <clipPath id="cp"><use href="#shape" clip-path="url(#left)"/></clipPath>
      </defs>
      <rect id="bg" width="100" height="100" fill="gray"/>
      <rect id="target" width="100" height="100" fill="red" clip-path="url(#cp)"/>
    </svg>
  )svg");
  DonnerController controller(document);
  const SVGElement bg = *document.querySelector("#bg");
  const SVGElement target = *document.querySelector("#target");

  EXPECT_THAT(controller.findIntersecting(Vector2d(20, 20)), Optional(target));
  EXPECT_THAT(controller.findIntersecting(Vector2d(60, 20)), Optional(bg))
      << "Inside the shape, outside the clip of the <use>";
  EXPECT_THAT(controller.findIntersecting(Vector2d(20, 90)), Optional(bg)) << "Outside the shape";
}

// --- Links inside text content ---

/// Returns the point halfway along the advance of one character and a quarter em of 20px text above
/// its baseline, following the character's rotation, in the local coordinates of its `<text>`.
Vector2d CharacterPoint(SVGDocument& document, std::string_view selector, std::size_t charnum) {
  const std::optional<SVGElement> element = document.querySelector(selector);
  EXPECT_THAT(element, testing::Ne(std::nullopt)) << selector;
  if (!element) {
    return Vector2d();
  }
  const auto text = element->cast<SVGTextContentElement>();
  const auto start = text.getStartPositionOfChar(charnum);
  const auto end = text.getEndPositionOfChar(charnum);
  const auto rotation = text.getRotationOfChar(charnum);
  EXPECT_TRUE(start.has_value() && end.has_value() && rotation.has_value())
      << selector << " has no character " << charnum;
  if (!start || !end || !rotation) {
    return Vector2d();
  }
  const Vector2d offset((*end - *start).length() * 0.5, -5.0);
  return *start + Transform2d::Rotate(*rotation * MathConstants<double>::kDegToRad)
                      .transformPosition(offset);
}

/// Returns the id of the link at \p point, or `std::nullopt` if there is none.
std::optional<std::string> LinkIdAt(DonnerController& controller, const Vector2d& point) {
  const auto link = controller.hitTestLink(point);
  return link ? std::make_optional(link->linkElement.id().str()) : std::nullopt;
}

/// @test An `<a>` inside `<text>` is found over its own characters, including its space, and not
/// over the text around it. The hit element stays the `<text>`, as for `findIntersecting`.
TEST_F(DonnerControllerTest, InlineLinkInTextIsHitOverItsOwnCharacters) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 400 100">
      <text id="t" x="20" y="40" font-size="20"
        >see <a id="link" href="#spec" target="_blank">SVG 2</a> for details</text>
    </svg>)svg");
  DonnerController controller(document);
  const SVGElement text = *document.querySelector("#t");

  for (const std::size_t charnum : {0u, 1u, 2u, 3u, 4u}) {
    SCOPED_TRACE(charnum);
    const auto link = controller.hitTestLink(CharacterPoint(document, "#link", charnum));
    ASSERT_THAT(link, testing::Ne(std::nullopt));
    EXPECT_EQ(link->linkElement, *document.querySelector("#link"));
    EXPECT_THAT(link->href, Eq(RcString("#spec")));
    EXPECT_THAT(link->target, Optional(RcString("_blank")));
    EXPECT_EQ(link->hitElement, text);
  }
  for (const std::size_t charnum : {0u, 2u, 10u, 14u}) {
    SCOPED_TRACE(charnum);
    const Vector2d point = CharacterPoint(document, "#t", charnum);
    EXPECT_THAT(LinkIdAt(controller, point), Eq(std::nullopt));
    EXPECT_THAT(controller.findIntersecting(point), Optional(text));
  }
}

/// @test Moving across a link's text never leaves the link between two glyphs.
TEST_F(DonnerControllerTest, InlineLinkHasNoGapsBetweenItsGlyphs) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 400 100">
      <text x="20" y="40" font-size="20">H<a id="link" href="#x">i i i</a>H</text>
    </svg>)svg");
  DonnerController controller(document);
  const auto link = document.querySelector("#link")->cast<SVGTextContentElement>();
  const auto start = link.getStartPositionOfChar(0);
  const auto end = link.getEndPositionOfChar(4);
  ASSERT_TRUE(start.has_value() && end.has_value());
  ASSERT_THAT(end->x, testing::Gt(start->x + 10.0));

  for (double x = start->x + 0.25; x < end->x; x += 0.5) {
    EXPECT_THAT(LinkIdAt(controller, Vector2d(x, 35)), Optional(Eq("link"))) << "x = " << x;
  }
}

/// @test A link around a whole `<text>` is found over all of it, and an inline link inside it wins
/// over its own characters only.
TEST_F(DonnerControllerTest, InlineLinkWinsOverLinkAroundTheText) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 400 100">
      <a id="outer" href="#outer-link"><text id="t" x="20" y="40" font-size="20"
        >ab <a id="inner" href="#inner-link">cd</a> <a id="plain">ef</a></text></a>
    </svg>)svg");
  DonnerController controller(document);
  EXPECT_THAT(LinkIdAt(controller, CharacterPoint(document, "#t", 0)), Optional(Eq("outer")));
  EXPECT_THAT(LinkIdAt(controller, CharacterPoint(document, "#inner", 1)), Optional(Eq("inner")));
  EXPECT_THAT(LinkIdAt(controller, CharacterPoint(document, "#plain", 0)), Optional(Eq("outer")));
}

/// @test The innermost link with an `href` wins among inline links and `<tspan>` elements nested in
/// either order.
TEST_F(DonnerControllerTest, NestedInlineLinksResolveToInnermostWithHref) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 400 100">
      <text x="20" y="40" font-size="20"><tspan id="before">ab</tspan><a id="outer" href="#1"
        ><tspan id="span">cd</tspan><a id="inner" href="#2"><tspan id="deep">ef</tspan></a
        ><a id="plain">gh</a></a><tspan id="after">ij<a id="in-span" href="#3">kl</a></tspan></text>
    </svg>)svg");
  DonnerController controller(document);
  EXPECT_THAT(LinkIdAt(controller, CharacterPoint(document, "#before", 0)), Eq(std::nullopt));
  EXPECT_THAT(LinkIdAt(controller, CharacterPoint(document, "#span", 0)), Optional(Eq("outer")));
  EXPECT_THAT(LinkIdAt(controller, CharacterPoint(document, "#deep", 0)), Optional(Eq("inner")));
  EXPECT_THAT(LinkIdAt(controller, CharacterPoint(document, "#plain", 0)), Optional(Eq("outer")));
  EXPECT_THAT(LinkIdAt(controller, CharacterPoint(document, "#after", 0)), Eq(std::nullopt));
  EXPECT_THAT(LinkIdAt(controller, CharacterPoint(document, "#in-span", 1)),
              Optional(Eq("in-span")));
}

/// @test The point is mapped through the transforms of the text and its ancestors.
TEST_F(DonnerControllerTest, InlineLinkInTransformedText) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 400 400">
      <g transform="translate(100 50)"><text id="t" transform="rotate(30)" x="20" y="40"
        font-size="20">abc<a id="link" href="#x">def</a>ghi</text></g>
    </svg>)svg");
  DonnerController controller(document);
  const Transform2d documentFromText =
      Transform2d::Rotate(30.0 * MathConstants<double>::kDegToRad) *
      Transform2d::Translate(100.0, 50.0);
  const auto linkAt = [&](std::string_view selector, std::size_t charnum) {
    return LinkIdAt(controller, documentFromText.transformPosition(
                                    CharacterPoint(document, selector, charnum)));
  };
  EXPECT_THAT(linkAt("#link", 0), Optional(Eq("link")));
  EXPECT_THAT(linkAt("#link", 2), Optional(Eq("link")));
  EXPECT_THAT(linkAt("#t", 2), Eq(std::nullopt));
  EXPECT_THAT(linkAt("#t", 6), Eq(std::nullopt));
}

/// @test A glyph turned by the `rotate` attribute is hit where it is painted.
TEST_F(DonnerControllerTest, InlineLinkWithRotatedGlyph) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 400 100">
      <text id="t" x="20" y="40" font-size="20">H<a id="link" href="#x" rotate="90">H</a></text>
    </svg>)svg");
  DonnerController controller(document);
  const Vector2d point = CharacterPoint(document, "#link", 0);
  // The turned glyph hangs below the baseline, further than an upright cell of this font reaches.
  ASSERT_THAT(point.y, testing::Gt(45.0));
  EXPECT_THAT(LinkIdAt(controller, point), Optional(Eq("link")));
  EXPECT_THAT(LinkIdAt(controller, CharacterPoint(document, "#t", 0)), Eq(std::nullopt));
}

/// @test Links are found in text on a path, with glyphs placed whole or stretched along it.
TEST_F(DonnerControllerTest, InlineLinkInTextPath) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  for (const std::string method : {"align", "stretch"}) {
    SCOPED_TRACE(method);
    SVGDocument document = ParseSVG(R"svg(
      <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 400 400">
        <path id="p" d="M50 20V300" fill="none"/>
        <text font-size="20"><textPath id="t" href="#p" method=")svg" +
                                    method +
                                    R"svg(">abc<a id="link" href="#x">def</a>ghi</textPath></text>
      </svg>)svg");
    DonnerController controller(document);
    EXPECT_THAT(LinkIdAt(controller, CharacterPoint(document, "#link", 0)), Optional(Eq("link")));
    EXPECT_THAT(LinkIdAt(controller, CharacterPoint(document, "#link", 2)), Optional(Eq("link")));
    EXPECT_THAT(LinkIdAt(controller, CharacterPoint(document, "#t", 1)), Eq(std::nullopt));
    EXPECT_THAT(LinkIdAt(controller, CharacterPoint(document, "#t", 7)), Eq(std::nullopt));
  }
}

/// @test A link far along a long, curved, stretched path is found where the path places it. The
/// checks that the text around the link and the empty space beside it are no link also pass without
/// support for links inside text. They show that the link is not found too widely.
TEST_F(DonnerControllerTest, InlineLinkFarAlongStretchedPath) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  std::string waves = "M0 200q100 -60 200 0";
  for (int i = 0; i < 19; ++i) {
    waves += "t200 0";
  }
  const std::string around(20, 'n');
  SVGDocument document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 4000 400">
      <path id="p" d=")svg" + waves +
                                  R"svg(" fill="none"/>
      <text font-size="20"><textPath id="t" href="#p" method="stretch" startOffset="3500">)svg" +
                                  around + R"svg(<a id="link" href="#x">nnnnnnnnnn</a>)svg" +
                                  around + R"svg(</textPath></text>
    </svg>)svg");
  DonnerController controller(document);

  for (const std::size_t charnum : {0u, 5u, 9u}) {
    const Vector2d point = CharacterPoint(document, "#link", charnum);
    ASSERT_THAT(point.x, testing::Gt(3000.0)) << "the link is not far along the path";
    EXPECT_THAT(LinkIdAt(controller, point), Optional(Eq("link"))) << charnum << ": " << point;
    const Vector2d beside = point + Vector2d(0.0, 60.0);
    EXPECT_THAT(LinkIdAt(controller, beside), Eq(std::nullopt)) << charnum << ": " << beside;
  }
  for (const std::size_t charnum : {0u, 19u, 30u, 49u}) {
    const Vector2d point = CharacterPoint(document, "#t", charnum);
    EXPECT_THAT(LinkIdAt(controller, point), Eq(std::nullopt)) << charnum << ": " << point;
  }
}

/// @test A character without a glyph still has a cell where a stretched path places it.
TEST_F(DonnerControllerTest, InlineLinkOverMissingGlyphOnStretchedPath) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 400 400">
      <path id="p" d="M50 20V300" fill="none"/>
      <text font-size="20"><textPath id="t" href="#p" method="stretch">MM<a id="link"
        href="#x">&#xE000;</a>MM</textPath></text>
    </svg>)svg");
  DonnerController controller(document);
  EXPECT_THAT(LinkIdAt(controller, CharacterPoint(document, "#link", 0)), Optional(Eq("link")));
  EXPECT_THAT(LinkIdAt(controller, CharacterPoint(document, "#t", 1)), Eq(std::nullopt));
}

/// @test Characters that do not fit on their path are not rendered and are not a link anywhere.
TEST_F(DonnerControllerTest, InlineLinkPastTheEndOfItsPathIsNotHit) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 400 100">
      <path id="p" d="M0 12H36" fill="none"/>
      <text id="t" font-size="20"><textPath href="#p">MM<a href="#x">MMMM</a></textPath></text>
    </svg>)svg");
  DonnerController controller(document);
  for (double x = 1.0; x < 36.0; x += 2.0) {
    for (double y = -4.0; y < 16.0; y += 2.0) {
      EXPECT_THAT(LinkIdAt(controller, Vector2d(x, y)), Eq(std::nullopt)) << x << ", " << y;
    }
  }
  EXPECT_THAT(controller.findIntersecting(Vector2d(8, 5)), Optional(*document.querySelector("#t")));
}

/// @test Links are found in vertical text, with glyphs set sideways or upright.
TEST_F(DonnerControllerTest, InlineLinkInVerticalText) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  for (const std::string style : {"writing-mode: vertical-rl; text-orientation: sideways",
                                  "writing-mode: vertical-rl; text-orientation: upright",
                                  "writing-mode: sideways-rl", "writing-mode: sideways-lr"}) {
    SCOPED_TRACE(style);
    SVGDocument document = ParseSVG(R"svg(
      <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 400 400">
        <text id="t" x="200" y="200" font-size="20" style=")svg" +
                                    style +
                                    R"svg(">HHH<a id="link" href="#x">HHH</a>HHH</text>
      </svg>)svg");
    DonnerController controller(document);
    // The line passes through every cell, so the middle of a character's advance is in its cell.
    const auto characterCenter = [&document](std::string_view selector, std::size_t charnum) {
      const auto text = document.querySelector(selector)->cast<SVGTextContentElement>();
      return (ValueOrTestFailure(text.getStartPositionOfChar(charnum)) +
              ValueOrTestFailure(text.getEndPositionOfChar(charnum))) *
             0.5;
    };
    EXPECT_THAT(LinkIdAt(controller, characterCenter("#link", 0)), Optional(Eq("link")));
    EXPECT_THAT(LinkIdAt(controller, characterCenter("#link", 2)), Optional(Eq("link")));
    EXPECT_THAT(LinkIdAt(controller, characterCenter("#t", 1)), Eq(std::nullopt));
    EXPECT_THAT(LinkIdAt(controller, characterCenter("#t", 7)), Eq(std::nullopt));
  }
}

/// @test Where characters of one `<text>` overlap, the one painted last decides.
TEST_F(DonnerControllerTest, OverlappingCharactersResolveToTheTopmost) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 400 100">
      <text x="20" y="40" font-size="20">H<a id="above" href="#x" x="20">H</a></text>
      <text x="120" y="40" font-size="20"><a id="below" href="#x">H</a><tspan x="120">H</tspan
        ></text>
      <text x="220" y="40" font-size="20"><a id="through" href="#x">H</a
        ><tspan x="220" pointer-events="none">H</tspan></text>
    </svg>)svg");
  DonnerController controller(document);
  EXPECT_THAT(LinkIdAt(controller, CharacterPoint(document, "#above", 0)), Optional(Eq("above")));
  EXPECT_THAT(LinkIdAt(controller, CharacterPoint(document, "#below", 0)), Eq(std::nullopt));
  EXPECT_THAT(LinkIdAt(controller, CharacterPoint(document, "#through", 0)),
              Optional(Eq("through")));
}

/// @test An element painted over an inline link occludes it.
TEST_F(DonnerControllerTest, ElementOverInlineLinkOccludesIt) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 400 100">
      <text x="20" y="40" font-size="20">H<a id="link" href="#x">HHHH</a></text>
      <rect width="40" height="100" transform="translate(-100)" id="cover"/>
    </svg>)svg");
  DonnerController controller(document);
  const Vector2d first = CharacterPoint(document, "#link", 0);
  const Vector2d last = CharacterPoint(document, "#link", 3);
  EXPECT_THAT(LinkIdAt(controller, first), Optional(Eq("link")));

  document.querySelector("#cover")->setAttribute(
      "transform", "translate(" + std::to_string(first.x + 5.0 - 40.0) + ")");
  EXPECT_THAT(LinkIdAt(controller, first), Eq(std::nullopt));
  EXPECT_THAT(LinkIdAt(controller, last), Optional(Eq("link")));
}

/// @test A character is part of a link, and is hit at all, only if its own element receives pointer
/// events there.
TEST_F(DonnerControllerTest, InlineLinkHonorsPointerEventsAndVisibility) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 800 100">
      <text id="t" x="20" y="40" font-size="20">H<a href="#x"
        ><tspan id="on">H</tspan><tspan id="none" pointer-events="none">H</tspan
        ><tspan id="hidden" visibility="hidden">H</tspan
        ><tspan id="hidden-all" visibility="hidden" pointer-events="all">H</tspan
        ><tspan id="unpainted" fill="none">H</tspan
        ><tspan id="unpainted-visible" fill="none" pointer-events="visible">H</tspan
        ></a>H</text>
    </svg>)svg");
  DonnerController controller(document);
  const auto isLinked = [&](std::string_view selector) {
    const Vector2d point = CharacterPoint(document, selector, 0);
    const bool linked = controller.hitTestLink(point).has_value();
    EXPECT_EQ(controller.findIntersecting(point).has_value(), linked) << selector;
    return linked;
  };
  EXPECT_THAT(isLinked("#on"), testing::IsTrue());
  EXPECT_THAT(isLinked("#none"), testing::IsFalse());
  EXPECT_THAT(isLinked("#hidden"), testing::IsFalse());
  EXPECT_THAT(isLinked("#hidden-all"), testing::IsTrue());
  EXPECT_THAT(isLinked("#unpainted"), testing::IsFalse());
  EXPECT_THAT(isLinked("#unpainted-visible"), testing::IsTrue());
}

/// @test An inline link with `display="none"` takes no space and is not found in its text.
TEST_F(DonnerControllerTest, InlineLinkWithDisplayNoneIsNotHit) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 400 100">
      <text x="20" y="40" font-size="20">HH<a href="#x" display="none">HH</a>HH</text>
    </svg>)svg");
  DonnerController controller(document);
  for (double x = 20.0; x < 120.0; x += 2.0) {
    EXPECT_THAT(LinkIdAt(controller, Vector2d(x, 35)), Eq(std::nullopt)) << "x = " << x;
  }
}

/// @test A gap that `dx` opens inside a `<text>` belongs to no character, so neither the text nor a
/// link around it is found there.
TEST_F(DonnerControllerTest, GapInTextIsNotHit) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 400 200">
      <text x="20" y="40" font-size="20"><a href="#x">H<tspan dx="60">H</tspan></a></text>
      <a id="outer" href="#outer-link"><text x="20" y="140" font-size="20"
        ><a href="#x">H<tspan dx="60">H</tspan></a></text></a>
    </svg>)svg");
  DonnerController controller(document);
  EXPECT_THAT(controller.findIntersecting(Vector2d(65, 35)), Eq(std::nullopt));
  EXPECT_THAT(LinkIdAt(controller, Vector2d(65, 35)), Eq(std::nullopt));
  EXPECT_THAT(LinkIdAt(controller, Vector2d(65, 135)), Eq(std::nullopt));
  EXPECT_THAT(controller.findIntersecting(Vector2d(65, 35), HitTestMode::EditorSelection),
              testing::Ne(std::nullopt))
      << "The selection in an editor uses the whole box of the text";
}

// --- Text hit by its characters ---

/// @test Only the character cells of a text are hit, so that content behind the empty space between
/// its lines stays reachable. A space is a character, too.
TEST_F(DonnerControllerTest, TextIsHitInItsCharacterCells) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 400 200">
      <rect id="behind" width="400" height="200"/>
      <text id="t" x="20" y="40" font-size="20">H H<tspan id="second" x="20" dy="100">H</tspan></text>
      <use id="use" href="#t" x="200"/>
    </svg>)svg");
  DonnerController controller(document);
  for (const auto& [id, offset] : {std::pair("t", 0.0), std::pair("use", 200.0)}) {
    SCOPED_TRACE(id);
    const Vector2d shift(offset, 0.0);
    for (const std::size_t charnum : {0u, 1u, 2u, 3u}) {
      EXPECT_THAT(controller.findIntersecting(CharacterPoint(document, "#t", charnum) + shift),
                  Optional(ElementIdEq(id)))
          << "character " << charnum;
    }
    const Vector2d betweenLines = Vector2d(25, 85) + shift;
    EXPECT_THAT(controller.findIntersecting(betweenLines), Optional(ElementIdEq("behind")));
    EXPECT_THAT(controller.findAllIntersecting(betweenLines),
                testing::ElementsAre(ElementIdEq("behind")));
    EXPECT_THAT(controller.findIntersecting(betweenLines, HitTestMode::EditorSelection),
                Optional(ElementIdEq(id)));
  }
}

/// @test The space that `letter-spacing` and `word-spacing` add after a character belongs to it, in
/// every direction and on a path, so that spaced text has no holes.
TEST_F(DonnerControllerTest, SpacingBetweenCharactersIsPartOfTheText) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  const auto expectNoHoles = [&](std::string_view attributes, std::string_view content,
                                 const Vector2d& step) {
    SCOPED_TRACE(testing::Message() << attributes << " " << content);
    SVGDocument document =
        ParseSVG(R"svg(
      <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 400 400">
        <defs><path id="line" d="M 20 40 H 380"/></defs>
        <text id="t" font-size="20" letter-spacing="15" word-spacing="25" )svg" +
                 std::string(attributes) + ">" + std::string(content) + "</text></svg>");
    DonnerController controller(document);
    const auto text = document.querySelector("#t")->cast<SVGTextContentElement>();
    const auto start = text.getStartPositionOfChar(0);
    const auto end = text.getEndPositionOfChar(3);
    ASSERT_TRUE(start.has_value() && end.has_value());
    const double length = (*end - *start).dot(step);
    ASSERT_THAT(length, testing::Gt(60.0));
    // INVARIANT: The points are over the letters. On the baseline they could miss the cells.
    const Vector2d across = Vector2d(step.y, -step.x) * 5.0;
    for (double distance = 0.5; distance < length; distance += 1.0) {
      EXPECT_THAT(controller.findIntersecting(*start + step * distance + across),
                  Optional(ElementIdEq("t")))
          << "distance " << distance;
    }
  };
  const Vector2d right(1, 0);
  expectNoHoles(R"(x="20" y="40")", "HH H", right);
  expectNoHoles(R"(x="20" y="40" textLength="300" lengthAdjust="spacingAndGlyphs")", "HH H", right);
  expectNoHoles(R"(x="20" y="40" textLength="300")", "HH H", right);
  expectNoHoles(R"(x="20" y="40" textLength="300")", R"(<tspan textLength="150">HH</tspan> H)",
                right);
  expectNoHoles("", R"(<textPath href="#line">HH H</textPath>)", right);
  expectNoHoles(R"(textLength="300")", R"(<textPath href="#line">HH H</textPath>)", right);
  const Vector2d down(0, 1);
  expectNoHoles(R"(x="100" y="20" writing-mode="vertical-rl")", "HH H", down);
  expectNoHoles(R"(x="100" y="20" writing-mode="sideways-rl")", "HH H", down);
  const Vector2d up(0, -1);
  expectNoHoles(R"(x="100" y="380" writing-mode="sideways-lr")", "HH H", up);
  expectNoHoles(R"(x="100" y="380" writing-mode="sideways-lr" textLength="300")", "HH H", up);
}

/// @test Text that runs from right to left has no holes at its spacing either.
TEST_F(DonnerControllerTest, SpacingInRightToLeftTextIsPartOfTheText) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  const auto expectNoHoles = [&](std::string_view attributes, std::string_view content) {
    SCOPED_TRACE(testing::Message() << attributes << " " << content);
    SVGDocument document =
        ParseSVG(R"svg(
      <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 400 400">
        <text id="t" x="380" y="40" font-size="20" letter-spacing="15" word-spacing="25"
          direction="rtl" unicode-bidi="bidi-override" )svg" +
                 std::string(attributes) + ">" + std::string(content) + "</text></svg>");
    DonnerController controller(document);
    const auto text = document.querySelector("#t")->cast<SVGTextContentElement>();
    // INVARIANT: The extent of a character is its outline, which is smaller than its cell.
    const auto lastStart = text.getStartPositionOfChar(3);
    const auto lastEnd = text.getEndPositionOfChar(3);
    const auto firstStart = text.getStartPositionOfChar(0);
    const auto firstEnd = text.getEndPositionOfChar(0);
    ASSERT_TRUE(lastStart.has_value() && lastEnd.has_value());
    ASSERT_TRUE(firstStart.has_value() && firstEnd.has_value());
    const double left = std::min(lastStart->x, lastEnd->x);
    const double right = std::max(firstStart->x, firstEnd->x);
    ASSERT_THAT(right - left, testing::Gt(60.0));
    for (double x = left + 0.5; x < right; x += 1.0) {
      EXPECT_THAT(controller.findIntersecting(Vector2d(x, 35)), Optional(ElementIdEq("t")))
          << "x " << x;
    }
    EXPECT_THAT(controller.findIntersecting(Vector2d(left - 1.0, 35)), Eq(std::nullopt));
  };
  expectNoHoles("", "HH H");
  expectNoHoles(R"(textLength="300")", "HH H");
  expectNoHoles(R"(textLength="300" lengthAdjust="spacingAndGlyphs")", "HH H");
  expectNoHoles(R"(textLength="300")", R"(<tspan textLength="150">HH</tspan> H)");
}

/// @test The spacing after an upright character in vertical text is part of its cell.
TEST_F(DonnerControllerTest, SpacingAfterUprightCharactersIsPartOfTheText) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 400 400">
      <text id="t" x="100" y="20" font-size="20" letter-spacing="15" writing-mode="vertical-rl"
        text-orientation="upright">HH</text>
    </svg>)svg");
  DonnerController controller(document);
  for (double y = 20.5; y < 70.0; y += 1.0) {
    EXPECT_THAT(controller.findIntersecting(Vector2d(100, y)), Optional(ElementIdEq("t"))) << y;
  }
  EXPECT_THAT(controller.findIntersecting(Vector2d(100, 19)), Eq(std::nullopt));
}

/// @test `textLength` stretches the cells of upright characters on a path, and the first one still
/// begins at the start of the path.
TEST_F(DonnerControllerTest, StretchedUprightCharactersOnAPathStartWithThePath) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  for (const std::string_view method : {"align", "stretch"}) {
    SCOPED_TRACE(method);
    SVGDocument document = ParseSVG(R"svg(
      <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 400 200">
        <defs><path id="line" d="M 50 100 H 380"/></defs>
        <text id="t" font-size="20" writing-mode="vertical-rl"
          textLength="240" lengthAdjust="spacingAndGlyphs"><textPath href="#line" method=")svg" +
                                    std::string(method) + R"svg(">&#xA7;&#xA7;</textPath></text>
      </svg>)svg");
    DonnerController controller(document);
    for (const double x : {52.0, 100.0, 168.0, 172.0, 230.0, 288.0}) {
      EXPECT_THAT(controller.findIntersecting(Vector2d(x, 100)), Optional(ElementIdEq("t"))) << x;
    }
    for (const double x : {48.0, 292.0}) {
      EXPECT_THAT(controller.findIntersecting(Vector2d(x, 100)), Eq(std::nullopt)) << x;
    }
  }
}

/// @test In wrapped text, the spacing after a character with a combining mark is hit, too. A space
/// that is removed at the end of a line leaves nothing to hit.
TEST_F(DonnerControllerTest, SpacingInWrappedTextIsHitWithinItsLine) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 400 200">
      <text id="t" x="20" y="40" font-size="20" letter-spacing="15" word-spacing="45"
        style="inline-size: 100px">x&#x301;H HH</text>
    </svg>)svg");
  DonnerController controller(document);
  const auto text = document.querySelector("#t")->cast<SVGTextContentElement>();
  const auto start = text.getStartPositionOfChar(0);
  const auto lineEnd = text.getEndPositionOfChar(2);
  const auto secondLine = text.getStartPositionOfChar(4);
  ASSERT_TRUE(start.has_value() && lineEnd.has_value() && secondLine.has_value());
  ASSERT_THAT(secondLine->y, testing::Gt(start->y)) << "The text must wrap at its space";
  for (double x = start->x + 0.5; x < lineEnd->x; x += 1.0) {
    EXPECT_THAT(controller.findIntersecting(Vector2d(x, start->y - 5.0)),
                Optional(ElementIdEq("t")))
        << "x " << x;
  }
  // The letter spacing of the last letter ends 15 units after it.
  EXPECT_THAT(controller.findIntersecting(Vector2d(lineEnd->x + 14.0, start->y - 5.0)),
              Optional(ElementIdEq("t")));
  EXPECT_THAT(controller.findIntersecting(Vector2d(lineEnd->x + 20.0, start->y - 5.0)),
              Eq(std::nullopt));
}

/// @test The spacing after a character is part of its cell, which `rotate` turns with the
/// character.
TEST_F(DonnerControllerTest, SpacingTurnsWithItsCharacter) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 400 200">
      <text id="t" x="50" y="50" font-size="20" letter-spacing="30" rotate="90">HH</text>
    </svg>)svg");
  DonnerController controller(document);
  EXPECT_THAT(controller.findIntersecting(Vector2d(55, 85)), Optional(ElementIdEq("t")));
  EXPECT_THAT(controller.findIntersecting(Vector2d(75, 55)), Eq(std::nullopt));
}

/// @test `textLength` adds no spacing before a character that has its own position, so a character
/// is not hit over the next one or in the gap before it.
TEST_F(DonnerControllerTest, TextLengthSpacingEndsBeforeAnAbsolutePosition) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 800 300">
      <text x="20" y="40" font-size="20" textLength="600">H<tspan x="60">H</tspan></text>
      <text x="20 160" y="140" font-size="20" textLength="600">HH</text>
      <text x="20" y="240" font-size="20" textLength="600"><tspan textLength="100">H</tspan
        ><tspan x="60">H</tspan></text>
    </svg>)svg");
  DonnerController controller(document);
  for (const double y : {35.0, 135.0, 235.0}) {
    EXPECT_THAT(controller.findIntersecting(Vector2d(25, y)), testing::Ne(std::nullopt)) << y;
    EXPECT_THAT(controller.findIntersecting(Vector2d(50, y)), Eq(std::nullopt)) << y;
  }
}

/// @test `textLength` can take spacing away, too. Then a character is not hit over the next one.
TEST_F(DonnerControllerTest, CompressedTextIsNotHitOverTheNextCharacter) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 400 100">
      <text id="t" x="20" y="40" font-size="20" letter-spacing="15" textLength="45">H<tspan
        pointer-events="none">H</tspan></text>
    </svg>)svg");
  DonnerController controller(document);
  EXPECT_THAT(controller.findIntersecting(CharacterPoint(document, "#t", 0)),
              Optional(ElementIdEq("t")));
  const auto second =
      document.querySelector("#t")->cast<SVGTextContentElement>().getStartPositionOfChar(1);
  ASSERT_TRUE(second.has_value());
  EXPECT_THAT(controller.findIntersecting(*second + Vector2d(1.0, -5.0)), Eq(std::nullopt));
}

/// @test The same from right to left, where the spacing after a character reaches to the character
/// before it. The second text also stretches only one of its characters.
TEST_F(DonnerControllerTest, RightToLeftTextIsNotHitOverThePrecedingCharacter) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  for (const auto& [textAttributes, spanAttributes] :
       {std::pair(R"(textLength="32")", ""),
        std::pair("", R"(textLength="60" lengthAdjust="spacingAndGlyphs")")}) {
    SCOPED_TRACE(testing::Message() << textAttributes << " " << spanAttributes);
    SVGDocument document =
        ParseSVG(R"svg(
      <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 400 100">
        <text id="t" x="380" y="40" font-size="20" letter-spacing="15" direction="rtl"
          unicode-bidi="bidi-override" )svg" +
                 std::string(textAttributes) + R"svg(><tspan pointer-events="none">H</tspan
          ><tspan id="second" )svg" +
                 std::string(spanAttributes) + ">H</tspan></text></svg>");
    DonnerController controller(document);
    const auto text = document.querySelector("#t")->cast<SVGTextContentElement>();
    // INVARIANT: A character starts at its right edge here.
    const auto middle = [&text](std::size_t charnum) -> std::optional<Vector2d> {
      const auto start = text.getStartPositionOfChar(charnum);
      const auto end = text.getEndPositionOfChar(charnum);
      return start.has_value() && end.has_value()
                 ? std::optional((*start + *end) * 0.5 - Vector2d(0, 5))
                 : std::nullopt;
    };
    ASSERT_TRUE(middle(0).has_value() && middle(1).has_value());
    EXPECT_THAT(controller.findIntersecting(*middle(1)), testing::Ne(std::nullopt));
    EXPECT_THAT(controller.findIntersecting(*middle(0)), Eq(std::nullopt));
  }
}

/// @test The `pointer-events`, `visibility` and paint of a text decide whether its characters are
/// hit.
TEST_F(DonnerControllerTest, TextHonorsPointerEventsPaintAndVisibility) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  struct Case {
    std::string_view attributes;
    bool isHit;
  };
  for (const auto& [attributes, isHit] : {
           Case{R"()", true},
           Case{R"(pointer-events="none")", false},
           Case{R"(fill="none")", false},
           Case{R"(fill="none" stroke="red")", true},
           Case{R"(fill="none" pointer-events="painted")", false},
           Case{R"(fill="none" pointer-events="visibleFill")", true},
           Case{R"(fill="none" pointer-events="visibleStroke")", true},
           Case{R"(fill="none" pointer-events="stroke")", true},
           Case{R"(fill="none" pointer-events="all")", true},
           Case{R"(visibility="hidden")", false},
           Case{R"(visibility="hidden" pointer-events="visible")", false},
           Case{R"(visibility="hidden" pointer-events="painted")", true},
           Case{R"(visibility="hidden" pointer-events="fill")", true},
           Case{R"(visibility="hidden" fill="none" pointer-events="bounding-box")", true},
       }) {
    SCOPED_TRACE(attributes);
    SVGDocument document = ParseSVG(R"svg(
      <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 400 100">
        <text id="t" x="20" y="40" font-size="20" )svg" +
                                    std::string(attributes) + ">H</text></svg>");
    DonnerController controller(document);
    EXPECT_EQ(controller.findIntersecting(CharacterPoint(document, "#t", 0)).has_value(), isHit);
  }
}

/// @test A `<tspan>` can receive pointer events in a `<text>` that does not, over its own
/// characters only.
TEST_F(DonnerControllerTest, SpanIsHitInTextWithoutPointerEvents) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  for (const auto& [ofText, ofSpan] :
       {std::pair(R"(pointer-events="none")", R"(pointer-events="auto")"),
        std::pair(R"(visibility="hidden")", R"(visibility="visible")"),
        std::pair(R"(fill="none")", R"(fill="red")")}) {
    SCOPED_TRACE(ofText);
    SVGDocument document = ParseSVG(R"svg(
      <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 400 100">
        <text id="t" x="20" y="40" font-size="20" )svg" +
                                    std::string(ofText) + R"svg(>H<a href="#x"><tspan )svg" +
                                    ofSpan + R"svg(>H</tspan></a>H</text></svg>)svg");
    DonnerController controller(document);
    EXPECT_THAT(controller.findIntersecting(CharacterPoint(document, "#t", 0)), Eq(std::nullopt));
    EXPECT_THAT(controller.findIntersecting(CharacterPoint(document, "#t", 1)),
                Optional(ElementIdEq("t")));
    EXPECT_THAT(controller.hitTestLink(CharacterPoint(document, "#t", 1)),
                testing::Ne(std::nullopt));
    EXPECT_THAT(controller.findIntersecting(CharacterPoint(document, "#t", 2)), Eq(std::nullopt));
  }
}

/// @test With `pointer-events="bounding-box"`, a text is hit in its whole bounding box.
TEST_F(DonnerControllerTest, BoundingBoxOfTextIsHitBetweenItsCharacters) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 400 100">
      <text id="t" x="20" y="40" font-size="20" pointer-events="bounding-box"
        >H<tspan dx="60">H</tspan></text>
    </svg>)svg");
  DonnerController controller(document);
  const Box2d box = document.querySelector("#t")->cast<SVGTextElement>().objectBoundingBox();
  for (const double y : {box.topLeft.y + 0.5, 35.0, box.bottomRight.y - 0.5}) {
    EXPECT_THAT(controller.findIntersecting(Vector2d(65, y)), Optional(ElementIdEq("t"))) << y;
  }
  EXPECT_THAT(controller.findIntersecting(Vector2d(65, box.bottomRight.y + 1.0)), Eq(std::nullopt));
}

/// @test The spacing after the last character is not in the bounding box, so it is not hit.
TEST_F(DonnerControllerTest, BoundingBoxOfTextEndsBeforeItsLastSpacing) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  constexpr std::string_view kBoundingBox = "pointer-events='bounding-box'";
  for (const auto& [onText, onSpan] :
       {std::pair(kBoundingBox, std::string_view()), std::pair(std::string_view(), kBoundingBox)}) {
    SCOPED_TRACE(onSpan.empty() ? "text" : "tspan");
    SVGDocument document = ParseSVG(
        R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 400 200">
        <rect id="behind" width="400" height="200"/>
        <text id="t" x="20" y="40" font-size="20" )svg" +
        std::string(onText) + "><tspan letter-spacing='60' " + std::string(onSpan) +
        R"svg(>H<tspan>H</tspan></tspan></text>
        <use id="u" href="#t" y="100"/>
      </svg>)svg");
    DonnerController controller(document);
    for (const auto& [id, y] : {std::pair("t", 35.0), std::pair("u", 135.0)}) {
      // The characters begin at 20 and 95, and are 15 wide.
      EXPECT_THAT(controller.findIntersecting(Vector2d(65, y)), Optional(ElementIdEq(id)));
      EXPECT_THAT(controller.findIntersecting(Vector2d(103, y)), Optional(ElementIdEq(id)));
      EXPECT_THAT(controller.findIntersecting(Vector2d(140, y)), Optional(ElementIdEq("behind")));
    }
  }
}

/// @test The spacing after a nested span is in the bounding box of the span around it.
TEST_F(DonnerControllerTest, BoundingBoxOfSpanIncludesSpacingOfNestedSpan) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  for (const std::string_view onText : {"", "pointer-events='bounding-box'"}) {
    SCOPED_TRACE(onText);
    SVGDocument document = ParseSVG(
        R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 400 200">
        <text id="t" x="20" y="40" font-size="20" )svg" +
        std::string(onText) +
        R"svg(><a href="#x" letter-spacing="60" pointer-events="bounding-box"
          ><tspan>H</tspan>H</a></text>
        <use id="u" href="#t" y="100"/>
      </svg>)svg");
    DonnerController controller(document);
    for (const auto& [id, y] : {std::pair("t", 35.0), std::pair("u", 135.0)}) {
      EXPECT_THAT(controller.findIntersecting(Vector2d(65, y)), Optional(ElementIdEq(id)));
      EXPECT_THAT(controller.hitTestLink(Vector2d(65, y)), testing::Ne(std::nullopt));
      EXPECT_THAT(controller.hitTestLink(Vector2d(140, y)), Eq(std::nullopt));
    }
  }
}

/// @test A span with `pointer-events="bounding-box"` is hit in its whole bounding box, whatever the
/// elements around it and in it use.
TEST_F(DonnerControllerTest, BoundingBoxOfSpanIsHitBetweenItsCharacters) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  constexpr std::string_view kSpan = "<tspan pointer-events='bounding-box'>";
  // The characters begin at 20 and 95, and are 15 wide.
  for (const std::string& content :
       {std::string(kSpan) + "H<tspan dx='60'>H</tspan></tspan>",
        std::string(kSpan) +
            "<tspan pointer-events='none'>H<tspan dx='60'>H</tspan></tspan></tspan>",
        std::string(kSpan) + "<tspan pointer-events='none' letter-spacing='60'>" +
            std::string(kSpan) + "H</tspan>H</tspan></tspan>"}) {
    SCOPED_TRACE(content);
    SVGDocument document = ParseSVG(
        R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 400 200">
        <rect id="behind" width="400" height="200"/>
        <text id="t" x="20" y="40" font-size="20" pointer-events="none">)svg" +
        content + R"svg(</text>
        <use id="u" href="#t" y="100"/>
      </svg>)svg");
    DonnerController controller(document);
    for (const auto& [id, y] : {std::pair("t", 35.0), std::pair("u", 135.0)}) {
      EXPECT_THAT(controller.findIntersecting(Vector2d(65, y)), Optional(ElementIdEq(id)));
      EXPECT_THAT(controller.findIntersecting(Vector2d(103, y)), Optional(ElementIdEq(id)));
      EXPECT_THAT(controller.findIntersecting(Vector2d(140, y)), Optional(ElementIdEq("behind")));
    }
  }
}

/// @test Where the bounding box of one element overlaps a character of another one, the element
/// that is painted later is hit.
TEST_F(DonnerControllerTest, CharactersAndBoundingBoxesOfSpansAreHitInPaintOrder) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  constexpr std::string_view kWide =
      "<a href='#wide' pointer-events='bounding-box'><tspan x='20'>H</tspan>"
      "<tspan x='120'>H</tspan></a>";
  struct Case {
    std::string_view name;
    std::string content;
    std::string_view expected;  ///< Link that is hit at x = 75, or "none".
  };
  for (const auto& [name, content, expected] :
       {Case{"box after the character",
             "<a href='#one'><tspan x='70'>H</tspan></a>" + std::string(kWide), "#wide"},
        Case{"box before the character",
             std::string(kWide) + "<a href='#one'><tspan x='70'>H</tspan></a>", "#one"},
        Case{"box in the element of the character, after it",
             "<tspan x='70'>H" + std::string(kWide) + "</tspan>", "#wide"},
        Case{"box in the element of the character, before it",
             "<tspan x='0 0 70'>" + std::string(kWide) + "H</tspan>", "none"},
        Case{"box of an element that receives no events",
             "<a href='#one'><tspan x='70'>H</tspan></a><a href='#wide'><tspan x='20'>H</tspan>"
             "<tspan x='120'>H</tspan></a>",
             "#one"}}) {
    SCOPED_TRACE(name);
    SVGDocument document = ParseSVG(
        R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 400 200">
        <text id="t" y="40" font-size="20">)svg" +
        content + R"svg(</text>
        <use href="#t" y="100"/>
      </svg>)svg");
    DonnerController controller(document);
    for (const double y : {35.0, 135.0}) {
      const auto link = controller.hitTestLink(Vector2d(75, y));
      EXPECT_THAT(link ? link->href : RcString("none"), Eq(expected)) << y;
    }
  }
}

/// @test The clip of a span with `pointer-events="bounding-box"` also cuts its bounding box. A
/// span with a clip is hit as an element of its own.
TEST_F(DonnerControllerTest, BoundingBoxOfSpanIsNotHitOutsideItsClip) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 400 100">
      <clipPath id="left"><rect width="60" height="100"/></clipPath>
      <text x="20" y="40" font-size="20"><tspan id="s" clip-path="url(#left)"
          pointer-events="bounding-box">H<tspan dx="60">H</tspan></tspan></text>
    </svg>)svg");
  DonnerController controller(document);
  EXPECT_THAT(controller.findIntersecting(Vector2d(50, 35)), Optional(ElementIdEq("s")));
  EXPECT_THAT(controller.findIntersecting(Vector2d(70, 35)), Eq(std::nullopt));
}

/// @test A turned character is hit where it is drawn, also outside the bounding box, which does not
/// turn with it.
TEST_F(DonnerControllerTest, TurnedCharacterOfSpanWithBoundingBoxIsHit) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 400 100">
      <text id="t" x="60" y="40" font-size="20"
        ><tspan rotate="180" pointer-events="bounding-box">H</tspan></text>
    </svg>)svg");
  DonnerController controller(document);
  EXPECT_THAT(controller.findIntersecting(Vector2d(52, 45)), Optional(ElementIdEq("t")));
}

/// @test One hit test looks at a limited number of characters, in all texts together. The texts
/// that are left when it reaches the limit are not hit.
TEST_F(DonnerControllerTest, HitTestLimitsTheCharactersOfAllTexts) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  constexpr int kTexts = 70;
  constexpr int kCharactersPerText = 1000;
  std::string source = R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 400 100">)svg";
  for (int i = 0; i < kTexts; ++i) {
    source += "<text id='t" + std::to_string(i) + "' x='20' y='40' font-size='20'>" +
              std::string(kCharactersPerText, 'H') + "</text>";
  }
  source += "</svg>";
  SVGDocument document = ParseSVG(source);
  DonnerController controller(document);

  const std::vector<SVGGraphicsElement> hits = controller.findAllIntersecting(Vector2d(25, 35));
  ASSERT_THAT(hits, testing::SizeIs(testing::AllOf(testing::Ge(60u), testing::Lt(66u))));
  EXPECT_THAT(hits.front(), ElementIdEq("t69"));
}

/// The source of a document with a `<clipPath id="clip">` for x < 60 that repeats its outline, so
/// that its path has four commands for each of \p outlines.
std::string SourceWithClip(int outlines, std::string_view content) {
  std::string path = "M0 0";
  for (int i = 0; i < outlines; ++i) {
    path += "H60V100H0V0";
  }
  return R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 400 100">
      <clipPath id="clip"><path d=")svg" +
         path + R"svg("/></clipPath>)svg" + std::string(content) + "</svg>";
}

/// @test One hit test does a limited amount of work for the clips of all spans together. When it
/// reaches the limit, it cannot know the topmost element, so the text is not hit.
TEST_F(DonnerControllerTest, HitTestLimitsTheClipsOfSpans) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  const auto link = [](std::string_view href) {
    return "<a href='" + std::string(href) +
           "' pointer-events='bounding-box'><tspan x='20'>H</tspan><tspan x='120'>H</tspan></a>";
  };
  for (const auto& [clippedSpans, expected] : {std::pair(5, "#low"), std::pair(50, "none")}) {
    std::string text = "<text y='40' font-size='20'>" + link("#low");
    for (int i = 0; i < clippedSpans; ++i) {
      text += "<tspan clip-path='url(#clip)'>" + link("#clipped") + "</tspan>";
    }
    SVGDocument document = ParseSVG(SourceWithClip(5000, text + "</text>"));
    DonnerController controller(document);
    const auto hit = controller.hitTestLink(Vector2d(75, 35));
    EXPECT_THAT(hit ? hit->href : RcString("none"), Eq(expected)) << clippedSpans;
  }
}

/// @test The limit for clips counts all elements at the point. A clip that several elements share
/// is tested once, and elements elsewhere do not count.
TEST_F(DonnerControllerTest, HitTestLimitsTheClipsOfElementsAtThePoint) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  struct Case {
    std::string_view name;
    int outlines;  ///< Outlines in the clip.
    double x;      ///< Position of the point.
    std::string_view start;
    std::string_view element;
    std::string_view end;
    testing::Matcher<std::size_t> hits;
    std::size_t elements = 50;
  };
  const auto isLimited = testing::AllOf(testing::Ge(10u), testing::Lt(50u));
  const std::string_view span =
      "<tspan clip-path='url(#clip)' pointer-events='bounding-box'><tspan x='20'>H</tspan>"
      "<tspan x='120'>H</tspan></tspan>";
  for (const auto& [name, outlines, x, start, element, end, hits, elements] :
       {Case{"texts", 5000, 25, "", "<text x='20' y='40' clip-path='url(#clip)'>H</text>", "",
             isLimited},
        Case{"spans", 5000, 50, "<text y='40'>", span, "</text>", isLimited},
        Case{"shapes", 5000, 25, "", "<rect width='90' height='90' clip-path='url(#clip)'/>", "",
             isLimited},
        Case{"edge of a clip with many segments", 40, 60, "",
             "<rect width='90' height='90' clip-path='url(#clip)'/>", "", isLimited},
        Case{"edge of a clip with curves", 1, 60,
             "<clipPath id='curves'><path d='M0 35C0 -10 60 -10 60 35S0 80 0 35'/></clipPath>",
             "<rect width='90' height='90' clip-path='url(#curves)'/>", "",
             testing::AllOf(testing::Ge(100u), testing::Lt(600u)), 600},
        Case{"edge of a simple clip", 1, 60, "",
             "<rect width='90' height='90' clip-path='url(#clip)'/>", "", Eq(50u)},
        Case{"clip of the group", 5000, 25, "<g clip-path='url(#clip)'>",
             "<text x='20' y='40'>H</text>", "</g>", Eq(50u)},
        Case{"texts elsewhere", 5000, 25, "<text x='20' y='40'>H</text>",
             "<text x='200' y='40' clip-path='url(#clip)'>H</text>", "", Eq(1u)}}) {
    std::string content = "<g font-size='20'>" + std::string(start);
    for (std::size_t i = 0; i < elements; ++i) {
      content += element;
    }
    SVGDocument document = ParseSVG(SourceWithClip(outlines, content + std::string(end) + "</g>"));
    DonnerController controller(document);
    EXPECT_THAT(controller.findAllIntersecting(Vector2d(x, 35)).size(), hits) << name;
  }
}

/// @test Only the lines at the point count, so a text with more characters than a hit test looks at
/// is hit on each line.
TEST_F(DonnerControllerTest, EveryLineOfALongTextIsHit) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  constexpr int kLines = 1000;
  constexpr int kCharactersPerLine = 80;
  std::string source = R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 400 100">
      <text id="t" font-size="10">)svg";
  for (int i = 0; i < kLines; ++i) {
    source += "<tspan x='20' y='" + std::to_string(20 * (i + 1)) + "'>" +
              std::string(kCharactersPerLine, 'H') + "</tspan>";
  }
  source += "</text></svg>";
  SVGDocument document = ParseSVG(source);
  DonnerController controller(document);
  for (const int line : {0, kLines / 2, kLines - 1}) {
    EXPECT_THAT(controller.findIntersecting(Vector2d(24, 20 * (line + 1) - 3)),
                Optional(ElementIdEq("t")))
        << "line " << line;
  }
}

/// @test With `pointer-events="bounding-box"`, vertical text and a span in it are hit in their
/// whole bounding boxes too.
TEST_F(DonnerControllerTest, BoundingBoxOfVerticalTextIsHitBetweenItsCharacters) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  struct Case {
    std::string_view writingMode;
    std::string_view start;
    std::string_view gap;
  };
  const std::string_view boundingBox = "pointer-events='bounding-box'";
  for (const auto& [textAttribute, spanAttribute] :
       {std::pair(boundingBox, std::string_view()), std::pair(std::string_view(), boundingBox)}) {
    for (const auto& [writingMode, start, gap] :
         {Case{"vertical-rl", "20", "60"}, Case{"vertical-lr", "20", "60"},
          Case{"sideways-rl", "20", "60"}, Case{"sideways-lr", "120", "-60"}}) {
      SCOPED_TRACE(std::string(writingMode) + (spanAttribute.empty() ? ", text" : ", span"));
      SVGDocument document = ParseSVG(
          R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 400 200">
        <defs><text id="t" x="100" y=")svg" +
          std::string(start) + R"svg(" font-size="20" )svg" + std::string(textAttribute) +
          R"svg( writing-mode=")svg" + std::string(writingMode) + R"svg("><tspan )svg" +
          std::string(spanAttribute) + R"svg(>H<tspan dy=")svg" + std::string(gap) +
          R"svg(">H</tspan></tspan></text></defs>
        <use id="first" href="#t"/><use id="second" href="#t" x="200"/>
      </svg>)svg");
      DonnerController controller(document);
      EXPECT_THAT(controller.findIntersecting(Vector2d(100, 70)), Optional(ElementIdEq("first")));
      EXPECT_THAT(controller.findIntersecting(Vector2d(300, 70)), Optional(ElementIdEq("second")));
      EXPECT_THAT(controller.findIntersecting(Vector2d(140, 70)), Eq(std::nullopt));
    }
  }
}

/// @test The cursor over a character is the one of the element that owns it.
TEST_F(DonnerControllerTest, CursorOverTextFollowsItsSpans) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 400 100">
      <text id="t" x="20" y="40" font-size="20" cursor="text">H<tspan cursor="pointer">H</tspan></text>
    </svg>)svg");
  DonnerController controller(document);
  const auto cursorOver = [&](std::size_t charnum) {
    return controller.cursorAt(CharacterPoint(document, "#t", charnum));
  };
  EXPECT_THAT(cursorOver(0), Optional(testing::Field(&Cursor::fallback, Eq(CursorType::Text))));
  EXPECT_THAT(cursorOver(1), Optional(testing::Field(&Cursor::fallback, Eq(CursorType::Pointer))));
  EXPECT_THAT(controller.resolveCursorAt(CharacterPoint(document, "#t", 1)),
              Optional(testing::Field(&ResolvedCursor::fallback, Eq(CursorType::Pointer))));
}

/// @test An inline link in text instantiated by `<use>` wins over a link around the `<use>`, and
/// the hit element is the `<use>`.
TEST_F(DonnerControllerTest, InlineLinkInsideUseWinsOverLinkWrappingUse) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 400 200">
      <text id="t" x="20" y="40" font-size="20">ab<a id="inner" href="#x">cd</a></text>
      <a id="outer" href="#y"><use id="u" href="#t" y="100"/></a>
    </svg>)svg");
  DonnerController controller(document);
  const Vector2d instanceOffset(0.0, 100.0);
  const auto inside =
      controller.hitTestLink(CharacterPoint(document, "#inner", 0) + instanceOffset);
  ASSERT_THAT(inside, testing::Ne(std::nullopt));
  EXPECT_EQ(inside->linkElement, *document.querySelector("#inner"));
  EXPECT_EQ(inside->hitElement, *document.querySelector("#u"));

  const auto outside = controller.hitTestLink(CharacterPoint(document, "#t", 0) + instanceOffset);
  ASSERT_THAT(outside, testing::Ne(std::nullopt));
  EXPECT_EQ(outside->linkElement, *document.querySelector("#outer"));
}

/// @test An instance whose text inherits another font size from its `<use>` is tested with its own
/// layout.
TEST_F(DonnerControllerTest, InlineLinkInsideUseFollowsTheInstanceFontSize) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 400 400">
      <defs font-size="5"><text id="t" x="20" y="40">HH<a id="link" href="#x">HH</a>H</text></defs>
      <text id="large" x="20" y="40" font-size="20">HH<a id="large-link">HH</a>H</text>
      <use href="#t" font-size="20" y="100"/>
    </svg>)svg");
  DonnerController controller(document);
  const Vector2d text = CharacterPoint(document, "#large", 0);
  const Vector2d link = CharacterPoint(document, "#large-link", 1);
  EXPECT_THAT(LinkIdAt(controller, text + Vector2d(0.0, 100.0)), Eq(std::nullopt));
  EXPECT_THAT(LinkIdAt(controller, link + Vector2d(0.0, 100.0)), Optional(Eq("link")));
}

/// @test A `::first-line` rule splits the text before the link where its first line ends. The link
/// is still found over its own characters only, in the text and in an instance of it.
TEST_F(DonnerControllerTest, InlineLinkAfterWrappedFirstLineIsHitOverItsOwnCharacters) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 400 400">
      <style>text::first-line { fill: red; }</style>
      <text id="t" x="20" y="40" font-size="20" style="inline-size: 50px"
        >HH HH <a id="link" href="#x">HH</a></text>
      <use href="#t" y="200"/>
    </svg>)svg");
  DonnerController controller(document);
  const Vector2d firstLine = CharacterPoint(document, "#t", 0);
  const Vector2d secondLine = CharacterPoint(document, "#t", 3);
  const Vector2d link = CharacterPoint(document, "#link", 0);
  ASSERT_GT(secondLine.y, firstLine.y);
  for (const double offset : {0.0, 200.0}) {
    SCOPED_TRACE(testing::Message() << "offset " << offset);
    EXPECT_THAT(LinkIdAt(controller, firstLine + Vector2d(0.0, offset)), Eq(std::nullopt));
    EXPECT_THAT(LinkIdAt(controller, secondLine + Vector2d(0.0, offset)), Eq(std::nullopt));
    EXPECT_THAT(LinkIdAt(controller, link + Vector2d(0.0, offset)), Optional(Eq("link")));
  }
}

/// @test Each query has its own allowance for the pseudo-element styles of an instance. Together,
/// many queries need more than the document has for its own styles.
TEST_F(DonnerControllerTest, ManyHitTestsOfAnInstanceKeepItsPseudoElementStyles) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 400 200">
      <style>text::first-line { fill: red; }</style>
      <text id="t" x="20" y="40" font-size="20" fill="none" pointer-events="all"
        >ab<a id="link" href="#x" pointer-events="painted">cd</a></text>
      <use href="#t" y="100"/>
    </svg>)svg");
  DonnerController controller(document);
  const Vector2d point = CharacterPoint(document, "#link", 0) + Vector2d(0.0, 100.0);
  ASSERT_THAT(LinkIdAt(controller, point), Optional(Eq("link")));

  components::StyleResourceBudget::Limits limits;
  limits.declarationByteWork = 256 * 1024;
  Registry& registry = document.registry();
  registry.ctx().erase<components::StyleResourceBudget>();
  registry.ctx().emplace<components::StyleResourceBudget>(limits);
  for (int i = 0; i < 300; ++i) {
    ASSERT_THAT(LinkIdAt(controller, point), Optional(Eq("link"))) << "query " << i;
  }
}

/// @test A `::first-line` or `::first-letter` rule can add or remove the paint of a link's
/// characters. With `pointer-events="painted"` the link is found where the text is painted.
TEST_F(DonnerControllerTest, InlineLinkIsHitByThePaintOfPseudoElementRules) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  struct Case {
    std::string_view rule;
    std::string_view linkAttributes;
    std::vector<std::size_t> hitCharacters;
  };
  // The first line has the first two characters of the link and the second line has the others.
  for (const Case& testCase : std::vector<Case>{
           {"text::first-line { fill: red; }", "", {0, 1}},
           {"text::first-line { stroke: red; }", "", {0, 1}},
           {"text::first-letter { fill: red; }", "", {0}},
           {"text::first-line { font-weight: bold; }", "", {}},
           {"a::first-line { fill: red; }", "", {}},
           {"text::first-line { fill: red; }", "fill='blue'", {0, 1, 3, 4}},
       }) {
    SCOPED_TRACE(testing::Message() << testCase.rule << " " << testCase.linkAttributes);
    SVGDocument document = ParseSVG(
        "<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 400 400'><style>" +
        std::string(testCase.rule) +
        "</style><text id='t' x='20' y='40' font-size='20' fill='none' pointer-events='all' "
        "style='inline-size: 50px'><a id='link' href='#x' pointer-events='painted' " +
        std::string(testCase.linkAttributes) + ">HH HH</a></text><use href='#t' y='200'/></svg>");
    DonnerController controller(document);
    ASSERT_GT(CharacterPoint(document, "#link", 3).y, CharacterPoint(document, "#link", 1).y);
    for (const double offset : {0.0, 200.0}) {
      std::vector<std::size_t> hitCharacters;
      for (const std::size_t charnum : {0u, 1u, 3u, 4u}) {
        const Vector2d point = CharacterPoint(document, "#link", charnum) + Vector2d(0.0, offset);
        if (LinkIdAt(controller, point) == "link") {
          hitCharacters.push_back(charnum);
        }
      }
      EXPECT_THAT(hitCharacters, testing::ElementsAreArray(testCase.hitCharacters))
          << "offset " << offset;
    }
  }
}

/// @test A `clip-path` on the `<text>` or on an ancestor, and the overflow clip of a nested
/// `<svg>`, hide an inline link outside of them.
TEST_F(DonnerControllerTest, InlineLinkIsNotHitWhereItsTextIsClipped) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 400 300">
      <clipPath id="left"><rect width="80" height="300"/></clipPath>
      <text x="0 40 120" y="40" font-size="20" clip-path="url(#left)"
        >H<a id="on-text" href="#x">HH</a></text>
      <g clip-path="url(#left)"><text x="0 40 120" y="140" font-size="20"
        >H<a id="on-group" href="#x">HH</a></text></g>
      <svg y="200" width="80" height="100" overflow="hidden"><text x="0 40 120" y="40"
        font-size="20">H<a id="in-viewport" href="#x">HH</a></text></svg>
    </svg>)svg");
  DonnerController controller(document);
  for (const auto& [id, offset] :
       {std::pair("on-text", 0.0), std::pair("on-group", 0.0), std::pair("in-viewport", 200.0)}) {
    SCOPED_TRACE(id);
    const std::string selector = std::string("#") + id;
    const Vector2d inside = CharacterPoint(document, selector, 0) + Vector2d(0.0, offset);
    const Vector2d clipped = CharacterPoint(document, selector, 1) + Vector2d(0.0, offset);
    EXPECT_THAT(LinkIdAt(controller, inside), Optional(Eq(id)));
    EXPECT_THAT(LinkIdAt(controller, clipped), Eq(std::nullopt));
  }
}

/// @test A `clip-path` on a `<use>` hides the inline link of its text outside the clip, and does
/// not clip another `<use>` of the same text.
TEST_F(DonnerControllerTest, InlineLinkIsNotHitWhereItsUseIsClipped) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 400 300">
      <clipPath id="left"><rect width="80" height="300"/></clipPath>
      <text id="t" x="0 40 120" y="40" font-size="20">H<a id="link" href="#x">HH</a></text>
      <use href="#t" y="100" clip-path="url(#left)"/>
      <use href="#t" y="200"/>
    </svg>)svg");
  DonnerController controller(document);
  const Vector2d inside = CharacterPoint(document, "#link", 0);
  const Vector2d clipped = CharacterPoint(document, "#link", 1);
  EXPECT_THAT(LinkIdAt(controller, inside + Vector2d(0.0, 100.0)), Optional(Eq("link")));
  EXPECT_THAT(LinkIdAt(controller, clipped + Vector2d(0.0, 100.0)), Eq(std::nullopt));
  EXPECT_THAT(LinkIdAt(controller, clipped + Vector2d(0.0, 200.0)), Optional(Eq("link")));
}

/// @test A `clip-path` on an inline link, or on a `<tspan>` around or inside it, hides the link
/// outside of the clip. The clipped characters do not hit the `<text>` either.
TEST_F(DonnerControllerTest, InlineLinkIsNotHitWhereItsSpanIsClipped) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 400 300">
      <clipPath id="left"><rect width="80" height="300"/></clipPath>
      <text x="0 40 120" y="40" font-size="20">H<a id="on-link" href="#x"
        clip-path="url(#left)">HH</a></text>
      <text x="0 40 120" y="140" font-size="20">H<tspan clip-path="url(#left)"
        ><a id="in-span" href="#x">HH</a></tspan></text>
      <text x="0 40 120" y="240" font-size="20">H<a id="around-span" href="#x"
        ><tspan clip-path="url(#left)">HH</tspan></a></text>
    </svg>)svg");
  DonnerController controller(document);
  for (const std::string_view id : {"on-link", "in-span", "around-span"}) {
    SCOPED_TRACE(id);
    const std::string selector = "#" + std::string(id);
    const Vector2d clipped = CharacterPoint(document, selector, 1);
    EXPECT_THAT(LinkIdAt(controller, CharacterPoint(document, selector, 0)), Optional(Eq(id)));
    EXPECT_THAT(LinkIdAt(controller, clipped), Eq(std::nullopt));
    EXPECT_THAT(controller.findIntersecting(clipped), Eq(std::nullopt));
  }
}

/// @test A `clip-path` with `clipPathUnits="objectBoundingBox"` on an inline link is placed on the
/// box of the text, not dropped with the rest of the link.
TEST_F(DonnerControllerTest, InlineLinkIsHitInsideBoundingBoxUnitsClip) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 400 100">
      <clipPath id="left-half" clipPathUnits="objectBoundingBox"><rect width="0.5" height="1"/>
      </clipPath>
      <text x="40 120" y="40" font-size="20"><a id="link" href="#x"
        clip-path="url(#left-half)">HH</a></text>
    </svg>)svg");
  DonnerController controller(document);
  EXPECT_THAT(LinkIdAt(controller, CharacterPoint(document, "#link", 0)), Optional(Eq("link")));
  EXPECT_THAT(LinkIdAt(controller, CharacterPoint(document, "#link", 1)), Eq(std::nullopt));
}

/// @test Where the topmost character is clipped away, the link of the character below it is found.
TEST_F(DonnerControllerTest, ClippedSpanDoesNotCoverTheLinkBelowIt) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 400 100">
      <clipPath id="left"><rect width="80" height="100"/></clipPath>
      <text x="40 120" y="40" font-size="20"><a id="below" href="#x">HH</a><tspan x="40 120"
        clip-path="url(#left)">HH</tspan></text>
    </svg>)svg");
  DonnerController controller(document);
  EXPECT_THAT(LinkIdAt(controller, CharacterPoint(document, "#below", 0)), Eq(std::nullopt));
  EXPECT_THAT(LinkIdAt(controller, CharacterPoint(document, "#below", 1)), Optional(Eq("below")));
}

/// @test Where spans with different clips overlap, each character follows the clip of its own span.
TEST_F(DonnerControllerTest, OverlappingSpansFollowTheirOwnClips) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 400 100">
      <clipPath id="left"><rect width="80" height="100"/></clipPath>
      <clipPath id="right"><rect x="80" width="320" height="100"/></clipPath>
      <text y="40" font-size="20"><a id="below" href="#x" clip-path="url(#right)"><tspan x="40 120"
        >HH</tspan></a><a id="above" href="#x" clip-path="url(#left)"><tspan x="40 120">HH</tspan
        ><tspan x="40 120">HH</tspan></a></text>
    </svg>)svg");
  DonnerController controller(document);
  EXPECT_THAT(LinkIdAt(controller, CharacterPoint(document, "#above", 0)), Optional(Eq("above")));
  EXPECT_THAT(LinkIdAt(controller, CharacterPoint(document, "#above", 1)), Optional(Eq("below")));
}

// --- Geometry of a <use> occurrence ---

/// @test The geometry of an occurrence is placed in document coordinates, like its bounds. The root
/// `viewBox` and the root `transform` are not part of it.
TEST_F(DonnerControllerTest, OccurrenceGeometryIsInDocumentCoordinates) {
  SVGDocument document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" width="200" height="200" viewBox="0 0 100 100"
         transform="translate(7 9)">
      <defs><rect id="r" x="10" y="10" width="20" height="10"/></defs>
      <use id="u" href="#r" x="5" y="3" transform="scale(2)"/>
    </svg>)svg");
  const std::optional<SVGElement> rect = document.querySelector("#r");
  const std::optional<SVGElement> use = document.querySelector("#u");
  ASSERT_THAT(rect, testing::Ne(std::nullopt));
  ASSERT_THAT(use, testing::Ne(std::nullopt));
  const std::vector<SVGElement> elements = {*rect};
  DonnerController controller(document);

  const auto geometries =
      controller.occurrenceGeometries(use->cast<SVGGraphicsElement>(), elements);
  ASSERT_THAT(geometries, ElementsAre(testing::SizeIs(1u)));
  const DonnerController::OccurrenceGeometry& geometry = geometries[0][0];
  EXPECT_THAT(geometry.worldFromGeometry, TransformIs(2.0, 0.0, 0.0, 2.0, 10.0, 6.0));

  const auto bounds = controller.occurrenceWorldBounds(use->cast<SVGGraphicsElement>(), elements);
  const auto expectedBounds = BoxEq(Vector2d(30, 26), Vector2d(70, 46));
  EXPECT_THAT(bounds, ElementsAre(Optional(expectedBounds)));
  EXPECT_THAT(geometry.pathLocal.transformedBounds(geometry.worldFromGeometry), expectedBounds);
}

}  // namespace donner::svg
