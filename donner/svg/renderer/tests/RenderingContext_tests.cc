/**
 * Tests for RenderingContext: render tree instantiation, hit testing, and bounds queries.
 */

#include "donner/svg/renderer/RenderingContext.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "donner/base/PackagedResource.h"
#include "donner/base/ParseWarningSink.h"
#include "donner/base/encoding/Base64.h"
#include "donner/base/tests/BaseTestUtils.h"
#include "donner/base/tests/ParseResultTestUtils.h"
#include "donner/base/xml/components/TreeComponent.h"
#include "donner/css/MediaEnvironment.h"
#include "donner/svg/DonnerController.h"
#include "donner/svg/SVGAccessibilityQuery.h"
#include "donner/svg/SVGGraphicsElement.h"
#include "donner/svg/SVGImageElement.h"
#include "donner/svg/SVGSVGElement.h"
#include "donner/svg/SVGTextElement.h"
#include "donner/svg/SVGUseElement.h"
#include "donner/svg/components/ComputedClipPathsComponent.h"
#include "donner/svg/components/DirtyFlagsComponent.h"
#include "donner/svg/components/DocumentResourceFamilyBudget.h"
#include "donner/svg/components/ElementTypeComponent.h"
#include "donner/svg/components/IdComponent.h"
#include "donner/svg/components/RenderingInstanceComponent.h"
#include "donner/svg/components/animation/AnimationResourceBudget.h"
#include "donner/svg/components/layout/LayoutSystem.h"
#include "donner/svg/components/paint/GradientComponent.h"
#include "donner/svg/components/resources/ResourceManagerContext.h"
#include "donner/svg/components/shadow/ShadowEntityComponent.h"
#include "donner/svg/components/shadow/ShadowTreeSystem.h"
#include "donner/svg/components/shape/ComputedPathComponent.h"
#include "donner/svg/components/shape/ShapeSystem.h"
#include "donner/svg/components/style/ComputedStyleComponent.h"
#include "donner/svg/components/style/StyleCascadeMetrics.h"
#include "donner/svg/components/style/StyleSystem.h"
#include "donner/svg/components/text/ComputedTextGeometryComponent.h"
#include "donner/svg/core/FontMetricsProvider.h"
#include "donner/svg/core/TransformReferenceBoxProvider.h"
#include "donner/svg/graph/RecursionGuard.h"
#include "donner/svg/parser/SVGParser.h"
#include "donner/svg/renderer/BoundingBoxQuery.h"
#include "donner/svg/renderer/ExternalUseStyleRetention.h"
#include "donner/svg/renderer/RenderedElements.h"
#include "donner/svg/renderer/tests/ComputedStyleSnapshot.h"
#include "donner/svg/resources/FontManager.h"
#include "donner/svg/text/TextEngine.h"
#include "donner/svg/text/TextTier.h"
#include "donner/svg/text/tests/TextTierTestUtils.h"
#include "embed_resources/PublicSansFont.h"

using testing::ElementsAre;
using testing::Eq;
using testing::Gt;
using testing::Lt;
using testing::NotNull;
using testing::Optional;

namespace donner::svg::components {

namespace {

/// Write \p text to the stderr file descriptor unbuffered, for death-test output matching.
void WriteStderr(std::string_view text) {
  (void)write(STDERR_FILENO, text.data(), text.size());
}

/**
 * Install an application resource session whose provider has no resources, reporting a setup
 * failure on stderr.
 *
 * @param providerQueries Incremented on each provider query, if not null.
 * @return True if the session was installed.
 */
bool InstallUnavailablePackagedResources(int* providerQueries) {
  if (SetPackagedResourceSession(std::make_shared<PackagedResourceSession>(
          [providerQueries](const PackagedResource&) -> ResourceBytes {
            if (providerQueries != nullptr) {
              ++*providerQueries;
            }
            return {};
          }))) {
    return true;
  }
  WriteStderr("setup failed: the resource session is not replaceable\n");
  return false;
}

/**
 * Format the shape-only resource test's observations with a fixed precision.
 *
 * @param rectWidth Width of the `ch`-sized rect.
 * @param warnings Number of preparation warnings.
 * @param providerQueries Number of resource provider queries.
 */
std::string FormatShapeOnlyReport(double rectWidth, size_t warnings, int providerQueries) {
  std::array<char, 128> report{};
  std::snprintf(report.data(), report.size(),
                "[/prepare] rect width: %.1f, warnings: %zu, provider queries: %d", rectWidth,
                warnings, providerQueries);
  return report.data();
}

}  // namespace

class RenderingContextTest : public ::testing::Test {
protected:
  SVGDocument ParseSVG(std::string_view input) {
    ParseWarningSink parseSink;
    auto maybeResult = parser::SVGParser::ParseSVG(input, parseSink);
    EXPECT_THAT(maybeResult, NoParseError());
    return std::move(maybeResult).result();
  }

  /**
   * Find the render-tree instance of the shadow entity instantiated for \p lightHandle (the
   * element in the document tree that a `<use>` shadow instance mirrors). Expects exactly one
   * shadow instance; returns nullptr if none exists.
   */
  static const RenderingInstanceComponent* findShadowInstance(Registry& registry,
                                                              EntityHandle lightHandle) {
    const RenderingInstanceComponent* result = nullptr;
    for (auto view = registry.view<RenderingInstanceComponent>(); auto entity : view) {
      const auto& instance = view.get<RenderingInstanceComponent>(entity);
      if (instance.dataEntity == lightHandle.entity() && entity != lightHandle.entity()) {
        EXPECT_THAT(result, testing::IsNull())
            << "Multiple shadow instances found for the same light entity";
        result = &instance;
      }
    }

    return result;
  }

  ParseWarningSink warningSink_;
};

// --- instantiateRenderTree ---

TEST_F(RenderingContextTest, InstantiateRenderTreeBasic) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <rect x="10" y="10" width="80" height="80" fill="red"/>
    </svg>
  )");

  RenderingContext ctx(document.registry());
  ctx.instantiateRenderTree(false, warningSink_);
}

TEST_F(RenderingContextTest, ResolvedFillPaintNamesTheIdOfItsServer) {
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <linearGradient id="a b"><stop stop-color="red"/></linearGradient>
      <linearGradient id="a%20b"><stop stop-color="lime"/></linearGradient>
      <rect width="80" height="80" fill="url(#a%2520b)"/>
    </svg>
  )svg");

  RenderingContext ctx(document.registry());
  ctx.instantiateRenderTree(false, warningSink_);
  EXPECT_THAT(document.querySelector("rect")->resolvedFillPaint(),
              Optional(Eq(PaintServer(
                  PaintServer::ElementReference(Reference("#a%2520b"), std::nullopt)))));
}

/// With text built in, `ch` measurement asks for the fallback font once; the recorded miss is
/// final.
const char* ExpectedShapeOnlyReport() {
  return IsTextBuiltIn()
             ? "\\[prepare\\]\\[/prepare\\] rect width: 10\\.0, warnings: 0, provider queries: 1$"
             : "\\[prepare\\]\\[/prepare\\] rect width: 10\\.0, warnings: 0, provider queries: 0$";
}

TEST_F(RenderingContextTest, ShapeOnlyDocumentNeedsNoPackagedFallbackFont) {
  // A re-executed child has no borrowed resource views, so it can install its own session. Any
  // diagnostic printed between the two markers breaks the expected adjacent text.
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  EXPECT_EXIT(
      {
        int providerQueries = 0;
        if (!InstallUnavailablePackagedResources(&providerQueries)) {
          std::_Exit(3);
        }
        auto document = ParseSVG(R"(
          <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
            <rect id="r" width="2ch" height="10" font-size="10"/>
            <rect x="20" width="10" height="10"/>
            <circle cx="50" cy="50" r="5"/>
          </svg>
        )");

        WriteStderr("[prepare]");
        RenderingContext ctx(document.registry());
        ctx.instantiateRenderTree(false, warningSink_);
        ctx.instantiateRenderTree(false, warningSink_);
        // Without a font to measure, `ch` is 0.5em per CSS Values.
        const auto* path =
            document.querySelector("#r").value().entityHandle().try_get<ComputedPathComponent>();
        WriteStderr(FormatShapeOnlyReport(path ? path->spline.bounds().width() : -1.0,
                                          warningSink_.warnings().size(), providerQueries));
        std::_Exit(0);
      },
      testing::ExitedWithCode(0), ExpectedShapeOnlyReport());
}

TEST_F(RenderingContextTest, TextDocumentReportsMissingFallbackFontOnce) {
  constexpr std::string_view kTextSvg = R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100"><text y="20">Hi</text></svg>
  )";
  if (!IsTextBuiltIn()) {
    GTEST_SKIP() << "Text is disabled in this renderer variant";
  }

  GTEST_FLAG_SET(death_test_style, "threadsafe");
  EXPECT_EXIT(
      {
        if (!InstallUnavailablePackagedResources(nullptr)) {
          std::_Exit(3);
        }
        auto document = ParseSVG(kTextSvg);
        ParseWarningSink warnings;
        RenderingContext ctx(document.registry());
        ctx.instantiateRenderTree(false, warnings);
        ctx.instantiateRenderTree(false, warnings);

        std::string report = "[warnings]";
        for (const ParseDiagnostic& warning : warnings.warnings()) {
          report += " " + std::string(warning.reason) + ";";
        }
        WriteStderr(report);
        std::_Exit(0);
      },
      testing::ExitedWithCode(0),
      "\\[warnings\\] Packaged fallback font \\(Public Sans\\) is unavailable; text that matches "
      "no @font-face, provider or system font is not rendered;$");
}

/// Each use of a pattern, mask or marker gets styled copies of its content after the style passes.
TEST_F(RenderingContextTest, StyleLimitReachedByCopiesOfPaintContentWarnsOnce) {
  const std::pair<std::string_view, std::string_view> kSources[] = {
      {"pattern", R"svg(<pattern id="p" width="1" height="1"><rect/><rect/><rect/></pattern>
         <circle r="1" fill="url(#p)"/><circle r="2" fill="url(#p)"/>)svg"},
      {"mask", R"svg(<mask id="m"><rect/><rect/><rect/></mask>
         <circle r="1" mask="url(#m)"/><circle r="2" mask="url(#m)"/>)svg"},
      {"marker in a mask", R"svg(<marker id="k"><rect/><rect/><rect/></marker>
         <mask id="m"><path d="M0 0H1" marker-start="url(#k)" marker-end="url(#k)"/></mask>
         <circle r="1" mask="url(#m)"/>)svg"},
  };
  for (const auto& [name, source] : kSources) {
    SCOPED_TRACE(name);
    const std::string svg = R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 10 10">
        <style>rect { width: 1px; height: 1px }</style>)svg" +
                            std::string(source) + "</svg>";
    auto unlimited = ParseSVG(svg);
    ParseWarningSink noWarnings;
    RenderingContext(unlimited.registry()).instantiateRenderTree(false, noWarnings);
    EXPECT_THAT(noWarnings.warnings(), testing::IsEmpty());

    // One declaration less than the last style pass and the copies after it need together.
    StyleResourceBudget::Limits limits;
    limits.declarationApplications =
        unlimited.registry().ctx().get<StyleResourceBudget>().declarationApplications() - 1;

    auto passOnly = ParseSVG(svg);
    passOnly.registry().ctx().emplace<StyleResourceBudget>(limits);
    StyleSystem().computeAllStyles(passOnly.registry(), noWarnings);
    EXPECT_THAT(passOnly.registry().ctx().get<StyleResourceBudget>().rejected(), testing::IsFalse())
        << "The style pass alone stays within the limit";

    for (const bool isPassRefused : {false, true}) {
      SCOPED_TRACE(isPassRefused ? "pass and copies refused" : "only copies refused");
      if (isPassRefused) {
        limits.declarationApplications = 1;
      }
      auto document = ParseSVG(svg);
      Registry& registry = document.registry();
      registry.ctx().emplace<StyleResourceBudget>(limits);
      RenderingContext ctx(registry);
      ParseWarningSink first;
      ctx.instantiateRenderTree(false, first);
      ASSERT_THAT(registry.ctx().get<StyleResourceBudget>().rejected(), testing::IsTrue());
      EXPECT_THAT(
          first.warnings(),
          ElementsAre(testing::Field(
              &ParseDiagnostic::reason,
              Eq(RcString("CSS rules exceed the style work limit; some elements lack styles")))));

      ParseWarningSink second;
      ctx.instantiateRenderTree(false, second);
      EXPECT_THAT(second.warnings(), testing::IsEmpty());
    }
  }
}

TEST_F(RenderingContextTest, InstantiateRenderTreeVerbose) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <rect width="50" height="50" fill="blue"/>
    </svg>
  )");

  RenderingContext ctx(document.registry());
  ctx.instantiateRenderTree(true, warningSink_);
}

TEST_F(RenderingContextTest, InstantiateRenderTreeWarnings) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <rect width="50" height="50" fill="red"/>
    </svg>
  )");

  RenderingContext ctx(document.registry());
  ctx.instantiateRenderTree(false, warningSink_);
}

TEST_F(RenderingContextTest, InstantiateRenderTreeMultipleShapes) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 200 200">
      <rect x="10" y="10" width="40" height="40" fill="red"/>
      <circle cx="100" cy="100" r="30" fill="blue"/>
      <ellipse cx="160" cy="50" rx="20" ry="30" fill="green"/>
      <line x1="0" y1="0" x2="200" y2="200" stroke="black"/>
    </svg>
  )");

  RenderingContext ctx(document.registry());
  ctx.instantiateRenderTree(false, warningSink_);
}

TEST_F(RenderingContextTest, DefsUseBranchesExpandOnlyWhenReferencedByPresentedContent) {
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <defs>
        <rect id="shape" width="10" height="10" fill="red"/>
        <use id="linked" href="#shape"/>
        <use id="directUnused" href="#shape"/>
        <g><use id="wrappedUnused" href="#shape"/></g>
      </defs>
      <use href="#linked"/>
    </svg>
  )svg");

  RenderingContext context(document.registry());
  context.instantiateRenderTree(false, warningSink_);

  const auto* budget = document.registry().ctx().find<ShadowTreeResourceBudget>();
  ASSERT_THAT(budget, NotNull());
  EXPECT_THAT(budget->instances(), Eq(1u))
      << "Definition-only uses must not consume the presentation shadow budget";
  EXPECT_THAT(budget->generatedEntities(), Eq(2u));
  EXPECT_THAT(
      findShadowInstance(document.registry(), document.querySelector("#shape")->entityHandle()),
      NotNull())
      << "The visible use must still instantiate the nested definition";
}

// --- Hit testing ---

TEST_F(RenderingContextTest, FindIntersectingHitsRect) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <rect id="r" x="10" y="10" width="80" height="80" fill="red"/>
    </svg>
  )");

  RenderingContext ctx(document.registry());
  ctx.instantiateRenderTree(false, warningSink_);

  Entity hit = ctx.findIntersecting(Vector2d(50, 50));
  EXPECT_TRUE(hit != entt::null);
}

TEST_F(RenderingContextTest, FindIntersectingMissesEmptyArea) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <rect x="50" y="50" width="40" height="40" fill="red"/>
    </svg>
  )");

  RenderingContext ctx(document.registry());
  ctx.instantiateRenderTree(false, warningSink_);

  Entity hit = ctx.findIntersecting(Vector2d(5, 5));
  EXPECT_TRUE(hit == entt::null);
}

TEST_F(RenderingContextTest, FindAllIntersecting) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <rect x="0" y="0" width="100" height="100" fill="red"/>
      <rect x="25" y="25" width="50" height="50" fill="blue"/>
    </svg>
  )");

  RenderingContext ctx(document.registry());
  ctx.instantiateRenderTree(false, warningSink_);

  std::vector<Entity> hits = ctx.findAllIntersecting(Vector2d(50, 50));
  EXPECT_THAT(hits.size(), Gt(0u));
}

TEST_F(RenderingContextTest, TextPathHitTestUsesTransformedGlyphBounds) {
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <g transform="translate(50 40)">
        <g transform="scale(2)">
          <path id="p" d="M 0 0 L 20 0" transform="matrix(0 2 -3 0 0 0)"
                transform-origin="10px 0" fill="none" stroke="gray"/>
        </g>
      </g>
      <g transform="translate(10 5)">
        <text id="t" transform="translate(5 15)" font-family="Noto Sans" font-size="12">
          <textPath href="#p" startOffset="25%">AB</textPath>
        </text>
      </g>
    </svg>
  )svg");

  RenderingContext ctx(document.registry());
  ctx.instantiateRenderTree(false, warningSink_);

  Registry& registry = document.registry();
  if (!registry.ctx().contains<TextEngine>()) {
    GTEST_SKIP() << "Text is disabled in this renderer variant";
  }

  const EntityHandle textHandle = document.querySelector("#t")->unsafeEntityHandle();
  const EntityHandle pathHandle = document.querySelector("#p")->unsafeEntityHandle();
  const Box2d localInkBounds = registry.ctx().get<TextEngine>().computedInkBounds(textHandle);
  ASSERT_FALSE(localInkBounds.isEmpty());

  EXPECT_THAT(ctx.getWorldBounds(pathHandle.entity()),
              Optional(BoxEq(Vector2Near(70.0, 0.0), Vector2Near(70.0, 80.0))));

  const Vector2d localCenter = (localInkBounds.topLeft + localInkBounds.bottomRight) * 0.5;
  const Vector2d worldCenter =
      LayoutSystem().getEntityFromWorldTransform(textHandle).transformPosition(localCenter);
  EXPECT_THAT(worldCenter.x, testing::AllOf(Gt(20.0), Lt(40.0)));
  EXPECT_THAT(ctx.findIntersecting(worldCenter), Eq(textHandle.entity()));
}

// --- World bounds ---

TEST_F(RenderingContextTest, GetWorldBoundsRect) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <rect id="r" x="10" y="20" width="30" height="40" fill="red"/>
    </svg>
  )");

  RenderingContext ctx(document.registry());
  ctx.instantiateRenderTree(false, warningSink_);

  auto element = document.querySelector("#r");
  ASSERT_TRUE(element.has_value());
  auto bounds = ctx.getWorldBounds(element->unsafeEntityHandle().entity());
  ASSERT_TRUE(bounds.has_value());
  EXPECT_NEAR(bounds->topLeft.x, 10.0, 1.0);
  EXPECT_NEAR(bounds->topLeft.y, 20.0, 1.0);
  EXPECT_NEAR(bounds->bottomRight.x, 40.0, 1.0);
  EXPECT_NEAR(bounds->bottomRight.y, 60.0, 1.0);
}

TEST_F(RenderingContextTest, GetWorldBoundsInvalidEntity) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100"/>
  )");

  RenderingContext ctx(document.registry());
  ctx.instantiateRenderTree(false, warningSink_);

  auto bounds = ctx.getWorldBounds(entt::null);
  EXPECT_FALSE(bounds.has_value());
}

// --- Font identity across style recomputes ---

/// Every style recompute re-announces the document's `@font-face` set to the font manager. That
/// must not change which entity a text run's font resolves to: downstream caches (rendered glyph
/// outlines, backend face objects) are keyed on that entity, so a new identity on every unrelated
/// mutation throws all of them away and reloads the same bytes onto a fresh entity, which also
/// charges the aggregate font budget again.
TEST_F(RenderingContextTest, RepeatedRecomputeKeepsResolvedFontIdentityAndBudget) {
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 200 200">
      <text id="t" x="10" y="120" font-family="TestFont" font-size="24" fill="black">Hello</text>
    </svg>
  )svg");

  Registry& registry = document.registry();

  // Supply the document font through the resource manager, already resolved to bytes. That is the
  // shape the render pass re-announces to the font layer on every recompute; the stylesheet-driven
  // path that produces those bytes is covered separately below.
  css::FontFace face;
  face.familyName = RcString("TestFont");
  css::FontFaceSource source;
  source.kind = css::FontFaceSource::Kind::Data;
  source.trusted = true;
  source.payload = std::make_shared<const std::vector<uint8_t>>(
      embedded::kPublicSansMediumOtf.begin(), embedded::kPublicSansMediumOtf.end());
  face.sources.push_back(std::move(source));
  registry.ctx().get<ResourceManagerContext>().addFontFaces(
      std::span<const css::FontFace>(&face, 1));

  RenderingContext ctx(registry);
  ctx.instantiateRenderTree(false, warningSink_);

  if (!registry.ctx().contains<FontManager>()) {
    GTEST_SKIP() << "Text is disabled in this renderer variant";
  }

  FontManager& fontManager = registry.ctx().get<FontManager>();
  const FontHandle resolved = fontManager.findFont("TestFont");
  ASSERT_TRUE(static_cast<bool>(resolved));
  ASSERT_NE(resolved, fontManager.fallbackFont())
      << "The document font never resolved, so this test would only be watching the fallback.";
  const size_t loadedFonts = fontManager.numLoadedFonts();
  const size_t loadedBytes = fontManager.loadedFontBytes();

  auto text = document.querySelector("#t");
  ASSERT_TRUE(text.has_value());

  for (int step = 0; step < 8; ++step) {
    text->setAttribute("x", std::to_string(10 + step));
    ctx.instantiateRenderTree(false, warningSink_);

    EXPECT_EQ(fontManager.findFont("TestFont"), resolved)
        << "The font entity changed on an unrelated mutation, at step " << step;
    EXPECT_EQ(fontManager.numLoadedFonts(), loadedFonts)
        << "A recompute loaded a duplicate font, at step " << step;
    EXPECT_EQ(fontManager.loadedFontBytes(), loadedBytes)
        << "A recompute charged duplicate font bytes, at step " << step;
  }
}

/// The same invariant on the path a real document takes: an `@font-face` rule in a `<style>` block
/// whose `src` has to be fetched and turned into bytes. Every recompute re-announces that rule, so
/// nothing along the chain may treat the re-announcement as a new declaration: re-registering it
/// would re-fetch the source, wrap the bytes in a fresh buffer, and hand the font layer an identity
/// it has never seen, discarding everything cached against the old one.
TEST_F(RenderingContextTest, RepeatedRecomputeKeepsStylesheetFontIdentityAndBudget) {
  const std::string fontUrl =
      "data:font/otf;base64," + EncodeBase64Data(embedded::kPublicSansMediumOtf);
  const std::string source =
      R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 200 200">
           <style>@font-face { font-family: TestFont; src: url()" +
      fontUrl +
      R"(); }</style>
           <text id="t" x="10" y="120" font-family="TestFont" font-size="24">Hello</text>
         </svg>)";

  auto document = ParseSVG(source);
  Registry& registry = document.registry();

  RenderingContext ctx(registry);
  ctx.instantiateRenderTree(false, warningSink_);

  if (!registry.ctx().contains<FontManager>()) {
    GTEST_SKIP() << "Text is disabled in this renderer variant";
  }

  const auto& resourceManager = registry.ctx().get<ResourceManagerContext>();
  ASSERT_EQ(resourceManager.fontFaces().size(), 1u);

  FontManager& fontManager = registry.ctx().get<FontManager>();
  const FontHandle resolved = fontManager.findFont("TestFont");
  ASSERT_TRUE(static_cast<bool>(resolved));
  ASSERT_NE(resolved, fontManager.fallbackFont())
      << "The stylesheet font never resolved, so this test would only be watching the fallback.";
  const size_t loadedFonts = fontManager.numLoadedFonts();
  const size_t loadedBytes = fontManager.loadedFontBytes();

  auto text = document.querySelector("#t");
  ASSERT_TRUE(text.has_value());

  for (int step = 0; step < 8; ++step) {
    text->setAttribute("x", std::to_string(10 + step));
    ctx.instantiateRenderTree(false, warningSink_);

    EXPECT_EQ(resourceManager.fontFaces().size(), 1u)
        << "The stylesheet's rule was registered again, at step " << step;
    EXPECT_EQ(fontManager.findFont("TestFont"), resolved)
        << "The font entity changed on an unrelated mutation, at step " << step;
    EXPECT_EQ(fontManager.numLoadedFonts(), loadedFonts)
        << "A recompute loaded a duplicate font, at step " << step;
    EXPECT_EQ(fontManager.loadedFontBytes(), loadedBytes)
        << "A recompute charged duplicate font bytes, at step " << step;
  }
}

// --- Invalidation ---

TEST_F(RenderingContextTest, InvalidateAndReinstantiate) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <rect x="10" y="10" width="80" height="80" fill="red"/>
    </svg>
  )");

  RenderingContext ctx(document.registry());
  ctx.instantiateRenderTree(false, warningSink_);
  ctx.invalidateRenderTree();
  ctx.instantiateRenderTree(false, warningSink_);
}

TEST_F(RenderingContextTest, RebuildSnapshotsNestedShadowHostsBeforeTeardown) {
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <defs>
        <rect id="leaf" width="10" height="10"/>
        <g id="nested"><use id="inner" href="#leaf"/></g>
      </defs>
      <use id="outer" href="#nested"/>
      <use id="unrelated" href="#leaf" x="20"/>
    </svg>)svg");
  auto& registry = document.registry();
  const Entity leaf = document.querySelector("#leaf")->unsafeEntityHandle().entity();
  const Entity inner = document.querySelector("#inner")->unsafeEntityHandle().entity();
  const Entity nested = document.querySelector("#nested")->unsafeEntityHandle().entity();
  const Entity outer = document.querySelector("#outer")->unsafeEntityHandle().entity();
  const Entity unrelated = document.querySelector("#unrelated")->unsafeEntityHandle().entity();
  RenderingContext context(registry);
  context.instantiateRenderTree(false, warningSink_);

  const size_t expectedRebuiltCount = registry.view<ShadowEntityComponent>().size();
  Entity nestedHost = entt::null;
  for (const Entity entity : registry.view<ShadowEntityComponent>()) {
    if (registry.get<ShadowEntityComponent>(entity).lightEntity == inner) {
      nestedHost = entity;
      break;
    }
  }
  ASSERT_NE(nestedHost, static_cast<Entity>(entt::null));
  ASSERT_FALSE(registry.all_of<ComputedShadowTreeComponent>(nestedHost));

  auto outerComputed = std::move(registry.get<ComputedShadowTreeComponent>(outer));
  registry.remove<ComputedShadowTreeComponent>(outer);
  const Entity nestedGenerated = registry.create();
  registry.emplace<donner::components::TreeComponent>(nestedGenerated,
                                                      xml::XMLQualifiedNameRef("rect"));
  registry.get<donner::components::TreeComponent>(nestedHost)
      .appendChild(registry, nestedGenerated);
  registry.emplace<ShadowEntityComponent>(nestedGenerated, ShadowEntityComponent{leaf});
  auto& nestedComputed = registry.emplace<ComputedShadowTreeComponent>(nestedHost);
  nestedComputed.mainBranch =
      ComputedShadowTreeComponent::BranchStorage{ShadowBranchType::Main, leaf, {nestedGenerated}};
  registry.emplace<ComputedShadowTreeComponent>(outer, std::move(outerComputed));
  ASSERT_TRUE(registry.all_of<ComputedShadowTreeComponent>(nestedHost));
  ASSERT_TRUE(registry.all_of<ComputedShadowTreeComponent>(outer));

  std::vector<Entity> firstGeneration;
  for (const Entity entity : registry.view<ShadowEntityComponent>()) {
    firstGeneration.push_back(entity);
  }
  ASSERT_THAT(firstGeneration, testing::SizeIs(testing::Gt(2u)));

  context.invalidateRenderTree();
  context.instantiateRenderTree(false, warningSink_);

  for (const Entity entity : firstGeneration) {
    EXPECT_FALSE(registry.valid(entity));
  }
  EXPECT_TRUE(registry.valid(leaf));
  EXPECT_TRUE(registry.valid(inner));
  EXPECT_TRUE(registry.valid(nested));
  EXPECT_TRUE(registry.valid(outer));
  EXPECT_TRUE(registry.valid(unrelated));
  EXPECT_EQ(registry.view<ShadowEntityComponent>().size(), expectedRebuiltCount);
}

TEST_F(RenderingContextTest, InstantiateRenderTreeClearsFullRebuildState) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <rect x="10" y="10" width="80" height="80" fill="red"/>
    </svg>
  )");

  RenderingContext ctx(document.registry());
  ctx.invalidateRenderTree();
  ctx.instantiateRenderTree(false, warningSink_);

  const auto* renderState = document.registry().ctx().find<RenderTreeState>();
  ASSERT_THAT(renderState, NotNull());
  EXPECT_FALSE(renderState->needsFullRebuild);
  EXPECT_FALSE(renderState->needsFullStyleRecompute);
  EXPECT_TRUE(renderState->hasBeenBuilt);
}

// --- Complex documents ---

TEST_F(RenderingContextTest, GroupedElements) {
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 200 200">
      <g transform="translate(50, 50)">
        <rect id="r" x="0" y="0" width="50" height="50" fill="red"/>
      </g>
    </svg>
  )svg");

  RenderingContext ctx(document.registry());
  ctx.instantiateRenderTree(false, warningSink_);

  auto bounds = ctx.getWorldBounds(document.querySelector("#r")->unsafeEntityHandle().entity());
  ASSERT_TRUE(bounds.has_value());
  EXPECT_NEAR(bounds->topLeft.x, 50.0, 1.0);
  EXPECT_NEAR(bounds->topLeft.y, 50.0, 1.0);
}

TEST_F(RenderingContextTest, NestedClipOverflowClearsStoredGeometry) {
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" width="32" height="16">
      <defs>
        <clipPath id="inner" transform="scale(1e200)"><rect width="1" height="1"/></clipPath>
        <clipPath id="outer">
          <rect width="1" height="1" transform="scale(1e200)" clip-path="url(#inner)"/>
        </clipPath>
      </defs>
      <rect id="target" width="32" height="16" clip-path="url(#outer)"/>
    </svg>
  )svg");
  RenderingContext context(document.registry());
  context.instantiateRenderTree(false, warningSink_);
  const auto target = document.querySelector("#target");
  ASSERT_TRUE(target.has_value());
  const auto* clips = target->entityHandle().try_get<ComputedClipPathsComponent>();
  ASSERT_THAT(clips, NotNull());
  const auto flattened = clips->flattenedClipPaths();
  EXPECT_THAT(flattened, testing::SizeIs(0));
  for (const auto& shape : flattened) {
    EXPECT_THAT(shape.parentFromEntity.data,
                testing::Each(testing::Truly([](double value) { return std::isfinite(value); })));
  }
}

TEST_F(RenderingContextTest, GradientAndClipPath) {
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <defs>
        <linearGradient id="g">
          <stop offset="0" stop-color="red"/>
          <stop offset="1" stop-color="blue"/>
        </linearGradient>
        <clipPath id="cp">
          <rect width="50" height="50"/>
        </clipPath>
      </defs>
      <rect width="100" height="100" fill="url(#g)" clip-path="url(#cp)"/>
    </svg>
  )svg");

  RenderingContext ctx(document.registry());
  ctx.instantiateRenderTree(false, warningSink_);
}

TEST_F(RenderingContextTest, UseInsideDefinitionClipPathStillClipsPresentedShape) {
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <defs>
        <rect id="clipShape" width="25" height="25"/>
        <clipPath id="clip"><use href="#clipShape"/></clipPath>
      </defs>
      <rect id="target" width="100" height="100" clip-path="url(#clip)"/>
    </svg>
  )svg");

  RenderingContext context(document.registry());
  context.instantiateRenderTree(false, warningSink_);

  const auto* clipPaths =
      document.querySelector("#target")->entityHandle().try_get<ComputedClipPathsComponent>();
  ASSERT_THAT(clipPaths, NotNull());
  EXPECT_THAT(clipPaths->flattenedClipPaths(), testing::SizeIs(1));
}

TEST_F(RenderingContextTest, NestedClipPathChainUsesLinearRecursionGuardWork) {
  auto makeChainSvg = [](std::size_t depth, bool clipOnElement) {
    std::string svg =
        R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="64" height="64"><defs>)svg";
    svg += R"svg(<clipPath id="c0"><rect width="64" height="64"/></clipPath>)svg";
    for (std::size_t i = 1; i < depth; ++i) {
      if (clipOnElement) {
        svg += "<clipPath id=\"c" + std::to_string(i) + "\" clip-path=\"url(#c" +
               std::to_string(i - 1) + ")\"><rect width=\"64\" height=\"64\"/></clipPath>";
      } else {
        svg += "<clipPath id=\"c" + std::to_string(i) +
               "\"><rect width=\"64\" height=\"64\" clip-path=\"url(#c" + std::to_string(i - 1) +
               ")\"/></clipPath>";
      }
    }
    svg +=
        "</defs><rect id=\"target\" width=\"64\" height=\"64\" fill=\"green\" clip-path=\"url(#c" +
        std::to_string(depth - 1) + ")\"/></svg>";
    return svg;
  };

  for (const bool clipOnElement : {true, false}) {
    for (const std::size_t depth : {std::size_t{8}, std::size_t{32}, std::size_t{64}}) {
      SCOPED_TRACE(testing::Message() << "clipOnElement=" << clipOnElement << " depth=" << depth);
      auto document = ParseSVG(makeChainSvg(depth, clipOnElement));
      RecursionGuard::ScopedStatsForTesting stats;
      RenderingContext context(document.registry());
      context.instantiateRenderTree(false, warningSink_);

      const auto target = document.querySelector("#target");
      ASSERT_THAT(target, testing::Optional(testing::_));
      const auto* clips = target->entityHandle().try_get<ComputedClipPathsComponent>();
      ASSERT_THAT(clips, NotNull());
      const std::size_t expectedPaths = clipOnElement ? (2 * depth - 1) : depth;
      EXPECT_EQ(clips->flattenedCount(), expectedPaths);
      EXPECT_EQ(stats.stats().copiedEntries, 0u);
      EXPECT_EQ(stats.stats().addCount, depth);
      EXPECT_EQ(stats.stats().removeCount, depth - 1);
    }
  }
}

TEST_F(RenderingContextTest, OverBudgetAcyclicClipPathChainFailsClosedWithoutCrashing) {
  auto makeChainSvg = [](std::size_t depth, bool clipOnElement) {
    std::string svg =
        R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="64" height="64"><defs>)svg";
    svg += R"svg(<clipPath id="c0"><rect width="64" height="64"/></clipPath>)svg";
    for (std::size_t i = 1; i < depth; ++i) {
      if (clipOnElement) {
        svg += "<clipPath id=\"c" + std::to_string(i) + "\" clip-path=\"url(#c" +
               std::to_string(i - 1) + ")\"><rect width=\"64\" height=\"64\"/></clipPath>";
      } else {
        svg += "<clipPath id=\"c" + std::to_string(i) +
               "\"><rect width=\"64\" height=\"64\" clip-path=\"url(#c" + std::to_string(i - 1) +
               ")\"/></clipPath>";
      }
    }
    svg +=
        "</defs><rect id=\"target\" width=\"64\" height=\"64\" fill=\"green\" clip-path=\"url(#c" +
        std::to_string(depth - 1) + ")\"/></svg>";
    return svg;
  };

  for (const bool clipOnElement : {true, false}) {
    for (const std::size_t depth : {std::size_t{65}, std::size_t{256}}) {
      SCOPED_TRACE(testing::Message() << "clipOnElement=" << clipOnElement << " depth=" << depth);
      auto document = ParseSVG(makeChainSvg(depth, clipOnElement));
      RenderingContext context(document.registry());
      context.instantiateRenderTree(false, warningSink_);

      const auto target = document.querySelector("#target");
      ASSERT_THAT(target, testing::Optional(testing::_));
      const auto* clips = target->entityHandle().try_get<ComputedClipPathsComponent>();
      ASSERT_THAT(clips, NotNull());
      EXPECT_THAT(clips->flattenedClipPaths(), testing::IsEmpty());
    }
  }
}

TEST_F(RenderingContextTest, NestedClipPathCycleBreaksWithoutInfiniteRecursion) {
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" width="64" height="64">
      <defs>
        <clipPath id="c1" clip-path="url(#c2)">
          <rect x="0" y="0" width="48" height="64"/>
        </clipPath>
        <clipPath id="c2" clip-path="url(#c1)">
          <rect x="16" y="0" width="48" height="64"/>
        </clipPath>
      </defs>
      <rect id="target" width="64" height="64" fill="green" clip-path="url(#c1)"/>
    </svg>
  )svg");

  RecursionGuard::ScopedStatsForTesting stats;
  RenderingContext context(document.registry());
  context.instantiateRenderTree(false, warningSink_);

  const auto target = document.querySelector("#target");
  ASSERT_THAT(target, testing::Optional(testing::_));
  const auto* clips = target->entityHandle().try_get<ComputedClipPathsComponent>();
  ASSERT_THAT(clips, NotNull());
  EXPECT_THAT(clips->flattenedClipPaths(), testing::Not(testing::IsEmpty()));
  EXPECT_EQ(stats.stats().copiedEntries, 0u);
  EXPECT_EQ(stats.stats().addCount, 3u);
  EXPECT_EQ(stats.stats().removeCount, 2u);
}

TEST_F(RenderingContextTest, NestedClipPathDiamondDagVisitsSharedBranchForBothSiblings) {
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" width="32" height="16">
      <defs>
        <clipPath id="shared">
          <rect x="0" y="4" width="32" height="8"/>
        </clipPath>
        <clipPath id="outer">
          <rect x="2" y="0" width="6" height="16" clip-path="url(#shared)"/>
          <rect x="20" y="0" width="6" height="16" clip-path="url(#shared)"/>
        </clipPath>
      </defs>
      <rect id="target" width="32" height="16" fill="green" clip-path="url(#outer)"/>
    </svg>
  )svg");

  RecursionGuard::ScopedStatsForTesting stats;
  RenderingContext context(document.registry());
  context.instantiateRenderTree(false, warningSink_);

  const auto target = document.querySelector("#target");
  ASSERT_THAT(target, testing::Optional(testing::_));
  const auto* clips = target->entityHandle().try_get<ComputedClipPathsComponent>();
  ASSERT_THAT(clips, NotNull());
  // Both sibling rects visit #shared (2 shared shapes + 2 sibling shapes).
  EXPECT_EQ(clips->flattenedCount(), 4u);
  EXPECT_EQ(stats.stats().copiedEntries, 0u);
  EXPECT_EQ(stats.stats().addCount, 3u);
  EXPECT_EQ(stats.stats().removeCount, 2u);
}

/// Total dynamic bytes retained by every computed clip path in \p registry, counting a path
/// shared between records once.
std::uint64_t RetainedClipGeometryBytes(Registry& registry) {
  std::set<const Path*> counted;
  std::uint64_t bytes = 0;
  for (const auto [entity, clips] : registry.view<ComputedClipPathsComponent>().each()) {
    clips.forEachClipPath([&](const ComputedClipPathsComponent::ClipPath& clip) {
      if (counted.insert(clip.path.get()).second) {
        bytes += clip.path->retainedBytes().value_or(0);
      }
    });
  }
  return bytes;
}

/// Number of resolved clip shapes in \p registry whose path has \p commands commands.
std::size_t ClipRecordsWithCommandCount(Registry& registry, std::size_t commands) {
  std::size_t records = 0;
  for (const auto [entity, clips] : registry.view<ComputedClipPathsComponent>().each()) {
    clips.forEachClipPath([&](const ComputedClipPathsComponent::ClipPath& clip) {
      records += clip.path->commands().size() == commands ? 1 : 0;
    });
  }
  return records;
}

/// A `d` attribute value with \p segments unit line segments.
std::string LongClipPathData(std::size_t segments) {
  std::string data = "M0 0";
  for (std::size_t i = 0; i < segments; ++i) {
    data += "h1";
  }
  return data;
}

/// Groups whose basic shapes use up the work that one document may spend on them.
std::string SpendBasicShapeWork() {
  constexpr std::size_t kSegments = 60000;
  constexpr std::size_t kGroups = CircleClipGeometryBudget::kMaximumWork / (2 * kSegments) + 1;
  // Each group measures the path for its basic shape.
  std::string result;
  for (std::size_t i = 0; i < kGroups; ++i) {
    result += R"svg(<g style="clip-path: circle(1px)">)svg";
  }
  result += "<path d=\"" + LongClipPathData(kSegments) + "\"/>";
  for (std::size_t i = 0; i < kGroups; ++i) {
    result += "</g>";
  }
  return result;
}

TEST_F(RenderingContextTest, SharedLargeClipPathRetentionIsBoundedAcrossClippedElements) {
  std::string svg =
      R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="64" height="64"><defs>)svg";
  svg += "<clipPath id=\"big\"><path d=\"" + LongClipPathData(20000) + "\"/></clipPath></defs>";
  for (int i = 0; i < 400; ++i) {
    svg += R"svg(<rect width="64" height="64" clip-path="url(#big)"/>)svg";
  }
  svg += "</svg>";

  auto document = ParseSVG(svg);
  RenderingContext context(document.registry());
  context.instantiateRenderTree(false, warningSink_);

  EXPECT_LE(RetainedClipGeometryBytes(document.registry()), 64ull * 1024 * 1024);
  // Every element keeps its clip: the geometry is stored once and referenced 400 times.
  const auto source = document.querySelector("#big path");
  ASSERT_TRUE(source.has_value());
  const auto* sourcePath = source->entityHandle().try_get<ComputedPathComponent>();
  ASSERT_THAT(sourcePath, NotNull());
  EXPECT_EQ(ClipRecordsWithCommandCount(document.registry(), sourcePath->spline.commands().size()),
            400u);
  EXPECT_LE(RetainedClipGeometryBytes(document.registry()),
            2 * sourcePath->spline.retainedBytes().value_or(0));
}

TEST_F(RenderingContextTest, NestedClipPathFanOutRetentionIsBoundedForOneElement) {
  std::string svg =
      R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="64" height="64"><defs>)svg";
  svg += "<clipPath id=\"big\"><path d=\"" + LongClipPathData(20000) + "\"/></clipPath>";
  svg += "<clipPath id=\"outer\">";
  for (int i = 0; i < 400; ++i) {
    svg += R"svg(<rect width="64" height="64" clip-path="url(#big)"/>)svg";
  }
  svg +=
      R"svg(</clipPath></defs><rect id="target" width="64" height="64" clip-path="url(#outer)"/>)svg";
  svg += "</svg>";

  auto document = ParseSVG(svg);
  RenderingContext context(document.registry());
  context.instantiateRenderTree(false, warningSink_);

  EXPECT_LE(RetainedClipGeometryBytes(document.registry()), 64ull * 1024 * 1024);
  // The element keeps its clip: one record per nested reference, all sharing one stored path.
  const auto source = document.querySelector("#big path");
  ASSERT_TRUE(source.has_value());
  const auto* sourcePath = source->entityHandle().try_get<ComputedPathComponent>();
  ASSERT_THAT(sourcePath, NotNull());
  EXPECT_EQ(ClipRecordsWithCommandCount(document.registry(), sourcePath->spline.commands().size()),
            400u);
}

TEST_F(RenderingContextTest, ClipUseInstancesWithOwnFontSizeKeepTheirOwnGeometry) {
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" width="200" height="200" font-size="16">
      <defs>
        <clipPath id="lightFirst">
          <rect id="r" width="2em" height="2em"/>
          <use href="#r" font-size="40"/>
        </clipPath>
        <clipPath id="useFirst">
          <use href="#r" font-size="40"/>
          <use href="#r" font-size="10"/>
        </clipPath>
        <clipPath id="otherUse"><use href="#r" font-size="20"/></clipPath>
      </defs>
      <rect id="a" width="200" height="200" clip-path="url(#lightFirst)"/>
      <rect id="b" width="200" height="200" clip-path="url(#useFirst)"/>
      <rect id="c" width="200" height="200" clip-path="url(#otherUse)"/>
    </svg>
  )svg");
  RenderingContext context(document.registry());
  context.instantiateRenderTree(false, warningSink_);

  const auto widthsOf = [&](std::string_view selector) {
    std::vector<double> widths;
    const auto* clip =
        document.querySelector(selector)->entityHandle().try_get<ComputedClipPathsComponent>();
    EXPECT_THAT(clip, NotNull());
    if (clip) {
      for (const auto& record : clip->flattenedClipPaths()) {
        widths.push_back(record.path->bounds().width());
      }
    }
    return widths;
  };
  EXPECT_THAT(widthsOf("#a"),
              ElementsAre(testing::DoubleNear(32.0, 1e-9), testing::DoubleNear(80.0, 1e-9)));
  EXPECT_THAT(widthsOf("#b"),
              ElementsAre(testing::DoubleNear(80.0, 1e-9), testing::DoubleNear(20.0, 1e-9)));
  EXPECT_THAT(widthsOf("#c"), ElementsAre(testing::DoubleNear(40.0, 1e-9)));
}

TEST_F(RenderingContextTest, ClearingTheRenderTreeReleasesSharedClipGeometry) {
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" width="64" height="64">
      <defs><clipPath id="clip"><path id="shape" d="M0 0h8v8z"/></clipPath></defs>
      <rect id="a" width="64" height="64" clip-path="url(#clip)"/>
      <rect id="b" width="64" height="64" clip-path="url(#clip)"/>
    </svg>
  )svg");
  RenderingContext context(document.registry());
  context.instantiateRenderTree(false, warningSink_);

  const auto clipOf = [&](std::string_view selector) {
    return document.querySelector(selector)->entityHandle().try_get<ComputedClipPathsComponent>();
  };
  ASSERT_THAT(clipOf("#a"), NotNull());
  ASSERT_THAT(clipOf("#b"), NotNull());
  const auto flattenedA = clipOf("#a")->flattenedClipPaths();
  const auto flattenedB = clipOf("#b")->flattenedClipPaths();
  ASSERT_THAT(flattenedA, testing::SizeIs(1));
  ASSERT_THAT(flattenedB, testing::SizeIs(1));
  EXPECT_EQ(flattenedA.front().path, flattenedB.front().path);
  EXPECT_EQ(clipOf("#a")->sharedList, clipOf("#b")->sharedList);
  EXPECT_EQ(document.registry().view<SharedClipGeometryComponent>().size(), 1u);
  EXPECT_EQ(document.registry().view<SharedClipPathsComponent>().size(), 1u);

  context.invalidateRenderTree();
  EXPECT_EQ(document.registry().view<SharedClipGeometryComponent>().size(), 0u);
  EXPECT_EQ(document.registry().view<SharedClipPathsComponent>().size(), 0u);
}

TEST_F(RenderingContextTest, SharedClipPathRetainsRecordsProportionalToElementsPlusChildren) {
  constexpr std::size_t kElements = 100;
  constexpr std::size_t kChildren = 100;
  std::string svg = R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="64" height="64">)svg";
  svg += R"svg(<defs><clipPath id="clip">)svg";
  for (std::size_t i = 0; i < kChildren; ++i) {
    svg += R"svg(<rect width="1" height="1"/>)svg";
  }
  svg += R"svg(</clipPath></defs>)svg";
  for (std::size_t i = 0; i < kElements; ++i) {
    svg += R"svg(<rect width="64" height="64" clip-path="url(#clip)"/>)svg";
  }
  svg += "</svg>";

  auto document = ParseSVG(svg);
  RenderingContext context(document.registry());
  context.instantiateRenderTree(false, warningSink_);

  EXPECT_EQ(document.registry().view<ComputedClipPathsComponent>().size(), kElements);
  const std::size_t records = ComputedClipPathsComponent::retainedRecordCount(document.registry());
  RecordProperty("records", std::to_string(records));
  EXPECT_THAT(records, testing::Le(4 * (kElements + kChildren)));
}

TEST_F(RenderingContextTest, NestedClipPathDagRetainsRecordsWithoutMultiplyingAcrossVisits) {
  {
    constexpr std::size_t kLeafChildren = 100;
    constexpr std::size_t kOuterChildrenEach = 40;
    constexpr std::size_t kElementsPerOuter = 50;
    std::string svg =
        R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="64" height="64"><defs>)svg";
    svg += R"svg(<clipPath id="sharedLeaf">)svg";
    for (std::size_t i = 0; i < kLeafChildren; ++i) {
      svg += R"svg(<rect width="2" height="2"/>)svg";
    }
    svg += R"svg(</clipPath><clipPath id="outerA">)svg";
    for (std::size_t i = 0; i < kOuterChildrenEach; ++i) {
      svg += R"svg(<rect width="8" height="8" clip-path="url(#sharedLeaf)"/>)svg";
    }
    svg += R"svg(</clipPath><clipPath id="outerB">)svg";
    for (std::size_t i = 0; i < kOuterChildrenEach; ++i) {
      svg += R"svg(<rect width="12" height="12" clip-path="url(#sharedLeaf)"/>)svg";
    }
    svg += R"svg(</clipPath></defs>)svg";
    for (std::size_t i = 0; i < kElementsPerOuter; ++i) {
      svg += R"svg(<rect width="64" height="64" clip-path="url(#outerA)"/>)svg";
      svg += R"svg(<rect width="64" height="64" clip-path="url(#outerB)"/>)svg";
    }
    svg += "</svg>";

    auto document = ParseSVG(svg);
    RenderingContext context(document.registry());
    context.instantiateRenderTree(false, warningSink_);

    constexpr std::size_t kTotalElements = 2 * kElementsPerOuter;
    constexpr std::size_t kTotalClipChildren = kLeafChildren + 2 * kOuterChildrenEach;
    EXPECT_EQ(document.registry().view<ComputedClipPathsComponent>().size(), kTotalElements);
    EXPECT_THAT(ComputedClipPathsComponent::retainedRecordCount(document.registry()),
                testing::Le(4 * (kTotalElements + kTotalClipChildren)));
  }

  {
    constexpr std::size_t kBaseChildren = 100;
    constexpr std::size_t kDiamondLevels = 10;
    constexpr std::size_t kReferencingElements = 10;
    std::string svg =
        R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="64" height="64"><defs>)svg";
    svg += R"svg(<clipPath id="d0">)svg";
    for (std::size_t i = 0; i < kBaseChildren; ++i) {
      svg += R"svg(<rect width="4" height="4"/>)svg";
    }
    svg += R"svg(</clipPath>)svg";
    for (std::size_t level = 1; level <= kDiamondLevels; ++level) {
      const std::string prev = "d" + std::to_string(level - 1);
      svg += "<clipPath id=\"d" + std::to_string(level) + "\">";
      svg += "<rect x=\"0\" width=\"32\" height=\"64\" clip-path=\"url(#" + prev + ")\"/>";
      svg += "<rect x=\"32\" width=\"32\" height=\"64\" clip-path=\"url(#" + prev + ")\"/>";
      svg += "</clipPath>";
    }
    svg += "</defs>";
    const std::string topId = "d" + std::to_string(kDiamondLevels);
    for (std::size_t i = 0; i < kReferencingElements; ++i) {
      svg += "<rect width=\"64\" height=\"64\" clip-path=\"url(#" + topId + ")\"/>";
    }
    svg += "</svg>";

    auto document = ParseSVG(svg);
    RenderingContext context(document.registry());
    context.instantiateRenderTree(false, warningSink_);

    constexpr std::size_t kTotalClipChildren = kBaseChildren + 2 * kDiamondLevels;
    EXPECT_EQ(document.registry().view<ComputedClipPathsComponent>().size(), kReferencingElements);
    EXPECT_THAT(ComputedClipPathsComponent::retainedRecordCount(document.registry()),
                testing::Le(4 * (kReferencingElements + kTotalClipChildren)));
  }
}

/// The transforms of `#inner` could overflow together, so its records are copied into `#outer`
/// instead of shared. The copy still tells that a limit refused the basic shape in it.
TEST_F(RenderingContextTest, CopiedNestedClipRecordsKeepARefusalOfTheirGeometry) {
  const std::string spendBasicShapeWork = SpendBasicShapeWork();
  for (const bool refused : {false, true}) {
    SCOPED_TRACE(testing::Message() << "refused=" << refused);
    auto document = ParseSVG(R"svg(
      <svg xmlns="http://www.w3.org/2000/svg" width="32" height="32">
        <defs>
          <clipPath id="inner" transform="scale(1e150)">
            <rect width="32" height="32" transform="scale(1e-150)"
                  style="clip-path: circle(100px)"/>
            <rect width="1" height="1" transform="scale(1e158)"/>
          </clipPath>
          <clipPath id="outer" clip-path="url(#inner)"><rect width="32" height="32"/></clipPath>
        </defs>)svg" + (refused ? spendBasicShapeWork : std::string()) +
                             R"svg(
        <rect id="target" width="32" height="32" clip-path="url(#outer)"/>
      </svg>)svg");
    RenderingContext context(document.registry());
    context.instantiateRenderTree(false, warningSink_);

    const auto target = document.querySelector("#target");
    ASSERT_TRUE(target.has_value());
    const auto* clip = target->entityHandle().try_get<ComputedClipPathsComponent>();
    ASSERT_THAT(clip, NotNull());
    ASSERT_THAT(clip->sharedList, NotNull());
    EXPECT_THAT(
        clip->sharedList->entries,
        testing::Each(testing::VariantWith<ComputedClipPathsComponent::ClipPath>(testing::_)));
    EXPECT_THAT(clip->geometryRefused, testing::Eq(refused));
  }
}

/// Expects that a clip path keeps the mark of a refused limit when its only child is \p child. The
/// clip of the child, `#half`, needs the box of the child, which a limit can refuse to measure.
void ExpectOnlyClipChildKeepsARefusalOfItsBox(std::string_view child) {
  const std::string spendBasicShapeWork = SpendBasicShapeWork();
  for (const bool refused : {false, true}) {
    SCOPED_TRACE(testing::Message() << "refused=" << refused);
    ParseWarningSink sink = ParseWarningSink::Disabled();
    auto parsed = parser::SVGParser::ParseSVG(
        R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="64" height="64"><defs>
          <clipPath id="half" clipPathUnits="objectBoundingBox"><rect width=".5" height="1"/>
          </clipPath>
          <rect id="r" width="32" height="32"/>
          <clipPath id="direct">)svg" +
            std::string(child) + R"svg(</clipPath>
          <clipPath id="nested"><rect width="64" height="64" clip-path="url(#direct)"/></clipPath>
          </defs>)svg" +
            (refused ? spendBasicShapeWork : std::string()) + R"svg(
          <rect id="directTarget" width="64" height="64" clip-path="url(#direct)"/>
          <rect id="nestedTarget" width="64" height="64" clip-path="url(#nested)"/></svg>)svg",
        sink);
    ASSERT_THAT(parsed, NoParseError());
    SVGDocument document = std::move(parsed).result();
    RenderingContext context(document.registry());
    context.instantiateRenderTree(false, sink);

    for (const std::string_view id : {"#directTarget", "#nestedTarget"}) {
      SCOPED_TRACE(id);
      const auto target = document.querySelector(id);
      ASSERT_TRUE(target.has_value());
      const auto* clip = target->entityHandle().try_get<ComputedClipPathsComponent>();
      ASSERT_THAT(clip, NotNull());
      EXPECT_THAT(clip->sharedList, NotNull());
      EXPECT_THAT(clip->geometryRefused, testing::Eq(refused));
    }
  }
}

TEST_F(RenderingContextTest, ClipPathWithOnlyAUseKeepsARefusalOfItsBox) {
  ExpectOnlyClipChildKeepsARefusalOfItsBox(R"svg(<use href="#r" clip-path="url(#half)"/>)svg");
}

TEST_F(RenderingContextTest, ClipPathWithOnlyATextKeepsARefusalOfItsBox) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  ExpectOnlyClipChildKeepsARefusalOfItsBox(
      R"svg(<text x="4" y="32" font-size="32" clip-path="url(#half)">H</text>)svg");
}

TEST_F(RenderingContextTest, SharedClipPathPreservesDepthBoundsRegardlessOfElementOrder) {
  const auto makeDocumentWithOrder = [](bool deepFirst) {
    constexpr std::size_t kTotalLevels = 65;
    std::string svg =
        R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="64" height="64"><defs>)svg";
    svg += R"svg(<clipPath id="c0"><rect width="64" height="64"/></clipPath>)svg";
    for (std::size_t i = 1; i < kTotalLevels; ++i) {
      svg += "<clipPath id=\"c" + std::to_string(i) +
             "\"><rect width=\"64\" height=\"64\" clip-path=\"url(#c" + std::to_string(i - 1) +
             ")\"/></clipPath>";
    }
    svg += "</defs>";
    const std::string shallow =
        R"svg(<rect id="shallow" width="64" height="64" clip-path="url(#c62)"/>)svg";
    const std::string deep =
        R"svg(<rect id="deep" width="64" height="64" clip-path="url(#c64)"/>)svg";
    svg += deepFirst ? (deep + shallow) : (shallow + deep);
    svg += "</svg>";
    return svg;
  };

  for (const bool deepFirst : {false, true}) {
    SCOPED_TRACE(testing::Message() << "deepFirst=" << deepFirst);
    auto document = ParseSVG(makeDocumentWithOrder(deepFirst));
    RenderingContext context(document.registry());
    context.instantiateRenderTree(false, warningSink_);

    const auto* shallowClip =
        document.querySelector("#shallow")->entityHandle().try_get<ComputedClipPathsComponent>();
    const auto* deepClip =
        document.querySelector("#deep")->entityHandle().try_get<ComputedClipPathsComponent>();
    ASSERT_THAT(shallowClip, NotNull());
    ASSERT_THAT(deepClip, NotNull());
    EXPECT_EQ(shallowClip->flattenedCount(), 63u);
    EXPECT_THAT(deepClip->flattenedClipPaths(), testing::IsEmpty());
  }
}

TEST_F(RenderingContextTest, TemplateGradientInsideDefsRetainsInheritedStops) {
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <defs>
        <linearGradient id="base">
          <stop offset="0" stop-color="red"/>
          <stop offset="1" stop-color="blue"/>
        </linearGradient>
        <linearGradient id="child" href="#base"/>
      </defs>
      <rect width="100" height="100" fill="url(#child)"/>
    </svg>
  )svg");

  RenderingContext context(document.registry());
  context.instantiateRenderTree(false, warningSink_);

  const auto* gradient =
      document.querySelector("#child")->entityHandle().try_get<ComputedGradientComponent>();
  ASSERT_THAT(gradient, NotNull());
  EXPECT_THAT(gradient->stops, testing::SizeIs(2));
}

TEST_F(RenderingContextTest, UseElement) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 200 200">
      <defs>
        <rect id="template" width="20" height="20" fill="green"/>
      </defs>
      <use href="#template" x="50" y="50"/>
    </svg>
  )");

  RenderingContext ctx(document.registry());
  ctx.instantiateRenderTree(false, warningSink_);
}

TEST_F(RenderingContextTest, DirtyUseRebuildRecomputesShadowTreeStyles) {
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 200 200">
      <defs>
        <rect id="template" width="20" height="20" fill="green"/>
      </defs>
      <use id="u" href="#template" x="50" y="50"/>
    </svg>
  )svg");

  RenderingContext ctx(document.registry());
  ctx.instantiateRenderTree(false, warningSink_);

  auto useElement = document.querySelector("#u");
  ASSERT_TRUE(useElement.has_value());
  useElement->setAttribute("transform", "translate(10 0)");

  ctx.instantiateRenderTree(false, warningSink_);

  for (auto view =
           document.registry().view<donner::components::TreeComponent, ComputedStyleComponent>();
       auto entity : view) {
    const auto& computedStyle = view.get<ComputedStyleComponent>(entity);
    EXPECT_THAT(computedStyle.properties(), NotNull())
        << "entity " << int(entt::to_integral(entity))
        << " kept an uncomputed style after dirty shadow-tree rebuild";
  }
}

// --- <use> referencing an inline <svg> (resvg structure/use/xlink-to-svg-element-*) ---

/**
 * `<use>` of an inline `<svg>` with `width`/`height` on the use element: the use's size overrides
 * the referenced svg's, the svg's own `x`/`y` offset the instance viewport, and the viewport
 * clips (UA style `overflow: hidden`). Mirrors resvg `structure/use/xlink-to-svg-element-with-
 * rect.svg`.
 */
TEST_F(RenderingContextTest, UseOfInlineSvgOverridesSizeAndClips) {
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 200 200">
      <defs>
        <svg id="inner" x="40" y="40" width="80" height="80">
          <circle cx="100" cy="100" r="120" fill="green"/>
        </svg>
      </defs>
      <use href="#inner" width="100" height="150"/>
    </svg>
  )svg");

  RenderingContext ctx(document.registry());
  ctx.instantiateRenderTree(false, warningSink_);

  const RenderingInstanceComponent* instance =
      findShadowInstance(document.registry(), document.querySelector("#inner")->entityHandle());
  ASSERT_THAT(instance, NotNull());

  // The clip is stored in entity-local viewport space; the driver applies the instance transform.
  ASSERT_THAT(instance->clipRect, Optional(Box2d::FromXYWH(0.0, 0.0, 100.0, 150.0)));
  EXPECT_THAT(instance->worldFromEntityTransform,
              TransformEq(Transform2d::Translate({40.0, 40.0})));
  EXPECT_THAT(instance->worldFromEntityTransform.transformBox(*instance->clipRect),
              BoxEq(Vector2d(40.0, 40.0), Vector2d(140.0, 190.0)));
}

/**
 * `<use>` of an inline `<svg viewBox="...">`: the instance viewport takes the use's size and the
 * viewBox maps into it with preserveAspectRatio (xMidYMid meet). Mirrors resvg
 * `structure/use/xlink-to-svg-element-with-viewBox.svg`.
 */
TEST_F(RenderingContextTest, UseOfInlineSvgWithViewBoxScalesContent) {
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 200 200">
      <defs>
        <svg id="inner" viewBox="0 0 200 200">
          <circle cx="100" cy="100" r="80" fill="green"/>
        </svg>
      </defs>
      <use href="#inner" width="100" height="150"/>
    </svg>
  )svg");

  RenderingContext ctx(document.registry());
  ctx.instantiateRenderTree(false, warningSink_);

  const RenderingInstanceComponent* instance =
      findShadowInstance(document.registry(), document.querySelector("#inner")->entityHandle());
  ASSERT_THAT(instance, NotNull());

  ASSERT_THAT(instance->clipRect, Optional(Box2d(Vector2d(0.0, -50.0), Vector2d(200.0, 250.0))));

  // viewBox 200x200 into 100x150 with xMidYMid meet: scale 0.5, centered vertically (+25 on y).
  EXPECT_THAT(instance->worldFromEntityTransform,
              TransformEq(Transform2d::Scale({0.5, 0.5}) * Transform2d::Translate({0.0, 25.0})));
  EXPECT_THAT(instance->worldFromEntityTransform.transformBox(*instance->clipRect),
              BoxEq(Vector2d(0.0, 0.0), Vector2d(100.0, 150.0)));
}

/**
 * `<use>` of an inline `<svg>` with no size of its own: the use's width/height define the clip
 * viewport and content renders unscaled. Mirrors resvg
 * `structure/use/xlink-to-svg-element-with-width-height-on-use.svg`.
 */
TEST_F(RenderingContextTest, UseOfInlineSvgSizeFromUseOnly) {
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 200 200">
      <defs>
        <svg id="inner">
          <circle cx="100" cy="100" r="80" fill="green"/>
        </svg>
      </defs>
      <use href="#inner" width="100" height="150"/>
    </svg>
  )svg");

  RenderingContext ctx(document.registry());
  ctx.instantiateRenderTree(false, warningSink_);

  const RenderingInstanceComponent* instance =
      findShadowInstance(document.registry(), document.querySelector("#inner")->entityHandle());
  ASSERT_THAT(instance, NotNull());

  EXPECT_THAT(instance->clipRect, Optional(Box2d(Vector2d(0.0, 0.0), Vector2d(100.0, 150.0))));
  EXPECT_THAT(instance->worldFromEntityTransform, TransformEq(Transform2d()));
}

/**
 * Nested `<use>` chain: `use1 -> use2 -> <svg>`. The inner use's `height` overrides the svg's,
 * while the outer use's `width` has no effect (its target is a `<use>`, which does not establish
 * a viewport). Mirrors resvg
 * `structure/use/nested-xlink-to-svg-element-with-rect-and-size.svg`.
 */
TEST_F(RenderingContextTest, NestedUseOfUseOfInlineSvgIgnoresOuterUseSize) {
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 200 200">
      <defs>
        <svg id="inner" x="40" y="40" width="80" height="80">
          <circle cx="100" cy="100" r="120" fill="green"/>
        </svg>
        <use id="use2" href="#inner" height="100"/>
      </defs>
      <use id="use1" href="#use2" width="200"/>
    </svg>
  )svg");

  RenderingContext ctx(document.registry());
  ctx.instantiateRenderTree(false, warningSink_);

  const RenderingInstanceComponent* instance =
      findShadowInstance(document.registry(), document.querySelector("#inner")->entityHandle());
  ASSERT_THAT(instance, NotNull());

  // Width stays 80 (from the svg), height 100 (from use2); use1's width="200" is ignored.
  ASSERT_THAT(instance->clipRect, Optional(Box2d::FromXYWH(0.0, 0.0, 80.0, 100.0)));
  EXPECT_THAT(instance->worldFromEntityTransform,
              TransformEq(Transform2d::Translate({40.0, 40.0})));
  EXPECT_THAT(instance->worldFromEntityTransform.transformBox(*instance->clipRect),
              BoxEq(Vector2d(40.0, 40.0), Vector2d(120.0, 140.0)));
}

/**
 * A descendant selector must keep matching through shadow-entity parents. Regression test:
 * ShadowedElementAdapter::parentElement() looked up ElementTypeComponent on the raw tree entity,
 * so a shadow entity whose parent was also a shadow entity appeared parentless (matching `:root`
 * and breaking descendant combinators; the UA rule `svg:not(:root) { overflow: hidden }` also
 * failed to clip nested `<use>` -> `<svg>` viewports).
 */
TEST_F(RenderingContextTest, ShadowTreeDescendantSelectorMatchesThroughShadowParents) {
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 200 200">
      <style>g rect { fill: rgb(1, 2, 3); }</style>
      <defs>
        <g id="template"><rect id="r" width="10" height="10"/></g>
      </defs>
      <use href="#template"/>
    </svg>
  )svg");

  RenderingContext ctx(document.registry());
  ctx.instantiateRenderTree(false, warningSink_);

  // The shadow rect's parent is the shadow <g>: the `g rect` selector only matches if ancestor
  // traversal resolves shadow entities to their light data entities.
  const RenderingInstanceComponent* instance =
      findShadowInstance(document.registry(), document.querySelector("#r")->entityHandle());
  ASSERT_THAT(instance, NotNull());

  const auto& style = instance->styleHandle(document.registry()).get<ComputedStyleComponent>();
  ASSERT_THAT(style.properties(), NotNull());
  EXPECT_EQ(style.properties()->fill.get().value(),
            PaintServer(PaintServer::Solid(css::Color(css::RGBA(1, 2, 3, 0xFF)))));
}

TEST_F(RenderingContextTest, FilterElement) {
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <defs>
        <filter id="blur">
          <feGaussianBlur stdDeviation="5"/>
        </filter>
      </defs>
      <rect width="80" height="80" fill="red" filter="url(#blur)"/>
    </svg>
  )svg");

  RenderingContext ctx(document.registry());
  ctx.instantiateRenderTree(false, warningSink_);
}

TEST_F(RenderingContextTest, DisplayNoneNotIntersectable) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <rect x="0" y="0" width="100" height="100" fill="red" style="display: none"/>
    </svg>
  )");

  RenderingContext ctx(document.registry());
  ctx.instantiateRenderTree(false, warningSink_);

  Entity hit = ctx.findIntersecting(Vector2d(50, 50));
  EXPECT_TRUE(hit == entt::null);
}

TEST_F(RenderingContextTest, RectIntersection) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 200 200">
      <rect x="50" y="50" width="100" height="100" fill="blue"/>
    </svg>
  )");

  RenderingContext ctx(document.registry());
  ctx.instantiateRenderTree(false, warningSink_);

  std::vector<Entity> hits = ctx.findIntersectingRect(Box2d(Vector2d(60, 60), Vector2d(80, 80)));
  EXPECT_THAT(hits.size(), Gt(0u));
}

TEST_F(RenderingContextTest, MaskElement) {
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <defs>
        <mask id="m">
          <rect width="50" height="50" fill="white"/>
        </mask>
      </defs>
      <rect width="100" height="100" fill="red" mask="url(#m)"/>
    </svg>
  )svg");

  RenderingContext ctx(document.registry());
  ctx.instantiateRenderTree(false, warningSink_);
}

TEST_F(RenderingContextTest, PointerEventsBoundingBoxHitsWithoutPaint) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <rect id="r" x="10" y="10" width="80" height="80"
            fill="none" stroke="none" pointer-events="bounding-box"/>
    </svg>
  )");

  RenderingContext ctx(document.registry());
  const Entity rectEntity = document.querySelector("#r")->unsafeEntityHandle().entity();
  EXPECT_EQ(ctx.findIntersecting(Vector2d(50, 50)), rectEntity);
}

TEST_F(RenderingContextTest, PointerEventsAutoUsesVisiblePaintedSemantics) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <rect id="painted" x="10" y="10" width="35" height="80" fill="red"
            pointer-events="auto"/>
      <rect x="55" y="10" width="35" height="80" fill="none" stroke="none"
            pointer-events="auto"/>
    </svg>
  )");

  RenderingContext ctx(document.registry());
  const Entity paintedEntity = document.querySelector("#painted")->unsafeEntityHandle().entity();
  EXPECT_EQ(ctx.findIntersecting(Vector2d(25, 50)), paintedEntity);
  EXPECT_TRUE(ctx.findIntersecting(Vector2d(75, 50)) == entt::null);
}

TEST_F(RenderingContextTest, PointerEventsVisibleFillHitsTransparentFill) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <rect id="r" x="10" y="10" width="80" height="80"
            fill="red" fill-opacity="0" stroke="none" pointer-events="visibleFill"/>
    </svg>
  )");

  RenderingContext ctx(document.registry());
  const Entity rectEntity = document.querySelector("#r")->unsafeEntityHandle().entity();
  EXPECT_EQ(ctx.findIntersecting(Vector2d(50, 50)), rectEntity);
}

TEST_F(RenderingContextTest, PointerEventsPaintedRequiresVisiblePaint) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <rect x="10" y="10" width="80" height="80"
            fill="none" stroke="none" pointer-events="painted"/>
    </svg>
  )");

  RenderingContext ctx(document.registry());
  EXPECT_TRUE(ctx.findIntersecting(Vector2d(50, 50)) == entt::null);
}

TEST_F(RenderingContextTest, PointerEventsVisibleStrokeRequiresVisibility) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <rect x="10" y="10" width="80" height="80"
            fill="none" stroke="black" stroke-width="20"
            visibility="hidden" pointer-events="visibleStroke"/>
    </svg>
  )");

  RenderingContext ctx(document.registry());
  EXPECT_TRUE(ctx.findIntersecting(Vector2d(15, 50)) == entt::null);
}

TEST_F(RenderingContextTest, PointerEventsStrokeHitsHiddenStrokeGeometry) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <rect id="r" x="10" y="10" width="80" height="80"
            fill="none" stroke="black" stroke-width="20"
            visibility="hidden" pointer-events="stroke"/>
    </svg>
  )");

  RenderingContext ctx(document.registry());
  const Entity rectEntity = document.querySelector("#r")->unsafeEntityHandle().entity();
  EXPECT_EQ(ctx.findIntersecting(Vector2d(15, 50)), rectEntity);
  EXPECT_TRUE(ctx.findIntersecting(Vector2d(50, 50)) == entt::null);
}

TEST_F(RenderingContextTest, StrokeHitAreaEndsAtThePaintedEdge) {
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 200 100">
      <circle id="circle" cx="32" cy="32" r="1" fill="none" stroke="black" stroke-width="40"
              stroke-linejoin="round"/>
      <line id="line" x1="70" y1="20" x2="110" y2="20" stroke="black" stroke-width="10"/>
      <path id="curve" d="M 130 20 Q 160 80 190 20" fill="none" stroke="black" stroke-width="10"/>
      <line id="scaled" x1="35" y1="40" x2="55" y2="40" stroke="black" stroke-width="5"
            transform="scale(2)"/>
    </svg>
  )svg");

  RenderingContext ctx(document.registry());
  const auto entity = [&](std::string_view selector) {
    return document.querySelector(selector)->unsafeEntityHandle().entity();
  };
  EXPECT_THAT(ctx.findIntersecting(Vector2d(51.9, 32)), Eq(entity("#circle")));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(53.1, 32)), Eq(Entity(entt::null)));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(57, 32)), Eq(Entity(entt::null)));

  EXPECT_THAT(ctx.findIntersecting(Vector2d(90, 24.9)), Eq(entity("#line")));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(90, 25.1)), Eq(Entity(entt::null)));

  // The curve's lowest point is (160, 50).
  EXPECT_THAT(ctx.findIntersecting(Vector2d(160, 54.8)), Eq(entity("#curve")));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(160, 55.2)), Eq(Entity(entt::null)));

  EXPECT_THAT(ctx.findIntersecting(Vector2d(90, 84.9)), Eq(entity("#scaled")));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(90, 85.1)), Eq(Entity(entt::null)));
}

TEST_F(RenderingContextTest, StrokeHitAreaFollowsCapsAndJoins) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 200 100">
      <rect id="miter" x="20" y="20" width="60" height="60" fill="none" stroke="black"
            stroke-width="20"/>
      <rect id="round" x="120" y="20" width="60" height="60" fill="none" stroke="black"
            stroke-width="20" stroke-linejoin="round"/>
      <line id="butt" x1="40" y1="50" x2="60" y2="50" stroke="black" stroke-width="10"/>
      <line id="square" x1="140" y1="50" x2="160" y2="50" stroke="black" stroke-width="10"
            stroke-linecap="square"/>
    </svg>
  )");

  RenderingContext ctx(document.registry());
  const auto entity = [&](std::string_view selector) {
    return document.querySelector(selector)->unsafeEntityHandle().entity();
  };
  // The outer corner is painted only by the miter join.
  EXPECT_THAT(ctx.findIntersecting(Vector2d(10.5, 10.5)), Eq(entity("#miter")));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(110.5, 10.5)), Eq(Entity(entt::null)));

  EXPECT_THAT(ctx.findIntersecting(Vector2d(59, 50)), Eq(entity("#butt")));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(61, 50)), Eq(Entity(entt::null)));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(164.5, 54.5)), Eq(entity("#square")));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(165.5, 50)), Eq(Entity(entt::null)));
}

TEST_F(RenderingContextTest, StrokeHitAreaOfWideStrokeOnSmallCircle) {
  for (const double strokeWidth : {20.0, 40.0}) {
    SCOPED_TRACE(strokeWidth);
    auto document = ParseSVG(R"svg(
      <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 64 64">
        <circle id="c" cx="32" cy="32" r="1" fill="none" stroke="black" stroke-width=")svg" +
                             std::to_string(strokeWidth) + R"svg("/>
      </svg>
    )svg");
    RenderingContext ctx(document.registry());
    const Entity circle = document.querySelector("#c")->unsafeEntityHandle().entity();
    const double radius = 1.0 + strokeWidth / 2.0;
    for (const Vector2d& diagonal :
         {Vector2d(1, 1), Vector2d(1, -1), Vector2d(-1, 1), Vector2d(-1, -1)}) {
      SCOPED_TRACE(testing::PrintToString(diagonal));
      const Vector2d center(32, 32);
      const Vector2d direction = diagonal.normalize();
      EXPECT_THAT(ctx.findIntersecting(center + direction * (radius - 0.2)), Eq(circle));
      EXPECT_THAT(ctx.findIntersecting(center + direction * (radius + 0.2)),
                  Eq(Entity(entt::null)));
      EXPECT_THAT(ctx.findIntersecting(center + diagonal * 10.0),
                  Eq(strokeWidth == 40.0 ? circle : Entity(entt::null)));
    }
  }
}

TEST_F(RenderingContextTest, StrokeHitAreaOfGentleCurveReachesThePaintedEdge) {
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <path id="p" d="M 0 0 C 25 30 75 30 100 0" fill="none" stroke="black" stroke-width="20"
            stroke-miterlimit="2"/>
    </svg>
  )svg");
  RenderingContext ctx(document.registry());
  const Entity curve = document.querySelector("#p")->unsafeEntityHandle().entity();
  // The curve's lowest point is (50, 22.5).
  EXPECT_THAT(ctx.findIntersecting(Vector2d(50, 32.4)), Eq(curve));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(50, 32.6)), Eq(Entity(entt::null)));
}

TEST_F(RenderingContextTest, StrokeHitAreaIsNotCutByTheShapeBounds) {
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 400 200">
      <line id="scaled" x1="30" y1="20" x2="60" y2="20" stroke="black" stroke-width="10"
            transform="scale(4)"/>
      <path id="miter" d="M 20 80 L 36 20 L 52 80" fill="none" stroke="black" stroke-width="10"/>
    </svg>
  )svg");
  RenderingContext ctx(document.registry());
  const auto entity = [&](std::string_view selector) {
    return document.querySelector(selector)->unsafeEntityHandle().entity();
  };
  EXPECT_THAT(ctx.findIntersecting(Vector2d(180, 99.5)), Eq(entity("#scaled")));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(180, 100.5)), Eq(Entity(entt::null)));

  // The miter tip is at y = 0.59.
  EXPECT_THAT(ctx.findIntersecting(Vector2d(36, 5)), Eq(entity("#miter")));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(36, 0.4)), Eq(Entity(entt::null)));
}

TEST_F(RenderingContextTest, StrokeHitAreaOfLongPathKeepsItsJoinsAndCaps) {
  // A comb of teeth above y = 100, closed through y = 180, and its open copy 200 units below.
  std::string comb = "M 10 10";
  for (int i = 1; i < 5000; ++i) {
    comb += " L " + std::to_string(10 + i * 0.036) + (i % 2 == 1 ? " 100" : " 90");
  }
  comb += " L 190 180 L 10 180";
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 200 400" fill="none" stroke="black"
         stroke-width="10">
      <path id="closed" d=")svg" +
                           comb + R"svg( Z"/>
      <path id="open" transform="translate(0 200)" d=")svg" +
                           comb + R"svg("/>
    </svg>
  )svg");
  RenderingContext ctx(document.registry());
  const Entity closed = document.querySelector("#closed")->unsafeEntityHandle().entity();
  const Entity open = document.querySelector("#open")->unsafeEntityHandle().entity();
  const Entity none = entt::null;
  // Mitered corners.
  EXPECT_THAT(ctx.findIntersecting(Vector2d(194.5, 184.5)), Eq(closed));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(5.5, 184.5)), Eq(closed));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(194.5, 384.5)), Eq(open));
  // The open copy ends in a butt cap at (10, 380) and has no line along x = 10.
  EXPECT_THAT(ctx.findIntersecting(Vector2d(10.5, 384.5)), Eq(open));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(9.5, 384.5)), Eq(none));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(6, 150)), Eq(closed));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(6, 350)), Eq(none));
}

TEST_F(RenderingContextTest, StrokeHitAreaOfZeroLengthSubpathsIsTheirCaps) {
  for (const std::string_view data :
       {"M 50 50 Z", "M 50 50 L 50 50", "M 20 20 Z M 50 50 Z", "M 0 0 L 5 0 M 50 50 Z"}) {
    const auto hitsAt = [&](std::string_view cap, const Vector2d& point) {
      auto document = ParseSVG(R"svg(
        <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100" fill="none" stroke="black"
             stroke-width="20">)svg" +
                               ("<path d=\"" + std::string(data) + "\" stroke-linecap=\"" +
                                std::string(cap) + "\"/></svg>"));
      return RenderingContext(document.registry()).findIntersecting(point) != entt::null;
    };
    SCOPED_TRACE(data);
    const Vector2d corner(59, 59);
    const Vector2d side(59, 50);
    const Vector2d outside(61, 50);
    EXPECT_THAT(hitsAt("square", corner), testing::IsTrue());
    EXPECT_THAT(hitsAt("square", outside), testing::IsFalse());
    EXPECT_THAT(hitsAt("round", side), testing::IsTrue());
    EXPECT_THAT(hitsAt("round", corner), testing::IsFalse());
    EXPECT_THAT(hitsAt("butt", Vector2d(50, 50)), testing::IsFalse());
  }
}

/// The hit area of a fill ends at its edge, also when a transform scales it up.
TEST_F(RenderingContextTest, FillHitAreaEndsAtItsEdgeAtAnyScale) {
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 800 400">
      <path id="notch" d="M 1 1 H 3 V 2 H 2 V 3 H 1 Z" transform="scale(100)"/>
      <path id="thin" d="M 4 1 L 6 3 L 6.02 3 L 4.02 1 Z" transform="scale(100)"/>
      <path id="small" d="M 700 100 H 720 V 110 H 710 V 120 H 700 Z"/>
    </svg>
  )svg");

  RenderingContext ctx(document.registry());
  const auto entity = [&](std::string_view selector) {
    return document.querySelector(selector)->unsafeEntityHandle().entity();
  };
  const Entity none = entt::null;
  EXPECT_THAT(ctx.findIntersecting(Vector2d(250, 199.9)), Eq(entity("#notch")));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(250, 200)), Eq(entity("#notch"))) << "on the edge";
  EXPECT_THAT(ctx.findIntersecting(Vector2d(200, 200)), Eq(entity("#notch"))) << "on the corner";
  EXPECT_THAT(ctx.findIntersecting(Vector2d(250, 200.1)), Eq(none));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(250, 205)), Eq(none));

  // This fill is 2 wide along the x-axis.
  EXPECT_THAT(ctx.findIntersecting(Vector2d(501, 200)), Eq(entity("#thin")));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(500, 200)), Eq(entity("#thin"))) << "on the edge";
  EXPECT_THAT(ctx.findIntersecting(Vector2d(499, 200)), Eq(none));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(503, 200)), Eq(none));

  EXPECT_THAT(ctx.findIntersecting(Vector2d(715, 109.95)), Eq(entity("#small")));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(715, 110.05)), Eq(none));
}

/// The hit area also ends at the edge if a transform scales a long path up in one direction only.
TEST_F(RenderingContextTest, FillHitAreaEndsAtItsEdgeUnderUnevenScale) {
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 200 200">
      <path id="notch" d="M 0 0 H 10000 V 0.5 H 5000 V 1 H 0 Z" transform="scale(0.01 100)"/>
      <path id="flat" d="M 0 0 H 10000 V 0.5 H 5000 V 1 H 0 Z" transform="translate(0 150) scale(0.01 0)"/>
    </svg>
  )svg");

  RenderingContext ctx(document.registry());
  const Entity notch = document.querySelector("#notch")->unsafeEntityHandle().entity();
  EXPECT_THAT(ctx.findIntersecting(Vector2d(75, 49.9)), Eq(notch));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(75, 50)), Eq(notch)) << "on the edge";
  EXPECT_THAT(ctx.findIntersecting(Vector2d(75, 50.1)), Eq(Entity(entt::null)));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(75, 55)), Eq(Entity(entt::null)));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(50.1, 75)), Eq(Entity(entt::null)));

  // A transform without an inverse leaves no area to hit.
  EXPECT_THAT(ctx.findIntersecting(Vector2d(25, 150)), Eq(Entity(entt::null)));
}

/// A line has no area to fill, so without a stroke not even its center is hit.
TEST_F(RenderingContextTest, FillWithoutAreaIsNotHit) {
  for (const std::string_view shape :
       {R"(<line x1="1" y1="1" x2="3" y2="3"/>)", R"(<line x1="1" y1="2" x2="3" y2="2"/>)",
        R"(<path d="M 1 1 L 3 3 L 1 1 Z"/>)", R"(<polyline points="1,1 2,2 3,3"/>)",
        R"(<path d="M 1 1 Q 2 2 3 3"/>)", R"(<path d="M 2 2 Z"/>)"}) {
    for (const std::string_view scale : {"1", "100"}) {
      SCOPED_TRACE(std::string(shape) + " scale " + std::string(scale));
      auto document = ParseSVG(R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 400 400">)"
                               R"(<g transform="scale()" +
                               std::string(scale) + ")\">" + std::string(shape) + "</g></svg>");
      RenderingContext ctx(document.registry());
      const double factor = scale == "1" ? 1.0 : 100.0;
      EXPECT_THAT(ctx.findIntersecting(Vector2d(2, 2) * factor), Eq(Entity(entt::null)));
      EXPECT_THAT(ctx.findIntersecting(Vector2d(2, 2.05) * factor), Eq(Entity(entt::null)));
    }
  }
}

/// A line next to an area does not hide it, and where contours cancel each other there is none.
TEST_F(RenderingContextTest, FillHitOnAnEdgeNeedsAreaBesideIt) {
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 200 100">
      <path id="spike" d="M 10 10 H 30 V 30 H 60 H 30 V 50 H 10 Z"/>
      <path id="canceled" fill-rule="evenodd" d="M 110 10 H 150 V 50 H 110 Z M 110 10 H 150 V 50 H 110 Z"/>
    </svg>
  )svg");

  RenderingContext ctx(document.registry());
  const Entity spike = document.querySelector("#spike")->unsafeEntityHandle().entity();
  EXPECT_THAT(ctx.findIntersecting(Vector2d(30, 20)), Eq(spike));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(30, 30)), Eq(spike));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(45, 30)), Eq(Entity(entt::null)));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(130, 30)), Eq(Entity(entt::null)));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(130, 10)), Eq(Entity(entt::null)));
}

/// With a tolerance, as in the editor, a very thin fill is hit from a little further away. This
/// never exceeds the tolerance.
TEST_F(RenderingContextTest, StrokeToleranceAlsoFindsThinFills) {
  const Path line = PathBuilder().moveTo({1, 1}).lineTo({3, 3}).build();
  for (const double scale : {1.0, 100.0}) {
    SCOPED_TRACE(scale);
    RenderingContext::HitGeometry geometry;
    geometry.testFill = true;
    geometry.documentBounds = Box2d({0, 0}, {400, 400});
    geometry.entityFromDocumentTransform = Transform2d::Scale(1.0 / scale);
    const auto hits = [&](double distance, double tolerance) {
      const double offset = distance * std::sqrt(0.5);
      StrokeHitBudget budget;
      return geometry.contains(Vector2d(2 * scale + offset, 2 * scale - offset), &line, tolerance,
                               budget);
    };
    const double reach = std::min(2.0, 0.1 * scale);
    EXPECT_THAT(hits(0.0, 0.0), testing::IsFalse());
    EXPECT_THAT(hits(0.0, 2.0), testing::IsTrue());
    EXPECT_THAT(hits(0.9 * reach, 2.0), testing::IsTrue());
    EXPECT_THAT(hits(1.1 * reach, 2.0), testing::IsFalse());
  }
}

TEST_F(RenderingContextTest, StrokeHitAgreesWithTinyRectangleQuery) {
  struct TestCase {
    std::string shape;
    Vector2d inside;
    Vector2d outside;
  };
  const TestCase kCases[] = {
      // A wide stroke.
      {R"svg(<path d="M 60 100 H 140" stroke-width="60"/>)svg", {100, 129.5}, {100, 130.5}},
      // A long miter, whose tip is at y = 39.75, and the same corner beveled at its limit.
      {R"svg(<path d="M 90 190 L 100 90 L 110 190" stroke-width="10" stroke-miterlimit="20"/>)svg",
       {100, 42},
       {100, 39}},
      {R"svg(<path d="M 90 190 L 100 90 L 110 190" stroke-width="10" stroke-miterlimit="4"/>)svg",
       {100, 90},
       {100, 85}},
      // Subpaths without length.
      {R"svg(<path d="M 100 100 L 100 100" stroke-width="60" stroke-linecap="square"/>)svg",
       {129.5, 129.5},
       {130.5, 100}},
      {R"svg(<path d="M 100 100 L 100 100" stroke-width="60" stroke-linecap="round"/>)svg",
       {129, 100},
       {129, 129}},
      {R"svg(<path d="M 100 100 Z" stroke-width="60" stroke-linecap="square"/>)svg",
       {129.5, 129.5},
       {130.5, 100}},
      {R"svg(<path d="M 100 100 Z" stroke-width="60" stroke-linecap="round"/>)svg",
       {129, 100},
       {129, 129}},
      // Strokes that a transform scales.
      {R"svg(<path d="M 6 10 H 14" stroke-width="4" transform="scale(10)"/>)svg",
       {100, 119.5},
       {100, 120.5}},
      {R"svg(<path d="M 2 2 L 2 2" stroke-width="1.2" stroke-linecap="round" transform="scale(50)"/>)svg",
       {129, 100},
       {131, 100}},
  };
  for (const TestCase& testCase : kCases) {
    SCOPED_TRACE(testCase.shape);
    auto document = ParseSVG(
        R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 200 200" fill="none" stroke="black">)" +
        testCase.shape + "</svg>");
    RenderingContext ctx(document.registry());
    const Entity path = document.querySelector("path")->unsafeEntityHandle().entity();
    const auto rectangleHits = [&](const Vector2d& point) {
      RectQueryBudget budget;
      return ctx.matchesRect(path, Box2d(point, point + Vector2d(1e-3, 1e-3)), Transform2d(),
                             RectMatch::Intersects, budget);
    };
    EXPECT_THAT(ctx.findIntersecting(testCase.inside), Eq(path));
    EXPECT_THAT(rectangleHits(testCase.inside), testing::IsTrue());
    EXPECT_THAT(ctx.findIntersecting(testCase.outside), Eq(Entity(entt::null)));
    EXPECT_THAT(rectangleHits(testCase.outside), testing::IsFalse());
  }
}

/// The stroke is hit in the gaps of a dash pattern too, on a line and on a subpath of one point.
TEST_F(RenderingContextTest, StrokeHitIgnoresDashes) {
  for (const std::string_view shape :
       {R"(<path d="M 50 50 Z" stroke-dasharray="1 1" stroke-dashoffset="1.5"/>)",
        R"(<path d="M 50 50 H 80" stroke-dasharray="1 50" stroke-dashoffset="2"/>)",
        R"(<path d="M 10 50 L 20 50" stroke-dasharray="1 100" stroke-dashoffset="50"/>)"}) {
    SCOPED_TRACE(shape);
    auto document = ParseSVG(R"svg(
      <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100" fill="none" stroke="black"
           stroke-width="20" stroke-linecap="square">)svg" +
                             std::string(shape) + "</svg>");
    RenderingContext ctx(document.registry());
    const Entity path = document.querySelector("path")->unsafeEntityHandle().entity();
    const bool isShortLine = shape.find("M 10 50") != std::string_view::npos;
    const Vector2d inside = isShortLine ? Vector2d(15, 50) : Vector2d(41, 41);
    const Vector2d outside = isShortLine ? Vector2d(15, 65) : Vector2d(39, 50);
    EXPECT_THAT(ctx.findIntersecting(inside), Eq(path));
    EXPECT_THAT(ctx.findIntersecting(outside), Eq(Entity(entt::null)));
    RectQueryBudget budget;
    EXPECT_THAT(ctx.matchesRect(path, Box2d(inside, inside + Vector2d(1e-3, 1e-3)), Transform2d(),
                                RectMatch::Intersects, budget),
                testing::IsTrue());
  }
}

/// A positive-length degenerate segment whose valid empty outline has no ink does not fall back to
/// segment bounds or exhaust the shared rectangle-query budget for subsequent elements.
TEST_F(RenderingContextTest, ValidEmptyStrokeOutlineDoesNotFallbackOrSpendMaxBudget) {
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100" fill="none" stroke="black"
         stroke-width="10" stroke-linecap="butt">
      <path id="degenerate" d="M 10 50 L 10.00000000001 50"/>
      <path id="diagonal" d="M 30 30 L 70 70"/>
    </svg>
  )svg");
  RenderingContext ctx(document.registry());
  const Entity degenerate = document.querySelector("#degenerate")->unsafeEntityHandle().entity();
  const Entity diagonal = document.querySelector("#diagonal")->unsafeEntityHandle().entity();

  RectQueryBudget budget;
  EXPECT_THAT(ctx.matchesRect(degenerate, Box2d({9, 49}, {11, 51}), Transform2d(),
                              RectMatch::Intersects, budget),
              testing::IsFalse());
  EXPECT_THAT(budget.strokes.spent(), testing::IsFalse());
  // Corner (30, 70) lies inside the diagonal's segment bbox, but outside its exact stroke outline.
  EXPECT_THAT(ctx.matchesRect(diagonal, Box2d({29, 69}, {31, 71}), Transform2d(),
                              RectMatch::Intersects, budget),
              testing::IsFalse());
}

TEST_F(RenderingContextTest, PointerEventsHitUnpaintedStrokeUnlessPaintIsRequired) {
  const auto hitsAt = [this](std::string_view pointerEvents, const Vector2d& point) {
    auto document = ParseSVG(R"svg(
      <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
        <rect x="20" y="20" width="60" height="60" fill="none" stroke="none" stroke-width="20"
              pointer-events=")svg" +
                             std::string(pointerEvents) + R"svg("/>
      </svg>
    )svg");
    return RenderingContext(document.registry()).findIntersecting(point) != entt::null;
  };
  const Vector2d stroke(11, 50);
  const Vector2d outside(9, 50);
  for (const std::string_view keyword : {"visibleStroke", "visible", "stroke", "all"}) {
    SCOPED_TRACE(keyword);
    EXPECT_THAT(hitsAt(keyword, stroke), testing::IsTrue());
    EXPECT_THAT(hitsAt(keyword, outside), testing::IsFalse());
    EXPECT_THAT(hitsAt(keyword, Vector2d(50, 50)),
                Eq(keyword == std::string_view("visible") || keyword == std::string_view("all")));
  }
  for (const std::string_view keyword : {"auto", "visiblePainted", "painted"}) {
    SCOPED_TRACE(keyword);
    EXPECT_THAT(hitsAt(keyword, stroke), testing::IsFalse());
  }
}

TEST_F(RenderingContextTest, StrokeToleranceDoesNotExtendTheFill) {
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 400 400">
      <rect id="r" x="1" y="1" width="1" height="1" transform="scale(100)"/>
    </svg>
  )svg");
  RenderingContext ctx(document.registry());
  const Entity rect = document.querySelector("#r")->unsafeEntityHandle().entity();
  EXPECT_THAT(ctx.findIntersecting(Vector2d(101, 150), HitTestMode::EditorSelection, 8.0),
              Eq(rect));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(95, 150), HitTestMode::EditorSelection, 8.0),
              Eq(Entity(entt::null)));
}

TEST_F(RenderingContextTest, HitTestClipPathRespectsDocumentSpaceWithViewBoxScale) {
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" width="200" height="200" viewBox="0 0 100 100">
      <defs>
        <clipPath id="half">
          <rect x="0" y="0" width="50" height="100"/>
        </clipPath>
      </defs>
      <rect id="r" x="0" y="0" width="100" height="100" fill="black" clip-path="url(#half)"/>
    </svg>
  )svg");
  RenderingContext ctx(document.registry());
  const Entity rect = document.querySelector("#r")->unsafeEntityHandle().entity();
  EXPECT_THAT(ctx.findIntersecting(Vector2d(25, 25)), Eq(rect));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(75, 25)), Eq(Entity(entt::null)));
}

TEST_F(RenderingContextTest, HitTestSucceedsAtMaximumElementDepth256) {
  std::string svg = R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">)svg";
  for (int i = 0; i < 254; ++i) {
    svg += "<g>";
  }
  svg += R"svg(<rect id="r" x="10" y="10" width="80" height="80" fill="black"/>)svg";
  for (int i = 0; i < 254; ++i) {
    svg += "</g>";
  }
  svg += "</svg>";
  auto document = ParseSVG(svg);
  RenderingContext ctx(document.registry());
  const Entity rect = document.querySelector("#r")->unsafeEntityHandle().entity();
  EXPECT_THAT(ctx.findIntersecting(Vector2d(50, 50)), Eq(rect));
}

TEST_F(RenderingContextTest, InvalidStrokeToleranceCountsAsZero) {
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <line id="l" x1="10" y1="50" x2="90" y2="50" stroke="black" stroke-width="10"/>
    </svg>
  )svg");
  RenderingContext ctx(document.registry());
  const Entity line = document.querySelector("#l")->unsafeEntityHandle().entity();
  EXPECT_THAT(ctx.findIntersecting(Vector2d(50, 56), HitTestMode::EditorSelection, 2.0), Eq(line));
  for (const double tolerance :
       {-2.0, std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity()}) {
    SCOPED_TRACE(tolerance);
    EXPECT_THAT(ctx.findIntersecting(Vector2d(50, 54), HitTestMode::EditorSelection, tolerance),
                Eq(line));
    EXPECT_THAT(ctx.findIntersecting(Vector2d(50, 56), HitTestMode::EditorSelection, tolerance),
                Eq(Entity(entt::null)));
  }
}

TEST_F(RenderingContextTest, StrokeToleranceIsADistanceInTheDocument) {
  struct TestCase {
    std::string line;
    std::vector<Vector2d> hits;    // 1.9 units outside the painted stroke.
    std::vector<Vector2d> misses;  // 2.1 units outside it.
  };
  const TestCase kCases[] = {
      // Paints x from 100 to 300 and y from 45 to 55.
      {R"svg(x1="1" y1="50" x2="3" y2="50" stroke-width="10" transform="scale(100 1)")svg",
       {{200, 43.1}, {200, 56.9}, {98.1, 50}, {301.9, 50}},
       {{200, 42.9}, {200, 57.1}, {97.9, 50}, {302.1, 50}}},
      // The same area, mirrored.
      {R"svg(x1="1" y1="50" x2="3" y2="50" stroke-width="10" transform="matrix(-100 0 0 1 400 0)")svg",
       {{200, 43.1}, {200, 56.9}, {98.1, 50}, {301.9, 50}},
       {{200, 42.9}, {200, 57.1}, {97.9, 50}, {302.1, 50}}},
      // Paints y from 100 to 200, and x - y from 95 to 105.
      {R"svg(x1="100" y1="100" x2="100" y2="200" stroke-width="10" transform="skewX(45)")svg",
       {{256.343, 148.657}, {243.657, 151.343}, {300, 201.9}},
       {{256.485, 148.515}, {243.515, 151.485}, {300, 202.1}}},
      // Paints x from 196 to 204 and y from 100 to 200.
      {R"svg(x1="25" y1="-50" x2="50" y2="-50" stroke-width="2" transform="rotate(90) scale(4)")svg",
       {{205.9, 150}, {194.1, 150}, {200, 201.9}},
       {{206.1, 150}, {193.9, 150}, {200, 202.1}}},
  };
  for (const TestCase& testCase : kCases) {
    SCOPED_TRACE(testCase.line);
    auto document = ParseSVG(
        R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 400 400"><line id="l" fill="none" stroke="black" )svg" +
        testCase.line + "/></svg>");
    RenderingContext ctx(document.registry());
    const Entity line = document.querySelector("#l")->unsafeEntityHandle().entity();
    for (const Vector2d& point : testCase.hits) {
      SCOPED_TRACE(point);
      EXPECT_THAT(ctx.findIntersecting(point, HitTestMode::EditorSelection, 2.0), Eq(line));
      EXPECT_THAT(ctx.findIntersecting(point, HitTestMode::EditorSelection),
                  Eq(Entity(entt::null)));
    }
    for (const Vector2d& point : testCase.misses) {
      SCOPED_TRACE(point);
      EXPECT_THAT(ctx.findIntersecting(point, HitTestMode::EditorSelection, 2.0),
                  Eq(Entity(entt::null)));
    }
  }
}

/// Returns the record of \p entity, or null.
const RenderingContext::HitRecord* FindRecord(
    const std::optional<std::vector<RenderingContext::HitRecord>>& records, Entity entity) {
  if (!records) {
    return nullptr;
  }
  const auto it = std::ranges::find(*records, entity, &RenderingContext::HitRecord::entity);
  return it != records->end() ? &*it : nullptr;
}

TEST_F(RenderingContextTest, StrokeHitOfFarPointDoesNotLookAtThePath) {
  std::string zigzag = "M 100 100";
  for (int i = 1; i <= 5000; ++i) {
    zigzag += " L " + std::to_string(100 + i * 0.02) + (i % 2 == 1 ? " 200" : " 100");
  }
  for (const std::string_view transform : {"scale(1)", "scale(3)", "scale(0.01 2)", "skewX(45)",
                                           "matrix(-2 0 0 2 0 0)", "rotate(30) scale(1 -4)"}) {
    SCOPED_TRACE(transform);
    auto document = ParseSVG(R"svg(
      <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 400 400">
        <path id="p" fill="none" stroke="black" stroke-width="4" d=")svg" +
                             zigzag + R"svg(" transform=")svg" + std::string(transform) +
                             R"svg("/>
      </svg>
    )svg");
    RenderingContext ctx(document.registry());
    const auto records = ctx.captureHitGeometry();
    const RenderingContext::HitRecord* found =
        FindRecord(records, document.querySelector("#p")->unsafeEntityHandle().entity());
    ASSERT_THAT(found, NotNull());
    const RenderingContext::HitRecord& record = *found;
    const Transform2d documentFromEntity = record.geometry.entityFromDocumentTransform.inverse();

    // The path is 100 units wide and high. The miter limit of 4 lets the stroke reach 10 units.
    for (const Vector2d& farPoint : {Vector2d(150, 0), Vector2d(150, 300), Vector2d(0, 150),
                                     Vector2d(500, 150), Vector2d(0, 0), Vector2d(500, 300)}) {
      SCOPED_TRACE(farPoint);
      const Vector2d point = documentFromEntity.transformPosition(farPoint);
      for (const double tolerance : {0.0, 0.5}) {
        SCOPED_TRACE(tolerance);
        StrokeHitBudget budget;
        EXPECT_THAT(record.geometry.contains(point, &record.path, tolerance, budget),
                    testing::IsFalse());
        EXPECT_THAT(budget.visitedCommands(), Eq(0u));
      }
    }

    StrokeHitBudget budget;
    EXPECT_THAT(record.geometry.contains(documentFromEntity.transformPosition({150, 150}),
                                         &record.path, 0.0, budget),
                testing::IsTrue());
    EXPECT_THAT(budget.visitedCommands(), Eq(record.path.commands().size()));
  }
}

TEST_F(RenderingContextTest, StrokeHitReachesPastThePathBounds) {
  struct TestCase {
    std::string shape;
    Vector2d hit;   // In the space of the shape, outside the bounds of its path.
    Vector2d miss;  // The same.
    double tolerance;
  };
  const TestCase kCases[] = {
      // The path ends at y = 90, and its miter tip is at y = 39.75.
      {R"svg(d="M 90 190 L 100 90 L 110 190" stroke-miterlimit="20")svg", {100, 42}, {100, 39}, 0},
      // The stroke ends at y = 55, and the tolerance of 2 units at y = 57.
      {R"svg(d="M 10 50 H 90")svg", {50, 56.9}, {50, 57.1}, 2},
      // The end of a butt cap.
      {R"svg(d="M 50 10 V 90")svg", {50, 91.9}, {50, 92.1}, 2},
  };
  // None of these changes a distance along y, or the distance from a horizontal edge.
  for (const std::string_view transform :
       {"scale(1)", "scale(-1 1)", "scale(20 1)", "skewX(45)", "matrix(-1 0 1 1 0 0)"}) {
    SCOPED_TRACE(transform);
    for (const TestCase& testCase : kCases) {
      SCOPED_TRACE(testCase.shape);
      auto document = ParseSVG(
          R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 400 400"><path id="p" fill="none" stroke="black" stroke-width="10" )svg" +
          testCase.shape + " transform=\"" + std::string(transform) + "\"/></svg>");
      RenderingContext ctx(document.registry());
      const auto records = ctx.captureHitGeometry();
      const RenderingContext::HitRecord* found =
          FindRecord(records, document.querySelector("#p")->unsafeEntityHandle().entity());
      ASSERT_THAT(found, NotNull());
      const RenderingContext::HitRecord& record = *found;
      const auto hits = [&](const Vector2d& point) {
        StrokeHitBudget budget;
        return record.geometry.contains(
            record.geometry.entityFromDocumentTransform.inverse().transformPosition(point),
            &record.path, testCase.tolerance, budget);
      };
      EXPECT_THAT(hits(testCase.hit), testing::IsTrue());
      EXPECT_THAT(hits(testCase.miss), testing::IsFalse());
    }
  }
}

TEST_F(RenderingContextTest, StrokeHitWithoutFiniteReachLooksAtThePath) {
  constexpr double kInfinity = std::numeric_limits<double>::infinity();
  constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
  const Path path = PathBuilder().moveTo({20, 20}).lineTo({80, 20}).build();
  RenderingContext::HitGeometry geometry;
  geometry.testStroke = true;
  geometry.stroke.width = 10.0;
  geometry.pathBounds = path.bounds();
  const Vector2d farPoint(500, 500);
  const auto visitedCommands = [&](const RenderingContext::HitGeometry& testGeometry) {
    StrokeHitBudget budget;
    EXPECT_THAT(testGeometry.contains(farPoint, &path, 0.0, budget), testing::IsFalse());
    return budget.visitedCommands();
  };
  EXPECT_THAT(visitedCommands(geometry), Eq(0u));

  RenderingContext::HitGeometry infiniteMiter = geometry;
  infiniteMiter.stroke.miterLimit = kInfinity;
  EXPECT_THAT(visitedCommands(infiniteMiter), Eq(path.commands().size()));

  RenderingContext::HitGeometry unknownBounds = geometry;
  unknownBounds.pathBounds = Box2d({kNaN, kNaN}, {kNaN, kNaN});
  EXPECT_THAT(visitedCommands(unknownBounds), Eq(path.commands().size()));
}

TEST_F(RenderingContextTest, StrokeToleranceNeedsAnInvertibleTransform) {
  const Path path = PathBuilder().moveTo({20, 20}).lineTo({80, 20}).build();
  RenderingContext::HitGeometry geometry;
  geometry.testStroke = true;
  geometry.stroke.width = 10.0;
  for (const double scale : {0.0, 1e-200, 1e200, std::numeric_limits<double>::infinity(),
                             std::numeric_limits<double>::quiet_NaN()}) {
    SCOPED_TRACE(scale);
    geometry.entityFromDocumentTransform = Transform2d::Scale(scale, scale);
    StrokeHitBudget budget;
    EXPECT_THAT(geometry.contains(Vector2d(1, 1), &path, 2.0, budget), testing::IsFalse());
  }
}

TEST_F(RenderingContextTest, StrokeToleranceChargesTheBudgetAndKeepsOneMethod) {
  const Path path = PathBuilder().moveTo({20, 20}).lineTo({80, 20}).build();
  RenderingContext::HitGeometry geometry;
  geometry.testStroke = true;
  geometry.stroke.width = 10.0;

  // The first outline spends the budget. The test with the tolerance still uses an outline, which
  // ends at the butt cap.
  StrokeHitBudget budget(path.commands().size());
  EXPECT_THAT(geometry.contains(Vector2d(83, 20), &path, 2.0, budget), testing::IsFalse());
  EXPECT_THAT(budget.spent(), testing::IsTrue());

  // After that, only the distance to the line counts.
  EXPECT_THAT(geometry.contains(Vector2d(83, 20), &path, 2.0, budget), testing::IsTrue());
  EXPECT_THAT(geometry.contains(Vector2d(50, 13.1), &path, 2.0, budget), testing::IsTrue());
  EXPECT_THAT(geometry.contains(Vector2d(50, 12.9), &path, 2.0, budget), testing::IsFalse());

  // The document draws x at a hundredth, so the tolerance alone reaches the line and is charged.
  // The bounds keep the test without a tolerance from charging anything.
  geometry.entityFromDocumentTransform = Transform2d::Scale(100, 1);
  geometry.pathBounds = path.bounds();
  StrokeHitBudget unevenBudget(path.commands().size());
  EXPECT_THAT(geometry.contains(Vector2d(0.5, 55), &path, 2.0, unevenBudget), testing::IsFalse());
  EXPECT_THAT(unevenBudget.spent(), testing::IsTrue());
}

TEST_F(RenderingContextTest, StrokeHitUsesDistanceOnceItsBudgetIsSpent) {
  const Path path = PathBuilder().moveTo({20, 80}).lineTo({20, 20}).lineTo({80, 20}).build();
  RenderingContext::HitGeometry geometry;
  geometry.testStroke = true;
  geometry.stroke.width = 10.0;
  const Vector2d edge(50, 15.5);
  const Vector2d outside(50, 14.5);
  const Vector2d miterCorner(15.5, 15.5);

  StrokeHitBudget budget(path.commands().size());
  EXPECT_THAT(geometry.contains(miterCorner, &path, 0.0, budget), testing::IsTrue());
  EXPECT_THAT(budget.spent(), testing::IsTrue());

  EXPECT_THAT(geometry.contains(miterCorner, &path, 0.0, budget), testing::IsFalse());
  EXPECT_THAT(geometry.contains(edge, &path, 0.0, budget), testing::IsTrue());
  EXPECT_THAT(geometry.contains(outside, &path, 0.0, budget), testing::IsFalse());

  // The middle of this curve is at (50, 50).
  const Path curve = PathBuilder().moveTo({20, 80}).quadTo({50, 20}, {80, 80}).build();
  EXPECT_THAT(geometry.contains(Vector2d(50, 45.5), &curve, 0.0, budget), testing::IsTrue());
  EXPECT_THAT(geometry.contains(Vector2d(50, 44.5), &curve, 0.0, budget), testing::IsFalse());
}

/// The budget counts every outline that is built.
TEST_F(RenderingContextTest, StrokeHitCountsEveryAttempt) {
  PathBuilder builder;
  for (int i = 0; i < 4000; ++i) {
    builder.addCircle({100 + i * 0.001, 100}, 0.1);
  }
  const Path path = builder.build();
  RenderingContext::HitGeometry geometry;
  geometry.testStroke = true;
  geometry.stroke = StrokeStyle{.width = 40.0, .join = LineJoin::Bevel};

  // The coarser outline alone fits in the budget.
  bool usedCoarserOutline = false;
  const Path outline = path.strokeToFill(geometry.stroke, 0.04, &usedCoarserOutline);
  ASSERT_THAT(usedCoarserOutline, testing::IsTrue());
  ASSERT_THAT(path.commands().size() + outline.points().size(),
              testing::Lt(StrokeHitBudget::kMaximumPoints));

  StrokeHitBudget budget;
  EXPECT_THAT(geometry.contains(Vector2d(102, 115), &path, 0.0, budget), testing::IsTrue());
  EXPECT_THAT(budget.spent(), testing::IsTrue());
}

/// The tests of one rectangle query share a budget. Once it is spent, a stroke is matched by the
/// bounds of its path segments, widened by half the stroke width.
TEST_F(RenderingContextTest, RectangleQueryUsesSegmentBoundsOnceItsBudgetIsSpent) {
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 200 200">
      <path d="M 20 20 L 50 80 H 90" fill="none" stroke="black" stroke-width="10"/>
    </svg>
  )svg");
  RenderingContext ctx(document.registry());
  const Entity path = document.querySelector("path")->unsafeEntityHandle().entity();
  ctx.findIntersecting(Vector2d(0, 0));  // Prepares the render tree.
  const auto matches = [&](const Box2d& rect, RectMatch match, RectQueryBudget& budget) {
    return ctx.matchesRect(path, rect, Transform2d(), match, budget);
  };
  const Box2d onTheStroke({70, 75.5}, {71, 76});
  const Box2d besideTheDiagonal({45, 25}, {46, 26});  // Inside its bounds.
  const Box2d outsideBothSegments({60, 40}, {80, 60});
  const Box2d around({10, 10}, {96, 90});
  const Box2d tight({15.2, 17}, {91, 86});  // Encloses the stroke, but not the widened bounds.

  RectQueryBudget full;
  EXPECT_THAT(matches(onTheStroke, RectMatch::Intersects, full), testing::IsTrue());
  EXPECT_THAT(matches(besideTheDiagonal, RectMatch::Intersects, full), testing::IsFalse());
  EXPECT_THAT(matches(outsideBothSegments, RectMatch::Intersects, full), testing::IsFalse());
  EXPECT_THAT(matches(around, RectMatch::Encloses, full), testing::IsTrue());
  EXPECT_THAT(matches(tight, RectMatch::Encloses, full), testing::IsTrue());
  EXPECT_THAT(full.strokes.spent(), testing::IsFalse());

  // The path has three commands, and its outline spends the rest.
  RectQueryBudget small{.strokes = StrokeHitBudget(4)};
  EXPECT_THAT(matches(besideTheDiagonal, RectMatch::Intersects, small), testing::IsFalse());
  EXPECT_THAT(small.strokes.spent(), testing::IsTrue());
  EXPECT_THAT(matches(besideTheDiagonal, RectMatch::Intersects, small), testing::IsTrue());
  EXPECT_THAT(matches(onTheStroke, RectMatch::Intersects, small), testing::IsTrue());
  EXPECT_THAT(matches(outsideBothSegments, RectMatch::Intersects, small), testing::IsFalse());
  EXPECT_THAT(matches(around, RectMatch::Encloses, small), testing::IsTrue());
  EXPECT_THAT(matches(tight, RectMatch::Encloses, small), testing::IsFalse());

  // A path that is too long for the budget gets no outline at all, and is not charged.
  RectQueryBudget tooSmall{.strokes = StrokeHitBudget(2)};
  EXPECT_THAT(matches(besideTheDiagonal, RectMatch::Intersects, tooSmall), testing::IsTrue());
  EXPECT_THAT(tooSmall.strokes.spent(), testing::IsFalse());
}

/// @test Once the work for comparing paths is used up, a rectangle query looks at the segments of a
/// fill. It never misses a shape, and never claims an enclosure that is not one.
TEST_F(RenderingContextTest, RectangleQueryLooksAtSegmentsOnceItsPathWorkIsSpent) {
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 500 500">
      <path id="curve" d="M0 0 C0 60 40 100 100 100Z"/>
      <rect id="square" x="200" width="100" height="100"/>
      <path id="corner" d="M0 200 H100 V210 H10 V300 H0Z"/>
      <path id="with-line" d="M200 200 H250 V250 H200Z M300 200 H350"/>
    </svg>
  )svg");
  RenderingContext ctx(document.registry());
  ctx.findIntersecting(Vector2d(0, 0));  // Prepares the render tree.
  struct Case {
    std::string_view element;
    Box2d rect;
    RectMatch match;
    bool expected;
    bool expectedWithoutWork;
  };
  const Case kCases[] = {
      {"#curve", Box2d::FromXYWH(80, 10, 10, 10), RectMatch::Intersects, false, true},
      {"#curve", Box2d::FromXYWH(80, 10, 10, 10), RectMatch::Marquee, false, true},
      {"#curve", Box2d::FromXYWH(40, 40, 20, 20), RectMatch::Intersects, true, true},
      {"#square", Box2d::FromXYWH(240, 40, 10, 10), RectMatch::Intersects, true, true},
      {"#square", Box2d::FromXYWH(240, 40, 10, 10), RectMatch::Marquee, false, false},
      {"#corner", Box2d::FromXYWH(50, 250, 10, 10), RectMatch::Intersects, false, false},
      {"#corner", Box2d::FromXYWH(50, 250, 10, 10), RectMatch::Marquee, false, false},
      {"#curve", Box2d::FromXYWH(-1, -1, 102, 102), RectMatch::Encloses, true, true},
      {"#curve", Box2d::FromXYWH(-1, -1, 50, 50), RectMatch::Encloses, false, false},
      {"#with-line", Box2d::FromXYWH(199, 199, 52, 52), RectMatch::Encloses, true, false},
  };
  for (const Case& c : kCases) {
    SCOPED_TRACE(testing::Message()
                 << c.element << " " << c.rect << " " << static_cast<int>(c.match));
    const Entity element = document.querySelector(c.element)->unsafeEntityHandle().entity();
    RectQueryBudget full;
    EXPECT_THAT(ctx.matchesRect(element, c.rect, Transform2d(), c.match, full), Eq(c.expected));
    RectQueryBudget spent{.paths = PathWorkBudget(0)};
    EXPECT_THAT(ctx.matchesRect(element, c.rect, Transform2d(), c.match, spent),
                Eq(c.expectedWithoutWork));
  }
}

/// @test All elements of one rectangle query share the work for comparing paths, fills and strokes.
TEST_F(RenderingContextTest, ElementsOfARectangleQueryShareThePathWork) {
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 200 200">
      <path id="fill" d="M0 0 C0 60 40 100 100 100Z"/>
      <path id="stroke" d="M0 0 L100 100" fill="none" stroke="black"/>
    </svg>
  )svg");
  RenderingContext ctx(document.registry());
  ctx.findIntersecting(Vector2d(0, 0));  // Prepares the render tree.
  const auto workOf = [&](std::string_view id, const Box2d& rect, RectQueryBudget& budget) {
    const std::size_t before = budget.paths.remaining();
    ctx.matchesRect(document.querySelector(id)->unsafeEntityHandle().entity(), rect, Transform2d(),
                    RectMatch::Intersects, budget);
    return before - budget.paths.remaining();
  };
  RectQueryBudget budget;
  const Box2d besideTheCurve = Box2d::FromXYWH(80, 10, 10, 10);
  const std::size_t workOfFill = workOf("#fill", besideTheCurve, budget);
  EXPECT_THAT(workOfFill, Gt(0u));
  EXPECT_THAT(workOf("#fill", besideTheCurve, budget), Eq(workOfFill));
  // Only a rectangle that an edge of the outline can cross needs the comparison of paths.
  EXPECT_THAT(workOf("#stroke", Box2d::FromXYWH(40, 40, 10, 10), budget), Gt(0u));
}

/// A path that turns at every one of its \p segments lines, between y = 100 and y = 200.
Path ZigzagPath(int segments) {
  PathBuilder builder;
  builder.moveTo({100, 100});
  for (int i = 1; i <= segments; ++i) {
    builder.lineTo({100.0 + 100.0 * i / segments, i % 2 == 1 ? 200.0 : 100.0});
  }
  return builder.build();
}

/// The hit geometry of a \p path with a 10 units wide stroke.
RenderingContext::HitGeometry StrokeGeometryOf(const Path& path) {
  RenderingContext::HitGeometry geometry;
  geometry.testStroke = true;
  geometry.stroke.width = 10.0;
  geometry.pathBounds = path.bounds();
  return geometry;
}

TEST_F(RenderingContextTest, StrokeHitReachIgnoresTheMiterLimitOfOtherJoins) {
  const Path path = ZigzagPath(5000);
  RenderingContext::HitGeometry geometry = StrokeGeometryOf(path);
  for (const double miterLimit : {4.0, 1e308, std::numeric_limits<double>::max()}) {
    SCOPED_TRACE(miterLimit);
    geometry.stroke.miterLimit = miterLimit;
    for (const LineJoin join : {LineJoin::Bevel, LineJoin::Round}) {
      SCOPED_TRACE(static_cast<int>(join));
      geometry.stroke.join = join;
      // The stroke ends 5 units from the path, and the tolerance 2 units further.
      for (const Vector2d& farPoint : {Vector2d(150, 92), Vector2d(150, 208), Vector2d(92, 150),
                                       Vector2d(208, 150), Vector2d(1e9, 150)}) {
        SCOPED_TRACE(farPoint);
        StrokeHitBudget budget;
        EXPECT_THAT(geometry.contains(farPoint, &path, 2.0, budget), testing::IsFalse());
        EXPECT_THAT(budget.visitedCommands(), Eq(0u));
      }
    }
  }
}

TEST_F(RenderingContextTest, StrokeHitReachesTheCornersOfSquareCaps) {
  const Path path = PathBuilder().moveTo({20, 20}).lineTo({80, 80}).build();
  RenderingContext::HitGeometry geometry = StrokeGeometryOf(path);
  geometry.stroke.join = LineJoin::Bevel;
  geometry.stroke.cap = LineCap::Square;
  // The end of the stroke has a corner at (87.07, 80).
  StrokeHitBudget budget;
  EXPECT_THAT(geometry.contains(Vector2d(86.9, 80), &path, 0.0, budget), testing::IsTrue());
  EXPECT_THAT(geometry.contains(Vector2d(87.2, 80), &path, 0.0, budget), testing::IsFalse());
}

TEST_F(RenderingContextTest, StrokeHitReachesMiterTipsWithHugeMiterLimits) {
  // The tip is at y = 90 - 5 / sin(atan(0.01)) = -410.02.
  const Path path = PathBuilder().moveTo({99, 190}).lineTo({100, 90}).lineTo({101, 190}).build();
  RenderingContext::HitGeometry geometry = StrokeGeometryOf(path);
  for (const double miterLimit : {101.0, 1e308, std::numeric_limits<double>::max(),
                                  std::numeric_limits<double>::infinity()}) {
    SCOPED_TRACE(miterLimit);
    geometry.stroke.miterLimit = miterLimit;
    StrokeHitBudget budget;
    EXPECT_THAT(geometry.contains(Vector2d(100, -400), &path, 0.0, budget), testing::IsTrue());
    EXPECT_THAT(geometry.contains(Vector2d(100, -411), &path, 0.0, budget), testing::IsFalse());
  }
}

TEST_F(RenderingContextTest, StrokeHitChargesThePathsThatAHugeMiterLimitReaches) {
  const Path path = ZigzagPath(5000);
  RenderingContext::HitGeometry geometry = StrokeGeometryOf(path);
  geometry.stroke.miterLimit = 1e308;
  constexpr std::size_t kBudget = 20000;
  StrokeHitBudget budget(kBudget);
  for (int i = 0; i < 100; ++i) {
    EXPECT_THAT(geometry.contains(Vector2d(1e9, 150), &path, 2.0, budget), testing::IsFalse());
  }
  // The path that crosses the limit is still looked at, once for each of the two distances.
  EXPECT_THAT(budget.visitedCommands(), testing::Le(kBudget + 2 * path.commands().size()));
}

TEST_F(RenderingContextTest, StrokeHitOfPathOverItsBudgetUsesDistance) {
  // More diagonals than are copied at once, whose bounds contain every point below, and then a
  // line, a curve and a closed shape.
  PathBuilder builder;
  builder.moveTo({0, 0});
  for (int i = 0; i < 40000; ++i) {
    builder.lineTo(i % 2 == 0 ? Vector2d(100, 100) : Vector2d(0, 0));
  }
  builder.moveTo({70, 20}).lineTo({90, 20});
  builder.moveTo({10, 60}).quadTo({20, 100}, {30, 60});
  builder.moveTo({60, 5}).lineTo({80, 5}).lineTo({80, 1}).lineTo({60, 1}).closePath();
  const Path path = builder.build();
  RenderingContext::HitGeometry geometry = StrokeGeometryOf(path);
  geometry.stroke.width = 2.0;
  geometry.stroke.join = LineJoin::Bevel;

  struct TestCase {
    Vector2d point;
    bool hit;
    bool hitWithTolerance;  //!< With a tolerance of 1 unit.
  };
  const TestCase kCases[] = {
      {{50, 50}, true, true},     // On the diagonals.
      {{80, 20.9}, true, true},   // On the line.
      {{80, 21.9}, false, true},  // Next to it.
      {{90.9, 20}, true, true},   // Past its butt cap, which the distance does not know.
      {{20, 80.9}, true, true},   // On the curve.
      {{20, 81.9}, false, true},  // Next to it.
      {{59.1, 3}, true, true},    // On the closing line.
      {{58.1, 3}, false, true},   // Next to it.
      {{80, 40}, false, false},   // Not near the path, but inside the bounds of the diagonals.
  };
  for (const TestCase& testCase : kCases) {
    SCOPED_TRACE(testCase.point);
    StrokeHitBudget budget(path.commands().size() - 1);
    EXPECT_THAT(geometry.contains(testCase.point, &path, 0.0, budget), Eq(testCase.hit));
    EXPECT_THAT(geometry.contains(testCase.point, &path, 1.0, budget),
                Eq(testCase.hitWithTolerance));
  }
}

TEST_F(RenderingContextTest, StrokeHitByDistanceMeasuresTheToleranceInTheDocument) {
  // The document draws the path mirrored and at a hundredth of its length, from x = 3 to x = 1.
  const Path path = PathBuilder().moveTo({100, 50}).lineTo({300, 50}).build();
  RenderingContext::HitGeometry geometry = StrokeGeometryOf(path);
  geometry.entityFromDocumentTransform.data[0] = -100.0;
  geometry.entityFromDocumentTransform.data[4] = 400.0;
  const auto hits = [&](const Vector2d& point) {
    StrokeHitBudget budget(0);
    return geometry.contains(point, &path, 2.0, budget);
  };
  // Half the stroke width is 0.05 units there, and the tolerance adds 2.
  EXPECT_THAT(hits({5.04, 50}), testing::IsTrue());
  EXPECT_THAT(hits({5.06, 50}), testing::IsFalse());
  EXPECT_THAT(hits({-1.04, 50}), testing::IsTrue());
  EXPECT_THAT(hits({-1.06, 50}), testing::IsFalse());
}

TEST_F(RenderingContextTest, StrokeHitDoesNotLookAtThePathForInvalidPoints) {
  const Path path = ZigzagPath(10);
  RenderingContext::HitGeometry geometry = StrokeGeometryOf(path);
  // The inverse of a transform that scales by zero.
  geometry.entityFromDocumentTransform = Transform2d::Scale(0.0, 0.0).inverse();
  // Charging the path once would spend the second budget.
  for (const std::size_t points :
       {std::size_t(0), path.commands().size(), StrokeHitBudget::kMaximumPoints}) {
    SCOPED_TRACE(points);
    StrokeHitBudget budget(points);
    EXPECT_THAT(geometry.contains(Vector2d(150, 150), &path, 2.0, budget), testing::IsFalse());
    EXPECT_THAT(budget.visitedCommands(), Eq(0u));
    EXPECT_THAT(budget.spent(), Eq(points == 0));
  }
}

TEST_F(RenderingContextTest, FarPathsDoNotUseTheBudgetOfFindAllIntersecting) {
  // The outline of the path in front has more points than one hit test may build.
  std::string zigzag = "M 0 300";
  for (int i = 0; i < 25000; ++i) {
    zigzag += "l.01 9l.01-9";
  }
  for (const std::string_view join : {"bevel", "round"}) {
    SCOPED_TRACE(join);
    auto document = ParseSVG(R"svg(
      <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 600 600" fill="none" stroke="black"
           stroke-width="10">
        <path id="back" d="M 20 80 V 20 H 80"/>
        <path stroke-miterlimit="1e308" stroke-linejoin=")svg" +
                             std::string(join) + "\" d=\"" + zigzag + "\"/></svg>");
    RenderingContext ctx(document.registry());
    const Entity back = document.querySelector("#back")->unsafeEntityHandle().entity();
    const Vector2d miterCorner(15.5, 15.5);
    EXPECT_THAT(ctx.findAllIntersecting(miterCorner), testing::ElementsAre(back));
  }
}

TEST_F(RenderingContextTest, HitTestRespectsClipPathAndPointerEvents) {
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <defs>
        <clipPath id="leftHalf"><rect x="0" y="0" width="50" height="100"/></clipPath>
      </defs>
      <rect id="bg" x="0" y="0" width="100" height="100" fill="gray"/>
      <rect id="clipped" x="0" y="0" width="100" height="100" fill="red"
            clip-path="url(#leftHalf)"/>
      <rect id="clippedAll" x="0" y="20" width="100" height="20" fill="none"
            pointer-events="all" clip-path="url(#leftHalf)"/>
      <rect id="clippedBox" x="0" y="60" width="100" height="20" fill="none"
            pointer-events="bounding-box" clip-path="url(#leftHalf)"/>
    </svg>
  )svg");

  RenderingContext ctx(document.registry());
  const auto entity = [&](std::string_view selector) {
    return document.querySelector(selector)->unsafeEntityHandle().entity();
  };
  EXPECT_THAT(ctx.findIntersecting(Vector2d(25, 10)), Eq(entity("#clipped")));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(75, 10)), Eq(entity("#bg")));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(25, 30)), Eq(entity("#clippedAll")));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(75, 30)), Eq(entity("#bg")));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(25, 70)), Eq(entity("#clippedBox")));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(75, 70)), Eq(entity("#bg")));
}

TEST_F(RenderingContextTest, HitTestRespectsAncestorClipPathAndViewportOverflow) {
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <defs>
        <clipPath id="band"><rect x="10" y="10" width="40" height="40"/></clipPath>
      </defs>
      <g clip-path="url(#band)">
        <rect id="child" x="0" y="0" width="80" height="80" fill="red"
              transform="translate(5, 5)"/>
      </g>
      <svg x="60" y="10" width="30" height="30" overflow="hidden">
        <rect id="nested" x="0" y="0" width="60" height="60" fill="blue"/>
      </svg>
    </svg>
  )svg");

  RenderingContext ctx(document.registry());
  const Entity child = document.querySelector("#child")->unsafeEntityHandle().entity();
  const Entity nested = document.querySelector("#nested")->unsafeEntityHandle().entity();
  const Entity none = entt::null;

  EXPECT_THAT(ctx.findIntersecting(Vector2d(25, 25)), Eq(child));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(6, 6)), Eq(none));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(55, 25)), Eq(none));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(75, 25)), Eq(nested));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(95, 25)), Eq(none));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(75, 50)), Eq(none));
}

TEST_F(RenderingContextTest, HitTestRespectsEmptyAndBasicShapeClipPaths) {
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <defs><clipPath id="empty"/></defs>
      <rect id="hidden" x="0" y="0" width="50" height="50" fill="red"
            clip-path="url(#empty)"/>
      <rect id="circleClip" x="0" y="0" width="100" height="100" fill="blue"
            clip-path="circle(20px at 50px 50px)"/>
    </svg>
  )svg");

  RenderingContext ctx(document.registry());
  const Entity circleClip = document.querySelector("#circleClip")->unsafeEntityHandle().entity();
  const Entity none = entt::null;

  EXPECT_THAT(ctx.findIntersecting(Vector2d(10, 10)), Eq(none));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(50, 50)), Eq(circleClip));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(65, 50)), Eq(circleClip));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(25, 25)), Eq(none));
}

TEST_F(RenderingContextTest, HitTestRespectsClipPathUnitsAndTransform) {
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <defs>
        <clipPath id="obb" clipPathUnits="objectBoundingBox">
          <rect x="0" y="0" width="0.5" height="1"/>
        </clipPath>
        <clipPath id="obbShifted" clipPathUnits="objectBoundingBox" transform="translate(10, 0)">
          <rect x="0" y="0" width="0.5" height="1"/>
        </clipPath>
        <clipPath id="shifted" transform="translate(40, 0)">
          <rect x="0" y="0" width="20" height="40"/>
        </clipPath>
      </defs>
      <rect id="obbTarget" x="20" y="5" width="60" height="20" fill="red"
            clip-path="url(#obb)"/>
      <rect id="obbShiftedTarget" x="20" y="30" width="60" height="20" fill="green"
            clip-path="url(#obbShifted)"/>
      <rect id="shiftedTarget" x="0" y="0" width="100" height="30" fill="blue"
            transform="translate(0, 60)" clip-path="url(#shifted)"/>
    </svg>
  )svg");

  RenderingContext ctx(document.registry());
  const Entity obbTarget = document.querySelector("#obbTarget")->unsafeEntityHandle().entity();
  const Entity obbShiftedTarget =
      document.querySelector("#obbShiftedTarget")->unsafeEntityHandle().entity();
  const Entity shiftedTarget =
      document.querySelector("#shiftedTarget")->unsafeEntityHandle().entity();
  const Entity none = entt::null;

  EXPECT_THAT(ctx.findIntersecting(Vector2d(35, 15)), Eq(obbTarget));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(65, 15)), Eq(none));
  // OBB maps [0..0.5] to [20..50], then clipPath transform shifts user space by (+10, 0).
  EXPECT_THAT(ctx.findIntersecting(Vector2d(25, 40)), Eq(none));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(45, 40)), Eq(obbShiftedTarget));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(55, 40)), Eq(obbShiftedTarget));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(65, 40)), Eq(none));
  // #shiftedTarget is translated by (0, 60), so local (50, 20) lands at document (50, 80).
  EXPECT_THAT(ctx.findIntersecting(Vector2d(50, 80)), Eq(shiftedTarget));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(20, 80)), Eq(none));
}

TEST_F(RenderingContextTest, HitTestRespectsClipRuleEvenOddAndMultiShapeUnion) {
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <defs>
        <clipPath id="donut">
          <path clip-rule="evenodd"
                d="M 10 10 H 50 V 50 H 10 Z M 20 20 H 40 V 40 H 20 Z"/>
          <rect x="70" y="10" width="20" height="40"/>
        </clipPath>
      </defs>
      <rect id="target" x="0" y="0" width="100" height="100" fill="red"
            clip-path="url(#donut)"/>
    </svg>
  )svg");

  RenderingContext ctx(document.registry());
  const Entity target = document.querySelector("#target")->unsafeEntityHandle().entity();
  const Entity none = entt::null;

  EXPECT_THAT(ctx.findIntersecting(Vector2d(15, 15)), Eq(target));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(30, 30)), Eq(none));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(80, 30)), Eq(target));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(60, 30)), Eq(none));
}

TEST_F(RenderingContextTest, HitTestRespectsNestedClipPathIntersectionAndGroupClip) {
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <defs>
        <clipPath id="inner"><rect x="0" y="0" width="50" height="100"/></clipPath>
        <clipPath id="childClip">
          <rect x="20" y="0" width="60" height="40" clip-path="url(#inner)"/>
          <rect x="80" y="0" width="15" height="40"/>
        </clipPath>
        <clipPath id="groupClip" clip-path="url(#inner)">
          <rect x="20" y="60" width="40" height="30"/>
          <rect x="40" y="60" width="50" height="30"/>
        </clipPath>
      </defs>
      <rect id="childTarget" x="0" y="0" width="100" height="40" fill="red"
            clip-path="url(#childClip)"/>
      <rect id="groupTarget" x="0" y="60" width="100" height="30" fill="blue"
            clip-path="url(#groupClip)"/>
    </svg>
  )svg");

  RenderingContext ctx(document.registry());
  const Entity childTarget = document.querySelector("#childTarget")->unsafeEntityHandle().entity();
  const Entity groupTarget = document.querySelector("#groupTarget")->unsafeEntityHandle().entity();
  const Entity none = entt::null;

  EXPECT_THAT(ctx.findIntersecting(Vector2d(30, 20)), Eq(childTarget));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(60, 20)), Eq(none));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(85, 20)), Eq(childTarget));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(10, 20)), Eq(none));

  EXPECT_THAT(ctx.findIntersecting(Vector2d(30, 75)), Eq(groupTarget));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(60, 75)), Eq(none));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(10, 75)), Eq(none));
}

TEST_F(RenderingContextTest, HitTestRespectsClipPathOnUseImageAndStrokeTolerance) {
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <defs>
        <rect id="unit" x="0" y="0" width="40" height="20" fill="red"/>
        <clipPath id="useClip"><rect x="0" y="0" width="20" height="40"/></clipPath>
        <clipPath id="imgClip"><rect x="0" y="40" width="20" height="20"/></clipPath>
        <clipPath id="strokeClip"><rect x="0" y="70" width="50" height="20"/></clipPath>
      </defs>
      <use id="u" href="#unit" clip-path="url(#useClip)"/>
      <g clip-path="url(#useClip)">
        <use id="groupedUse" href="#unit" y="20"/>
      </g>
      <svg x="60" y="0" width="20" height="20" overflow="hidden">
        <use id="overflowUse" href="#unit"/>
      </svg>
      <image id="img" x="0" y="40" width="40" height="20" clip-path="url(#imgClip)"
        href="data:image/gif;base64,R0lGODlhAQABAIABAP8AAP///yH5BAEAAAEALAAAAAABAAEAAAICTAEAOw=="/>
      <line id="line" x1="10" y1="80" x2="90" y2="80" stroke="black" stroke-width="4"
            clip-path="url(#strokeClip)"/>
    </svg>
  )svg");

  RenderingContext ctx(document.registry());
  const Entity img = document.querySelector("#img")->unsafeEntityHandle().entity();
  const Entity line = document.querySelector("#line")->unsafeEntityHandle().entity();
  const Entity none = entt::null;

  EXPECT_THAT(RenderingContext::EventTargetEntity(document.registry(),
                                                  ctx.findIntersecting(Vector2d(10, 10))),
              Eq(document.querySelector("#u")->unsafeEntityHandle().entity()));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(30, 10)), Eq(none));

  EXPECT_THAT(RenderingContext::EventTargetEntity(document.registry(),
                                                  ctx.findIntersecting(Vector2d(10, 25))),
              Eq(document.querySelector("#groupedUse")->unsafeEntityHandle().entity()));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(30, 25)), Eq(none));

  EXPECT_THAT(RenderingContext::EventTargetEntity(document.registry(),
                                                  ctx.findIntersecting(Vector2d(70, 10))),
              Eq(document.querySelector("#overflowUse")->unsafeEntityHandle().entity()));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(90, 10)), Eq(none));

  EXPECT_THAT(ctx.findIntersecting(Vector2d(10, 50)), Eq(img));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(30, 50)), Eq(none));

  EXPECT_THAT(ctx.findIntersecting(Vector2d(45, 80), HitTestMode::EditorSelection, 4.0), Eq(line));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(52, 80), HitTestMode::EditorSelection, 4.0), Eq(none));
}

TEST_F(RenderingContextTest, HitTestRespectsClipPathOnText) {
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 200 100">
      <defs>
        <clipPath id="leftHalf"><rect x="0" y="0" width="20" height="100"/></clipPath>
      </defs>
      <text id="t" x="10" y="50" font-family="Noto Sans" font-size="24"
            clip-path="url(#leftHalf)">HELLO</text>
    </svg>
  )svg");

  RenderingContext ctx(document.registry());
  ctx.instantiateRenderTree(false, warningSink_);
  Registry& registry = document.registry();
  if (!registry.ctx().contains<TextEngine>()) {
    GTEST_SKIP() << "Text is disabled in this renderer variant";
  }

  const EntityHandle textHandle = document.querySelector("#t")->unsafeEntityHandle();
  const Box2d inkBounds = registry.ctx().get<TextEngine>().computedInkBounds(textHandle);
  ASSERT_FALSE(inkBounds.isEmpty());
  const double midY = (inkBounds.topLeft.y + inkBounds.bottomRight.y) * 0.5;
  EXPECT_THAT(ctx.findIntersecting(Vector2d(inkBounds.topLeft.x + 2.0, midY)),
              Eq(textHandle.entity()));
  EXPECT_THAT(ctx.findIntersecting(Vector2d(inkBounds.bottomRight.x - 2.0, midY)),
              Eq(Entity(entt::null)));
}

/// @test A hit test lays out the text of a `<use>` instance only if some of the text can be hit.
TEST_F(RenderingContextTest, HitTestDoesNotLayOutInstancesOfInertText) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  const auto layoutsOfHitTest = [&](std::string_view attributes) {
    auto document = ParseSVG(R"svg(
      <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 200 100">
        <defs><text id="t" x="10" y="50" font-size="24" )svg" +
                             std::string(attributes) + R"svg(>A<tspan>B</tspan></text></defs>
        <use href="#t"/><use href="#t" x="50"/>
      </svg>
    )svg");
    RenderingContext ctx(document.registry());
    ctx.instantiateRenderTree(false, warningSink_);
    const auto& engine = document.registry().ctx().get<TextEngine>();
    const std::size_t before = engine.layoutCallCountForTesting();
    EXPECT_THAT(ctx.findIntersecting(Vector2d(190, 90)), Eq(Entity(entt::null)));
    return engine.layoutCallCountForTesting() - before;
  };
  EXPECT_THAT(layoutsOfHitTest(R"(pointer-events="none")"), Eq(0u));
  EXPECT_THAT(layoutsOfHitTest(R"(visibility="hidden")"), Eq(0u));
  EXPECT_THAT(layoutsOfHitTest(""), testing::Gt(0u)) << "The test must be able to see a layout";
}

namespace {

std::size_t ClipChainDepth(const RenderingContext::HitClipNode* chain) {
  std::size_t depth = 0;
  for (const RenderingContext::HitClipNode* node = chain; node != nullptr;
       node = node->parent.get()) {
    ++depth;
  }
  return depth;
}

std::set<const RenderingContext::HitClipNode*> CollectUniqueClipNodes(
    std::span<const RenderingContext::HitRecord> records) {
  std::set<const RenderingContext::HitClipNode*> uniqueNodes;
  for (const auto& record : records) {
    for (const RenderingContext::HitClipNode* node = record.geometry.clipChain.get();
         node != nullptr; node = node->parent.get()) {
      uniqueNodes.insert(node);
    }
  }
  return uniqueNodes;
}

std::size_t SumCapturedSourcePathBytes(Registry& registry,
                                       std::span<const RenderingContext::HitRecord> records) {
  std::size_t total = 0;
  for (const auto& record : records) {
    if (const auto* computed = registry.try_get<ComputedPathComponent>(record.entity)) {
      const auto bytes = computed->spline.retainedBytes();
      EXPECT_TRUE(bytes.has_value());
      total += bytes.value_or(0u);
    }
  }
  return total;
}

}  // namespace

TEST_F(RenderingContextTest, CaptureHitGeometryChargesClipPathBytesAndDeduplicatesSharedClips) {
  std::string d = "M 0 0";
  for (int i = 1; i <= 120; ++i) {
    d += " L " + std::to_string(i) + " " + std::to_string((i % 2) * 100);
  }
  d += " Z";

  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 200 100">
      <defs>
        <clipPath id="big"><path d=")svg" +
                           d + R"svg("/></clipPath>
      </defs>
      <rect id="r1" x="0" y="0" width="10" height="10" fill="red" clip-path="url(#big)"/>
      <rect id="r2" x="20" y="0" width="10" height="10" fill="red" clip-path="url(#big)"/>
      <rect id="r3" x="40" y="0" width="10" height="10" fill="red" clip-path="url(#big)"/>
      <rect id="r4" x="60" y="0" width="10" height="10" fill="red" clip-path="url(#big)"/>
    </svg>
  )svg");

  RenderingContext ctx(document.registry());
  const auto full = ctx.captureHitGeometry();
  ASSERT_TRUE(full.has_value());
  ASSERT_THAT(full->size(), Eq(5u));

  const std::size_t totalShapeBytes = SumCapturedSourcePathBytes(document.registry(), *full);

  const auto uniqueNodes = CollectUniqueClipNodes(*full);
  ASSERT_GE(uniqueNodes.size(), 4u);
  ASSERT_LE(uniqueNodes.size(), 5u);

  const auto* r1Clip = document.registry().try_get<ComputedClipPathsComponent>(
      document.querySelector("#r1")->unsafeEntityHandle().entity());
  ASSERT_THAT(r1Clip, testing::NotNull());
  std::size_t singleClipBytes = 0;
  r1Clip->forEachClipPath([&](const ComputedClipPathsComponent::ClipPath& shape) {
    if (shape.path != nullptr) {
      const auto bytes = shape.path->retainedBytes();
      ASSERT_TRUE(bytes.has_value());
      singleClipBytes += *bytes;
    }
  });
  ASSERT_GT(singleClipBytes, totalShapeBytes);
  const std::size_t clipNodeBytes = uniqueNodes.size() * sizeof(RenderingContext::HitClipNode);

  EXPECT_FALSE(ctx.captureHitGeometry(65536, totalShapeBytes + singleClipBytes + clipNodeBytes - 1)
                   .has_value());
  EXPECT_TRUE(
      ctx.captureHitGeometry(65536, totalShapeBytes + singleClipBytes + clipNodeBytes).has_value());
}

TEST_F(RenderingContextTest, CaptureHitGeometryChargesBasicShapeClipPathBytes) {
  std::string points;
  for (int i = 0; i < 80; ++i) {
    if (i > 0) {
      points += ", ";
    }
    points += std::to_string(i) + "px " + std::to_string((i % 2) * 50) + "px";
  }

  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <rect id="r" x="0" y="0" width="100" height="100" fill="red"
            style="clip-path: polygon()svg" +
                           points + R"svg()"/>
    </svg>
  )svg");

  RenderingContext ctx(document.registry());
  const auto full = ctx.captureHitGeometry();
  ASSERT_TRUE(full.has_value());
  ASSERT_THAT(full->size(), Eq(2u));
  const std::size_t totalShapeBytes = SumCapturedSourcePathBytes(document.registry(), *full);

  const auto uniqueNodes = CollectUniqueClipNodes(*full);
  ASSERT_GE(uniqueNodes.size(), 1u);
  ASSERT_LE(uniqueNodes.size(), 2u);

  const auto* clip = document.registry().try_get<ComputedClipPathsComponent>(
      document.querySelector("#r")->unsafeEntityHandle().entity());
  ASSERT_THAT(clip, testing::NotNull());
  ASSERT_TRUE(clip->basicShape.has_value());
  ASSERT_THAT(clip->basicShape->path, testing::NotNull());
  const auto clipBytes = clip->basicShape->path->retainedBytes();
  ASSERT_TRUE(clipBytes.has_value());
  ASSERT_GT(*clipBytes, 0u);
  const std::size_t clipNodeBytes = uniqueNodes.size() * sizeof(RenderingContext::HitClipNode);

  EXPECT_FALSE(
      ctx.captureHitGeometry(65536, totalShapeBytes + *clipBytes + clipNodeBytes - 1).has_value());
  EXPECT_TRUE(
      ctx.captureHitGeometry(65536, totalShapeBytes + *clipBytes + clipNodeBytes).has_value());
}

TEST_F(RenderingContextTest, CaptureHitGeometrySharesAncestorClipChainNodesAcrossSiblings) {
  std::string svg = R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 200 200">
      <defs>
        <clipPath id="c"><rect x="0" y="0" width="100" height="100"/></clipPath>
      </defs>
  )svg";
  constexpr std::size_t kNestedGroups = 64;
  constexpr std::size_t kSiblings = 128;
  for (std::size_t i = 0; i < kNestedGroups; ++i) {
    svg += R"svg(<g clip-path="url(#c)">)svg";
  }
  for (std::size_t i = 0; i < kSiblings; ++i) {
    svg += R"svg(<rect x="10" y="10" width="20" height="20" fill="red"/>)svg";
  }
  for (std::size_t i = 0; i < kNestedGroups; ++i) {
    svg += "</g>";
  }
  svg += "</svg>";

  auto document = ParseSVG(svg);
  RenderingContext ctx(document.registry());
  const auto full = ctx.captureHitGeometry();
  ASSERT_TRUE(full.has_value());
  ASSERT_THAT(full->size(), Eq(kSiblings + kNestedGroups + 1u));

  const std::size_t totalShapeBytes = SumCapturedSourcePathBytes(document.registry(), *full);
  std::size_t maxDepth = 0;
  const RenderingContext::HitClipNode* sharedChain = nullptr;
  for (const auto& record : *full) {
    const std::size_t depth = ClipChainDepth(record.geometry.clipChain.get());
    if (depth > maxDepth) {
      maxDepth = depth;
      sharedChain = record.geometry.clipChain.get();
    }
  }
  ASSERT_THAT(sharedChain, testing::NotNull());
  ASSERT_GE(maxDepth, kNestedGroups);
  ASSERT_LE(maxDepth, kNestedGroups + 1u);

  std::size_t sharedCount = 0;
  for (const auto& record : *full) {
    if (ClipChainDepth(record.geometry.clipChain.get()) == maxDepth) {
      EXPECT_EQ(record.geometry.clipChain.get(), sharedChain);
      ++sharedCount;
    }
  }
  ASSERT_EQ(sharedCount, kSiblings + 1u);

  const auto uniqueNodes = CollectUniqueClipNodes(*full);
  ASSERT_GE(uniqueNodes.size(), kNestedGroups);
  ASSERT_LE(uniqueNodes.size(), kNestedGroups + 1u);

  const auto* clip = document.registry().try_get<ComputedClipPathsComponent>(
      document.querySelector("g")->unsafeEntityHandle().entity());
  ASSERT_THAT(clip, testing::NotNull());
  std::size_t singleClipBytes = 0;
  clip->forEachClipPath([&](const ComputedClipPathsComponent::ClipPath& shape) {
    if (shape.path != nullptr) {
      const auto bytes = shape.path->retainedBytes();
      ASSERT_TRUE(bytes.has_value());
      singleClipBytes += *bytes;
    }
  });
  const std::size_t exactBudget = totalShapeBytes + singleClipBytes +
                                  uniqueNodes.size() * sizeof(RenderingContext::HitClipNode);

  EXPECT_FALSE(ctx.captureHitGeometry(65536, exactBudget - 1).has_value());
  EXPECT_TRUE(ctx.captureHitGeometry(65536, exactBudget).has_value());
}

TEST_F(RenderingContextTest, FindIntersectingRectReturnsFrontToBackOrder) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <rect id="back" x="0" y="0" width="100" height="100" fill="red"/>
      <rect id="front" x="25" y="25" width="50" height="50" fill="blue"/>
      <rect id="outside" x="80" y="80" width="10" height="10" fill="green"/>
    </svg>
  )");

  RenderingContext ctx(document.registry());
  const Entity backEntity = document.querySelector("#back")->unsafeEntityHandle().entity();
  const Entity frontEntity = document.querySelector("#front")->unsafeEntityHandle().entity();

  const std::vector<Entity> hits = ctx.findIntersectingRect(Box2d::FromXYWH(30, 30, 10, 10));
  ASSERT_THAT(hits.size(), Gt(1u));
  EXPECT_EQ(hits.front(), frontEntity);
  EXPECT_THAT(hits, testing::Contains(backEntity));
}

namespace {

/// Every hit test, at a place that hits nothing, so that it has to look at every rendered element.
struct HitTestQuery {
  std::string_view name;
  std::function<void()> run;
};

std::vector<HitTestQuery> HitTestsOfEveryElement(SVGDocument& document) {
  const Vector2d missed(5, 5);
  const Box2d missedRect({4, 4}, {6, 6});
  return {
      {"findIntersecting",
       [&document, missed] { (void)DonnerController(document).findIntersecting(missed); }},
      {"findAllIntersecting",
       [&document, missed] { (void)DonnerController(document).findAllIntersecting(missed); }},
      {"cursorAt", [&document, missed] { (void)DonnerController(document).cursorAt(missed); }},
      {"captureHitTest", [&document] { (void)DonnerController(document).captureHitTest(); }},
      {"findIntersectingRect",
       [&document, missedRect] {
         (void)RenderingContext(document.registry()).findIntersectingRect(missedRect);
       }},
  };
}

/// Expects that no hit test of \p document visits more than \p elements elements for their bounds.
void ExpectHitTestsVisitAtMost(SVGDocument& document, std::uint64_t elements) {
  Registry& registry = document.registry();
  ParseWarningSink disabledSink = ParseWarningSink::Disabled();
  RenderingContext(registry).instantiateRenderTree(false, disabledSink);
  const auto visits = [&registry] {
    return registry.ctx().get<RenderTreeState>().counters.boundsVisits;
  };
  for (const HitTestQuery& query : HitTestsOfEveryElement(document)) {
    SCOPED_TRACE(query.name);
    const std::uint64_t before = visits();
    query.run();
    EXPECT_THAT(visits() - before, testing::AllOf(Gt(0u), testing::Le(elements)));
  }
}

/// Source of a chain of \p levels nested groups around one rectangle.
std::string NestedGroups(int levels) {
  std::string source;
  for (int i = 0; i < levels; ++i) {
    source += "<g>";
  }
  source += R"svg(<rect x="40" y="40" width="20" height="20"/>)svg";
  for (int i = 0; i < levels; ++i) {
    source += "</g>";
  }
  return source;
}

constexpr std::string_view kSvgPrefix =
    R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">)svg";

/// A document with every kind of element whose bounds differ from the union of its children, or
/// that adds nothing to the bounds of its ancestors.
constexpr std::string_view kMixedBoundsSource = R"svg(
  <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 200 200" pointer-events="bounding-box">
    <defs>
      <clipPath id="clip"><rect x="5" y="70" width="20" height="20"/></clipPath>
      <mask id="mask"><g><rect width="60" height="200" fill="white"/></g></mask>
      <pattern id="pattern" width="10" height="10" patternUnits="userSpaceOnUse">
        <g><rect width="5" height="5"/></g>
      </pattern>
      <marker id="marker" markerWidth="4" markerHeight="4"><g><path d="M0 0H4V4Z"/></g></marker>
      <symbol id="symbol" viewBox="0 0 10 10"><g><circle cx="5" cy="5" r="5"/></g></symbol>
      <g id="shared">
        <g transform="rotate(20)">
          <rect width="20" height="10"/>
          <text y="30" font-size="10">shared</text>
        </g>
      </g>
    </defs>
    <g id="transformed" transform="translate(20 20) rotate(30)">
      <g transform="skewX(15)">
        <rect width="40" height="10" stroke="black" stroke-width="6"/>
      </g>
      <path d="M0 40 L30 60" fill="none" stroke="red" marker-end="url(#marker)"/>
    </g>
    <g id="clipped" clip-path="url(#clip)"><g><rect y="65" width="50" height="50"/></g></g>
    <g id="masked" mask="url(#mask)">
      <rect y="120" width="90" height="20" fill="url(#pattern)"/>
    </g>
    <g id="hidden" visibility="hidden"><g><rect x="150" width="9" height="9"/></g></g>
    <g id="notDisplayed">
      <g display="none"><rect x="160" width="9" height="9"/></g>
      <rect x="170" y="10" width="9" height="9"/>
    </g>
    <g id="empty"><g/></g>
    <g id="flat"><g transform="scale(0)"><rect width="9" height="9"/></g></g>
    <switch id="switch">
      <g systemLanguage="xx"><rect x="100" y="100" width="50" height="50"/></g>
      <g><rect x="100" y="100" width="20" height="5"/></g>
      <g><rect x="0" y="0" width="200" height="5"/></g>
    </switch>
    <g id="conditional">
      <rect systemLanguage="xx" x="100" y="110" width="80" height="80"/>
      <rect x="100" y="110" width="8" height="8"/>
    </g>
    <g id="viewport">
      <svg x="100" y="130" width="40" height="40" viewBox="0 0 10 10">
        <g><rect x="2" y="2" width="20" height="3"/></g>
      </svg>
    </g>
    <g id="sized">
      <image x="150" y="130" width="12" height="7"/>
      <foreignObject x="150" y="150" width="8" height="9"/>
    </g>
    <g id="label">
      <text x="10" y="180" font-size="12">One <tspan dy="5" font-size="20">two</tspan></text>
    </g>
    <g id="uses">
      <use href="#shared" x="60" y="20"/>
      <g transform="translate(120 40)"><use href="#shared"/></g>
      <use href="#symbol" x="180" y="180" width="15" height="15"/>
    </g>
  </svg>
)svg";

}  // namespace

/// Every group needs the bounds of what is inside it. A hit test must not measure the innermost
/// shape again for each group around it.
TEST_F(RenderingContextTest, HitTestsOfNestedGroupsVisitEachElementOnce) {
  constexpr int kLevels = 200;
  for (const std::string_view pointerEvents : {"auto", "bounding-box"}) {
    SCOPED_TRACE(pointerEvents);
    SVGDocument document =
        ParseSVG(std::string(kSvgPrefix) + "<g pointer-events=\"" + std::string(pointerEvents) +
                 "\">" + NestedGroups(kLevels - 1) + "</g></svg>");
    ExpectHitTestsVisitAtMost(document, kLevels + 2);
  }
}

TEST_F(RenderingContextTest, HitTestsOfManySiblingsVisitEachElementOnce) {
  constexpr int kSiblings = 300;
  std::string siblings;
  for (int i = 0; i < kSiblings; ++i) {
    siblings += R"svg(<rect x="40" y="40" width="20" height="20"/>)svg";
  }
  SVGDocument document = ParseSVG(std::string(kSvgPrefix) + siblings + "</svg>");
  ExpectHitTestsVisitAtMost(document, kSiblings + 1);
}

/// The two instances of the groups are elements of their own.
TEST_F(RenderingContextTest, HitTestsOfNestedGroupsInUseVisitEachElementOnce) {
  constexpr int kLevels = 100;
  SVGDocument document =
      ParseSVG(std::string(kSvgPrefix) + "<defs><g id=\"chain\">" + NestedGroups(kLevels - 1) +
               "</g></defs><use href=\"#chain\"/><use href=\"#chain\" x=\"10\"/></svg>");
  constexpr int kElementsOfUse = 1 + kLevels + 1;
  constexpr int kRootAndDefinitions = 2;
  ExpectHitTestsVisitAtMost(document, kRootAndDefinitions + 2 * kElementsOfUse);
}

/// Only the path of a shape with font-relative lengths needs font metrics, and only when it is
/// built. A hit test of a drawn document builds no path.
TEST_F(RenderingContextTest, HitTestsOfNestedGroupsDoNotResolveFontMetricsForEachElement) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  constexpr int kLevels = 100;
  SVGDocument document = ParseSVG(std::string(kSvgPrefix) + NestedGroups(kLevels) + "</svg>");
  Registry& registry = document.registry();
  RenderingContext(registry).instantiateRenderTree(false, warningSink_);
  auto* provider = registry.ctx().find<FontMetricsProvider>();
  ASSERT_THAT(provider, NotNull());
  int resolutions = 0;
  provider->resolve = [&resolutions, original = provider->resolve](Registry& target, Entity entity,
                                                                   const Box2d& viewBox) {
    ++resolutions;
    return original(target, entity, viewBox);
  };
  for (const HitTestQuery& query : HitTestsOfEveryElement(document)) {
    SCOPED_TRACE(query.name);
    resolutions = 0;
    query.run();
    EXPECT_THAT(resolutions, Eq(0));
  }
}

/// `pointer-events: bounding-box` makes a group a target, over the bounds of all that is inside it.
TEST_F(RenderingContextTest, PointerEventsBoundingBoxHitsNestedGroups) {
  SVGDocument document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <g id="outer" pointer-events="bounding-box">
        <g id="inner" transform="translate(50 50)">
          <rect id="moved" width="20" height="20"/>
          <rect visibility="hidden" x="10" y="10" width="15" height="15"/>
          <rect display="none" width="50" height="50"/>
        </g>
        <rect id="sibling" x="10" y="10" width="10" height="10"/>
      </g>
      <g id="other"><rect id="plain" x="80" y="10" width="10" height="10"/></g>
    </svg>
  )svg");
  RenderingContext ctx(document.registry());
  const auto entity = [&document](std::string_view selector) {
    return document.querySelector(selector)->unsafeEntityHandle().entity();
  };

  EXPECT_THAT(ctx.findAllIntersecting(Vector2d(55, 55)),
              ElementsAre(entity("#moved"), entity("#inner"), entity("#outer")));
  EXPECT_THAT(ctx.findAllIntersecting(Vector2d(15, 15)),
              ElementsAre(entity("#sibling"), entity("#outer")));
  EXPECT_THAT(ctx.findAllIntersecting(Vector2d(72, 52)),
              ElementsAre(entity("#inner"), entity("#outer")))
      << "The hidden rectangle extends the bounds of the groups.";
  EXPECT_THAT(ctx.findAllIntersecting(Vector2d(30, 40)), ElementsAre(entity("#outer")));
  EXPECT_THAT(ctx.findAllIntersecting(Vector2d(85, 85)), testing::IsEmpty())
      << "Content that is not displayed does not extend the bounds.";
  EXPECT_THAT(ctx.findAllIntersecting(Vector2d(85, 15)), ElementsAre(entity("#plain")));
}

/// What one hit test knows about the bounds must not outlive it.
TEST_F(RenderingContextTest, HitTestOfGroupBoundsFollowsAnEdit) {
  SVGDocument document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <g id="outer" pointer-events="bounding-box"><g><rect width="10" height="10"/></g></g>
    </svg>
  )svg");
  RenderingContext ctx(document.registry());
  const Entity outer = document.querySelector("#outer")->unsafeEntityHandle().entity();
  EXPECT_THAT(ctx.findAllIntersecting(Vector2d(5, 5)), testing::Contains(outer));
  EXPECT_THAT(ctx.findAllIntersecting(Vector2d(55, 55)), testing::IsEmpty());

  document.querySelector("rect")->setAttribute("transform", "translate(50 50)");
  EXPECT_THAT(ctx.findAllIntersecting(Vector2d(5, 5)), testing::IsEmpty());
  EXPECT_THAT(ctx.findAllIntersecting(Vector2d(55, 55)), testing::Contains(outer));
}

/// A hit test uses the same bounds as a query of each element on its own.
TEST_F(RenderingContextTest, HitTestBoundsMatchTheBoundsOfEachElement) {
  SVGDocument document = ParseSVG(kMixedBoundsSource);
  Registry& registry = document.registry();
  RenderingContext ctx(registry);
  const auto records = ctx.captureHitGeometry();
  ASSERT_THAT(records, Optional(testing::Not(testing::IsEmpty())));
  int measuredGroups = 0;
  for (const RenderingContext::HitRecord& record : *records) {
    if (record.geometry.textBounds) {
      continue;
    }
    const std::optional<Box2d> bounds =
        ShapeSystem().getShapeWorldBounds(EntityHandle(registry, record.entity));
    ASSERT_THAT(bounds, Optional(testing::_)) << entt::to_integral(record.entity);
    EXPECT_THAT(record.geometry.documentBounds,
                Eq(bounds->inflatedBy(record.geometry.stroke.width)))
        << entt::to_integral(record.entity);
    measuredGroups += record.path.empty() ? 1 : 0;
  }
  EXPECT_THAT(measuredGroups, Gt(10));

  for (const Box2d& rect :
       {Box2d({0, 0}, {200, 200}), Box2d({45, 25}, {46, 26}), Box2d({155, 2}, {156, 3}),
        Box2d({165, 2}, {166, 3}), Box2d({150, 175}, {151, 176}), Box2d({130, 60}, {131, 61}),
        Box2d({10, 170}, {60, 190})}) {
    std::vector<Entity> expected;
    auto view = registry.view<RenderingInstanceComponent>();
    for (auto it = view.rbegin(); it != view.rend(); ++it) {
      const auto bounds = ShapeSystem().getShapeWorldBounds(EntityHandle(registry, *it));
      if (bounds && bounds->topLeft.x <= rect.bottomRight.x &&
          bounds->bottomRight.x >= rect.topLeft.x && bounds->topLeft.y <= rect.bottomRight.y &&
          bounds->bottomRight.y >= rect.topLeft.y) {
        expected.push_back(*it);
      }
    }
    EXPECT_THAT(ctx.findIntersectingRect(rect), testing::ElementsAreArray(expected)) << rect;
  }
}

/// These queries go from the outside to the inside. An element whose bounds are already known is
/// visited once more, for its own query.
TEST_F(RenderingContextTest, RectQueriesInUseVisitNestedGroupsTwiceAtMost) {
  constexpr int kLevels = 100;
  SVGDocument document =
      ParseSVG(std::string(kSvgPrefix) + "<defs><g id=\"shared\">" + NestedGroups(kLevels - 1) +
               R"svg(</g></defs><use id="use" href="#shared"/></svg>)svg");
  RenderingContext ctx(document.registry());
  ctx.instantiateRenderTree(false, warningSink_);
  const Entity use = document.querySelector("#use")->unsafeEntityHandle().entity();
  const Box2d missedRect({4, 4}, {6, 6});
  const std::uint64_t& visits =
      document.registry().ctx().get<RenderTreeState>().counters.boundsVisits;

  std::uint64_t before = visits;
  EXPECT_THAT(ctx.findUseIntersections(use, missedRect, /*maximumHits=*/10), testing::IsEmpty());
  EXPECT_THAT(visits - before, testing::AllOf(Gt(0u), testing::Le(2u * (kLevels + 1))));

  before = visits;
  RectQueryBudget budget;
  EXPECT_THAT(ctx.matchesRect(use, missedRect, Transform2d(), RectMatch::Intersects, budget),
              testing::IsFalse());
  EXPECT_THAT(visits - before, testing::AllOf(Gt(0u), testing::Le(2u * (kLevels + 1))));
}

/// Bounds do not depend on what a query measured before. That includes elements that have bounds
/// only when they are queried themselves, such as the definitions or a part of a text.
TEST_F(RenderingContextTest, CachedWorldBoundsAreTheSameInEveryOrder) {
  SVGDocument document = ParseSVG(kMixedBoundsSource);
  Registry& registry = document.registry();
  RenderingContext(registry).instantiateRenderTree(false, warningSink_);
  std::vector<Entity> entities;
  for (const Entity entity : registry.view<donner::components::TreeComponent>()) {
    if (registry.any_of<ElementTypeComponent, ShadowEntityComponent>(entity)) {
      entities.push_back(entity);
    }
  }
  ASSERT_THAT(entities, testing::SizeIs(Gt(50u)));

  for (const std::string_view order : {"storage order", "reverse storage order"}) {
    SCOPED_TRACE(order);
    ShapeWorldBoundsCache cache;
    for (const Entity entity : entities) {
      const EntityHandle handle(registry, entity);
      EXPECT_THAT(ShapeSystem().getShapeWorldBounds(handle, cache),
                  Eq(ShapeSystem().getShapeWorldBounds(handle)))
          << "entity " << entt::to_integral(entity);
    }
    std::ranges::reverse(entities);
  }
}

/// Content whose bounds overflow leaves every element around it without bounds, also if the bounds
/// of the content are already known.
TEST_F(RenderingContextTest, CachedWorldBoundsKeepOverflowOfDescendants) {
  SVGDocument document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <g id="outer">
        <g id="inner">
          <rect id="huge" transform="scale(1e300)" width="1e10" height="1e10"/>
        </g>
        <g id="finite"><rect width="10" height="20"/></g>
      </g>
    </svg>
  )svg");
  Registry& registry = document.registry();
  RenderingContext(registry).instantiateRenderTree(false, warningSink_);
  ShapeWorldBoundsCache cache;
  const auto bounds = [&](std::string_view selector) {
    return ShapeSystem().getShapeWorldBounds(document.querySelector(selector)->unsafeEntityHandle(),
                                             cache);
  };
  EXPECT_THAT(bounds("#huge"), Eq(std::nullopt));
  EXPECT_THAT(bounds("#inner"), Eq(std::nullopt));
  EXPECT_THAT(bounds("#finite"), Optional(testing::_));
  EXPECT_THAT(bounds("#outer"), Eq(std::nullopt));
}

TEST_F(RenderingContextTest, RecursiveMarkerKeepsNestedSubtreeOutsideParentRenderRange) {
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 200 200">
      <defs>
        <marker id="a" markerWidth="6" markerHeight="6" refX="1" refY="3" orient="auto">
          <use href="#recursive-path" transform="matrix(-1 0 0 1 6 0)"/>
        </marker>
        <marker id="b" markerWidth="6" markerHeight="6" refX="5" refY="3" orient="auto">
          <use href="#recursive-path"/>
        </marker>
        <path id="recursive-path" d="M 1 1 5 3 1 5" fill="none" stroke="blue"
              marker-start="url(#a)" marker-end="url(#b)"/>
      </defs>
      <path id="host" d="M 10 10 L 190 190" fill="none" stroke="green" stroke-width="5"
            marker-start="url(#a)" marker-end="url(#b)"/>
    </svg>
  )svg");

  RenderingContext ctx(document.registry());
  ctx.instantiateRenderTree(false, warningSink_);

  Registry& registry = document.registry();
  const Entity hostEntity = document.querySelector("#host")->unsafeEntityHandle().entity();
  const auto& hostInstance = registry.get<RenderingInstanceComponent>(hostEntity);
  ASSERT_TRUE(hostInstance.markerStart.has_value());
  ASSERT_TRUE(hostInstance.markerStart->subtreeInfo.has_value());

  const SubtreeInfo& rootInfo = *hostInstance.markerStart->subtreeInfo;
  const int rootFirstOrder =
      registry.get<RenderingInstanceComponent>(rootInfo.firstRenderedEntity).drawOrder;
  const int rootLastOrder =
      registry.get<RenderingInstanceComponent>(rootInfo.lastRenderedEntity).drawOrder;

  const RenderingInstanceComponent* nestedPath = nullptr;
  for (const Entity entity : registry.view<RenderingInstanceComponent>()) {
    const auto& candidate = registry.get<RenderingInstanceComponent>(entity);
    const auto* id = registry.try_get<IdComponent>(candidate.dataEntity);
    if (id && id->id() == "recursive-path" && candidate.drawOrder >= rootFirstOrder &&
        candidate.drawOrder <= rootLastOrder && candidate.markerEnd.has_value()) {
      nestedPath = &candidate;
      break;
    }
  }

  ASSERT_THAT(nestedPath, NotNull());
  ASSERT_TRUE(nestedPath->markerEnd->subtreeInfo.has_value());
  const int nestedLastOrder =
      registry
          .get<RenderingInstanceComponent>(nestedPath->markerEnd->subtreeInfo->lastRenderedEntity)
          .drawOrder;
  // Nested markers are rendered through their referencing path, not as part of the parent's direct
  // range. Renderer cleanup must still skip their separate inline ranges after drawing the parent.
  EXPECT_GT(nestedLastOrder, rootLastOrder);
}

// --- full restyle ---

namespace {

/// A document whose styles depend on SMIL animation: an animated fill and geometry on a shape drawn
/// through `<use>`, a `<use>` whose target is animated, and an animated inherited color.
std::string AnimatedRestyleDocument(std::string_view shapeClass) {
  return R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 32 16">
      <style>.a { stroke: green } .b { stroke: purple; stroke-width: 2px }</style>
      <defs>
        <rect id="shape" class=")svg" +
         std::string(shapeClass) + R"svg(" width="8" height="8" fill="red">
          <animate attributeName="fill" from="red" to="blue" dur="2s"/>
          <animate attributeName="x" from="0" to="4" dur="2s"/>
        </rect>
        <circle id="dot" class="a" r="4"/>
        <circle id="ring" class="a" r="4" fill="none"/>
      </defs>
      <g id="group" color="black">
        <set attributeName="color" to="red"/>
        <use id="instance" href="#shape"/>
        <use id="retargeted" href="#dot" x="16"><set attributeName="href" to="#ring"/></use>
        <rect id="local" y="8" width="8" height="8" fill="currentColor"/>
      </g>
    </svg>)svg";
}

}  // namespace

TEST_F(RenderingContextTest, AnimatedDocumentFullRestyleMatchesFirstFrame) {
  // A class edit restyles the whole document. After its frame, every computed style, animated or
  // not and in the document or a shadow tree, must equal what a document parsed with the edit
  // already applied computes on its first frame at the same time.
  auto edited = ParseSVG(AnimatedRestyleDocument("a"));
  edited.setTime(1);
  RenderingContext editedContext(edited.registry());
  editedContext.instantiateRenderTree(false, warningSink_);
  edited.querySelector("#shape")->setClassName("b");
  editedContext.instantiateRenderTree(false, warningSink_);

  auto reference = ParseSVG(AnimatedRestyleDocument("b"));
  reference.setTime(1);
  RenderingContext referenceContext(reference.registry());
  referenceContext.instantiateRenderTree(false, warningSink_);

  EXPECT_THAT(PositionedStyles(edited), testing::ElementsAreArray(PositionedStyles(reference)));

  // The comparison is not vacuous: the edited frame applied both the new class and the animation.
  const PropertyRegistry& shape = edited.querySelector("#shape")->getComputedStyle();
  EXPECT_THAT(shape.stroke.get(),
              Optional(PaintServer(PaintServer::Solid(css::Color(css::RGBA(128, 0, 128, 0xFF))))));
  EXPECT_THAT(shape.fill.get(), Optional(testing::Ne(PaintServer(
                                    PaintServer::Solid(css::Color(css::RGBA(0xFF, 0, 0, 0xFF)))))));
  EXPECT_THAT(edited.querySelector("#local")->getComputedStyle().color.get(),
              Optional(css::Color(css::RGBA(0xFF, 0, 0, 0xFF))));
}

TEST_F(RenderingContextTest, FullRestyleRecomputesElementsTheEditDidNotTouch) {
  // A class edit invalidates only the edited element's own style; the full restyle it requests
  // must still recompute the rest, here a child inheriting the class's fill and a sibling selected
  // through it.
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16">
      <style>.a { fill: red } .b { fill: blue } .b + rect { stroke: green }</style>
      <g id="group" class="a"><rect id="child" width="8" height="8"/></g>
      <rect id="sibling" x="8" width="8" height="8"/>
    </svg>
  )svg");

  RenderingContext ctx(document.registry());
  ctx.instantiateRenderTree(false, warningSink_);
  document.querySelector("#group")->setClassName("b");
  ctx.instantiateRenderTree(false, warningSink_);

  EXPECT_THAT(document.querySelector("#child")->getComputedStyle().fill.get(),
              Optional(PaintServer(PaintServer::Solid(css::Color(css::RGBA(0, 0, 0xFF, 0xFF))))));
  EXPECT_THAT(document.querySelector("#sibling")->getComputedStyle().stroke.get(),
              Optional(PaintServer(PaintServer::Solid(css::Color(css::RGBA(0, 0x80, 0, 0xFF))))));
}

TEST_F(RenderingContextTest, PartialRebuildRestylesOnlyDirtyEntities) {
  // An `opacity` write marks only its element dirty. With retained updates off the frame takes the
  // full rebuild, but without a full restyle it must keep every other computed style: one element
  // is cascaded, testing only its candidates (the `*:not(svg)` user agent rule and `rect`), which
  // both match with one declaration each, its local declarations are copied once into its new
  // record on a cache miss for the newly specified opacity, and nothing is discarded.
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16">
      <style>rect { fill: blue }</style>
      <rect id="edited" width="8" height="8"/>
      <circle cx="12" cy="12" r="4"/>
    </svg>
  )svg");
  Registry& registry = document.registry();
  registry.ctx().emplace<RenderTreeState>().retainedUpdatesEnabled = false;

  RenderingContext ctx(registry);
  ctx.instantiateRenderTree(false, warningSink_);
  const StyleCascadeCounters styleBefore = registry.ctx().get<StyleCascadeMetrics>().counters;
  const RenderTreeState::Counters rebuildsBefore = registry.ctx().get<RenderTreeState>().counters;

  document.querySelector("#edited")->setAttribute("opacity", "0.5");
  ctx.instantiateRenderTree(false, warningSink_);

  EXPECT_EQ(registry.ctx().get<RenderTreeState>().counters.fullRebuilds,
            rebuildsBefore.fullRebuilds + 1);
  EXPECT_THAT(registry.ctx().get<StyleCascadeMetrics>().counters - styleBefore,
              Eq(StyleCascadeCounters{.elementsCascaded = 1,
                                      .rulesTested = 2,
                                      .rulesMatched = 2,
                                      .declarationsApplied = 2,
                                      .fullClears = 0,
                                      .budgetRejections = 0,
                                      .registryCopies = 1,
                                      .matchedPropertiesCacheMisses = 1}));
}

TEST_F(RenderingContextTest, FullRestyleMatchesUseHostWithoutItsShadowTree) {
  // A `<use>` shadow tree is not part of the host's children for selector matching, so `:empty`
  // and `:has()` must match the same way on the first frame and after an edit restyles the whole
  // document, even though the shadow root is attached under the host while the frame is built.
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16">
      <style>
        use { fill: blue }
        use:empty { fill: green }
        g:has(rect) { stroke: red }
      </style>
      <defs><rect id="shape" width="8" height="8"/></defs>
      <g id="group"><use id="instance" href="#shape"/></g>
      <circle id="other" r="1"/>
    </svg>
  )svg");

  RenderingContext ctx(document.registry());
  ctx.instantiateRenderTree(false, warningSink_);
  const std::vector<PositionedStyle> firstFrame = PositionedStyles(document);

  document.querySelector("#other")->setClassName("edited");
  ctx.instantiateRenderTree(false, warningSink_);

  EXPECT_THAT(PositionedStyles(document), testing::ElementsAreArray(firstFrame));
  const PaintServer green(PaintServer::Solid(css::Color(css::RGBA(0, 0x80, 0, 0xFF))));
  EXPECT_THAT(document.querySelector("#instance")->getComputedStyle().fill.get(), Optional(green));
  EXPECT_THAT(document.querySelector("#group")->getComputedStyle().stroke.get(),
              Optional(PaintServer(PaintServer::None())));
}

TEST_F(RenderingContextTest, RetainedUpdateMatchesUseHostWithoutItsShadowTree) {
  // Selectors on document elements must not see a `<use>` shadow tree, which is attached under
  // its host while a frame is built: not through `:has()`, structural pseudo-classes or sibling
  // combinators (the `title` rules see the host's document child next to the attached shadow
  // root). A retained update restyles with the shadow tree attached, so it must match exactly as
  // the first frame and a full rebuild do.
  constexpr std::string_view kSource = R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16">
      <style>
        g:has(rect) { stroke: red }
        g:has(> use > rect) { stroke-width: 3 }
        use:has(rect) { fill: red }
        use:empty { fill: green }
        title:last-child { stroke: red }
        title:only-child { stroke-width: 3 }
        title:nth-last-child(1) { stroke-opacity: 0.5 }
        title:has(~ rect) { fill: red }
        title:has(+ *) { fill-opacity: 0.5 }
      </style>
      <defs><rect id="shape" width="8" height="8"/></defs>
      <g id="group"><use id="instance" href="#shape"><title id="label">x</title></use></g>
    </svg>
  )svg";
  auto document = ParseSVG(kSource);

  RenderingContext ctx(document.registry());
  ctx.instantiateRenderTree(false, warningSink_);
  const auto& counters = document.registry().ctx().get<RenderTreeState>().counters;
  const auto fullRebuilds = counters.fullRebuilds;
  const auto retainedUpdates = counters.retainedUpdates;

  // An opacity write restyles the group and its subtree, including the host and its document
  // child, through the retained update.
  document.querySelector("#group")->setAttribute("opacity", "0.5");
  ctx.instantiateRenderTree(false, warningSink_);
  ASSERT_EQ(counters.fullRebuilds, fullRebuilds);
  ASSERT_GT(counters.retainedUpdates, retainedUpdates);

  const auto none = PaintServer(PaintServer::None());
  EXPECT_THAT(document.querySelector("#group")->getComputedStyle().stroke.get(), Optional(none));

  // Every style is what the first frame of the document authored with the edit computes.
  auto authored = ParseSVG(std::string(kSource).replace(std::string(kSource).find("id=\"group\""),
                                                        10, "id=\"group\" opacity=\"0.5\""));
  RenderingContext authoredCtx(authored.registry());
  authoredCtx.instantiateRenderTree(false, warningSink_);
  EXPECT_THAT(PositionedStyles(document), testing::ElementsAreArray(PositionedStyles(authored)));

  // A class edit takes the full rebuild, which must agree.
  document.querySelector("#group")->setClassName("edited");
  ctx.instantiateRenderTree(false, warningSink_);
  ASSERT_GT(counters.fullRebuilds, fullRebuilds);
  EXPECT_THAT(PositionedStyles(document), testing::ElementsAreArray(PositionedStyles(authored)));
}

/// Matches a computed style whose properties set by the selectors of
/// `ShadowTreeSelectorsMatchWithinTheirOwnTree` equal those of \p expected, naming each mismatch.
testing::Matcher<const PropertyRegistry&> SelectorStyledLike(const PropertyRegistry& expected) {
  using testing::AllOf;
  using testing::ResultOf;
  return AllOf(
      ResultOf(
          "fill", [](const PropertyRegistry& p) { return p.fill.get(); }, Eq(expected.fill.get())),
      ResultOf(
          "stroke", [](const PropertyRegistry& p) { return p.stroke.get(); },
          Eq(expected.stroke.get())),
      ResultOf(
          "stroke-width", [](const PropertyRegistry& p) { return p.strokeWidth.get(); },
          Eq(expected.strokeWidth.get())),
      ResultOf(
          "opacity", [](const PropertyRegistry& p) { return p.opacity.get(); },
          Eq(expected.opacity.get())),
      ResultOf(
          "stroke-opacity", [](const PropertyRegistry& p) { return p.strokeOpacity.get(); },
          Eq(expected.strokeOpacity.get())),
      ResultOf(
          "fill-opacity", [](const PropertyRegistry& p) { return p.fillOpacity.get(); },
          Eq(expected.fillOpacity.get())));
}

TEST_F(RenderingContextTest, ShadowTreeSelectorsMatchWithinTheirOwnTree) {
  // Inside a `<use>` shadow tree, structural pseudo-classes, sibling combinators and `:has()`
  // match among the cloned elements as they do among the elements they clone, except the instance
  // root, the clone of the referenced element, which is the only element of its tree: the host's
  // own children are not its siblings. Here the referenced `<g>` is also an only child, so its
  // clone matches as it does.
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16">
      <style>
        rect:first-child { fill: green }
        .a + .b { stroke: green }
        rect:nth-child(2) { stroke-width: 3 }
        g:has(> .b) { opacity: 0.5 }
        g:only-child { stroke-opacity: 0.5 }
        g:first-child { fill-opacity: 0.5 }
      </style>
      <defs><g id="template"><rect class="a" width="2" height="2"/><rect class="b" width="2" height="2"/></g></defs>
      <use id="instance" href="#template"><title>x</title></use>
    </svg>
  )svg");

  RenderingContext ctx(document.registry());
  ctx.instantiateRenderTree(false, warningSink_);

  // Each clone computes what the element it clones computes, apart from inheritance from the
  // host, which these properties do not depend on.
  Registry& registry = document.registry();
  int clones = 0;
  for (const auto& [entity, shadow] : registry.view<components::ShadowEntityComponent>().each()) {
    const auto* cloneStyle = registry.try_get<components::ComputedStyleComponent>(entity);
    const auto* lightStyle =
        registry.try_get<components::ComputedStyleComponent>(shadow.lightEntity);
    ASSERT_NE(cloneStyle, nullptr);
    ASSERT_NE(lightStyle, nullptr);
    EXPECT_THAT(*cloneStyle->properties(), SelectorStyledLike(*lightStyle->properties()))
        << "clone of " << registry.get<donner::components::TreeComponent>(entity).tagName();
    ++clones;
  }
  EXPECT_EQ(clones, 3);
}

TEST_F(RenderingContextTest, ShadowTreeRootIsTheOnlyElementOfItsTree) {
  // A `<use>` instance root is the only element child of its tree for selector purposes: index 1
  // of 1, first and last of its type, whatever its host's own children; and the host's children
  // never count it. The same holds for a nested instance root and on every path.
  constexpr std::string_view kSource = R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16">
      <style>
        g:nth-child(1) { opacity: 0.5 }
        g:nth-child(2) { opacity: 0.1 }
        g:nth-last-child(1) { flood-color: green }
        g:nth-last-child(2) { flood-color: red }
        g:nth-of-type(1) { stop-color: green }
        g:nth-of-type(2) { stop-color: red }
        g:nth-last-of-type(1) { lighting-color: green }
        g:nth-last-of-type(2) { lighting-color: red }
        g:nth-child(1 of .t) { text-decoration-color: green }
        g:nth-last-child(1 of .z) { text-decoration-color: red }
        desc:nth-child(1) { stroke-width: 2 }
        title:nth-child(2) { stroke-width: 3 }
        title:nth-last-child(1) { stroke-opacity: 0.5 }
        desc:nth-last-of-type(1) { fill-opacity: 0.5 }
        #other-restyle { fill: blue }
      </style>
      <defs>
        <rect id="unused" width="1" height="1"/>
        <g id="inner" class="t"><rect width="1" height="1"/></g>
        <g id="outer" class="t"><rect width="1" height="1"/><use href="#inner"/></g>
      </defs>
      <g id="parent"><use id="host" href="#outer"><desc id="d"/><title id="n"/></use></g>
      <circle id="other" r="1"/>
    </svg>
  )svg";
  auto document = ParseSVG(kSource);
  Registry& registry = document.registry();
  const Entity inner = document.querySelector("#inner")->entityHandle().entity();
  const Entity outer = document.querySelector("#outer")->entityHandle().entity();

  const auto expectRootRule = [&](std::string_view path) {
    SCOPED_TRACE(path);
    int roots = 0;
    for (const auto& [entity, shadow] : registry.view<components::ShadowEntityComponent>().each()) {
      if (!registry.all_of<components::ShadowTreeRootComponent>(entity) ||
          (shadow.lightEntity != inner && shadow.lightEntity != outer)) {
        continue;
      }
      ++roots;
      const PropertyRegistry& root =
          *registry.get<components::ComputedStyleComponent>(entity).properties();
      // Non-inherited properties, so a match cannot come from the host's ancestors.
      const css::Color green(css::RGBA(0, 0x80, 0, 0xFF));
      EXPECT_THAT(root.opacity.get(), Optional(0.5));
      EXPECT_THAT(root.floodColor.get(), Optional(green));
      EXPECT_THAT(root.stopColor.get(), Optional(green));
      EXPECT_THAT(root.lightingColor.get(), Optional(green));
      EXPECT_THAT(root.textDecorationColor.get(), Optional(green));
    }
    // The main instance root (a clone of `#outer`) and the nested one (a clone of `#inner`).
    EXPECT_EQ(roots, 2);

    // The host's own children keep their places among themselves: `<desc>` first, `<title>`
    // second and last.
    const auto styleOf = [&](const char* id) -> const PropertyRegistry& {
      const auto& tree = registry.get<donner::components::TreeComponent>(
          document.querySelector("#host")->entityHandle().entity());
      for (Entity child = tree.firstChild(); child != entt::null;
           child = registry.get<donner::components::TreeComponent>(child).nextSibling()) {
        if (const auto* idComponent = registry.try_get<components::IdComponent>(child);
            idComponent != nullptr && idComponent->id() == id) {
          return *registry.get<components::ComputedStyleComponent>(child).properties();
        }
      }
      ADD_FAILURE() << "no host child " << id;
      static const PropertyRegistry kEmpty;
      return kEmpty;
    };
    EXPECT_THAT(styleOf("d").strokeWidth.get(), Optional(Lengthd(2, Lengthd::Unit::None)));
    EXPECT_THAT(styleOf("d").fillOpacity.get(), Optional(0.5));
    EXPECT_THAT(styleOf("n").strokeWidth.get(), Optional(Lengthd(3, Lengthd::Unit::None)));
    EXPECT_THAT(styleOf("n").strokeOpacity.get(), Optional(0.5));
  };

  RenderingContext ctx(registry);
  ctx.instantiateRenderTree(false, warningSink_);
  expectRootRule("first frame");

  const auto& counters = registry.ctx().get<RenderTreeState>().counters;
  auto other = document.querySelector("#other");
  ASSERT_THAT(other, Optional(testing::_));
  const auto fullRebuilds = counters.fullRebuilds;
  const auto classUpdates = counters.retainedUpdates;
  other->setClassName("edited");
  ctx.instantiateRenderTree(false, warningSink_);
  EXPECT_EQ(counters.fullRebuilds, fullRebuilds);
  EXPECT_EQ(counters.retainedUpdates, classUpdates + 1);
  expectRootRule("retained class edit");

  // An ID edit still restyles the document and rebuilds its shadow instances.
  other->setId("other-restyle");
  ctx.instantiateRenderTree(false, warningSink_);
  ASSERT_EQ(counters.fullRebuilds, fullRebuilds + 1);
  EXPECT_THAT(other->getComputedStyle().fill.get(),
              Optional(PaintServer(PaintServer::Solid(css::Color(css::RGBA::RGB(0, 0, 255))))));
  expectRootRule("full restyle");

  const auto retainedUpdates = counters.retainedUpdates;
  document.querySelector("#parent")->setAttribute("opacity", "0.5");
  ctx.instantiateRenderTree(false, warningSink_);
  ASSERT_GT(counters.retainedUpdates, retainedUpdates);
  expectRootRule("retained update");
}

TEST_F(RenderingContextTest, PatternOffscreenShadowRootStructuralPseudoClasses) {
  constexpr std::string_view kSource = R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16">
      <style>
        pattern:root { opacity: 0.1; }
        pattern:nth-child(1) { opacity: 0.5; }
        pattern:nth-child(2) { opacity: 0.2; }
        pattern:nth-last-child(1) { flood-color: green; }
        pattern:nth-last-child(2) { flood-color: red; }
        pattern:nth-of-type(1) { stop-color: green; }
        pattern:nth-of-type(2) { stop-color: red; }
        pattern:nth-last-of-type(1) { lighting-color: green; }
        pattern:nth-last-of-type(2) { lighting-color: red; }
        pattern:first-child:last-child:only-child:first-of-type:last-of-type:only-of-type {
          text-decoration-color: green;
        }
        defs pattern { stroke: red; }
      </style>
      <defs>
        <rect id="unused" width="1" height="1"/>
        <pattern id="pat" width="4" height="4" patternUnits="userSpaceOnUse">
          <rect width="4" height="4" fill="blue"/>
        </pattern>
      </defs>
      <rect width="16" height="16" fill="url(#pat)"/>
    </svg>
  )svg";

  auto document = ParseSVG(kSource);
  Registry& registry = document.registry();
  const Entity pat = document.querySelector("#pat")->entityHandle().entity();

  RenderingContext ctx(registry);
  ctx.instantiateRenderTree(false, warningSink_);

  int roots = 0;
  for (const auto& [entity, shadow] : registry.view<components::ShadowEntityComponent>().each()) {
    if (!registry.all_of<components::ShadowTreeRootComponent>(entity) ||
        shadow.lightEntity != pat) {
      continue;
    }
    ++roots;
    const PropertyRegistry& root =
        *registry.get<components::ComputedStyleComponent>(entity).properties();
    const css::Color green(css::RGBA(0, 0x80, 0, 0xFF));
    EXPECT_THAT(root.opacity.get(), Optional(0.5));
    EXPECT_THAT(root.floodColor.get(), Optional(green));
    EXPECT_THAT(root.stopColor.get(), Optional(green));
    EXPECT_THAT(root.lightingColor.get(), Optional(green));
    EXPECT_THAT(root.textDecorationColor.get(), Optional(green));
    EXPECT_EQ(root.stroke.get(), PaintServer(PaintServer::None()));
  }
  EXPECT_EQ(roots, 1);
}

// --- context-fill / context-stroke resolution ---

/// Matches a ResolvedPaintServer holding a solid color equal to @p expectedColor.
MATCHER_P(IsSolidPaint, expectedColor, "is solid paint " + testing::PrintToString(expectedColor)) {
  const auto* solid = std::get_if<PaintServer::Solid>(&arg);
  if (!solid) {
    *result_listener << "which is not a solid paint (variant index " << arg.index() << ")";
    return false;
  }
  if (solid->color != expectedColor) {
    *result_listener << "whose color is " << solid->color;
    return false;
  }
  return true;
}

/// Matches a ResolvedPaintServer holding PaintServer::None.
MATCHER(IsNoPaint, "is no paint") {
  if (!std::holds_alternative<PaintServer::None>(arg)) {
    *result_listener << "which holds variant index " << arg.index();
    return false;
  }
  return true;
}

/// Matches a ResolvedPaintServer holding a PaintResolvedReference whose contextRemap matches
/// @p remapMatcher.
MATCHER_P(IsPaintReferenceWithRemap, remapMatcher, "is a paint reference with a context remap") {
  const auto* ref = std::get_if<PaintResolvedReference>(&arg);
  if (!ref) {
    *result_listener << "which is not a paint reference (variant index " << arg.index() << ")";
    return false;
  }
  if (!ref->contextRemap.has_value()) {
    *result_listener << "which has no context remap";
    return false;
  }
  return testing::ExplainMatchResult(remapMatcher, *ref->contextRemap, result_listener);
}

/// Matches a PaintContextRemap field-by-field: bounds, entityFromContextTransform,
/// resolveAtDrawTime, seededFromStroke.
MATCHER_P4(RemapIs, boundsMatcher, entityFromContextMatcher, resolveAtDrawTimeValue,
           seededFromStrokeValue, "") {
  bool matched = true;
  if (!testing::ExplainMatchResult(boundsMatcher, arg.contextBounds, result_listener)) {
    *result_listener << " (contextBounds " << arg.contextBounds << ") ";
    matched = false;
  }
  if (!testing::ExplainMatchResult(entityFromContextMatcher, arg.entityFromContextTransform,
                                   result_listener)) {
    *result_listener << " (entityFromContextTransform " << arg.entityFromContextTransform << ") ";
    matched = false;
  }
  if (arg.resolveAtDrawTime != resolveAtDrawTimeValue) {
    *result_listener << " (resolveAtDrawTime is " << arg.resolveAtDrawTime << ") ";
    matched = false;
  }
  if (arg.seededFromStroke != seededFromStrokeValue) {
    *result_listener << " (seededFromStroke is " << arg.seededFromStroke << ") ";
    matched = false;
  }
  return matched;
}

class RenderingContextContextPaintTest : public RenderingContextTest {
protected:
  /// Find the rendering instance whose data entity carries the given id. Prefers shadow
  /// instances (content instantiated through <use> or markers) over the light instance.
  const RenderingInstanceComponent* findInstanceByDataId(Registry& registry, std::string_view id) {
    const RenderingInstanceComponent* result = nullptr;
    for (const Entity entity : registry.view<RenderingInstanceComponent>()) {
      const auto& instance = registry.get<RenderingInstanceComponent>(entity);
      const auto* idComponent = registry.try_get<IdComponent>(instance.dataEntity);
      if (idComponent && idComponent->id() == id) {
        if (result == nullptr || instance.isShadow(registry)) {
          result = &instance;
        }
      }
    }
    return result;
  }
};

TEST_F(RenderingContextContextPaintTest, UseContextSolidPaintsSwapFillAndStroke) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 200 200">
      <defs>
        <path id="consumer" fill="context-stroke" stroke="context-fill" d="M 10 10 H 90 V 90 Z"/>
      </defs>
      <use href="#consumer" fill="blue" stroke="green"/>
    </svg>
  )");

  RenderingContext ctx(document.registry());
  ctx.instantiateRenderTree(false, warningSink_);

  const auto* instance = findInstanceByDataId(document.registry(), "consumer");
  ASSERT_THAT(instance, NotNull());
  EXPECT_THAT(instance->resolvedFill, IsSolidPaint(css::Color(css::RGBA(0, 0x80, 0, 0xFF))));
  EXPECT_THAT(instance->resolvedStroke, IsSolidPaint(css::Color(css::RGBA(0, 0, 0xFF, 0xFF))));
}

TEST_F(RenderingContextContextPaintTest, ContextPaintWithoutContextElementResolvesToNone) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 200 200">
      <rect id="consumer" x="10" y="10" width="80" height="80"
            fill="context-fill" stroke="context-stroke"/>
    </svg>
  )");

  RenderingContext ctx(document.registry());
  ctx.instantiateRenderTree(false, warningSink_);

  const auto* instance = findInstanceByDataId(document.registry(), "consumer");
  ASSERT_THAT(instance, NotNull());
  EXPECT_THAT(instance->resolvedFill, IsNoPaint());
  EXPECT_THAT(instance->resolvedStroke, IsNoPaint());
}

TEST_F(RenderingContextContextPaintTest, UseContextGradientCarriesRemapWithContextBounds) {
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 200 200">
      <linearGradient id="lg">
        <stop offset="0" stop-color="white"/>
        <stop offset="1" stop-color="green"/>
      </linearGradient>
      <defs>
        <g id="g1">
          <rect id="consumer" x="50" y="50" width="100" height="100" fill="context-fill"/>
          <rect x="30" y="40" width="20" height="20" fill="context-fill"/>
        </g>
      </defs>
      <use href="#g1" fill="url(#lg)"/>
    </svg>
  )svg");

  RenderingContext ctx(document.registry());
  ctx.instantiateRenderTree(false, warningSink_);

  const auto* instance = findInstanceByDataId(document.registry(), "consumer");
  ASSERT_THAT(instance, NotNull());

  // The context bounding box is the union of the <use> content in the use's space, and the
  // consumer shares the use's coordinate space (no transforms), so the remap transform is
  // identity and is fully determined at instantiation time.
  EXPECT_THAT(instance->resolvedFill,
              IsPaintReferenceWithRemap(RemapIs(
                  BoxEq(Vector2Eq(30.0, 40.0), Vector2Eq(150.0, 150.0)), TransformIsIdentity(),
                  /*resolveAtDrawTimeValue=*/false, /*seededFromStrokeValue=*/false)));
}

TEST_F(RenderingContextContextPaintTest, UseContextGradientRemapAccountsForConsumerTransform) {
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 200 200">
      <linearGradient id="lg">
        <stop offset="0" stop-color="white"/>
        <stop offset="1" stop-color="green"/>
      </linearGradient>
      <defs>
        <g id="g1" transform="translate(10 20)">
          <rect id="consumer" x="50" y="50" width="100" height="100" fill="context-fill"/>
        </g>
      </defs>
      <use href="#g1" fill="url(#lg)"/>
    </svg>
  )svg");

  RenderingContext ctx(document.registry());
  ctx.instantiateRenderTree(false, warningSink_);

  const auto* instance = findInstanceByDataId(document.registry(), "consumer");
  ASSERT_THAT(instance, NotNull());

  // The consumer sits inside a translate(10 20) group; the paint is evaluated in the use
  // element's space, so the remap maps use space -> consumer local space: translate(-10, -20).
  EXPECT_THAT(instance->resolvedFill,
              IsPaintReferenceWithRemap(
                  RemapIs(testing::_, TransformEq(Transform2d::Translate(Vector2d(-10.0, -20.0))),
                          /*resolveAtDrawTimeValue=*/false, /*seededFromStrokeValue=*/false)));
}

TEST_F(RenderingContextContextPaintTest, MarkerContextPaintsResolveAtDrawTime) {
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 200 200">
      <linearGradient id="lg">
        <stop offset="0" stop-color="white"/>
        <stop offset="1" stop-color="green"/>
      </linearGradient>
      <marker id="m1" refX="10" refY="10" markerWidth="20" markerHeight="20">
        <path id="consumer" d="M 10 0 16 20 H 4 Z" fill="context-fill" stroke="context-stroke"/>
      </marker>
      <path id="host" fill="url(#lg)" stroke="green" d="M 20 30 L 180 30 L 100 170 Z"
            marker-start="url(#m1)"/>
    </svg>
  )svg");

  RenderingContext ctx(document.registry());
  ctx.instantiateRenderTree(false, warningSink_);

  const auto* instance = findInstanceByDataId(document.registry(), "consumer");
  ASSERT_THAT(instance, NotNull());

  // A gradient inherited into marker content is evaluated against the referencing shape's
  // bounding box, with the concrete transform substituted per marker placement at draw time.
  EXPECT_THAT(instance->resolvedFill,
              IsPaintReferenceWithRemap(
                  RemapIs(BoxEq(Vector2Eq(20.0, 30.0), Vector2Eq(180.0, 170.0)), testing::_,
                          /*resolveAtDrawTimeValue=*/true, /*seededFromStrokeValue=*/false)));

  // Solid context paints pass through unchanged.
  EXPECT_THAT(instance->resolvedStroke, IsSolidPaint(css::Color(css::RGBA(0, 0x80, 0, 0xFF))));
}

TEST_F(RenderingContextContextPaintTest, NestedUseTakesInnermostContext) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 200 200">
      <defs>
        <path id="consumer" stroke="context-fill" fill="context-stroke"
              d="M 10 10 H 90 V 90 Z"/>
      </defs>
      <use id="use2" href="#consumer" stroke="green" fill="blue"/>
      <use id="use1" href="#use2" stroke="red" fill="yellow"/>
    </svg>
  )");

  RenderingContext ctx(document.registry());
  ctx.instantiateRenderTree(false, warningSink_);

  // Every instance of the consumer (one per <use>) takes its paints from the *innermost*
  // referencing <use> (use2): the context element is the element referencing the shadow tree
  // the consumer was instantiated into.
  int matched = 0;
  Registry& registry = document.registry();
  for (const Entity entity : registry.view<RenderingInstanceComponent>()) {
    const auto& instance = registry.get<RenderingInstanceComponent>(entity);
    const auto* idComponent = registry.try_get<IdComponent>(instance.dataEntity);
    if (!idComponent || idComponent->id() != "consumer" || !instance.isShadow(registry)) {
      continue;
    }

    ++matched;
    EXPECT_THAT(instance.resolvedFill, IsSolidPaint(css::Color(css::RGBA(0, 0x80, 0, 0xFF))));
    EXPECT_THAT(instance.resolvedStroke, IsSolidPaint(css::Color(css::RGBA(0, 0, 0xFF, 0xFF))));
  }
  EXPECT_EQ(matched, 2);
}

namespace {

/// Runs \p query and returns the declaration bytes that it charges for pseudo-element styles.
std::size_t PseudoStyleBytesOf(Registry& registry, const std::function<void()>& query) {
  StyleResourceBudget budget;
  const StyleResourceBudget::OwnerScope owner(budget);
  const StyleResourceBudget::ActiveRegistryScope active(budget, registry);
  query();
  return budget.declarationByteWork();
}

/// A document with \p levels nested text elements that each have an underline and a pattern of
/// their own for \p paints. The innermost has \p spans spans with a clip path, which use none of
/// the patterns. The first of them is `#s0`.
std::string NestedPatternLines(int levels, std::string_view paints, int spans) {
  std::string svg = R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 200 200">
    <clipPath id="all"><rect width="200" height="200"/></clipPath>)svg";
  std::string open;
  for (int i = 0; i < levels; ++i) {
    const std::string id = "p" + std::to_string(i);
    svg += "<pattern id='" + id +
           "' width='4' height='4' patternUnits='userSpaceOnUse'><rect width='2' "
           "height='2'/></pattern>";
    open += i == 0 ? "<text y='20'" : "<tspan";
    open += " text-decoration='underline'";
    if (paints.find("fill") != std::string_view::npos) {
      open += " fill='url(#" + id + ")'";
    }
    if (paints.find("stroke") != std::string_view::npos) {
      open += " stroke='url(#" + id + ")'";
    }
    open += ">";
  }
  svg += open;
  for (int i = 0; i < spans; ++i) {
    svg += "<tspan id='s" + std::to_string(i) +
           "' clip-path='url(#all)' fill='green' stroke='none'>X</tspan>";
  }
  for (int i = 1; i < levels; ++i) {
    svg += "</tspan>";
  }
  return svg + "</text></svg>";
}

/// How many patterns the instance of each span of \ref NestedPatternLines records.
std::vector<std::size_t> SpanPatternCounts(SVGDocument& document) {
  std::vector<std::size_t> counts;
  for (std::optional<SVGElement> span = document.querySelector("#s0"); span;
       span = span->nextSibling()) {
    const auto* instance = document.registry().try_get<RenderingInstanceComponent>(
        span->unsafeEntityHandle().entity());
    EXPECT_THAT(instance, NotNull()) << "span " << counts.size();
    counts.push_back(instance != nullptr ? instance->spanPatternPaints.size() : 0);
  }
  return counts;
}

}  // namespace

/// A span shows the lines of at most 64 elements. With more, it shows none and needs no pattern.
TEST_F(RenderingContextTest, SpanWithAnEffectRecordsThePatternsOfUpTo64Lines) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  struct Case {
    int levels;
    std::string_view paints;
    std::size_t expected;
  };
  for (const Case& c :
       {Case{1, "fill", 1}, Case{3, "fill stroke", 6}, Case{64, "fill", 64}, Case{65, "fill", 0}}) {
    SCOPED_TRACE(testing::Message() << c.levels << " levels, " << c.paints);
    SVGDocument document = ParseSVG(NestedPatternLines(c.levels, c.paints, 2));
    RenderingContext context(document.registry());
    context.instantiateRenderTree(false, warningSink_);
    EXPECT_THAT(SpanPatternCounts(document), ElementsAre(c.expected, c.expected));
  }
}

/// The spans of one render tree record at most 65,536 patterns of lines. The first spans get them,
/// and each build of the tree counts from zero, so a redraw shows the same picture.
TEST_F(RenderingContextTest, RenderTreeLimitsThePatternsOfLinesAroundSpansWithAnEffect) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  constexpr int kSpans = 550;
  constexpr std::size_t kPatternsOfASpan = 120;
  SVGDocument document = ParseSVG(NestedPatternLines(60, "fill stroke", kSpans));
  RenderingContext context(document.registry());
  std::vector<std::size_t> expected(kSpans, 0);
  std::fill_n(expected.begin(), 546, kPatternsOfASpan);
  expected[546] = 65'536 - 546 * kPatternsOfASpan;
  for (int build = 0; build < 2; ++build) {
    SCOPED_TRACE(testing::Message() << "build " << build);
    context.instantiateRenderTree(false, warningSink_);
    EXPECT_THAT(SpanPatternCounts(document), testing::ElementsAreArray(expected));
    context.invalidateRenderTree();
  }
}

/// The box of a text is measured once per render tree, however many spans have a pattern line that
/// needs it.
TEST_F(RenderingContextTest, PatternLinesOfManySpansMeasureTheTextOnce) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  const auto layoutCalls = [&](int spans) {
    std::string svg = R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 200 200">
      <clipPath id="all"><rect width="200" height="200"/></clipPath>
      <path id="curve" d="M8 40C8 0 120 0 120 40" fill="none"/>
      <pattern id="box" width="0.5" height="0.5"><rect width="2" height="2"/></pattern>
      <text id="text" y="80" fill="url(#box)" text-decoration="underline"><textPath
        href="#curve" method="stretch">A</textPath>)svg";
    for (int i = 0; i < spans; ++i) {
      svg += "<tspan clip-path='url(#all)' fill='green'>X</tspan>";
    }
    SVGDocument document = ParseSVG(svg + "</text></svg>");
    Registry& registry = document.registry();
    // Enough to measure one line segment, but not the curve.
    DocumentResourceFamilyBudget::Limits limits;
    limits.textPathMeasurementWorkUnits = 2;
    registry.ctx().get<DocumentResourceFamilyContext>().budget =
        std::make_shared<DocumentResourceFamilyBudget>(limits);
    RenderingContext context(registry);
    context.instantiateRenderTree(false, warningSink_);
    const auto* geometry = document.querySelector("#text")
                               ->unsafeEntityHandle()
                               .try_get<ComputedTextGeometryComponent>();
    EXPECT_THAT(geometry, testing::Pointee(testing::Field(
                              &ComputedTextGeometryComponent::retryAfterTextPathWorkRejection,
                              testing::IsTrue())));
    return registry.ctx().get<TextEngine>().layoutCallCountForTesting();
  };
  const std::size_t few = layoutCalls(2);
  EXPECT_THAT(few, Gt(0u));
  EXPECT_THAT(layoutCalls(20), Eq(few));
}

/// Every public query that measures reused text has its own allowance for pseudo-element styles.
/// One that used the budget of the document would stop applying them after enough repeats.
TEST_F(RenderingContextTest, QueriesOfReusedTextLeaveDocumentStyleBudgetUnchanged) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = ParseSVG(R"svg(
    <svg id="root" xmlns="http://www.w3.org/2000/svg" viewBox="0 0 200 200">
      <style>text::first-letter { font-size: 100px; stroke: red; stroke-width: 4px; }</style>
      <defs><text id="t" x="10" y="100" font-size="10">AAAA</text></defs>
      <g id="uses"><use id="u" href="#t"/><use href="#t"/></g>
      <g id="turned" style="transform: rotate(10deg); transform-box: fill-box"><use href="#t"/></g>
    </svg>
  )svg");
  Registry& registry = document.registry();
  RenderingContext context(registry);
  context.instantiateRenderTree(false, warningSink_);

  const auto element = [&](std::string_view selector) {
    return document.querySelector(selector)->cast<SVGGraphicsElement>();
  };
  const SVGGraphicsElement text = element("#t");
  const SVGGraphicsElement use = element("#u");
  const Entity useEntity = use.unsafeEntityHandle().entity();
  const std::array<Entity, 1> lightEntities{text.unsafeEntityHandle().entity()};
  const Vector2d point(30, 60);
  const Box2d rect({20, 50}, {40, 70});
  const std::vector<Entity> hits = context.findAllIntersecting(point);
  ASSERT_THAT(hits, testing::Not(testing::IsEmpty()));

  struct Query {
    std::string_view name;
    std::function<void()> run;
  };
  const std::vector<Query> queries{
      {"findIntersecting", [&] { (void)context.findIntersecting(point); }},
      {"findAllIntersecting", [&] { (void)context.findAllIntersecting(point); }},
      {"findIntersectingRect", [&] { (void)context.findIntersectingRect(rect); }},
      {"captureHitGeometry", [&] { (void)context.captureHitGeometry(); }},
      {"getWorldBounds", [&] { (void)context.getWorldBounds(hits.back()); }},
      {"useWorldBounds", [&] { (void)context.useWorldBounds(useEntity); }},
      {"sharedUseWorldBounds", [&] { (void)context.sharedUseWorldBounds(useEntity); }},
      {"useContentWorldBounds",
       [&] { (void)context.useContentWorldBounds(useEntity, lightEntities); }},
      {"sharedUseContentWorldBounds",
       [&] { (void)context.sharedUseContentWorldBounds(useEntity, lightEntities); }},
      {"findUseIntersections", [&] { (void)context.findUseIntersections(useEntity, rect); }},
      {"getBBox", [&] { (void)element("#uses").getBBox({.stroke = true}); }},
      {"transform", [&] { (void)element("#turned").transform(); }},
      {"getCTM", [&] { (void)element("#turned").getCTM(); }},
      {"getScreenCTM", [&] { (void)element("#turned").getScreenCTM(); }},
      {"getIntersectionList", [&] { (void)document.svgElement().getIntersectionList(rect); }},
      {"checkIntersection",
       [&] { (void)document.svgElement().checkIntersection(element("#uses"), rect); }},
      {"textOccurrenceGeometry",
       [&] {
         (void)DonnerController(document).textOccurrenceGeometry(use, text.cast<SVGTextElement>());
       }},
      {"ComputeAccessibilityTree", [&] { (void)ComputeAccessibilityTree(document); }},
  };
  for (const Query& query : queries) {
    SCOPED_TRACE(query.name);
    query.run();
    const auto* documentBudget = registry.ctx().find<StyleResourceBudget>();
    ASSERT_THAT(documentBudget, NotNull());
    const std::size_t before = documentBudget->declarationByteWork();
    query.run();
    EXPECT_THAT(documentBudget->declarationByteWork(), Eq(before));
    EXPECT_THAT(PseudoStyleBytesOf(registry, query.run), Gt(0u))
        << "This query resolves no pseudo-element style, so the check above shows nothing.";
  }
}

/// Moving an element discards its cached transform, but it does not restyle the document and so
/// does not reset the document's budget. Each query after a move needs its own allowance.
TEST_F(RenderingContextTest, TransformQueriesAfterMovesLeaveDocumentStyleBudgetUnchanged) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 200 200">
      <style>text::first-letter { font-size: 100px; }</style>
      <defs>
        <text id="t" x="10" y="100" font-size="10">AAAA</text>
        <clipPath id="clip"><rect width="50" height="50"/></clipPath>
      </defs>
      <g id="moved" style="transform-box: fill-box" clip-path="url(#clip)">
        <use id="inner" href="#t"/>
        <rect id="box" width="20" height="20"/>
        <image id="picture" width="20" height="20"/>
      </g>
    </svg>
  )svg");
  Registry& registry = document.registry();
  RenderingContext context(registry);
  context.instantiateRenderTree(false, warningSink_);

  const SVGGeometryElement box = document.querySelector("#box")->cast<SVGGeometryElement>();
  const SVGImageElement picture = document.querySelector("#picture")->cast<SVGImageElement>();
  SVGGraphicsElement moved = document.querySelector("#moved")->cast<SVGGraphicsElement>();
  const SVGGraphicsElement inner = document.querySelector("#inner")->cast<SVGGraphicsElement>();
  double offset = 0.0;
  const auto move = [&] { moved.setTransform(Transform2d::Translate(++offset, 0.0)); };

  struct Query {
    std::string_view name;
    std::function<void()> run;
  };
  const std::vector<Query> queries{
      {"elementFromWorld",
       [&] {
         move();
         (void)moved.elementFromWorld();
       }},
      {"localTransformForDocumentPose",
       [&] {
         move();
         EXPECT_THAT(inner.localTransformForDocumentPose(Transform2d()),
                     testing::Optional(testing::_));
       }},
      {"resolvedSimpleClipPathOutline",
       [&] {
         move();
         EXPECT_THAT(moved.resolvedSimpleClipPathOutline(128, 256, 16384),
                     testing::Optional(testing::_));
       }},
      {"SVGGeometryElement::worldBounds",
       [&] {
         move();
         EXPECT_THAT(box.worldBounds(), testing::Optional(testing::_));
       }},
      {"SVGGeometryElement::isPointInStroke",
       [&] {
         move();
         (void)box.isPointInStroke(Vector2d());
       }},
      {"SVGImageElement::worldBounds",
       [&] {
         move();
         EXPECT_THAT(picture.worldBounds(), testing::Optional(testing::_));
       }},
  };
  for (const Query& query : queries) {
    SCOPED_TRACE(query.name);
    query.run();
    const auto* documentBudget = registry.ctx().find<StyleResourceBudget>();
    ASSERT_THAT(documentBudget, NotNull());
    const std::size_t before = documentBudget->declarationByteWork();
    query.run();
    EXPECT_THAT(documentBudget->declarationByteWork(), Eq(before));
    EXPECT_THAT(PseudoStyleBytesOf(registry, query.run), Gt(0u))
        << "This query resolves no pseudo-element style, so the check above shows nothing.";
  }
}

/// The transform of an element that is not rendered is computed by the query itself, not by the
/// preparation before it. That measures the text of a sibling again after each move.
/// The `<a>` is needed: a `<use>` in `<defs>` with only `<g>` elements between them has no shadow
/// tree, so its text would not be measured.
TEST_F(RenderingContextTest, QueriesNextToUnrenderedTextLeaveDocumentStyleBudgetUnchanged) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  SVGDocument document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 200 200">
      <style>text::first-letter { font-size: 100px; }</style>
      <defs><text id="t" x="10" y="100" font-size="10">AAAA</text></defs>
      <g id="moved">
        <defs>
          <g transform="scale(2)" style="transform-box: fill-box">
            <a><use href="#t"/></a>
            <rect id="source" width="20" height="20"/>
            <svg id="nested" width="20" height="20"><rect id="inside" width="5" height="5"/></svg>
          </g>
        </defs>
        <use id="u" href="#source"/>
        <use id="other" href="#source"/>
      </g>
    </svg>
  )svg");
  Registry& registry = document.registry();
  RenderingContext context(registry);
  context.instantiateRenderTree(false, warningSink_);

  SVGGraphicsElement moved = document.querySelector("#moved")->cast<SVGGraphicsElement>();
  const SVGUseElement use = document.querySelector("#u")->cast<SVGUseElement>();
  const SVGSVGElement nested = document.querySelector("#nested")->cast<SVGSVGElement>();
  const SVGElement inside = *document.querySelector("#inside");
  double offset = 0.0;
  const auto move = [&] { moved.setTransform(Transform2d::Translate(++offset, 0.0)); };

  struct Query {
    std::string_view name;
    std::function<void()> run;
  };
  const std::vector<Query> queries{
      {"instanceReference",
       [&] {
         move();
         EXPECT_THAT(use.instanceReference(), testing::Optional(testing::_));
       }},
      {"sharedInstanceTransforms",
       [&] {
         move();
         EXPECT_THAT(use.sharedInstanceTransforms(), testing::SizeIs(1));
       }},
      {"checkIntersection",
       [&] {
         move();
         (void)nested.checkIntersection(inside, Box2d::FromXYWH(0, 0, 10, 10));
       }},
  };
  for (const Query& query : queries) {
    SCOPED_TRACE(query.name);
    query.run();
    const auto* documentBudget = registry.ctx().find<StyleResourceBudget>();
    ASSERT_THAT(documentBudget, NotNull());
    const std::size_t before = documentBudget->declarationByteWork();
    const auto fullRebuilds = registry.ctx().get<RenderTreeState>().counters.fullRebuilds;
    query.run();
    EXPECT_THAT(documentBudget->declarationByteWork(), Eq(before));
    EXPECT_THAT(registry.ctx().get<RenderTreeState>().counters.fullRebuilds, Eq(fullRebuilds))
        << "A full rebuild resets the budget, so the check above shows nothing.";
    EXPECT_THAT(PseudoStyleBytesOf(registry, query.run), Gt(0u))
        << "This query resolves no pseudo-element style, so the check above shows nothing.";
  }
}

namespace {

constexpr int kReusedTexts = 8;

/// A text whose first letter is ten times larger than the text, and \p uses that refer to it.
std::string ReusedEnlargedLetterSource(std::string_view uses) {
  return R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 2000 200">
      <style>text::first-letter { font-size: 100px; }</style>
      <defs><text id="t" x="10" y="100" font-size="10">A</text></defs>)svg" +
         std::string(uses) + "</svg>";
}

/// Gives the document, and so each of its queries, an allowance of \p bytes for style work.
void LimitDeclarationBytes(Registry& registry, std::size_t bytes) {
  StyleResourceBudget::Limits limits;
  limits.declarationByteWork = bytes;
  registry.ctx().erase<StyleResourceBudget>();
  registry.ctx().emplace<StyleResourceBudget>(limits);
}

}  // namespace

/// A hit test over many `<use>` elements has one allowance for all of them, not one for each.
TEST_F(RenderingContextTest, HitTestOverManyUsesHasOnePseudoStyleAllowance) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  std::string uses;
  for (int i = 0; i < kReusedTexts; ++i) {
    uses += R"(<use href="#t"/>)";
  }
  SVGDocument document = ParseSVG(ReusedEnlargedLetterSource(uses));
  Registry& registry = document.registry();
  RenderingContext context(registry);
  context.instantiateRenderTree(false, warningSink_);

  // Only the enlarged letter covers this point.
  const auto hits = [&] { return context.findAllIntersecting(Vector2d(30, 60)); };
  ASSERT_THAT(hits(), testing::SizeIs(kReusedTexts));
  const std::size_t allBytes = PseudoStyleBytesOf(registry, [&] { (void)hits(); });
  ASSERT_THAT(allBytes, Gt(0u));

  LimitDeclarationBytes(registry, allBytes / 2);
  const std::vector<Entity> limitedHits = hits();
  EXPECT_THAT(limitedHits,
              testing::SizeIs(testing::AllOf(Gt(0u), Lt(static_cast<std::size_t>(kReusedTexts)))));
  EXPECT_THAT(hits(), testing::ElementsAreArray(limitedHits))
      << "The next query starts with a new allowance.";
}

/// The same holds for the bounding box of a group.
TEST_F(RenderingContextTest, BBoxOverManyUsesHasOnePseudoStyleAllowance) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  std::string uses = R"(<g id="row">)";
  for (int i = 0; i < kReusedTexts; ++i) {
    uses += "<use href=\"#t\" x=\"" + std::to_string(200 * i) + "\"/>";
  }
  uses += "</g>";
  SVGDocument document = ParseSVG(ReusedEnlargedLetterSource(uses));
  Registry& registry = document.registry();
  RenderingContext(registry).instantiateRenderTree(false, warningSink_);

  const auto rowWidth = [&] {
    return document.querySelector("#row")->cast<SVGGraphicsElement>().getBBox().width();
  };
  const double fullWidth = rowWidth();
  const std::size_t allBytes = PseudoStyleBytesOf(registry, [&] { (void)rowWidth(); });
  ASSERT_THAT(allBytes, Gt(0u));

  // The last letter in the row is then measured without its pseudo-element style.
  LimitDeclarationBytes(registry, allBytes / 2);
  const double limitedWidth = rowWidth();
  EXPECT_THAT(limitedWidth, Lt(fullWidth));
  EXPECT_THAT(rowWidth(), Eq(limitedWidth)) << "The next query starts with a new allowance.";
}

namespace {

/// The stored computed style of each element that has one.
std::vector<std::pair<Entity, const ComputedStyle*>> StoredStyles(const Registry& registry) {
  std::vector<std::pair<Entity, const ComputedStyle*>> result;
  for (const auto [entity, style] : registry.view<const ComputedStyleComponent>().each()) {
    result.emplace_back(entity, style.style.get());
  }
  return result;
}

/// A deep element, with a class on its group, next to elements that a query should not visit.
std::string SourceWithManySiblings() {
  std::string siblings;
  for (int i = 0; i < 100; ++i) {
    siblings += "<rect/>";
  }
  return R"(<svg xmlns="http://www.w3.org/2000/svg"><style>.hidden { display: none }</style>
      <g id="group"><rect id="target"/>)" +
         siblings + "</g></svg>";
}

}  // namespace

TEST_F(RenderingContextTest, FindInnermostRenderedLeavesNothingBehind) {
  SVGDocument document = ParseSVG(SourceWithManySiblings());
  Registry& registry = document.registry();
  const EntityHandle target = document.querySelector("#target")->entityHandle();
  const Entity root = document.svgElement().entityHandle().entity();

  const auto stylesOfParser = StoredStyles(registry);
  EXPECT_THAT(FindInnermostRendered(target), Eq(target.entity()));
  EXPECT_THAT(StoredStyles(registry), Eq(stylesOfParser));

  RenderingContext(registry).instantiateRenderTree(false, warningSink_);
  EXPECT_THAT(target.all_of<RenderingInstanceComponent>(), Eq(true));
  document.querySelector("#group")->setAttribute("class", "hidden");
  const auto styles = StoredStyles(registry);
  const RenderTreeState state = registry.ctx().get<RenderTreeState>();
  const std::size_t dirtyCount = registry.view<DirtyFlagsComponent>().size();
  const StyleCascadeCounters before = registry.ctx().get<StyleCascadeMetrics>().counters;

  EXPECT_THAT(FindInnermostRendered(target), Eq(root));

  EXPECT_THAT(StoredStyles(registry), Eq(styles));
  const RenderTreeState& stateAfter = registry.ctx().get<RenderTreeState>();
  EXPECT_THAT(stateAfter.needsFullStyleRecompute, Eq(state.needsFullStyleRecompute));
  EXPECT_THAT(stateAfter.needsFullRebuild, Eq(state.needsFullRebuild));
  EXPECT_THAT(stateAfter.preRenderStylesCurrent, Eq(state.preRenderStylesCurrent));
  EXPECT_THAT(registry.view<DirtyFlagsComponent>().size(), Eq(dirtyCount));
  const StyleCascadeCounters work = registry.ctx().get<StyleCascadeMetrics>().counters - before;
  EXPECT_THAT(work.elementsCascaded, Eq(3u)) << "The element and its two ancestors.";

  RenderingContext(registry).instantiateRenderTree(false, warningSink_);
  EXPECT_THAT(target.all_of<RenderingInstanceComponent>(), Eq(false));
}

/// These flags make the next draw compute all styles again.
TEST_F(RenderingContextTest, FindInnermostRenderedKeepsTheFlagsOfFontSizes) {
  SVGDocument document = ParseSVG(R"(<svg xmlns="http://www.w3.org/2000/svg">
      <g style="font-size: 2vw"><rect id="target" style="font-size: 2ex"/></g></svg>)");
  Registry& registry = document.registry();
  const auto& viewportFontSizes = registry.ctx().emplace<ViewportFontSizeState>();
  const auto& metricFontSizes = registry.ctx().emplace<FontMetricFontSizeState>();
  const EntityHandle target = document.querySelector("#target")->entityHandle();
  for (const bool value : {false, true}) {
    SCOPED_TRACE(value);
    viewportFontSizes.present = value;
    viewportFontSizes.needsOwnerReplay = value;
    metricFontSizes.present = value;
    EXPECT_THAT(FindInnermostRendered(target), Eq(target.entity()));
    EXPECT_THAT(viewportFontSizes.present.load(), Eq(value));
    EXPECT_THAT(viewportFontSizes.needsOwnerReplay.load(), Eq(value));
    EXPECT_THAT(metricFontSizes.present.load(), Eq(value));
  }
}

/// A script can ask again and again between two draws.
TEST_F(RenderingContextTest, FindInnermostRenderedDoesNotUseUpTheStyleBudget) {
  SVGDocument document = ParseSVG(SourceWithManySiblings());
  Registry& registry = document.registry();
  RenderingContext(registry).instantiateRenderTree(false, warningSink_);
  document.querySelector("#group")->setAttribute("class", "hidden");
  const EntityHandle target = document.querySelector("#target")->entityHandle();
  const Entity root = document.svgElement().entityHandle().entity();

  StyleResourceBudget::Limits limits;
  limits.ruleElementMatches = 100;
  registry.ctx().erase<StyleResourceBudget>();
  registry.ctx().emplace<StyleResourceBudget>(limits);
  for (int i = 0; i < 200; ++i) {
    ASSERT_THAT(FindInnermostRendered(target), Eq(root)) << i;
  }
  EXPECT_THAT(registry.ctx().get<StyleResourceBudget>().rejected(), Eq(false));
}

TEST_F(RenderingContextTest, PreferredColorSchemeRestylesOnlyDocumentsThatDependOnIt) {
  struct Case {
    std::string_view description;
    std::string_view content;
    bool restyles;
  };
  const std::array<Case, 6> cases = {{
      {"no color scheme", "<rect fill='canvas'/>", false},
      {"normal", "<rect fill='canvas' style='color-scheme: normal'/>", false},
      {"one scheme", "<rect fill='canvas' style='color-scheme: dark'/>", false},
      {"both schemes", "<rect fill='canvas' style='color-scheme: light dark'/>", true},
      {"both schemes on an ancestor",
       "<g style='color-scheme: dark light'><rect fill='canvas'/></g>", true},
      {"media query", "<style>@media (prefers-color-scheme: dark) { rect { fill: red } }</style>",
       true},
  }};
  for (const Case& testCase : cases) {
    SCOPED_TRACE(testCase.description);
    SVGDocument document = ParseSVG("<svg xmlns='http://www.w3.org/2000/svg'>" +
                                    std::string(testCase.content) + "</svg>");
    RenderingContext context(document.registry());
    context.instantiateRenderTree(false, warningSink_);
    EXPECT_THAT(context.setMedia({.colorScheme = css::ColorScheme::Dark}, std::nullopt),
                Eq(testCase.restyles));
  }
}

namespace {

/// A document of \p levels nested groups around one rectangle. The transform of each group depends
/// on the bounds of its content. The groups use each of the four boxes in turn, and have the ids
/// "g1" (the outermost), "g2" and so on.
std::string NestedTransformBoxes(int levels) {
  constexpr std::array<std::string_view, 4> kBoxes = {"fill-box", "stroke-box", "content-box",
                                                      "border-box"};
  std::string source(kSvgPrefix);
  for (int i = 0; i < levels; ++i) {
    source += "<g id=\"g" + std::to_string(i + 1) + "\" transform=\"rotate(10)\" style=\"" +
              "transform-origin: 50% 50%; transform-box: " + std::string(kBoxes[i % 4]) + "\">";
  }
  source += R"svg(<rect id="rect" x="40" y="40" width="20" height="20" stroke="black"/>)svg";
  for (int i = 0; i < levels; ++i) {
    source += "</g>";
  }
  return source + "</svg>";
}

SVGGraphicsElement GraphicsElement(SVGDocument& document, const std::string& selector) {
  return document.querySelector(selector)->cast<SVGGraphicsElement>();
}

/// How often \p work measures the content of an element for the reference box of its transform.
std::uint64_t CountTransformReferenceBoxes(SVGDocument& document,
                                           const std::function<void()>& work) {
  const auto count = [&document]() -> std::uint64_t {
    const auto* state = document.registry().ctx().find<RenderTreeState>();
    return state != nullptr ? state->counters.transformReferenceBoxes : 0;
  };
  const std::uint64_t before = count();
  work();
  return count() - before;
}

/// Runs the query of getBBox(), but not getBBox() itself. That puts the counters back at its end.
void QueryBoundingBox(const SVGGraphicsElement& element) {
  (void)ComputeBoundingBox(element.unsafeEntityHandle(), BoundingBoxOptions());
}

constexpr std::array<int, 3> kTransformBoxLevels = {4, 7, 10};

/// Adds a group with a rectangle and \p branches smaller trees of \p levels - 1 to \p source. The
/// transform of each group depends on the bounds of its content. Returns the number of groups.
int AppendTransformBoxTree(int levels, int branches, std::string& source) {
  source += R"svg(<g transform="rotate(10)" style="transform-origin: 50% 50%; )svg"
            R"svg(transform-box: fill-box"><rect width="20" height="10"/>)svg";
  int groups = 1;
  for (int i = 0; levels > 1 && i < branches; ++i) {
    groups += AppendTransformBoxTree(levels - 1, branches, source);
  }
  source += "</g>";
  return groups;
}

/// Passes of one frame that need the reference boxes: the layout, the layout again once shapes and
/// text are known, and the render tree.
constexpr std::uint64_t kPassesPerFrame = 3;

}  // namespace

TEST_F(RenderingContextTest, FrameMeasuresEachTransformReferenceBoxOncePerPass) {
  for (const int levels : kTransformBoxLevels) {
    SCOPED_TRACE(levels);
    SVGDocument document = ParseSVG(NestedTransformBoxes(levels));
    RenderingContext context(document.registry());
    const auto prepare = [&] { context.instantiateRenderTree(false, warningSink_); };

    EXPECT_THAT(CountTransformReferenceBoxes(document, prepare),
                testing::AllOf(Gt(0u), testing::Le(kPassesPerFrame * levels)));
  }
}

TEST_F(RenderingContextTest, FrameAfterAnEditMeasuresEachTransformReferenceBoxOncePerPass) {
  for (const int levels : kTransformBoxLevels) {
    SCOPED_TRACE(levels);
    SVGDocument document = ParseSVG(NestedTransformBoxes(levels));
    RenderingContext context(document.registry());
    const auto prepare = [&] { context.instantiateRenderTree(false, warningSink_); };
    prepare();

    GraphicsElement(document, "#rect").setTransform(Transform2d::Translate({5, 0}));
    EXPECT_THAT(CountTransformReferenceBoxes(document, prepare),
                testing::AllOf(Gt(0u), testing::Le(kPassesPerFrame * levels)))
        << "after a move";

    GraphicsElement(document, "#rect").setAttribute("width", "30");
    EXPECT_THAT(CountTransformReferenceBoxes(document, prepare),
                testing::AllOf(Gt(0u), testing::Le(kPassesPerFrame * levels)))
        << "after a new width";
  }
}

/// The frame keeps its computed components and recomputes the changed transforms in one pass.
TEST_F(RenderingContextTest, FrameAfterManyEditsMeasuresEachTransformReferenceBoxOncePerPass) {
  for (const int levels : kTransformBoxLevels) {
    SCOPED_TRACE(levels);
    SVGDocument document = ParseSVG(NestedTransformBoxes(levels));
    RenderingContext context(document.registry());
    const auto prepare = [&] { context.instantiateRenderTree(false, warningSink_); };
    prepare();
    const RenderTreeState& state = document.registry().ctx().get<RenderTreeState>();
    const std::uint64_t retainedBefore = state.counters.retainedUpdates;

    for (int level = 1; level <= levels; ++level) {
      GraphicsElement(document, "#g" + std::to_string(level))
          .setTransform(Transform2d::Rotate(0.2));
    }

    EXPECT_THAT(CountTransformReferenceBoxes(document, prepare),
                testing::AllOf(Gt(0u), testing::Le(kPassesPerFrame * levels)));
    EXPECT_THAT(state.counters.retainedUpdates - retainedBefore, Eq(1u));
  }
}

TEST_F(RenderingContextTest, GroupsWithSeveralGroupsMeasureEachTransformReferenceBoxOnce) {
  std::string source(kSvgPrefix);
  const int groups = AppendTransformBoxTree(/*levels=*/4, /*branches=*/3, source);
  ASSERT_THAT(groups, Eq(40));
  SVGDocument document = ParseSVG(source + R"(</svg>)");
  RenderingContext context(document.registry());
  const auto prepare = [&] { context.instantiateRenderTree(false, warningSink_); };
  EXPECT_THAT(CountTransformReferenceBoxes(document, prepare),
              testing::AllOf(Gt(0u), testing::Le(kPassesPerFrame * groups)))
      << "first frame";

  const SVGGraphicsElement deepest = GraphicsElement(document, "g > g > g > g");
  const auto query = [&] { (void)deepest.getCTM(); };
  GraphicsElement(document, "g > g > g > g > rect").setAttribute("width", "30");
  EXPECT_THAT(CountTransformReferenceBoxes(document, query),
              testing::AllOf(Gt(0u), testing::Le(static_cast<std::uint64_t>(groups))))
      << "query after an edit";
  EXPECT_THAT(CountTransformReferenceBoxes(document, prepare),
              testing::AllOf(Gt(0u), testing::Le(kPassesPerFrame * groups)))
      << "frame after an edit";
}

TEST_F(RenderingContextTest, QueryMeasuresEachTransformReferenceBoxOnce) {
  for (const int levels : kTransformBoxLevels) {
    SVGDocument document = ParseSVG(NestedTransformBoxes(levels));
    RenderingContext(document.registry()).instantiateRenderTree(false, warningSink_);
    const SVGGraphicsElement outermost = GraphicsElement(document, "#g1");
    const SVGGraphicsElement innermost = GraphicsElement(document, "#g" + std::to_string(levels));
    const std::array<std::pair<std::string_view, std::function<void()>>, 6> queries = {{
        {"getCTM", [&] { (void)innermost.getCTM(); }},
        {"getScreenCTM", [&] { (void)innermost.getScreenCTM(); }},
        {"transform", [&] { (void)outermost.transform(); }},
        {"getBBox", [&] { QueryBoundingBox(outermost); }},
        {"getCTM after an edit",
         [&] {
           GraphicsElement(document, "#rect").setAttribute("width", "30");
           (void)innermost.getCTM();
         }},
        // The edit drops the cached transforms.
        {"elementFromWorld",
         [&] {
           GraphicsElement(document, "#rect").setTransform(Transform2d::Translate({5, 0}));
           (void)innermost.elementFromWorld();
         }},
    }};
    for (const auto& [name, query] : queries) {
      SCOPED_TRACE(testing::Message() << name << ", levels: " << levels);
      EXPECT_THAT(CountTransformReferenceBoxes(document, query),
                  testing::AllOf(Gt(0u), testing::Le(static_cast<std::uint64_t>(levels))));
    }
  }
}

TEST_F(RenderingContextTest, FeImageFragmentMeasuresEachTransformReferenceBoxOnce) {
  for (const int levels : kTransformBoxLevels) {
    SCOPED_TRACE(levels);
    std::string source = NestedTransformBoxes(levels);
    source.insert(source.rfind("</svg>"), R"svg(<rect id="host" width="1" height="1"/>)svg");
    SVGDocument document = ParseSVG(source);
    RenderingContext context(document.registry());
    context.instantiateRenderTree(false, warningSink_);
    const Entity host = GraphicsElement(document, "#host").unsafeEntityHandle().entity();
    const Entity target = GraphicsElement(document, "#g1").unsafeEntityHandle().entity();

    std::optional<RenderingContext::FeImageSubtreeResult> fragment;
    EXPECT_THAT(
        CountTransformReferenceBoxes(
            document, [&] { fragment = context.createFeImageShadowTree(host, target, false); }),
        testing::AllOf(Gt(0u), testing::Le(static_cast<std::uint64_t>(levels))));
    EXPECT_THAT(fragment, Optional(testing::_));
  }
}

/// The groups are in `<defs>`, so only the query expands the `<use>` in each of them.
TEST_F(RenderingContextTest, BoundingBoxQueryWithUsesMeasuresEachTransformReferenceBoxOnce) {
  for (const int levels : kTransformBoxLevels) {
    SCOPED_TRACE(levels);
    std::string source = R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="200" height="200">
        <defs><rect id="far" width="10" height="10"/>)svg";
    for (int level = 1; level <= levels; ++level) {
      source +=
          "<g id=\"g" + std::to_string(level) +
          R"svg(" transform="rotate(10)" style="transform-box: fill-box; transform-origin: 50% 50%">)svg" +
          R"svg(<use href="#far"/><rect x="40" y="40" width="20" height="20"/>)svg";
    }
    for (int level = 1; level <= levels; ++level) {
      source += "</g>";
    }
    SVGDocument document = ParseSVG(source + "</defs></svg>");
    RenderingContext(document.registry()).instantiateRenderTree(false, warningSink_);

    EXPECT_THAT(CountTransformReferenceBoxes(
                    document, [&] { QueryBoundingBox(GraphicsElement(document, "#g1")); }),
                testing::AllOf(Gt(0u), testing::Le(static_cast<std::uint64_t>(levels))));
  }
}

/// The query gives `#use` its content only when it gets there, after it placed `#inner`. The clip
/// then measures `#outer` again, now with that content in the transform reference box of `#inner`.
/// With one box for both, `#inner` would be from (0, 0) to (40, 40), so the first placement is a
/// known error. This test only expects that the clip does not use the old box as well.
TEST_F(RenderingContextTest, BoundingBoxQueryMeasuresAgainAfterItExpandsAUse) {
  SVGDocument document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" width="200" height="200">
      <defs>
        <clipPath id="upper-half" clipPathUnits="objectBoundingBox">
          <rect width="1" height="0.5"/>
        </clipPath>
        <rect id="far" width="10" height="10"/>
        <g id="outer" clip-path="url(#upper-half)">
          <g id="inner" transform="scale(2)" style="transform-box: fill-box; transform-origin: 0 0">
            <rect x="10" y="10" width="10" height="10"/>
            <use id="use" href="#far"/>
          </g>
        </g>
      </defs>
    </svg>)svg");

  // The content is placed from (-10, -10) to (30, 30), and the clip from (0, 0) to (40, 20).
  EXPECT_THAT(GraphicsElement(document, "#outer").getBBox({.clipped = true}),
              BoxEq(Vector2Near(0, 0), Vector2Near(30, 20)));
}

/// A pass has one box for each group, and no box is left once it ends.
TEST_F(RenderingContextTest, TransformReferenceBoxesLastForOnePass) {
  constexpr int kLevels = 10;
  SVGDocument document = ParseSVG(NestedTransformBoxes(kLevels));
  Registry& registry = document.registry();
  RenderingContext(registry).instantiateRenderTree(false, warningSink_);
  const auto countBoxes = [&registry] {
    const auto& boxes = registry.ctx().get<TransformReferenceBoxes>();
    return boxes.byElement[0].size() + boxes.byElement[1].size();
  };
  EXPECT_THAT(countBoxes(), Eq(0u)) << "after a frame";
  {
    const ScopedTransformReferenceBoxPass pass(registry);
    (void)GraphicsElement(document, "#g5").getCTM();
    (void)GraphicsElement(document, "#g10").getCTM();
    EXPECT_THAT(countBoxes(), Eq(static_cast<std::size_t>(kLevels)));
  }
  EXPECT_THAT(countBoxes(), Eq(0u)) << "after the pass";
  EXPECT_THAT(registry.ctx().get<TransformReferenceBoxes>().openPasses, Eq(0));
}

/// The transform of each group depends on the bounds of its content, which the groups in it move.
/// The transform of `#middle` also depends on the size of its own box.
TEST_F(RenderingContextTest, NestedTransformReferenceBoxesFollowTheContent) {
  constexpr std::string_view kSource = R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" width="200" height="200">
      <g id="outer" transform="scale(0.5)" style="transform-box: stroke-box; transform-origin: 0 0">
        <g id="middle" style="transform-box: fill-box; transform: translate(50%, 0)">
          <g id="inner" transform="rotate(90)"
             style="transform-box: content-box; transform-origin: 100% 0">
            <rect id="rect" x="40" y="40" width="20" height="10" stroke="black" stroke-width="2"/>
          </g>
        </g>
      </g>
    </svg>)svg";
  const auto expectFirstGeometry = [&](SVGDocument& document) {
    EXPECT_THAT(GraphicsElement(document, "#inner").getCTM(),
                Optional(TransformIs(0, 0.5, -0.5, 0, 79.5, -0.5)));
    EXPECT_THAT(GraphicsElement(document, "#outer").getCTM(),
                Optional(TransformIs(0.5, 0, 0, 0.5, 27, 9.5)));
    EXPECT_THAT(GraphicsElement(document, "#middle").getCTM(),
                Optional(TransformIs(0.5, 0, 0, 0.5, 29.5, 9.5)));
  };
  const auto expectSecondGeometry = [&](SVGDocument& document) {
    EXPECT_THAT(GraphicsElement(document, "#outer").getCTM(),
                Optional(TransformIs(0.5, 0, 0, 0.5, 37, -0.5)));
    EXPECT_THAT(GraphicsElement(document, "#middle").getCTM(),
                Optional(TransformIs(0.5, 0, 0, 0.5, 39.5, -0.5)));
    EXPECT_THAT(GraphicsElement(document, "#inner").getCTM(),
                Optional(TransformIs(0, 0.5, -0.5, 0, 99.5, -20.5)));
  };
  for (const bool drawFrames : {false, true}) {
    SCOPED_TRACE(testing::Message() << "frames between the queries: " << drawFrames);
    SVGDocument document = ParseSVG(kSource);
    const auto prepare = [&] {
      if (drawFrames) {
        RenderingContext(document.registry()).instantiateRenderTree(false, warningSink_);
      }
    };
    prepare();
    expectFirstGeometry(document);

    GraphicsElement(document, "#rect").setAttribute("width", "40");
    prepare();
    expectSecondGeometry(document);

    GraphicsElement(document, "#rect").setAttribute("width", "20");
    prepare();
    expectFirstGeometry(document);
  }
}

namespace {

/// A change of something that the boxes of three nested groups depend on.
struct BoxEdit {
  std::string_view name;
  std::string_view contentBefore;
  std::string_view contentAfter;
  std::function<void(SVGDocument&)> edit;
  std::string_view rootBefore = R"(viewBox="0 0 100 100")";
  std::string_view rootAfter = R"(viewBox="0 0 100 100")";
  std::string_view groupBefore = R"svg(transform="scale(0.5)")svg";
  std::string_view groupAfter = R"svg(transform="scale(0.5)")svg";
  /// Whether a query before the next frame still gives the old transform. That is a known fault of
  /// boxes that come from the computed path or the computed text of the last frame.
  bool staleUntilNextFrame = false;
};

void PrintTo(const BoxEdit& edit, std::ostream* os) {
  *os << edit.name;
}

/// Three nested groups around \p content. Each transform depends on the bounds of the content, and
/// \p group has the attributes of the innermost one.
std::string ThreeTransformBoxes(std::string_view root, std::string_view group,
                                std::string_view content) {
  std::string source = R"(<svg xmlns="http://www.w3.org/2000/svg" width="200" height="200" )";
  source +=
      std::string(root) + R"(><defs><rect id="shape" x="30" y="10" width="20" height="10"/>)" +
      R"svg(</defs><g id="g1" transform="rotate(30)" )svg" +
      R"(style="transform-box: fill-box; transform-origin: 50% 50%">)" +
      R"svg(<g id="g2" style="transform-box: stroke-box; transform: translate(50%, 25%)">)svg" +
      R"(<rect x="5" y="5" width="10" height="10"/><g id="g3" )" + std::string(group) +
      R"( style="transform-box: content-box; transform-origin: 100% 100%">)" +
      std::string(content) + "</g></g></g></svg>";
  return source;
}

void SetAttribute(SVGDocument& document, std::string_view selector, std::string_view name,
                  std::string_view value) {
  std::optional<SVGElement> element = document.querySelector(selector);
  ASSERT_THAT(element, testing::Ne(std::nullopt)) << "no element matches " << selector;
  element->setAttribute(name, value);
}

std::vector<BoxEdit> BoxEdits() {
  constexpr std::string_view kRect =
      R"(<rect id="rect" x="40" y="40" width="20" height="10" stroke="black"/>)";
  return {
      {.name = "geometry",
       .contentBefore = kRect,
       .contentAfter = R"(<rect id="rect" x="40" y="40" width="50" height="10" stroke="black"/>)",
       .edit = [](SVGDocument& document) { SetAttribute(document, "#rect", "width", "50"); }},
      {.name = "transform of the content",
       .contentBefore = kRect,
       .contentAfter = R"svg(<rect id="rect" x="40" y="40" width="20" height="10" stroke="black"
                             transform="translate(30 5)"/>)svg",
       .edit =
           [](SVGDocument& document) {
             SetAttribute(document, "#rect", "transform", "translate(30 5)");
           }},
      {.name = "stroke width",
       .contentBefore = kRect,
       .contentAfter = R"(<rect id="rect" x="40" y="40" width="20" height="10" stroke="black"
                             style="stroke-width: 9"/>)",
       .edit =
           [](SVGDocument& document) {
             SetAttribute(document, "#rect", "style", "stroke-width: 9");
           }},
      {.name = "hidden content",
       .contentBefore = R"(<rect id="rect" x="40" y="40" width="20" height="10"/>
                           <rect x="10" y="10" width="5" height="5"/>)",
       .contentAfter = R"(<rect id="rect" x="40" y="40" width="20" height="10" display="none"/>
                          <rect x="10" y="10" width="5" height="5"/>)",
       .edit = [](SVGDocument& document) { SetAttribute(document, "#rect", "display", "none"); }},
      {.name = "removed child",
       .contentBefore = R"(<rect id="rect" x="40" y="40" width="20" height="10"/>
                           <rect x="10" y="10" width="5" height="5"/>)",
       .contentAfter = R"(<rect x="10" y="10" width="5" height="5"/>)",
       .edit = [](SVGDocument& document) { document.querySelector("#rect")->remove(); }},
      {.name = "added child",
       .contentBefore = R"(<rect x="10" y="10" width="5" height="5"/>)",
       .contentAfter = R"(<rect x="10" y="10" width="5" height="5"/>
                          <rect id="shape" x="30" y="10" width="20" height="10"/>)",
       .edit =
           [](SVGDocument& document) {
             document.querySelector("#g3")->appendChild(*document.querySelector("#shape"));
           }},
      {.name = "font size",
       .contentBefore = R"(<rect id="rect" x="2em" y="40" width="1em" height="10"/>)",
       .contentAfter = R"(<rect id="rect" x="2em" y="40" width="1em" height="10" font-size="30"/>)",
       .edit = [](SVGDocument& document) { SetAttribute(document, "#rect", "font-size", "30"); },
       .staleUntilNextFrame = true},
      {.name = "viewport",
       .contentBefore = R"(<rect x="10%" y="40" width="20%" height="10"/>)",
       .contentAfter = R"(<rect x="10%" y="40" width="20%" height="10"/>)",
       .edit =
           [](SVGDocument& document) {
             // querySelector() does not return the root element.
             document.svgElement().setAttribute("viewBox", "0 0 300 100");
           },
       .rootAfter = R"(viewBox="0 0 300 100")"},
      {.name = "transform of a nested group",
       .contentBefore = kRect,
       .contentAfter = kRect,
       .edit =
           [](SVGDocument& document) { SetAttribute(document, "#g3", "transform", "rotate(70)"); },
       .groupAfter = R"svg(transform="rotate(70)")svg"},
      {.name = "text",
       .contentBefore = R"(<text id="text" x="10" y="40" font-size="20">A</text>)",
       .contentAfter = R"(<text id="text" x="10" y="40" font-size="20">AAAAA</text>)",
       .edit =
           [](SVGDocument& document) { document.querySelector("#text")->setTextContent("AAAAA"); },
       .staleUntilNextFrame = true},
      {.name = "target of a use element",
       .contentBefore =
           R"(<use href="#source"/><defs><rect id="source" width="9" height="9"/></defs>)",
       .contentAfter =
           R"(<use href="#source"/><defs><rect id="source" width="60" height="9"/></defs>)",
       .edit = [](SVGDocument& document) { SetAttribute(document, "#source", "width", "60"); },
       .staleUntilNextFrame = true},
  };
}

}  // namespace

class TransformReferenceBoxEditTest : public RenderingContextTest,
                                      public testing::WithParamInterface<BoxEdit> {
protected:
  void prepare(SVGDocument& document) {
    RenderingContext(document.registry()).instantiateRenderTree(false, warningSink_);
  }
};

/// An edit in the innermost group moves all groups around it, as if the file was loaded with it.
TEST_P(TransformReferenceBoxEditTest, MovesTheGroupsLikeANewLoad) {
  const BoxEdit& param = GetParam();
  for (const bool drawFrame : {true, false}) {
    if (!drawFrame && param.staleUntilNextFrame) {
      continue;
    }
    SCOPED_TRACE(testing::Message() << "frame after the edit: " << drawFrame);
    SVGDocument edited =
        ParseSVG(ThreeTransformBoxes(param.rootBefore, param.groupBefore, param.contentBefore));
    prepare(edited);
    for (const char* group : {"#g1", "#g2", "#g3"}) {
      (void)GraphicsElement(edited, group).getCTM();
    }
    param.edit(edited);

    SVGDocument loaded =
        ParseSVG(ThreeTransformBoxes(param.rootAfter, param.groupAfter, param.contentAfter));
    prepare(loaded);
    if (drawFrame) {
      prepare(edited);
    }
    for (const char* group : {"#g1", "#g2", "#g3"}) {
      SCOPED_TRACE(group);
      const SVGGraphicsElement actual = GraphicsElement(edited, group);
      const SVGGraphicsElement expected = GraphicsElement(loaded, group);
      EXPECT_THAT(actual.getCTM(),
                  Optional(TransformEq(expected.getCTM().value_or(Transform2d()))));
      if (drawFrame) {
        EXPECT_THAT(actual.elementFromWorld(), TransformEq(expected.elementFromWorld()));
      }
    }
    // getBBox() prepares a frame, so it comes after all other queries.
    for (const char* group : {"#g1", "#g2", "#g3"}) {
      SCOPED_TRACE(group);
      const Box2d box = GraphicsElement(loaded, group).getBBox();
      EXPECT_THAT(GraphicsElement(edited, group).getBBox(),
                  BoxEq(Vector2Near(box.topLeft.x, box.topLeft.y),
                        Vector2Near(box.bottomRight.x, box.bottomRight.y)));
    }
  }
}

INSTANTIATE_TEST_SUITE_P(Edits, TransformReferenceBoxEditTest, testing::ValuesIn(BoxEdits()),
                         [](const testing::TestParamInfo<BoxEdit>& info) {
                           std::string name(info.param.name);
                           std::replace(name.begin(), name.end(), ' ', '_');
                           return name;
                         });

namespace {

/// How often \p work computes the path of a shape.
std::uint64_t CountPathComputations(SVGDocument& document, const std::function<void()>& work) {
  const auto count = [&document]() -> std::uint64_t {
    const auto* state = document.registry().ctx().find<RenderTreeState>();
    return state != nullptr ? state->counters.pathComputations : 0;
  };
  const std::uint64_t before = count();
  work();
  return count() - before;
}

}  // namespace

TEST_F(RenderingContextTest, BuildingInstancesReusesComputedPathsForTransformBoxShapes) {
  constexpr std::array<std::string_view, 2> kBoxes = {"fill-box", "stroke-box"};
  for (const std::string_view box : kBoxes) {
    SCOPED_TRACE(box);
    const std::string source =
        std::string(kSvgPrefix) +
        R"svg(<rect id="shape" x="20" y="20" width="40" height="20" stroke="black" )svg" +
        R"svg(stroke-width="4" transform="rotate(30)" style="transform-origin: 50% 50%; )svg" +
        "transform-box: " + std::string(box) + R"svg("/></svg>)svg";
    SVGDocument document = ParseSVG(source);
    RenderingContext context(document.registry());
    const auto prepare = [&] { context.instantiateRenderTree(false, warningSink_); };

    ASSERT_THAT(
        CountPathComputations(document, [&] { context.ensureComputedComponents(warningSink_); }),
        Gt(0u));

    const RenderTreeState& state = document.registry().ctx().get<RenderTreeState>();
    const std::uint64_t instancesBeforeFirst = state.counters.instanceRebuilds;
    const std::uint64_t fullBeforeFirst = state.counters.fullRebuilds;
    EXPECT_THAT(CountPathComputations(document, prepare), Eq(0u)) << "initial instance build";
    EXPECT_THAT(state.counters.instanceRebuilds - instancesBeforeFirst, Eq(1u));
    EXPECT_THAT(state.counters.fullRebuilds - fullBeforeFirst, Eq(0u));

    GraphicsElement(document, "#shape").setTransform(Transform2d::Rotate(0.5));
    const std::uint64_t retainedBefore = state.counters.retainedUpdates;
    const std::uint64_t instancesBeforeRetained = state.counters.instanceRebuilds;
    const std::uint64_t fullBeforeRetained = state.counters.fullRebuilds;
    EXPECT_THAT(CountPathComputations(document, prepare), Eq(0u)) << "retained instance rebuild";
    EXPECT_THAT(state.counters.retainedUpdates - retainedBefore, Eq(1u));
    EXPECT_THAT(state.counters.instanceRebuilds - instancesBeforeRetained, Eq(1u));
    EXPECT_THAT(state.counters.fullRebuilds - fullBeforeRetained, Eq(0u));
  }
}

TEST_F(RenderingContextTest, BuildingInstancesReusesComputedPathsForTransformBoxGroup) {
  constexpr std::array<std::string_view, 2> kBoxes = {"fill-box", "stroke-box"};
  for (const std::string_view box : kBoxes) {
    SCOPED_TRACE(box);
    const std::string source =
        std::string(kSvgPrefix) +
        R"svg(<g id="group" transform="rotate(20)" style="transform-origin: 50% 50%; )svg" +
        "transform-box: " + std::string(box) + R"svg(">)svg" +
        R"svg(<rect x="10" y="10" width="20" height="10" stroke="black" stroke-width="2"/>)svg" +
        R"svg(<circle cx="40" cy="20" r="8" stroke="black" stroke-width="2"/>)svg" +
        R"svg(<ellipse cx="60" cy="20" rx="10" ry="6" stroke="black" stroke-width="2"/>)svg" +
        R"svg(<line x1="10" y1="40" x2="50" y2="50" stroke="black" stroke-width="2"/>)svg" +
        R"svg(<polygon points="70,10 90,10 80,30" stroke="black" stroke-width="2"/>)svg" +
        R"svg(<path d="M 10 60 L 40 60 L 25 80 Z" stroke="black" stroke-width="2"/>)svg" +
        "</g></svg>";
    SVGDocument document = ParseSVG(source);
    RenderingContext context(document.registry());
    const auto prepare = [&] { context.instantiateRenderTree(false, warningSink_); };

    ASSERT_THAT(
        CountPathComputations(document, [&] { context.ensureComputedComponents(warningSink_); }),
        Gt(0u));

    const RenderTreeState& state = document.registry().ctx().get<RenderTreeState>();
    const std::uint64_t instancesBeforeFirst = state.counters.instanceRebuilds;
    const std::uint64_t fullBeforeFirst = state.counters.fullRebuilds;
    EXPECT_THAT(CountPathComputations(document, prepare), Eq(0u)) << "initial instance build";
    EXPECT_THAT(state.counters.instanceRebuilds - instancesBeforeFirst, Eq(1u));
    EXPECT_THAT(state.counters.fullRebuilds - fullBeforeFirst, Eq(0u));

    GraphicsElement(document, "#group").setTransform(Transform2d::Rotate(0.4));
    const std::uint64_t retainedBefore = state.counters.retainedUpdates;
    const std::uint64_t instancesBeforeRetained = state.counters.instanceRebuilds;
    const std::uint64_t fullBeforeRetained = state.counters.fullRebuilds;
    EXPECT_THAT(CountPathComputations(document, prepare), Eq(0u)) << "retained instance rebuild";
    EXPECT_THAT(state.counters.retainedUpdates - retainedBefore, Eq(1u));
    EXPECT_THAT(state.counters.instanceRebuilds - instancesBeforeRetained, Eq(1u));
    EXPECT_THAT(state.counters.fullRebuilds - fullBeforeRetained, Eq(0u));
  }
}

TEST_F(RenderingContextTest, BuildingInstancesDoesNotChargeAnimatedLengthBudgetAgain) {
  SVGDocument document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" width="200" height="200">
      <g id="group" transform="rotate(15)"
         style="transform-box: fill-box; transform-origin: 50% 50%">
        <rect id="rect" x="10" y="10" width="20" height="20">
          <animate attributeName="width" from="20" to="60" dur="2s"/>
        </rect>
      </g>
    </svg>)svg");
  document.setTime(1.0);
  RenderingContext context(document.registry());
  const auto prepare = [&] { context.instantiateRenderTree(false, warningSink_); };
  ASSERT_THAT(
      CountPathComputations(document, [&] { context.ensureComputedComponents(warningSink_); }),
      Gt(0u));

  const auto& budget = document.registry().ctx().get<AnimationResourceBudget>();
  const std::size_t remainingBefore = budget.remainingContextualWork();
  ASSERT_THAT(remainingBefore, Lt(AnimationResourceBudget::kMaximumContextualWork));

  const RenderTreeState& state = document.registry().ctx().get<RenderTreeState>();
  const std::uint64_t instancesBefore = state.counters.instanceRebuilds;
  const std::uint64_t fullBefore = state.counters.fullRebuilds;
  EXPECT_THAT(CountPathComputations(document, prepare), Eq(0u));
  EXPECT_THAT(state.counters.instanceRebuilds - instancesBefore, Eq(1u));
  EXPECT_THAT(state.counters.fullRebuilds - fullBefore, Eq(0u));
  EXPECT_THAT(budget.remainingContextualWork(), Eq(remainingBefore));
}

TEST_F(RenderingContextTest, RealRestyleStillUpdatesPathsBeforeFirstMeasurement) {
  const auto makeSource = [](std::string_view hostAttr) {
    return std::string(R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="200" height="200">
      <style>[data-wide="1"] rect { width: 80px; }</style>
      <g id="host")svg") +
           std::string(hostAttr) + R"svg(>
        <g id="group" transform="rotate(90)"
           style="transform-box: fill-box; transform-origin: 50% 50%">
          <rect id="rect" x="10" y="10" width="20" height="20" transform="rotate(90)"
                style="transform-box: stroke-box; transform-origin: 50% 50%"
                stroke="black" stroke-width="4"/>
        </g>
      </g>
    </svg>)svg";
  };

  SVGDocument expected = ParseSVG(makeSource(R"( data-wide="1")"));
  RenderingContext(expected.registry()).instantiateRenderTree(false, warningSink_);

  for (const bool drawFrame : {false, true}) {
    SCOPED_TRACE(testing::Message() << "frame after restyle: " << drawFrame);
    SVGDocument edited = ParseSVG(makeSource(""));
    RenderingContext context(edited.registry());
    const auto prepare = [&] { context.instantiateRenderTree(false, warningSink_); };
    prepare();

    SetAttribute(edited, "#host", "data-wide", "1");
    ASSERT_THAT(edited.registry().ctx().get<RenderTreeState>().needsFullStyleRecompute, Eq(true));

    if (drawFrame) {
      EXPECT_THAT(CountPathComputations(edited, prepare), Gt(0u));
    } else {
      std::optional<Transform2d> firstGroupCtm;
      EXPECT_THAT(CountPathComputations(
                      edited, [&] { firstGroupCtm = GraphicsElement(edited, "#group").getCTM(); }),
                  Gt(0u));
      EXPECT_THAT(firstGroupCtm,
                  Optional(TransformEq(
                      GraphicsElement(expected, "#group").getCTM().value_or(Transform2d()))));
    }

    for (const char* selector : {"#group", "#rect"}) {
      SCOPED_TRACE(selector);
      const SVGGraphicsElement actual = GraphicsElement(edited, selector);
      const SVGGraphicsElement reference = GraphicsElement(expected, selector);
      EXPECT_THAT(actual.getCTM(),
                  Optional(TransformEq(reference.getCTM().value_or(Transform2d()))));
      if (drawFrame) {
        EXPECT_THAT(actual.elementFromWorld(), TransformEq(reference.elementFromWorld()));
      }
    }
    for (const char* selector : {"#group", "#rect"}) {
      SCOPED_TRACE(selector);
      const Box2d box = GraphicsElement(expected, selector).getBBox();
      EXPECT_THAT(GraphicsElement(edited, selector).getBBox(),
                  BoxEq(Vector2Near(box.topLeft.x, box.topLeft.y),
                        Vector2Near(box.bottomRight.x, box.bottomRight.y)));
    }
  }

  SVGDocument invalidated = ParseSVG(makeSource(""));
  RenderingContext context(invalidated.registry());
  context.instantiateRenderTree(false, warningSink_);
  context.invalidateRenderTree();
  const RenderTreeState& state = invalidated.registry().ctx().get<RenderTreeState>();
  EXPECT_THAT(state.needsFullRebuild, Eq(true));
  EXPECT_THAT(state.needsFullStyleRecompute, Eq(true));
}

namespace {

/// Lowered per-box repeated-visit limit for fast limit tests.
constexpr std::size_t kLoweredTransformBoxVisitLimit = 32;
/// Lowered per-pass visit limit for fast limit tests.
constexpr std::size_t kLoweredTransformBoxPassVisitLimit = 128;
/// Nesting depth used in visit-limit tests: with 19 empty filler siblings (20 children inside the
/// innermost group), 6 levels need 115 descendant visits (at or below 32 + 4 * 26 = 136), 7 levels
/// need 141 (above 32 + 4 * 27 = 140), and outer levels past 7 stop immediately.
constexpr int kTransformBoxVisitTestLevels = 10;
constexpr int kTransformBoxVisitTestFillers = 19;
/// Expected production defaults in TransformReferenceBoxes; verified by value because one frame at
/// the real 65,536-visit limit needs over 200,000 element visits (over 4 s in debug builds with
/// text), and no separate real-limit measurement test exists yet.
constexpr std::size_t kExpectedTransformBoxVisitLimit = 65'536;
constexpr std::size_t kExpectedTransformBoxPassVisitLimit = 4 * kExpectedTransformBoxVisitLimit;
constexpr std::size_t kExpectedTransformBoxRepeatedVisitMultiplier = 4;

/// Lower the transform reference box visit limits on \p registry for small-fixture tests.
void SetTransformBoxVisitLimits(Registry& registry, std::size_t maximumVisits,
                                std::size_t maximumPassVisits) {
  if (!registry.ctx().contains<TransformReferenceBoxes>()) {
    registry.ctx().emplace<TransformReferenceBoxes>();
  }
  auto& boxes = registry.ctx().get<TransformReferenceBoxes>();
  boxes.maximumVisits = maximumVisits;
  boxes.maximumPassVisits = maximumPassVisits;
}

/// \p levels nested groups around \p content, each translating by 100% of its own fill-box width.
std::string NestedMovingGroups(int levels, std::string_view content) {
  std::string source;
  source.reserve(content.size() + static_cast<std::size_t>(levels) * 96 + 128);
  source += R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="1000" height="100">)svg";
  for (int level = 1; level <= levels; ++level) {
    source += "<g id=\"g" + std::to_string(level) +
              R"svg(" style="transform-box: fill-box; transform: translate(100%, 0)">)svg";
  }
  source += content;
  for (int level = 1; level <= levels; ++level) {
    source += "</g>";
  }
  source += "</svg>";
  return source;
}

/// A 10x10 rectangle followed by \p fillers empty groups.
std::string FillerGroupsWithRect(int fillers) {
  std::string content;
  content.reserve(static_cast<std::size_t>(fillers) * 4 + 48);
  content += R"svg(<rect id="rect" width="10" height="10"/>)svg";
  for (int i = 0; i < fillers; ++i) {
    content += "<g/>";
  }
  return content;
}

/// How many elements \p work visits while measuring bounds.
std::uint64_t CountBoundsVisits(SVGDocument& document, const std::function<void()>& work) {
  const auto count = [&document]() -> std::uint64_t {
    const auto* state = document.registry().ctx().find<RenderTreeState>();
    return state != nullptr ? state->counters.boundsVisits : 0;
  };
  const std::uint64_t before = count();
  work();
  return count() - before;
}

/// Drawn world-space x translation of \p selector from the last prepared frame.
double DrawnTransformBoxX(SVGDocument& document, const std::string& selector) {
  return document.registry()
      .get<RenderingInstanceComponent>(GraphicsElement(document, selector).unsafeEntityHandle())
      .worldFromEntityTransform.data[4];
}

}  // namespace

TEST_F(RenderingContextTest, TransformReferenceBoxVisitLimitDefaults) {
  EXPECT_THAT(TransformReferenceBoxes::kRepeatedVisitMultiplier,
              Eq(kExpectedTransformBoxRepeatedVisitMultiplier));
  EXPECT_THAT(TransformReferenceBoxes::kMaximumVisits, Eq(kExpectedTransformBoxVisitLimit));
  EXPECT_THAT(TransformReferenceBoxes::kMaximumPassVisits, Eq(kExpectedTransformBoxPassVisitLimit));

  const TransformReferenceBoxes defaults;
  EXPECT_THAT(defaults.maximumVisits, Eq(TransformReferenceBoxes::kMaximumVisits));
  EXPECT_THAT(defaults.maximumPassVisits, Eq(TransformReferenceBoxes::kMaximumPassVisits));
}

TEST_F(RenderingContextTest, TransformReferenceBoxVisitsAreLimitedInFrameAndQuery) {
  constexpr std::uint64_t kTestElementCount =
      1 + kTransformBoxVisitTestLevels + 1 + kTransformBoxVisitTestFillers;
  constexpr std::uint64_t kMaxVisitsPerPass =
      kLoweredTransformBoxVisitLimit +
      (kExpectedTransformBoxRepeatedVisitMultiplier + 1) * kTestElementCount +
      static_cast<std::uint64_t>(kTransformBoxVisitTestLevels);
  SVGDocument document = ParseSVG(NestedMovingGroups(
      kTransformBoxVisitTestLevels, FillerGroupsWithRect(kTransformBoxVisitTestFillers)));
  SetTransformBoxVisitLimits(document.registry(), kLoweredTransformBoxVisitLimit,
                             kLoweredTransformBoxPassVisitLimit);
  RenderingContext context(document.registry());
  ParseWarningSink warnings;

  EXPECT_THAT(CountBoundsVisits(document, [&] { context.instantiateRenderTree(false, warnings); }),
              testing::AllOf(Gt(0u), testing::Le(kPassesPerFrame * kMaxVisitsPerPass)))
      << "full frame bounds visits should stay within the per-pass visit limit";

  EXPECT_THAT(DrawnTransformBoxX(document, "#g1"), testing::DoubleEq(0.0));
  EXPECT_THAT(DrawnTransformBoxX(document, "#g4"), testing::DoubleEq(0.0));
  EXPECT_THAT(DrawnTransformBoxX(document, "#g5"), testing::DoubleEq(10.0));
  EXPECT_THAT(DrawnTransformBoxX(document, "#g10"), testing::DoubleEq(60.0));

  const SVGGraphicsElement outermost = GraphicsElement(document, "#g1");
  const SVGGraphicsElement innermost = GraphicsElement(document, "#g10");
  const std::array<std::pair<std::string_view, std::function<void()>>, 5> queries = {{
      {"getCTM", [&] { (void)innermost.getCTM(); }},
      {"getScreenCTM", [&] { (void)innermost.getScreenCTM(); }},
      {"transform", [&] { (void)outermost.transform(); }},
      {"getBBox", [&] { QueryBoundingBox(outermost); }},
      {"elementFromWorld",
       [&] {
         GraphicsElement(document, "#rect").setTransform(Transform2d::Translate({5, 0}));
         (void)innermost.elementFromWorld();
       }},
  }};
  for (const auto& [name, query] : queries) {
    SCOPED_TRACE(name);
    EXPECT_THAT(CountBoundsVisits(document, query),
                testing::AllOf(Gt(0u), testing::Le(kMaxVisitsPerPass)))
        << "query bounds visits should stay within the visit limit";
  }
}

TEST_F(RenderingContextTest, TransformReferenceBoxLimitDoesNotDependOnQueryOrder) {
  const std::string source = NestedMovingGroups(
      kTransformBoxVisitTestLevels, FillerGroupsWithRect(kTransformBoxVisitTestFillers));
  const std::array<std::pair<std::string, double>, 4> expected = {
      {{"#g1", 0.0}, {"#g4", 0.0}, {"#g5", 10.0}, {"#g10", 60.0}}};
  for (const bool outermostFirst : {false, true}) {
    SCOPED_TRACE(testing::Message() << "outermostFirst: " << outermostFirst);
    SVGDocument document = ParseSVG(source);
    SetTransformBoxVisitLimits(document.registry(), kLoweredTransformBoxVisitLimit,
                               kLoweredTransformBoxPassVisitLimit);
    RenderingContext(document.registry()).instantiateRenderTree(false, warningSink_);
    const ScopedTransformReferenceBoxPass pass(document.registry());
    (void)GraphicsElement(document, outermostFirst ? "#g1" : "#g10").getCTM();
    for (const auto& [selector, x] : expected) {
      EXPECT_THAT(GraphicsElement(document, selector).getCTM(),
                  Optional(TransformIs(1, 0, 0, 1, x, 0)))
          << selector;
    }
  }
}

TEST_F(RenderingContextTest, TransformReferenceBoxLimitCountsAllSiblingsOfNestedGroups) {
  // Measuring #g2 and the 11 groups inside it takes 90 visits. #g1 may repeat 32 visits, and 4 for
  // each of its elements: 88 for its 14 elements, and 92 with one more.
  constexpr int kLevels = 13;
  const std::string nested = NestedMovingGroups(kLevels, FillerGroupsWithRect(0));
  std::string siblingBefore = nested;
  siblingBefore.insert(siblingBefore.find("<g id=\"g2\""), "<g/>");
  std::string siblingAfter = nested;
  siblingAfter.insert(siblingAfter.rfind("</g></svg>"), "<g/>");
  const std::array<std::tuple<std::string_view, std::string, double>, 3> cases = {{
      {"no sibling", nested, 0.0},
      {"sibling before", siblingBefore, 10.0},
      {"sibling after", siblingAfter, 10.0},
  }};
  for (const auto& [name, source, expectedX] : cases) {
    SCOPED_TRACE(name);
    SVGDocument document = ParseSVG(source);
    SetTransformBoxVisitLimits(document.registry(), kLoweredTransformBoxVisitLimit,
                               kLoweredTransformBoxPassVisitLimit);
    ParseWarningSink warnings;
    RenderingContext(document.registry()).instantiateRenderTree(false, warnings);
    EXPECT_THAT(DrawnTransformBoxX(document, "#g1"), testing::DoubleEq(expectedX));
    EXPECT_THAT(DrawnTransformBoxX(document, "#g2"), testing::DoubleEq(expectedX + 10.0));
    EXPECT_THAT(warnings.warnings(), testing::SizeIs(expectedX == 0.0 ? 1 : 0));
  }
}

TEST_F(RenderingContextTest, TransformReferenceBoxLimitWarnsOncePerDocument) {
  const std::string fillers = FillerGroupsWithRect(kTransformBoxVisitTestFillers);

  {
    SCOPED_TRACE("below limit warns nothing");
    SVGDocument document = ParseSVG(NestedMovingGroups(6, fillers));
    SetTransformBoxVisitLimits(document.registry(), kLoweredTransformBoxVisitLimit,
                               kLoweredTransformBoxPassVisitLimit);
    ParseWarningSink warnings;
    RenderingContext(document.registry()).instantiateRenderTree(false, warnings);
    EXPECT_THAT(warnings.warnings(), testing::IsEmpty());
    EXPECT_THAT(DrawnTransformBoxX(document, "#g1"), testing::DoubleEq(10.0));
    EXPECT_THAT(DrawnTransformBoxX(document, "#g6"), testing::DoubleEq(60.0));
  }

  {
    SCOPED_TRACE("above limit warns once even after disabled draw and edits");
    SVGDocument document = ParseSVG(NestedMovingGroups(kTransformBoxVisitTestLevels, fillers));
    SetTransformBoxVisitLimits(document.registry(), kLoweredTransformBoxVisitLimit,
                               kLoweredTransformBoxPassVisitLimit);
    RenderingContext context(document.registry());
    ParseWarningSink disabled = ParseWarningSink::Disabled();
    context.instantiateRenderTree(false, disabled);

    ParseWarningSink warnings;
    context.instantiateRenderTree(false, warnings);
    GraphicsElement(document, "#rect").setAttribute("width", "20");
    context.instantiateRenderTree(false, warnings);
    EXPECT_THAT(warnings.warnings(),
                ElementsAre(ParseErrorIs("Transform reference box visit limit exceeded")));
  }

  {
    SCOPED_TRACE("query over limit before first draw warns once on draw");
    SVGDocument document = ParseSVG(NestedMovingGroups(kTransformBoxVisitTestLevels, fillers));
    SetTransformBoxVisitLimits(document.registry(), kLoweredTransformBoxVisitLimit,
                               kLoweredTransformBoxPassVisitLimit);
    (void)GraphicsElement(document, "#g1").getCTM();
    ParseWarningSink warnings;
    RenderingContext(document.registry()).instantiateRenderTree(false, warnings);
    EXPECT_THAT(warnings.warnings(),
                ElementsAre(ParseErrorIs("Transform reference box visit limit exceeded")));
  }

  {
    SCOPED_TRACE("edit below limit clears warning from earlier query");
    SVGDocument document = ParseSVG(NestedMovingGroups(7, fillers));
    SetTransformBoxVisitLimits(document.registry(), kLoweredTransformBoxVisitLimit,
                               kLoweredTransformBoxPassVisitLimit);
    (void)GraphicsElement(document, "#g1").getCTM();
    GraphicsElement(document, "#g1").setAttribute("style", "");
    ParseWarningSink warnings;
    RenderingContext(document.registry()).instantiateRenderTree(false, warnings);
    EXPECT_THAT(warnings.warnings(), testing::IsEmpty());
    EXPECT_THAT(DrawnTransformBoxX(document, "#g2"), testing::DoubleEq(10.0));
  }
}

TEST_F(RenderingContextTest, FeImageFragmentPatternMeasuresEachTransformReferenceBoxOnce) {
  constexpr int kLevels = 16;
  std::string nested;
  for (int i = 1; i <= kLevels; ++i) {
    nested +=
        R"svg(<g transform="rotate(10)" style="transform-box: fill-box; transform-origin: 50% 50%">)svg";
  }
  nested += R"svg(<rect x="2" y="2" width="10" height="10" fill="red"/>)svg";
  for (int i = 1; i <= kLevels; ++i) {
    nested += "</g>";
  }
  // Light #shape has no pattern of its own and the <use> in <defs> is dormant during the main
  // frame, so createFeImageShadowTree() builds a fresh pattern shadow tree and traverses it under
  // its shared ScopedTransformReferenceBoxPass.
  SVGDocument document = ParseSVG(
      std::string(kSvgPrefix) +
      R"svg(<defs><pattern id="pat" width="20" height="20" patternUnits="userSpaceOnUse">)svg" +
      nested + R"svg(</pattern><rect id="shape" width="20" height="20"/>)svg" +
      R"svg(<g id="target" fill="url(#pat)"><use href="#shape"/></g></defs>)svg" +
      R"svg(<rect id="host" width="20" height="20"/></svg>)svg");
  RenderingContext context(document.registry());
  context.instantiateRenderTree(false, warningSink_);
  const Entity host = GraphicsElement(document, "#host").unsafeEntityHandle().entity();
  const Entity target = GraphicsElement(document, "#target").unsafeEntityHandle().entity();

  std::optional<RenderingContext::FeImageSubtreeResult> fragment;
  EXPECT_THAT(
      CountTransformReferenceBoxes(
          document, [&] { fragment = context.createFeImageShadowTree(host, target, false); }),
      testing::AllOf(Gt(0u), testing::Le(static_cast<std::uint64_t>(kLevels))))
      << "feImage fragment pattern should measure each nested transform reference box once";
  EXPECT_THAT(fragment, Optional(testing::_));
}

TEST_F(RenderingContextTest, ExternalUsePatternAndMaskMeasureEachTransformReferenceBoxOnce) {
  constexpr int kLevels = 16;
  std::string nested;
  for (int i = 1; i <= kLevels; ++i) {
    nested +=
        R"svg(<g transform="rotate(10)" style="transform-box: fill-box; transform-origin: 50% 50%">)svg";
  }
  nested += R"svg(<rect x="2" y="2" width="10" height="10" fill="white"/>)svg";
  for (int i = 1; i <= kLevels; ++i) {
    nested += "</g>";
  }
  for (const bool useMask : {false, true}) {
    SCOPED_TRACE(useMask ? "mask" : "pattern");
    const std::string resource =
        useMask
            ? "<mask id=\"res\">" + nested + "</mask>"
            : "<pattern id=\"res\" width=\"20\" height=\"20\" patternUnits=\"userSpaceOnUse\">" +
                  nested + "</pattern>";
    const std::string attr = useMask ? R"svg(mask="url(#res)" )svg" : R"svg(fill="url(#res)" )svg";
    SVGDocument document =
        ParseSVG(std::string(kSvgPrefix) + "<defs>" + resource +
                 R"(</defs><rect id="target" width="20" height="20" )" + attr + "/></svg>");
    Registry& registry = document.registry();
    const Entity target = GraphicsElement(document, "#target").unsafeEntityHandle().entity();
    const auto inherited = std::make_shared<const ComputedStyle>();
    registry.ctx().emplace<ExternalUseStyleContext>(target, inherited, PaintServer::None(),
                                                    PaintServer::None(), nullptr);
    ExternalUseStyleRetention::PrepareOccurrence(registry);
    registry.ctx().emplace<ExternalUseInstanceContext>(target, Box2d::WithSize({100.0, 100.0}));
    ExternalUseStyleRetention::PrepareInstance(registry);
    RenderingContext context(registry);
    const std::uint64_t boxes = CountTransformReferenceBoxes(
        document, [&] { context.instantiateRenderTree(false, warningSink_); });
    EXPECT_THAT(registry.try_get<RenderingInstanceComponent>(target), NotNull());
    ExternalUseStyleRetention::FinishOccurrence(registry);
    registry.ctx().erase<ExternalUseInstanceContext>();
    registry.ctx().erase<ExternalUseStyleContext>();
    // Four passes of kLevels: light groups in computeLocalTransforms, light and shadow groups in
    // recomputeBoxDependentTransforms, and the offscreen shadow groups traversed from #target.
    EXPECT_THAT(boxes,
                testing::AllOf(Gt(0u), testing::Le(4u * static_cast<std::uint64_t>(kLevels))))
        << "external use pattern/mask should measure each nested transform reference box once per "
           "pass";
  }
}

TEST_F(RenderingContextTest, FlatGroupPastTransformReferenceBoxLimitKeepsItsBox) {
  constexpr int kFillers = 150;
  SVGDocument document = ParseSVG(NestedMovingGroups(1, FillerGroupsWithRect(kFillers)));
  SetTransformBoxVisitLimits(document.registry(), kLoweredTransformBoxVisitLimit,
                             kLoweredTransformBoxPassVisitLimit);
  ParseWarningSink warnings;
  RenderingContext(document.registry()).instantiateRenderTree(false, warnings);

  EXPECT_THAT(warnings.warnings(), testing::IsEmpty());
  EXPECT_THAT(DrawnTransformBoxX(document, "#g1"), testing::DoubleEq(10.0));
  EXPECT_THAT(GraphicsElement(document, "#g1").getCTM(), Optional(TransformIs(1, 0, 0, 1, 10, 0)));
}

TEST_F(RenderingContextTest, ManySeparateShapesPastTransformReferenceBoxPassLimitKeepTheirBoxes) {
  constexpr int kShapes = 100;
  std::string source =
      R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="1000" height="100">)svg";
  for (int i = 0; i < kShapes; ++i) {
    source += R"svg(<rect id="r)svg" + std::to_string(i) +
              R"svg(" width="10" height="10" style="transform-box: fill-box; )svg" +
              R"svg(transform: translate(100%, 0)"/>)svg";
  }
  source += "</svg>";

  SVGDocument document = ParseSVG(source);
  SetTransformBoxVisitLimits(document.registry(), kLoweredTransformBoxVisitLimit,
                             /*maximumPassVisits=*/64);
  ParseWarningSink warnings;
  RenderingContext(document.registry()).instantiateRenderTree(false, warnings);

  EXPECT_THAT(warnings.warnings(), testing::IsEmpty());
  for (int i = 0; i < kShapes; ++i) {
    const std::string selector = "#r" + std::to_string(i);
    EXPECT_THAT(DrawnTransformBoxX(document, selector), testing::DoubleEq(10.0)) << selector;
  }

  const ScopedTransformReferenceBoxPass pass(document.registry());
  for (int i = 0; i < kShapes; ++i) {
    const std::string selector = "#r" + std::to_string(i);
    EXPECT_THAT(GraphicsElement(document, selector).getCTM(),
                Optional(TransformIs(1, 0, 0, 1, 10, 0)))
        << selector;
  }
}

}  // namespace donner::svg::components
