#include "donner/svg/SVGDocument.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <ostream>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "donner/base/ParseWarningSink.h"
#include "donner/base/ThreadingConfig.h"
#include "donner/base/Transform.h"
#include "donner/base/encoding/Base64.h"
#include "donner/base/tests/BaseTestUtils.h"
#include "donner/base/tests/DomErrorTestUtils.h"
#include "donner/base/tests/ParseResultTestUtils.h"
#include "donner/base/xml/XMLDocument.h"
#include "donner/base/xml/XMLNode.h"
#include "donner/base/xml/XMLParser.h"
#include "donner/base/xml/XMLWriter.h"
#include "donner/base/xml/components/XMLDocumentContext.h"
#include "donner/editor/tests/BitmapGoldenCompare.h"
#include "donner/svg/AllSVGElements.h"
#include "donner/svg/DonnerController.h"
#include "donner/svg/SVGAnimationQuery.h"
#include "donner/svg/SVGRectElement.h"
#include "donner/svg/SVGStyleElement.h"
#include "donner/svg/SVGStyleQuery.h"
#include "donner/svg/SVGTextElement.h"
#include "donner/svg/components/DescriptiveTextComponent.h"
#include "donner/svg/components/DirtyFlagsComponent.h"
#include "donner/svg/components/DocumentResourceFamilyBudget.h"
#include "donner/svg/components/NodeLifetimeCollector.h"
#include "donner/svg/components/ParsedPayloadResourceBudget.h"
#include "donner/svg/components/RenderingBehaviorComponent.h"
#include "donner/svg/components/RenderingInstanceComponent.h"
#include "donner/svg/components/SVGDocumentContext.h"
#include "donner/svg/components/StylesheetComponent.h"
#include "donner/svg/components/animation/AnimationReference.h"
#include "donner/svg/components/animation/AnimationStateComponent.h"
#include "donner/svg/components/animation/AnimationSystem.h"
#include "donner/svg/components/filter/FilterComponent.h"
#include "donner/svg/components/filter/FilterPrimitiveComponent.h"
#include "donner/svg/components/layout/LayoutSystem.h"
#include "donner/svg/components/paint/ClipPathComponent.h"
#include "donner/svg/components/paint/GradientComponent.h"
#include "donner/svg/components/shadow/ShadowEntityComponent.h"
#include "donner/svg/components/style/ComputedStyleComponent.h"
#include "donner/svg/components/text/TextComponent.h"
#include "donner/svg/components/text/TextRootComponent.h"
#include "donner/svg/core/FontMetricsProvider.h"
#include "donner/svg/internal/RenderingDiagnostics.h"
#include "donner/svg/parser/SVGParser.h"
#include "donner/svg/properties/PaintServer.h"
#include "donner/svg/properties/PropertyRegistry.h"
#include "donner/svg/renderer/GifEncoder.h"
#include "donner/svg/renderer/Renderer.h"
#include "donner/svg/renderer/RenderingContext.h"
#include "donner/svg/source/SourceView.h"
#include "donner/svg/tests/ParserTestUtils.h"

using testing::Eq;
using testing::Optional;

namespace donner::svg {

namespace {

/// Helper to parse an SVG string and return the resulting document.
SVGDocument ParseSVG(std::string_view input, parser::SVGParser::Options options = {}) {
  options.disableUserAttributes = false;

  ParseWarningSink disabled = ParseWarningSink::Disabled();
  auto maybeResult = parser::SVGParser::ParseSVG(input, disabled, options);
  EXPECT_THAT(maybeResult, NoParseError());
  return std::move(maybeResult).result();
}

/// Helper to open an SVG string in a \ref source::SourceView.
source::SourceView OpenView(std::string_view input, parser::SVGParser::Options options = {}) {
  options.disableUserAttributes = false;
  source::SourceView::Options viewOptions;
  viewOptions.parseOptions = options;
  ParseWarningSink disabled = ParseWarningSink::Disabled();
  auto maybeResult = source::SourceView::Open(input, disabled, viewOptions);
  EXPECT_THAT(maybeResult, NoParseError());
  return std::move(maybeResult).result();
}

/// Apply a source edit that replaces the first \p needle in \p view's source.
source::SourceEditResult ReplaceInView(source::SourceView& view, std::string_view needle,
                                       std::string_view replacement) {
  const std::size_t start = view.sourceText().find(needle);
  if (start == std::string_view::npos) {
    ADD_FAILURE() << "missing source text: " << needle;
    return {};
  }
  return view.applyEdit(source::SourceEdit{
      .start = start,
      .end = start + needle.size(),
      .replacement = std::string(replacement),
      .expectedVersion = view.sourceVersion(),
  });
}

/// The id of a query result, so a presence assertion prints which element matched.
std::optional<RcString> QueriedId(const std::optional<SVGElement>& element) {
  return element ? std::optional<RcString>(element->id()) : std::nullopt;
}

/// Tag, id and entity of \p element, for test failure messages.
std::string DescribeElement(const SVGElement& element) {
  return "<" + element.tagName().toString() + "> id=\"" + element.id().str() + "\" (entity " +
         std::to_string(entt::to_integral(element.entityHandle().entity())) + ")";
}

/// Matches the same element as \p expected, not one that only looks like it.
MATCHER_P(IsElement, expected,
          std::string(negation ? "is not" : "is") + " the element " + DescribeElement(expected)) {
  *result_listener << "which is " << DescribeElement(arg);
  return arg == expected;
}

/// Matcher to check for an element with the given id.
MATCHER_P(ElementIdEq, id, "") {
  return arg.id() == id;
}

auto TimingReferenceIs(std::string_view id, std::size_t start, std::size_t end) {
  return testing::AllOf(
      testing::Field("sourceId", &SVGAnimationTimingReference::sourceId, std::string(id)),
      testing::Field(
          "sourceIdRange", &SVGAnimationTimingReference::sourceIdRange,
          testing::AllOf(testing::Field("start", &SourceRange::start, FileOffset::Offset(start)),
                         testing::Field("end", &SourceRange::end, FileOffset::Offset(end)))));
}

components::RenderTreeState& EnsureRenderTreeState(Registry& registry) {
  if (!registry.ctx().contains<components::RenderTreeState>()) {
    registry.ctx().emplace<components::RenderTreeState>();
  }
  return registry.ctx().get<components::RenderTreeState>();
}

constexpr std::string_view kSvgNamespaceUri = "http://www.w3.org/2000/svg";
constexpr std::string_view kForeignNamespaceUri = "http://example.test/foreign";

/// A descriptive element type and its tag.
struct DescriptiveCase {
  std::string_view tag;
  ElementType type;
};

constexpr std::array<DescriptiveCase, 3> kDescriptiveCases = {{
    {"title", ElementType::Title},
    {"desc", ElementType::Desc},
    {"metadata", ElementType::Metadata},
}};

/// The text of a `<title>`, `<desc>` or `<metadata>` element.
RcString DescriptiveText(SVGElement element) {
  switch (element.type()) {
    case ElementType::Title: return element.cast<SVGTitleElement>().textContent();
    case ElementType::Desc: return element.cast<SVGDescElement>().textContent();
    case ElementType::Metadata: return element.cast<SVGMetadataElement>().textContent();
    default: ADD_FAILURE() << "not a descriptive element: " << element.type(); return RcString();
  }
}

}  // namespace

TEST(SVGDocument, Create) {
  SVGDocument document;
  EXPECT_TRUE(document.rootEntityHandle());
  EXPECT_EQ(document.svgElement().ownerDocument(), document);
}

TEST(SVGDocument, DocumentUrl) {
  EXPECT_EQ(SVGDocument().documentUrl(), "");
  SVGDocument::Settings settings;
  settings.documentUrl = "HTTP://Example.com/a/../b c.svg#d";
  EXPECT_EQ(SVGDocument(std::move(settings)).documentUrl(), "http://example.com/b%20c.svg");
}

TEST(SVGDocument, UnsafeRegistryNamesRawEscapeHatch) {
  SVGDocument document;

  EXPECT_EQ(&document.unsafeRegistry(), &document.registry());
}

TEST(SVGDocument, RenderingDiagnosticsDoesNotBuildOrConsumeRenderingState) {
  auto document = ParseSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><rect id="shape" width="10" height="10"/></svg>)");
  auto element = document.querySelector("#shape");
  ASSERT_TRUE(element.has_value());
  const auto revision = document.handle()->revision();
  const auto before = internal::CaptureRenderingDiagnostics(document, 0);
  EXPECT_TRUE(before.instances.empty());
  EXPECT_EQ(element->computedStyleIfPresent(), nullptr);
  EXPECT_EQ(document.handle()->revision(), revision);

  Renderer renderer;
  renderer.draw(document);
  const auto captured = internal::CaptureRenderingDiagnostics(document, 1);
  ASSERT_TRUE(captured.state.has_value());
  EXPECT_TRUE(captured.state->hasBeenBuilt);
  EXPECT_GT(captured.instanceCount, 0u);
  EXPECT_EQ(captured.instances.size(), 1u);

  element->setId("changed");
  const auto changedRevision = document.handle()->revision();
  const bool pending = document.hasPendingRenderInvalidation();
  const auto pendingState = internal::CaptureRenderingDiagnostics(document, 0);
  EXPECT_TRUE(pendingState.instances.empty());
  EXPECT_TRUE(pendingState.dirtyEntities.empty());
  EXPECT_EQ(document.hasPendingRenderInvalidation(), pending);
  EXPECT_EQ(document.handle()->revision(), changedRevision);
  EXPECT_TRUE(captured.state->hasBeenBuilt);
}

static auto FillCountIs(std::size_t instances, std::size_t matching) {
  return testing::AllOf(
      testing::Field("instances", &internal::VisibleFillCount::instances, instances),
      testing::Field("matching", &internal::VisibleFillCount::matching, matching));
}

TEST(SVGDocument, CountVisibleFillsResolvesCurrentColorOfEachInstance) {
  auto document = ParseSVG(R"(<svg xmlns="http://www.w3.org/2000/svg">
    <defs><rect id="shape" width="10" height="10" fill="currentColor"/></defs>
    <g id="group" color="#0000ff"><use href="#shape"/></g>
    <use href="#shape" color="#ff0000"/>
  </svg>)");
  const auto shape = document.querySelector("#shape");
  auto group = document.querySelector("#group");
  ASSERT_THAT(shape, testing::Ne(std::nullopt));
  ASSERT_THAT(group, testing::Ne(std::nullopt));

  Renderer renderer;
  renderer.draw(document);
  EXPECT_THAT(internal::CountVisibleFills(document, *shape, css::RGBA::RGB(0, 0, 0xFF)),
              FillCountIs(2, 1));
  EXPECT_THAT(internal::CountVisibleFills(document, *shape, css::RGBA::RGB(0xFF, 0, 0)),
              FillCountIs(2, 1));

  group->setAttribute("color", "#ff0000");
  renderer.draw(document);
  EXPECT_THAT(internal::CountVisibleFills(document, *shape, css::RGBA::RGB(0xFF, 0, 0)),
              FillCountIs(2, 2));
}

// An edit drops the computed style at once, while the instance stays until the next draw.
TEST(SVGDocument, CountVisibleFillsWithoutComputedStyleIsNoMatch) {
  auto document = ParseSVG(R"svg(<svg xmlns="http://www.w3.org/2000/svg">
    <linearGradient id="gradient"><stop stop-color="blue"/></linearGradient>
    <rect id="shape" width="10" height="10" fill="#0000ff"/>
    <rect id="painted" width="10" height="10" fill="url(#gradient)"/>
  </svg>)svg");
  auto shape = document.querySelector("#shape");
  auto painted = document.querySelector("#painted");
  const auto gradient = document.querySelector("#gradient");
  ASSERT_THAT(shape, testing::Ne(std::nullopt));
  ASSERT_THAT(painted, testing::Ne(std::nullopt));
  ASSERT_THAT(gradient, testing::Ne(std::nullopt));
  Renderer renderer;
  renderer.draw(document);
  EXPECT_THAT(internal::CountVisibleFills(document, *shape, css::RGBA::RGB(0, 0, 0xFF)),
              FillCountIs(1, 1));
  EXPECT_THAT(internal::CountVisibleFills(document, *painted, std::cref(*gradient)),
              FillCountIs(1, 1));

  shape->setAttribute("fill", "#ff0000");
  EXPECT_THAT(internal::CountVisibleFills(document, *shape, css::RGBA::RGB(0, 0, 0xFF)),
              FillCountIs(1, 0));
  painted->setAttribute("fill", "#ff0000");
  EXPECT_THAT(internal::CountVisibleFills(document, *painted, std::cref(*gradient)),
              FillCountIs(1, 0));

  renderer.draw(document);
  EXPECT_THAT(internal::CountVisibleFills(document, *shape, css::RGBA::RGB(0xFF, 0, 0)),
              FillCountIs(1, 1));
}

TEST(SVGDocument, CanvasSize) {
  SVGDocument document;
  EXPECT_EQ(document.canvasSize(), Vector2i(512, 512));
  EXPECT_EQ(document.canvasSizeOverride(), std::nullopt);

  document.setCanvasSize(100, 200);
  EXPECT_EQ(document.canvasSize(), Vector2i(100, 200));
  EXPECT_EQ(document.canvasSizeOverride(), std::optional(Vector2i(100, 200)));

  document.useAutomaticCanvasSize();
  EXPECT_EQ(document.canvasSize(), Vector2i(512, 512));
  EXPECT_EQ(document.canvasSizeOverride(), std::nullopt);
}

TEST(SVGDocument, SetCanvasSizeNoOpDoesNotInvalidateBuiltRenderTree) {
  SVGDocument document;
  document.setCanvasSize(100, 200);

  auto& renderState = EnsureRenderTreeState(document.registry());
  renderState.hasBeenBuilt = true;
  renderState.needsFullRebuild = false;
  renderState.needsFullStyleRecompute = false;
  document.registry().clear<components::DirtyFlagsComponent>();

  document.setCanvasSize(100, 200);

  EXPECT_FALSE(document.hasPendingRenderInvalidation());
  EXPECT_EQ(document.canvasSize(), Vector2i(100, 200));

  document.setCanvasSize(100, 201);

  EXPECT_TRUE(document.hasPendingRenderInvalidation());
  EXPECT_EQ(document.canvasSize(), Vector2i(100, 201));
}

/// Matches \ref css::MediaSettings field by field.
testing::Matcher<const css::MediaSettings&> MediaSettingsAre(css::MediaType mediaType,
                                                             css::ColorScheme colorScheme,
                                                             double resolution) {
  return testing::AllOf(
      testing::Field("mediaType", &css::MediaSettings::mediaType, Eq(mediaType)),
      testing::Field("colorScheme", &css::MediaSettings::colorScheme, Eq(colorScheme)),
      testing::Field("resolution", &css::MediaSettings::resolution, Eq(resolution)));
}

TEST(SVGDocument, MediaSettingsChooseStylesheetRules) {
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" width="10" height="10">
      <style>
        @media (prefers-color-scheme: dark) { rect { stroke-width: 2 } }
        @media print { rect { stroke-width: 3 } }
        @media (min-resolution: 2dppx) { rect { stroke-width: 4 } }
      </style>
      <rect id="r" width="10" height="10"/>
    </svg>)svg");
  const auto strokeWidth = [&] {
    return document.querySelector("#r")->getComputedStyle().strokeWidth.get();
  };
  const auto isPx = [](double value) {
    return testing::Optional(Lengthd(value, Lengthd::Unit::None));
  };
  EXPECT_THAT(document.mediaSettings(),
              MediaSettingsAre(css::MediaType::Screen, css::ColorScheme::Light, 1.0));
  EXPECT_THAT(strokeWidth(), isPx(1));

  document.setMediaSettings({.colorScheme = css::ColorScheme::Dark});
  EXPECT_THAT(document.mediaSettings(),
              MediaSettingsAre(css::MediaType::Screen, css::ColorScheme::Dark, 1.0));
  EXPECT_THAT(strokeWidth(), isPx(2));
  document.setMediaSettings({.mediaType = css::MediaType::Print});
  EXPECT_THAT(strokeWidth(), isPx(3));
  document.setMediaSettings({.resolution = 2.0});
  EXPECT_THAT(strokeWidth(), isPx(4));
  document.setMediaSettings({});
  EXPECT_THAT(strokeWidth(), isPx(1));
}

TEST(SVGDocument, MediaSettingsInvalidateOnlyWhenTheyDiffer) {
  // No rule of the document itself depends on the settings, but a document it draws could.
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" width="10" height="10">
      <image width="10" height="10" href="external.svg"/>
    </svg>)svg");
  auto& renderState = EnsureRenderTreeState(document.registry());
  renderState.hasBeenBuilt = true;
  renderState.needsFullRebuild = false;
  renderState.needsFullStyleRecompute = false;
  document.registry().clear<components::DirtyFlagsComponent>();
  const std::uint64_t revision = document.handle()->revision();

  document.setMediaSettings({});
  EXPECT_FALSE(document.hasPendingRenderInvalidation());
  EXPECT_EQ(document.handle()->revision(), revision);

  document.setMediaSettings({.colorScheme = css::ColorScheme::Dark});
  EXPECT_TRUE(document.hasPendingRenderInvalidation());
  EXPECT_GT(document.handle()->revision(), revision);
}

TEST(SVGDocument, MediaSettingsReplaceAnInvalidResolution) {
  auto document = ParseSVG(R"svg(<svg xmlns="http://www.w3.org/2000/svg"/>)svg");
  for (const double resolution : {0.0, -2.0, std::numeric_limits<double>::quiet_NaN()}) {
    SCOPED_TRACE(resolution);
    document.setMediaSettings({.resolution = 2.0});
    document.setMediaSettings({.resolution = resolution});
    EXPECT_THAT(document.mediaSettings(), testing::Eq(css::MediaSettings()));
  }
}

TEST(SVGDocument, SetTimeNoOpDoesNotInvalidateBuiltRenderTree) {
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" width="10" height="10">
      <rect width="10" height="10" fill="red">
        <animate attributeName="opacity" from="1" to="0" dur="10s"/>
      </rect>
    </svg>)svg");
  document.setTime(5.0);
  EXPECT_EQ(document.currentTime(), 5.0);

  auto& renderState = EnsureRenderTreeState(document.registry());
  renderState.hasBeenBuilt = true;
  renderState.needsFullRebuild = false;
  renderState.needsFullStyleRecompute = false;
  document.registry().clear<components::DirtyFlagsComponent>();

  document.setTime(5.0);

  EXPECT_FALSE(document.hasPendingRenderInvalidation());
  EXPECT_EQ(document.currentTime(), 5.0);

  document.setTime(6.0);

  EXPECT_TRUE(document.hasPendingRenderInvalidation());
  EXPECT_EQ(document.currentTime(), 6.0);
}

TEST(SVGDocument, SetTimeWithoutDeclarativeAnimationsDoesNotInvalidateRenderTree) {
  SVGDocument document;
  document.setTime(5.0);
  EXPECT_EQ(document.currentTime(), 5.0);

  auto& renderState = EnsureRenderTreeState(document.registry());
  renderState.hasBeenBuilt = true;
  renderState.needsFullRebuild = false;
  renderState.needsFullStyleRecompute = false;
  document.registry().clear<components::DirtyFlagsComponent>();

  document.setTime(6.0);

  EXPECT_FALSE(document.hasPendingRenderInvalidation());
  EXPECT_FALSE(renderState.needsFullRebuild);
  EXPECT_FALSE(renderState.needsFullStyleRecompute);
  EXPECT_EQ(document.currentTime(), 6.0);
}

TEST(SVGDocument, UserLanguagesRoundTripAndNoOpSkipsInvalidation) {
  SVGDocument document;
  EXPECT_THAT(document.userLanguages(), testing::ElementsAre(RcString("en")));

  auto& renderState = EnsureRenderTreeState(document.registry());
  renderState.hasBeenBuilt = true;
  renderState.needsFullRebuild = false;
  renderState.needsFullStyleRecompute = false;
  document.registry().clear<components::DirtyFlagsComponent>();

  document.setUserLanguages({RcString("en")});

  EXPECT_FALSE(document.hasPendingRenderInvalidation());
  EXPECT_THAT(document.userLanguages(), testing::ElementsAre(RcString("en")));

  document.setUserLanguages({RcString("de"), RcString("en")});

  EXPECT_TRUE(document.hasPendingRenderInvalidation());
  EXPECT_THAT(document.userLanguages(), testing::ElementsAre(RcString("de"), RcString("en")));
}

/// The render invalidation a document has pending, for comparing two setters' effects.
struct PendingInvalidation {
  bool needsFullRebuild = false;
  bool needsFullStyleRecompute = false;
  bool needsInstanceRebuild = false;
  size_t dirtyEntities = 0;

  bool operator==(const PendingInvalidation&) const = default;

  friend std::ostream& operator<<(std::ostream& os, const PendingInvalidation& value) {
    return os << "{fullRebuild=" << value.needsFullRebuild
              << " fullStyle=" << value.needsFullStyleRecompute
              << " instances=" << value.needsInstanceRebuild
              << " dirtyEntities=" << value.dirtyEntities << "}";
  }
};

/// Marks \p document's render tree as built and clean, then runs \p change and reports what it
/// invalidated.
template <typename Change>
PendingInvalidation InvalidationOf(SVGDocument& document, Change change) {
  auto& renderState = EnsureRenderTreeState(document.registry());
  renderState.hasBeenBuilt = true;
  renderState.needsFullRebuild = false;
  renderState.needsFullStyleRecompute = false;
  renderState.needsInstanceRebuild = false;
  document.registry().clear<components::DirtyFlagsComponent>();
  change(document);
  const auto& after = EnsureRenderTreeState(document.registry());
  return PendingInvalidation{
      .needsFullRebuild = after.needsFullRebuild,
      .needsFullStyleRecompute = after.needsFullStyleRecompute,
      .needsInstanceRebuild = after.needsInstanceRebuild,
      .dirtyEntities = document.registry().view<components::DirtyFlagsComponent>().size(),
  };
}

TEST(SVGDocument, SupportedExtensionsRoundTripAndNoOpSkipsInvalidation) {
  SVGDocument document;
  EXPECT_THAT(document.supportedExtensions(), testing::IsEmpty());

  EXPECT_THAT(InvalidationOf(document, [](SVGDocument& d) { d.setSupportedExtensions({}); }),
              testing::Eq(PendingInvalidation{}));
  EXPECT_THAT(document.hasPendingRenderInvalidation(), testing::IsFalse());

  document.setSupportedExtensions({RcString("https://example.test/b"),
                                   RcString("https://example.test/a"),
                                   RcString("https://example.test/b"), RcString("")});
  EXPECT_THAT(document.hasPendingRenderInvalidation(), testing::IsTrue());
  EXPECT_THAT(
      document.supportedExtensions(),
      testing::ElementsAre(RcString("https://example.test/a"), RcString("https://example.test/b")));

  // The same set in another order and with duplicates is no change.
  EXPECT_THAT(InvalidationOf(document,
                             [](SVGDocument& d) {
                               d.setSupportedExtensions({RcString("https://example.test/a"),
                                                         RcString("https://example.test/b"),
                                                         RcString("https://example.test/a")});
                             }),
              testing::Eq(PendingInvalidation{}));
}

TEST(SVGDocument, SupportedExtensionsInvalidateWhatUserLanguagesInvalidate) {
  constexpr std::string_view kSource = R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16">
      <switch><g requiredExtensions="https://example.test/a" systemLanguage="de"><rect/></g>
      <rect/></switch>
    </svg>)";
  SVGDocument languages = ParseSVG(kSource);
  SVGDocument extensions = ParseSVG(kSource);

  const PendingInvalidation byLanguages = InvalidationOf(
      languages, [](SVGDocument& d) { d.setUserLanguages({RcString("de"), RcString("en")}); });
  const PendingInvalidation byExtensions = InvalidationOf(extensions, [](SVGDocument& d) {
    d.setSupportedExtensions({RcString("https://example.test/a")});
  });
  EXPECT_THAT(byExtensions, testing::Eq(byLanguages));
  EXPECT_THAT(byExtensions, testing::Ne(PendingInvalidation{}));
}

TEST(SVGDocument, CanvasSizeFromFile) {
  {
    auto document = ParseSVG(R"(
      <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 200 200">
      </svg>
    )");
    EXPECT_EQ(document.canvasSize(), Vector2i(200, 200));
  }

  {
    auto document = ParseSVG(R"(
      <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 200 200" width="100" height="200">
      </svg>
    )");
    EXPECT_EQ(document.canvasSize(), Vector2i(100, 200));
  }
}

TEST(SVGDocument, CanvasOverrideContainsFreshCssRootSizeBeforeAndAfterRender) {
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg">
      <style>svg { width:100px; height:50px }</style>
    </svg>
  )svg");
  document.setCanvasSize(200, 200);

  EXPECT_THAT(document.canvasSize(), Vector2Eq(200, 100));

  Renderer renderer;
  renderer.draw(document);
  EXPECT_THAT(document.canvasSize(), Vector2Eq(200, 100));
}

TEST(SVGDocument, CanvasOverrideReadsFreshGeometryWithoutPreparingStyleOrFonts) {
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" width="100" height="50"/>
  )svg");
  document.setCanvasSize(200, 200);
  const Entity root = document.svgElement().entityHandle().entity();

  EXPECT_FALSE(document.registry().all_of<components::ComputedStyleComponent>(root));
  EXPECT_FALSE(document.registry().ctx().contains<FontMetricsProvider>());
  EXPECT_THAT(document.canvasSize(), Vector2Eq(200, 100));
  EXPECT_FALSE(document.registry().all_of<components::ComputedStyleComponent>(root));
  EXPECT_FALSE(document.registry().ctx().contains<FontMetricsProvider>());
}

TEST(SVGDocument, CanvasOverridePreparesOnlyRequiredCssRootDependencies) {
  for (const auto& [declarations, expectsFontMetrics] :
       std::array<std::pair<std::string_view, bool>, 3>{
           std::pair{"width:100px;height:50px", false},
           std::pair{"font-size:20px;width:5em;height:2.5em", false},
           std::pair{"font-size:20px;width:100ex;height:50ex", true},
       }) {
    SCOPED_TRACE(declarations);
    auto document = ParseSVG(std::string(R"svg(
      <svg xmlns="http://www.w3.org/2000/svg"><style>svg {)svg") +
                             std::string(declarations) + "}</style></svg>");
    document.setCanvasSize(200, 200);

    EXPECT_EQ(document.registry().ctx().contains<FontMetricsProvider>(), expectsFontMetrics);
    EXPECT_THAT(document.canvasSize(), Vector2Eq(200, 100));
    EXPECT_EQ(document.registry().ctx().contains<FontMetricsProvider>(), expectsFontMetrics);
    EXPECT_THAT(document.canvasSize(), Vector2Eq(200, 100));
  }
}

TEST(SVGDocument, PendingRenderInvalidationRequiresBuiltRenderTree) {
  SVGDocument document;

  EXPECT_FALSE(document.hasPendingRenderInvalidation());

  auto& renderState = document.registry().ctx().emplace<components::RenderTreeState>();
  renderState.hasBeenBuilt = false;
  renderState.needsFullRebuild = true;
  renderState.needsFullStyleRecompute = true;
  document.svgElement().entityHandle().get_or_emplace<components::DirtyFlagsComponent>().mark(
      components::DirtyFlagsComponent::RenderInstance);

  EXPECT_FALSE(document.hasPendingRenderInvalidation());
}

TEST(SVGDocument, PendingRenderInvalidationReflectsDirtyFlagsAndFullInvalidation) {
  SVGDocument document;
  Registry& registry = document.registry();
  auto& renderState = EnsureRenderTreeState(registry);
  renderState.hasBeenBuilt = true;
  renderState.needsFullRebuild = false;
  renderState.needsFullStyleRecompute = false;
  registry.clear<components::DirtyFlagsComponent>();

  EXPECT_FALSE(document.hasPendingRenderInvalidation());

  document.svgElement().entityHandle().get_or_emplace<components::DirtyFlagsComponent>().mark(
      components::DirtyFlagsComponent::RenderInstance);

  EXPECT_TRUE(document.hasPendingRenderInvalidation());

  registry.clear<components::DirtyFlagsComponent>();
  renderState.needsFullRebuild = true;
  renderState.needsFullStyleRecompute = false;

  EXPECT_TRUE(document.hasPendingRenderInvalidation());

  renderState.needsFullRebuild = false;
  renderState.needsFullStyleRecompute = true;

  EXPECT_TRUE(document.hasPendingRenderInvalidation());
}

TEST(SVGDocument, QuerySelector) {
  {
    auto document = ParseSVG(R"(
      <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 200 200">
        <rect id="rect1" x="10" y="10" width="100" height="100" />
        <rect id="rect2" x="10" y="10" width="100" height="100" />
      </svg>
    )");

    EXPECT_THAT(document.querySelector("rect"), Optional(ElementIdEq("rect1")));
    EXPECT_THAT(document.querySelector("#rect2"), Optional(ElementIdEq("rect2")));
    EXPECT_THAT(document.querySelector("svg > :nth-child(2)"), Optional(ElementIdEq("rect2")));
    EXPECT_THAT(document.querySelector("does-not-exist"), Eq(std::nullopt));
    EXPECT_THAT(document.querySelector("["), Eq(std::nullopt));
  }
}

TEST(SVGDocument, UseTraversalFindsAuthoredChildrenBeforeAndAfterRendering) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" width="20" height="20">
      <defs><rect id="shape" width="8" height="8"/></defs>
      <use id="host" href="#shape">
        <title id="label">Label</title>
        <desc id="description">Description</desc>
      </use>
      <use id="empty-host" href="#shape" x="10"/>
      <g><title id="group-label">Group label</title></g>
    </svg>
  )");

  auto host = document.querySelector("#host");
  ASSERT_THAT(host, Optional(ElementIdEq("host")));
  const auto emptyHost = document.querySelector("#empty-host");
  ASSERT_THAT(emptyHost, Optional(ElementIdEq("empty-host")));
  const auto expectAuthoredChildren = [&] {
    EXPECT_THAT(host->firstChild(), Optional(ElementIdEq("label")));
    EXPECT_THAT(host->lastChild(), Optional(ElementIdEq("description")));
    EXPECT_THAT(document.querySelector("#label"), Optional(ElementIdEq("label")));
    EXPECT_THAT(document.querySelector("use > title"), Optional(ElementIdEq("label")));
    EXPECT_THAT(host->querySelector(":scope > desc"), Optional(ElementIdEq("description")));
    EXPECT_THAT(document.querySelector("#group-label"), Optional(ElementIdEq("group-label")));
    EXPECT_THAT(QueriedId(document.querySelector("use > rect")), Eq(std::nullopt));
    EXPECT_THAT(QueriedId(emptyHost->firstChild()), Eq(std::nullopt));
    EXPECT_THAT(QueriedId(emptyHost->lastChild()), Eq(std::nullopt));
  };

  {
    SCOPED_TRACE("before rendering");
    expectAuthoredChildren();
  }

  Renderer renderer;
  renderer.draw(document);

  {
    SCOPED_TRACE("after rendering");
    expectAuthoredChildren();
  }
}

TEST(SVGDocument, UseTraversalFollowsAuthoredEditsAfterRendering) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" width="20" height="20">
      <defs>
        <rect id="original" width="8" height="8"/>
        <circle id="replacement" cx="4" cy="4" r="4"/>
      </defs>
      <use id="host" href="#original"><title id="label">Label</title></use>
    </svg>
  )");
  auto host = document.querySelector("#host");
  ASSERT_THAT(host, Optional(ElementIdEq("host")));
  auto use = host->cast<SVGUseElement>();
  Renderer renderer;
  renderer.draw(document);

  const auto label = use.firstChild();
  ASSERT_THAT(label, Optional(ElementIdEq("label")));
  EXPECT_THAT(label->parentElement(), Optional(ElementIdEq("host")));

  auto appended = SVGDescElement::Create(document);
  appended.setId("appended");
  use.appendChild(appended);
  EXPECT_THAT(use.lastChild(), Optional(ElementIdEq("appended")));
  EXPECT_THAT(appended.parentElement(), Optional(ElementIdEq("host")));

  auto inserted = SVGTitleElement::Create(document);
  inserted.setId("inserted");
  use.insertBefore(inserted, label);
  EXPECT_THAT(use.firstChild(), Optional(ElementIdEq("inserted")));
  EXPECT_THAT(inserted.nextSibling(), Optional(ElementIdEq("label")));
  EXPECT_THAT(label->previousSibling(), Optional(ElementIdEq("inserted")));

  use.removeChild(appended);
  EXPECT_THAT(QueriedId(appended.parentElement()), Eq(std::nullopt));
  EXPECT_THAT(QueriedId(use.querySelector("#appended")), Eq(std::nullopt));
  EXPECT_THAT(use.lastChild(), Optional(ElementIdEq("label")));

  use.setHref("#replacement");
  renderer.draw(document);
  EXPECT_THAT(use.href(), Eq("#replacement"));
  EXPECT_THAT(use.querySelector(":scope > title"), Optional(ElementIdEq("inserted")));
  EXPECT_THAT(QueriedId(use.querySelector(":scope > circle")), Eq(std::nullopt));

  use.removeAttribute("href");
  renderer.draw(document);
  EXPECT_THAT(use.href(), Eq(""));
  EXPECT_THAT(use.firstChild(), Optional(ElementIdEq("inserted")));
  EXPECT_THAT(use.lastChild(), Optional(ElementIdEq("label")));
  EXPECT_THAT(inserted.parentElement(), Optional(ElementIdEq("host")));
}

TEST(SVGDocument, TitledGradientInheritsStopsAndExposesItsOwnTitle) {
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" width="20" height="20">
      <defs>
        <linearGradient id="swatch">
          <stop offset="0" stop-color="red"/>
          <stop offset="1" stop-color="blue"/>
        </linearGradient>
        <linearGradient id="paint" href="#swatch"><title id="label">Paint</title></linearGradient>
      </defs>
      <rect width="20" height="20" fill="url(#paint)"/>
    </svg>
  )svg");
  auto gradient = document.querySelector("#paint");
  ASSERT_THAT(gradient, Optional(ElementIdEq("paint")));
  Renderer renderer;
  renderer.draw(document);

  EXPECT_THAT(gradient->firstChild(), Optional(ElementIdEq("label")));
  EXPECT_THAT(gradient->lastChild(), Optional(ElementIdEq("label")));
  EXPECT_THAT(gradient->querySelector(":scope > title"), Optional(ElementIdEq("label")));
  EXPECT_THAT(QueriedId(gradient->querySelector(":scope > stop")), Eq(std::nullopt));
  const auto* computed = gradient->entityHandle().try_get<components::ComputedGradientComponent>();
  ASSERT_THAT(computed, testing::NotNull());
  EXPECT_THAT(computed->stops,
              testing::ElementsAre(
                  testing::Field(&GradientStop::color, css::Color(css::RGBA(255, 0, 0, 255))),
                  testing::Field(&GradientStop::color, css::Color(css::RGBA(0, 0, 255, 255)))));
}

TEST(SVGDocument, EmptySelectorPreservesAndRefreshesProjectedGenericText) {
  auto view = OpenView(R"svg(<svg xmlns="http://www.w3.org/2000/svg">
    <g id="generic">word<!--c--> </g><g id="data"><![CDATA[word]]></g>
  </svg>)svg");
  SVGDocument& document = view.document();
  EXPECT_THAT(QueriedId(document.querySelector("#generic:empty")), Eq(std::nullopt));
  auto attribute = ReplaceInView(view, "id=\"generic\"", "id=\"generic\" class=\"new\"");
  ASSERT_TRUE(attribute.accepted);
  ASSERT_THAT(attribute.diagnostic, Eq(std::nullopt));
  EXPECT_THAT(QueriedId(document.querySelector("#generic:empty")), Eq(std::nullopt));
  auto replacement = ReplaceInView(view, "<g id=\"generic\" class=\"new\">word<!--c--> </g>",
                                   "<g id=\"generic\"/>");
  ASSERT_TRUE(replacement.accepted);
  ASSERT_THAT(replacement.diagnostic, Eq(std::nullopt));
  EXPECT_THAT(QueriedId(document.querySelector("#generic:empty")), Optional(testing::_));
  EXPECT_THAT(QueriedId(document.querySelector("#data:empty")), Eq(std::nullopt));
}

TEST(SVGDocument, EmptySelectorTextAuthoritySurvivesSourceAndTypedEdits) {
  auto view = OpenView(R"svg(<svg xmlns="http://www.w3.org/2000/svg">
    <text id="text">initial</text><title id="title">title</title>
  </svg>)svg");
  SVGDocument& document = view.document();
  auto replacement = ReplaceInView(view, "<text id=\"text\">initial</text>",
                                   "<text id=\"text\">new<!--c--><![CDATA[word]]></text>");
  ASSERT_TRUE(replacement.accepted);
  ASSERT_THAT(replacement.diagnostic, Eq(std::nullopt));
  auto text = document.querySelector("#text")->cast<SVGTextElement>();
  auto node = xml::XMLNode::TryCast(text.unsafeEntityHandle()).value();
  for (auto child = node.firstChild(); child; child = child->nextSibling()) {
    if (child->type() == xml::XMLNode::Type::Data || child->type() == xml::XMLNode::Type::CData) {
      child->setValue(" ");
    }
  }
  EXPECT_TRUE(text.isEmptyForSelector(nullptr));
  text.appendText(" ");
  EXPECT_TRUE(text.isEmptyForSelector(nullptr));
  text.appendText("append");
  EXPECT_FALSE(text.isEmptyForSelector(nullptr));
  text.appendText("");
  EXPECT_FALSE(text.isEmptyForSelector(nullptr));
  text.setTextContent("");
  EXPECT_TRUE(text.isEmptyForSelector(nullptr));
  replacement = ReplaceInView(view, "title</title>", "new<![CDATA[word]]></title>");
  ASSERT_TRUE(replacement.accepted);
  ASSERT_THAT(replacement.diagnostic, Eq(std::nullopt));
  auto title = document.querySelector("#title")->cast<SVGTitleElement>();
  EXPECT_FALSE(title.isEmptyForSelector(nullptr));
  title.setTextContent("");
  EXPECT_TRUE(title.isEmptyForSelector(nullptr));
}

TEST(SVGDocument, EmptySelectorKeepsRetainedAuthorityForRawTextDeltas) {
  auto view = OpenView(R"svg(<svg xmlns="http://www.w3.org/2000/svg">
    <style>
      text { opacity: .2 } text:empty { opacity: .8 }
      #parent { opacity: .4 } #parent:has(> text:empty) { opacity: .6 }
    </style>
    <g id="parent"><text id="text">word</text></g>
  </svg>)svg");
  SVGDocument& document = view.document();
  auto text = document.querySelector("#text").value();
  auto parent = document.querySelector("#parent").value();
  auto xmlDocument = document.xmlDocument();
  auto delta = xml::XMLNode::CreateDataNode(xmlDocument, " ");
  xml::XMLNode::TryCast(text.unsafeEntityHandle())->appendChild(delta);
  EXPECT_THAT(text.getComputedStyle().opacity.get(), Optional(.2));
  EXPECT_THAT(parent.getComputedStyle().opacity.get(), Optional(.4));
  auto changed = ReplaceInView(view, "word", "new");
  ASSERT_THAT(changed.diagnostic, Eq(std::nullopt));
  EXPECT_FALSE(text.isEmptyForSelector(nullptr));
  changed = ReplaceInView(view, "new", " ");
  ASSERT_THAT(changed.diagnostic, Eq(std::nullopt));
  EXPECT_TRUE(text.isEmptyForSelector(nullptr));
  EXPECT_THAT(text.getComputedStyle().opacity.get(), Optional(.8));
  EXPECT_THAT(parent.getComputedStyle().opacity.get(), Optional(.6));
}

TEST(SVGDocument, EmptySelectorIgnoresRejectedRawTextProjection) {
  source::SourceView::Options options;
  options.parseOptions.maximumContentProjectionChunks = 1;
  auto view = OpenView(R"(<svg xmlns="http://www.w3.org/2000/svg"><text id="t"> </text></svg>)",
                       options.parseOptions);
  SVGDocument& document = view.document();
  auto text = document.querySelector("#t").value();
  EXPECT_TRUE(text.isEmptyForSelector(nullptr));
  auto changed =
      ReplaceInView(view, "<text id=\"t\"> </text>", "<text id=\"t\">word<![CDATA[other]]></text>");
  ASSERT_TRUE(changed.accepted);
  ASSERT_THAT(changed.diagnostic, Optional(testing::_));
  EXPECT_THAT(changed.diagnostic->reason, testing::HasSubstr("too many chunks"));
  EXPECT_EQ(text.entityHandle().get<components::TextComponent>().text, "");
  EXPECT_TRUE(text.isEmptyForSelector(nullptr));
}

TEST(SVGDocument, EmptySelectorSourceSetterReplacesMaterializedRawText) {
  for (const std::string_view content :
       {"word<![CDATA[other]]>", "<![CDATA[word]]>", " <![CDATA[ ]]>"}) {
    SCOPED_TRACE(content);
    auto view =
        OpenView(R"(<svg xmlns="http://www.w3.org/2000/svg"><text id="t">seed</text></svg>)");
    SVGDocument& document = view.document();
    const std::string replacement = "<text id=\"t\">" + std::string(content) + "</text>";
    auto changed = ReplaceInView(view, "<text id=\"t\">seed</text>", replacement);
    ASSERT_THAT(changed.diagnostic, Eq(std::nullopt));
    auto text = document.querySelector("#t").value();
    for (const std::string_view value : {" ", "new & <text>", ""}) {
      auto replaced = document.setElementTextContent(text, value);
      ASSERT_TRUE(replaced.applied);
      auto fresh = ParseSVG(view.sourceText());
      EXPECT_EQ(text.isEmptyForSelector(nullptr),
                fresh.querySelector("#t")->isEmptyForSelector(nullptr));
      EXPECT_EQ(text.cast<SVGTextElement>().textContent(), value);
      EXPECT_EQ(fresh.querySelector("#t")->cast<SVGTextElement>().textContent(), value);
    }
  }
  for (const bool initiallyEmpty : {false, true}) {
    SCOPED_TRACE(initiallyEmpty);
    auto view =
        OpenView(R"(<svg xmlns="http://www.w3.org/2000/svg"><text id="t">seed</text></svg>)");
    SVGDocument& document = view.document();
    auto changed =
        ReplaceInView(view, "<text id=\"t\">seed</text>",
                      initiallyEmpty ? "<text id=\"t\"> </text>" : "<text id=\"t\">word</text>");
    ASSERT_THAT(changed.diagnostic, Eq(std::nullopt));
    auto text = document.querySelector("#t").value();
    EXPECT_EQ(text.isEmptyForSelector(nullptr), initiallyEmpty);
    auto replaced = document.setElementTextContent(text, initiallyEmpty ? "new" : " ");
    ASSERT_TRUE(replaced.applied);
    EXPECT_EQ(text.isEmptyForSelector(nullptr), !initiallyEmpty);
  }
}

TEST(SVGDocument, PathLengthQueryAfterRemovingReferencedPaintContent) {
  for (const std::string_view removed : {"pattern", "mask", "marker", "defs"}) {
    SCOPED_TRACE(removed);
    SVGDocument document = ParseSVG(
        R"x(<svg xmlns="http://www.w3.org/2000/svg" width="20" height="20"><defs>)x"
        R"x(<pattern id="p" width="4" height="4"><rect width="2" height="2"/></pattern>)x"
        R"x(<mask id="m"><rect width="9" height="9"/></mask>)x"
        R"x(<marker id="k"><rect width="2" height="2"/></marker></defs>)x"
        R"x(<path d="M0 0H5V6" fill="url(#p)" mask="url(#m)" marker-start="url(#k)"/></svg>)x");
    Renderer renderer;
    renderer.draw(document);
    const Entity source = document.querySelector(removed)->unsafeEntityHandle().entity();
    document.querySelector(removed)->remove();
    ASSERT_FALSE(document.unsafeRegistry().valid(source));
    EXPECT_EQ(document.querySelector("path")->cast<SVGPathElement>().computedPathLength(), 11);
  }
}

/// Draws a document where an `:empty` rule matches a circle, removes the circle, and returns the
/// document before its next frame. The circle is in a group that \p use has an instance of.
SVGDocument RemoveInstancedCircle(std::string_view use) {
  SVGDocument document =
      ParseSVG(R"(<svg xmlns="http://www.w3.org/2000/svg" width="20" height="20">)"
               "<style>circle:empty { stroke-width: 7 }</style>"
               R"(<g id="group"><circle r="3"/><rect width="5" height="6"/></g>)" +
               std::string(use) + "</svg>");
  Renderer renderer;
  renderer.draw(document);
  const Entity circle = document.querySelector("circle")->unsafeEntityHandle().entity();
  document.querySelector("circle")->remove();
  EXPECT_FALSE(document.unsafeRegistry().valid(circle));
  return document;
}

// The instance keeps its copy of the removed circle until the next frame. Both queries style the
// instance before that.
TEST(SVGDocument, TextQueryAfterRemovingInstancedEmptyElement) {
  SVGDocument document = RemoveInstancedCircle(R"(<text y="9">a<use href="#group"/></text>)");
  std::ignore = document.querySelector("text")->cast<SVGTextElement>().inkBoundingBox();
}

TEST(SVGDocument, PathLengthQueryAfterRemovingInstancedEmptyElement) {
  SVGDocument document = RemoveInstancedCircle(R"(<use href="#group"/>)");
  EXPECT_EQ(document.querySelector("rect")->cast<SVGRectElement>().computedPathLength(), 22);
}

TEST(SVGDocument, TransformOfInstanceOfRemovedElement) {
  SVGDocument document =
      ParseSVG(R"(<svg xmlns="http://www.w3.org/2000/svg" width="20" height="20">)"
               "<style>g { transform: translate(1px, 2px) }</style>"
               R"(<g id="outer"><g id="inner"/></g><use href="#outer"/></svg>)");
  Renderer renderer;
  renderer.draw(document);
  Registry& registry = document.unsafeRegistry();
  const Entity inner = document.querySelector("#inner")->unsafeEntityHandle().entity();
  Entity instance = entt::null;
  for (const auto& [entity, shadow] : registry.view<components::ShadowEntityComponent>().each()) {
    if (shadow.lightEntity == inner) {
      instance = entity;
    }
  }
  ASSERT_THAT(instance, testing::Ne(Entity(entt::null)));
  EXPECT_THAT(
      components::LayoutSystem().getEntityFromParentTransform(EntityHandle(registry, instance)),
      TransformEq(Transform2d::Translate(1, 2)));

  document.querySelector("#inner")->remove();
  ASSERT_FALSE(registry.valid(inner));
  // Rules no longer match the instance, so it does not have the transform either.
  EXPECT_THAT(
      components::LayoutSystem().getEntityFromParentTransform(EntityHandle(registry, instance)),
      TransformIsIdentity());
}

/// A document with a group that \p user refers to. The group has a `<wrapper>` element with
/// \p contents, either parsed or created through the XML node API.
SVGDocument WrapperInReferencedContent(std::string_view user, std::string_view contents, bool raw) {
  const std::string inner(contents);
  SVGDocument document =
      ParseSVG(R"(<svg xmlns="http://www.w3.org/2000/svg" width="20" height="20"><defs>)"
               R"(<g id="group"><rect width="5" height="6" fill="red"/>)" +
               (raw ? "<g id=\"wrapped\">" + inner + "</g>" : "<wrapper>" + inner + "</wrapper>") +
               R"(</g><pattern id="p" width="9" height="9" patternUnits="userSpaceOnUse">)"
               R"(<use href="#group"/></pattern></defs>)" +
               std::string(user) + "</svg>");
  if (raw) {
    xml::XMLDocument xmlDocument = document.xmlDocument();
    xml::XMLNode group =
        xml::XMLNode::TryCast(document.querySelector("#group")->unsafeEntityHandle()).value();
    xml::XMLNode wrapped =
        xml::XMLNode::TryCast(document.querySelector("#wrapped")->unsafeEntityHandle()).value();
    xml::XMLNode wrapper = xml::XMLNode::CreateElementNode(xmlDocument, "wrapper");
    group.insertBefore(wrapper, wrapped);
    while (const auto child = wrapped.firstChild()) {
      wrapper.appendChild(*child);
    }
    wrapped.remove();
  }
  return document;
}

// An unknown element has no transform, also if it was inserted through the XML node API. It and its
// contents are not drawn, and the rest of the referenced content is.
TEST(SVGDocument, ReferencedContentWithRawXmlElement) {
  struct User {
    std::string_view markup;
    Box2d bounds;
  };
  const User users[] = {
      {R"(<use id="user" href="#group" x="3" y="4"/>)", Box2d({3, 4}, {8, 10})},
      {R"x(<use id="user" href="#group" transform="translate(3 4)"/>)x", Box2d({0, 0}, {5, 6})},
      {R"x(<rect id="user" width="18" height="18" fill="url(#p)"/>)x", Box2d({0, 0}, {18, 18})},
  };
  const auto draw = [](SVGDocument& document) {
    Renderer renderer;
    renderer.draw(document);
    return renderer.takeSnapshot();
  };
  SVGDocument blank =
      ParseSVG(R"(<svg xmlns="http://www.w3.org/2000/svg" width="20" height="20"/>)");
  const RendererBitmap blankBitmap = draw(blank);
  auto anyDifference = editor::tests::PixelmatchIdentityParams();
  anyDifference.maxMismatchedPixels = std::numeric_limits<int>::max();

  for (const User& user : users) {
    for (const std::string_view contents : {"", R"(<circle cx="8" cy="8" r="3" fill="blue"/>)"}) {
      SCOPED_TRACE(testing::Message() << user.markup << " contents " << contents);
      SVGDocument document = WrapperInReferencedContent(user.markup, contents, /*raw=*/true);
      SVGDocument parsed = WrapperInReferencedContent(user.markup, contents, /*raw=*/false);
      EXPECT_THAT(document.querySelector("#user")->cast<SVGGraphicsElement>().getBBox(),
                  Eq(user.bounds));
      EXPECT_THAT(DonnerController(document).findIntersecting(Vector2d(4, 5)),
                  Optional(ElementIdEq("user")));

      const RendererBitmap actual = draw(document);
      int drawnPixels = 0;
      editor::tests::CompareBitmapToBitmap(actual, blankBitmap,
                                           "raw_xml_element_in_referenced_content_not_blank",
                                           anyDifference, &drawnPixels);
      EXPECT_GT(drawnPixels, 0);
      editor::tests::CompareBitmapToBitmap(actual, draw(parsed),
                                           "raw_xml_element_in_referenced_content",
                                           editor::tests::PixelmatchIdentityParams());
    }
  }
}

/// Number of instances whose light element was destroyed.
int CountStaleInstances(SVGDocument& document) {
  Registry& registry = document.unsafeRegistry();
  int count = 0;
  for (const auto& [entity, shadow] : registry.view<components::ShadowEntityComponent>().each()) {
    count += registry.valid(shadow.lightEntity) ? 0 : 1;
  }
  return count;
}

// Nothing is queried between the removals and the next frame.
TEST(SVGDocument, DrawAfterRemovingShapeAndItsPaintContent) {
  for (const std::string_view removed : {"pattern", "mask", "marker"}) {
    SCOPED_TRACE(removed);
    SVGDocument document = ParseSVG(
        R"x(<svg xmlns="http://www.w3.org/2000/svg" width="20" height="20">)x"
        "<style>rect:empty { stroke-width: 2 }</style>"
        R"x(<pattern id="p" width="4" height="4"><rect width="2" height="2"/></pattern>)x"
        R"x(<mask id="m"><rect width="9" height="9"/></mask>)x"
        R"x(<marker id="k"><rect width="2" height="2"/></marker>)x"
        R"x(<path d="M0 0H5V6" fill="url(#p)" mask="url(#m)" marker-start="url(#k)"/></svg>)x");
    Renderer renderer;
    renderer.draw(document);
    document.querySelector("path")->remove();
    document.querySelector(removed)->remove();
    EXPECT_GT(CountStaleInstances(document), 0);
    renderer.draw(document);
    EXPECT_EQ(CountStaleInstances(document), 0);
  }
}

// The other shape still has its own instances, and the frame is the same as for a new document.
TEST(SVGDocument, DrawAfterRemovingOneOfTwoShapesWithTheSamePaintContent) {
  const std::string removed =
      R"x(<path d="M12 0H17V6Z" fill="url(#p)" mask="url(#m)" marker-start="url(#k)"/>)x";
  const auto source = [](std::string_view shape) {
    return R"x(<svg xmlns="http://www.w3.org/2000/svg" width="20" height="20">)x"
           R"x(<pattern id="p" width="4" height="4" patternUnits="userSpaceOnUse">)x"
           R"x(<rect width="2" height="2" fill="red"/></pattern>)x"
           R"x(<mask id="m"><rect width="20" height="5" fill="white"/></mask>)x"
           R"x(<marker id="k"><rect width="2" height="2" fill="blue"/></marker>)x" +
           std::string(shape) +
           R"x(<path d="M2 1H9V8Z" fill="url(#p)" mask="url(#m)" marker-start="url(#k)"/></svg>)x";
  };
  const auto draw = [](SVGDocument& document) {
    Renderer renderer;
    renderer.draw(document);
    return renderer.takeSnapshot();
  };
  const auto countInstances = [](SVGDocument& document) {
    return document.unsafeRegistry().view<components::ShadowEntityComponent>().size();
  };

  SVGDocument document = ParseSVG(source(removed));
  const RendererBitmap before = draw(document);
  document.querySelector("path")->remove();
  const RendererBitmap after = draw(document);

  SVGDocument fresh = ParseSVG(source(""));
  const RendererBitmap expected = draw(fresh);
  // The removed shape was visible, so the comparison after it can fail.
  auto anyDifference = editor::tests::PixelmatchIdentityParams();
  anyDifference.maxMismatchedPixels = std::numeric_limits<int>::max();
  int removedShapePixels = 0;
  editor::tests::CompareBitmapToBitmap(before, expected, "shared_paint_content_before_removal",
                                       anyDifference, &removedShapePixels);
  EXPECT_GT(removedShapePixels, 0);
  editor::tests::CompareBitmapToBitmap(after, expected, "shared_paint_content_after_removal",
                                       editor::tests::PixelmatchIdentityParams());
  EXPECT_EQ(countInstances(document), countInstances(fresh));
}

// The users of the mask are inside it, so one edit removes the mask and its users.
/// Whole-document invalidation observed after a typed text edit on a built render tree.
struct TextEditInvalidation {
  bool fullRebuild = false;
  bool fullStyleRecompute = false;
  bool siblingStyleRetained = false;
  std::optional<PaintServer> siblingFill;  ///< `#r` fill computed after the edit.

  bool operator==(const TextEditInvalidation& other) const = default;

  friend std::ostream& operator<<(std::ostream& os, const TextEditInvalidation& value) {
    return os << "{fullRebuild=" << value.fullRebuild
              << ", fullStyleRecompute=" << value.fullStyleRecompute
              << ", siblingStyleRetained=" << value.siblingStyleRetained << ", siblingFill=";
    if (value.siblingFill.has_value()) {
      os << *value.siblingFill;
    } else {
      os << "nullopt";
    }
    return os << "}";
  }
};

/// Apply the editor's text-typing sequence to `#t` after marking the render tree as built.
/// \p prepare runs on the parsed document first, before any style is computed.
TextEditInvalidation TypeTextIntoBuiltDocument(
    std::string_view svg, std::string_view typed,
    const std::function<void(source::SourceView&)>& prepare = {}) {
  source::SourceView view = OpenView(svg);
  SVGDocument& document = view.document();
  if (prepare) {
    prepare(view);
  }
  SVGElement text = document.querySelector("#t").value();
  SVGElement sibling = document.querySelector("#r").value();
  std::ignore = sibling.getComputedStyle();
  auto& renderState = EnsureRenderTreeState(document.registry());
  renderState.hasBeenBuilt = true;
  renderState.needsFullRebuild = false;
  renderState.needsFullStyleRecompute = false;
  document.registry().clear<components::DirtyFlagsComponent>();

  const xml::ApplySourceEditResult result = document.setElementTextContent(text, typed);
  EXPECT_TRUE(result.applied) << svg;
  text.cast<SVGTextContentElement>().setTextContent(typed);

  TextEditInvalidation invalidation{
      .fullRebuild = renderState.needsFullRebuild,
      .fullStyleRecompute = renderState.needsFullStyleRecompute,
      .siblingStyleRetained = sibling.entityHandle().all_of<components::ComputedStyleComponent>(),
  };
  invalidation.siblingFill = sibling.getComputedStyle().fill.get();
  return invalidation;
}

TEST(SVGDocument, TypedTextWithoutEmptySelectorKeepsIncrementalInvalidation) {
  const PaintServer kRed = PaintServer::Solid(css::Color(css::RGBA(0xFF, 0, 0, 0xFF)));
  for (const std::string_view initial : {R"(<text id="t"/>)", R"(<text id="t">S</text>)"}) {
    SCOPED_TRACE(initial);
    const std::string svg = R"(<svg xmlns="http://www.w3.org/2000/svg">
      <style>rect { fill: red } text:first-child + rect { opacity: .5 }</style>
      <rect id="r" width="10" height="10"/>)" +
                            std::string(initial) + "</svg>";
    EXPECT_THAT(TypeTextIntoBuiltDocument(svg, "SVG"),
                Eq(TextEditInvalidation{.siblingStyleRetained = true, .siblingFill = kRed}));
  }
}

TEST(SVGDocument, TypedTextReplacingRawTextChildrenKeepsIncrementalInvalidation) {
  const PaintServer kRed = PaintServer::Solid(css::Color(css::RGBA(0xFF, 0, 0, 0xFF)));
  constexpr std::string_view kSvg = R"(<svg xmlns="http://www.w3.org/2000/svg">
    <style>rect { fill: red }</style><rect id="r" width="10" height="10"/><text id="t">seed</text>
  </svg>)";
  // An incremental source edit retains the text's Data and CDATA children, which the typed setter
  // then discards; removing them must not count as a structural edit.
  const auto materializeRawText = [](source::SourceView& view) {
    SVGDocument& document = view.document();
    const auto changed = ReplaceInView(view, R"(<text id="t">seed</text>)",
                                       R"(<text id="t">word<![CDATA[other]]></text>)");
    ASSERT_TRUE(changed.accepted);
    ASSERT_THAT(changed.diagnostic, Eq(std::nullopt));
    const std::optional<xml::XMLNode> text =
        xml::XMLNode::TryCast(document.querySelector("#t")->unsafeEntityHandle());
    ASSERT_THAT(text, Optional(testing::_));
    const std::optional<xml::XMLNode> firstChild = text->firstChild();
    EXPECT_THAT(firstChild ? std::optional(firstChild->type()) : std::nullopt,
                Optional(xml::XMLNode::Type::Data))
        << "the edit must retain raw text children";
  };
  EXPECT_THAT(TypeTextIntoBuiltDocument(kSvg, "SVG", materializeRawText),
              Eq(TextEditInvalidation{.siblingStyleRetained = true, .siblingFill = kRed}));
}

TEST(SVGDocument, TypedTextEmptinessChangeRestylesEmptySelectorDocuments) {
  const PaintServer kBlack = PaintServer::Solid(css::Color(css::RGBA(0, 0, 0, 0xFF)));
  const PaintServer kRed = PaintServer::Solid(css::Color(css::RGBA(0xFF, 0, 0, 0xFF)));
  for (const auto& [rule, fill] :
       {std::pair<std::string_view, PaintServer>{"text:empty + rect { fill: red }", kBlack},
        std::pair<std::string_view, PaintServer>{"svg:has(text:not(:empty)) rect { fill: red }",
                                                 kRed}}) {
    SCOPED_TRACE(rule);
    const std::string svg = R"(<svg xmlns="http://www.w3.org/2000/svg"><style>)" +
                            std::string(rule) +
                            R"(</style><text id="t"/><rect id="r" width="10" height="10"/></svg>)";
    EXPECT_THAT(TypeTextIntoBuiltDocument(svg, "SVG"),
                Eq(TextEditInvalidation{
                    .fullRebuild = true, .fullStyleRecompute = true, .siblingFill = fill}));
  }
}

TEST(SVGDocument, QuerySelectorSkipsRetainedRawTextAndComments) {
  auto view = OpenView(R"(<svg xmlns="http://www.w3.org/2000/svg"><text id="t">seed</text></svg>)");
  SVGDocument& document = view.document();
  auto changed = ReplaceInView(view, "<text id=\"t\">seed</text>",
                               "<text id=\"t\">word<![CDATA[other]]><!--c--></text>");
  ASSERT_THAT(changed.diagnostic, Eq(std::nullopt));
  auto text = document.querySelector("#t").value();
  ASSERT_THAT(QueriedId(text.querySelector("*")), Eq(std::nullopt));
  EXPECT_THAT(QueriedId(text.querySelector(":defined")), Eq(std::nullopt));
  changed = ReplaceInView(view, "word<![CDATA[other]]><!--c-->",
                          "word<![CDATA[other]]><!--c--><tspan id=\"real\"/>");
  ASSERT_THAT(changed.diagnostic, Eq(std::nullopt));
  EXPECT_THAT(text.querySelector("*")->id(), Eq("real"));
  EXPECT_THAT(text.querySelector(":defined")->id(), Eq("real"));
}

TEST(SVGDocument, TextProjectionPreservesChunkBoundariesAroundChildElements) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg">
      <text id="label">one<tspan>two</tspan>three<![CDATA[four]]></text>
      <text id="leading-child"><tspan/>tail</text>
      <text id="adjacent-children"><tspan/>middle<tspan/>tail</text>
    </svg>
  )");

  SVGElement label = document.querySelector("#label").value();
  const auto& labelText = label.entityHandle().get<components::TextComponent>();
  EXPECT_EQ(labelText.text, "onethreefour");
  EXPECT_THAT(labelText.textChunks, testing::ElementsAre(RcString("one"), RcString("threefour")));

  SVGElement leadingChild = document.querySelector("#leading-child").value();
  const auto& leadingText = leadingChild.entityHandle().get<components::TextComponent>();
  EXPECT_EQ(leadingText.text, "tail");
  EXPECT_THAT(leadingText.textChunks, testing::ElementsAre(RcString(""), RcString("tail")));

  SVGElement adjacentChildren = document.querySelector("#adjacent-children").value();
  const auto& adjacentText = adjacentChildren.entityHandle().get<components::TextComponent>();
  EXPECT_EQ(adjacentText.text, "middletail");
  EXPECT_THAT(adjacentText.textChunks,
              testing::ElementsAre(RcString(""), RcString("middle"), RcString("tail")));
}

TEST(SVGDocument, StyleProjectionCombinesDataAndCDataTextChildren) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg">
      <style id="style">rect { fill: red; }<![CDATA[circle { fill: blue; }]]></style>
      <rect/>
      <circle/>
    </svg>
  )");
  SVGElement style = document.querySelector("#style").value();

  const auto& stylesheet = style.entityHandle().get<components::StylesheetComponent>();
  EXPECT_THAT(stylesheet.text, testing::HasSubstr("rect { fill: red; }"));
  EXPECT_THAT(stylesheet.text, testing::HasSubstr("circle { fill: blue; }"));
  EXPECT_EQ(stylesheet.stylesheet.rules().size(), 2u);
}

TEST(SVGDocument, StyleProjectionSkipsNonCssType) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg">
      <style id="style" type="text/plain">rect { fill: red; }</style>
      <rect/>
    </svg>
  )");
  SVGElement style = document.querySelector("#style").value();

  const auto& stylesheet = style.entityHandle().get<components::StylesheetComponent>();
  EXPECT_FALSE(stylesheet.isCssType());
  EXPECT_TRUE(stylesheet.text.empty());
  EXPECT_TRUE(stylesheet.stylesheet.rules().empty());
}

TEST(SVGDocument, StyleProjectionHandlesEmptyCssStyleElement) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg">
      <style id="empty-style"></style>
      <rect/>
    </svg>
  )");
  SVGElement style = document.querySelector("#empty-style").value();

  EXPECT_EQ(style.entityHandle().try_get<components::StylesheetComponent>(), nullptr);
  EXPECT_EQ(style.cast<SVGStyleElement>().textContent(), "");
}

TEST(SVGDocument, WhitespaceInSvgElementCanBeEditedInTheSource) {
  auto view =
      OpenView("<svg xmlns='http://www.w3.org/2000/svg'>\n<rect/><svg>\t<rect/></svg></svg>");

  for (const std::string_view space : {"\n", "\t"}) {
    SCOPED_TRACE(space == "\n" ? "root" : "nested");
    const auto result = ReplaceInView(view, space, "  ");

    EXPECT_TRUE(result.accepted);
    EXPECT_THAT(result.diagnostic, Eq(std::nullopt));
  }
}

TEST(SVGDocument, StyleProjectionIgnoresElementChildrenWithWarning) {
  parser::SVGParser::Options options;
  options.disableUserAttributes = false;

  ParseWarningSink warnings;
  auto result = parser::SVGParser::ParseSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><style><rect/></style></svg>)", warnings, options);

  EXPECT_THAT(result, NoParseError());
  EXPECT_THAT(warnings.warnings(),
              testing::ElementsAre(testing::AllOf(
                  testing::Field(&ParseDiagnostic::severity, DiagnosticSeverity::Warning),
                  testing::Field(&ParseDiagnostic::reason,
                                 testing::HasSubstr("Unexpected <style> element contents")))));
}

TEST(SVGDocument, NamespaceEditKeepsTextPositions) {
  auto document = ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg">
      <text id="t" x="calc(20px)" y="20" rotate="calc(45)">A</text>
    </svg>)svg");
  const auto text = document.querySelector("#t")->cast<SVGTextElement>();
  ASSERT_THAT(text.xList(), testing::ElementsAre(Lengthd(20, Lengthd::Unit::Px)));

  EXPECT_THAT(
      document.svgElement().setAttribute(xml::XMLQualifiedNameRef("xmlns", "foo"), "urn:foo"),
      Succeeds());
  EXPECT_THAT(text.xList(), testing::ElementsAre(Lengthd(20, Lengthd::Unit::Px)));
  EXPECT_THAT(text.yList(), testing::ElementsAre(Lengthd(20)));
  EXPECT_THAT(text.rotateList(), testing::ElementsAre(45.0));
}

// A warning about an attribute that only the attribute parser reads does not end a namespace edit.
TEST(SVGDocument, NamespaceEditContinuesAfterTypedAttributeWarning) {
  auto document = ParseSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg" xmlns:s="urn:other"><linearGradient id="g" gradientUnits="bad"/><s:rect id="r" width="4"/></svg>)");
  ASSERT_EQ(document.querySelector("#r")->type(), ElementType::Unknown);
  EXPECT_THAT(document.svgElement().setAttribute(xml::XMLQualifiedNameRef("xmlns", "s"),
                                                 "http://www.w3.org/2000/svg"),
              Succeeds());
  EXPECT_EQ(document.querySelector("#r")->type(), ElementType::Rect);
}

TEST(SVGDocument, GlyphOrientationMutationInvalidatesAncestorTextGeometry) {
  auto document = ParseSVG(R"(<svg xmlns="http://www.w3.org/2000/svg"><text id="m"
    writing-mode="vertical-rl"><tspan id="s">A</tspan></text></svg>)");
  SVGElement tspan = document.querySelector("#s").value();
  SVGElement text = document.querySelector("#m").value();
  text.entityHandle().remove<components::DirtyFlagsComponent>();

  tspan.setAttribute("glyph-orientation-vertical", "0");

  const auto* dirtyFlags = text.entityHandle().try_get<components::DirtyFlagsComponent>();
  ASSERT_NE(dirtyFlags, nullptr);
  EXPECT_TRUE(dirtyFlags->test(components::DirtyFlagsComponent::TextGeometry));
}

/// A `<style>` whose element child has text that would be a rule for `#r` if it were read.
constexpr std::string_view kStyleWithElementChild =
    R"(<svg xmlns="http://www.w3.org/2000/svg" width="9" height="9">)"
    R"(<style id="s">rect { fill: red }<title id="skipped">rect { fill: blue }</title></style>)"
    R"(<rect id="r" width="9" height="9"/></svg>)";

/// The CSS text that the stylesheet of `#s` was parsed from.
std::string StylesheetText(SVGDocument& document) {
  const std::optional<SVGElement> style = document.querySelector("#s");
  const auto* stylesheet =
      style ? style->entityHandle().try_get<components::StylesheetComponent>() : nullptr;
  return stylesheet != nullptr ? stylesheet->text.str() : "<no stylesheet>";
}

/// The computed fill of `#r`.
std::optional<PaintServer> FillOfRect(SVGDocument& document) {
  return document.querySelector("#r")->getComputedStyle().fill.get();
}

testing::Matcher<std::optional<PaintServer>> IsFillColor(css::RGBA color) {
  return Optional(Eq(PaintServer(PaintServer::Solid(css::Color(color)))));
}

/// Expect that the document of \p view has the stylesheet and the fill that parsing its source
/// gives.
void ExpectSameStyleAfterReload(source::SourceView& view) {
  SCOPED_TRACE(view.sourceText());
  SVGDocument& document = view.document();
  SVGDocument reloaded = ParseSVG(view.sourceText());
  EXPECT_THAT(StylesheetText(document), Eq(StylesheetText(reloaded)));
  EXPECT_THAT(FillOfRect(document), Eq(FillOfRect(reloaded)));
}

TEST(SVGDocument, StyleTextEditWithInsertedElementChildUpdatesStylesheet) {
  source::SourceView view = OpenView(R"(
    <svg xmlns="http://www.w3.org/2000/svg">
      <style id="s">rect { fill: red; }</style>
      <rect id="r"/>
    </svg>
  )");
  SVGDocument& document = view.document();
  SVGElement style = document.querySelector("#s").value();
  SVGRectElement inserted = SVGRectElement::Create(document);
  inserted.setId("inserted");
  ASSERT_THAT(document.insertElement(style, inserted).applied, testing::IsTrue());

  const source::SourceEditResult result = ReplaceInView(view, "red", "lime");

  EXPECT_THAT(result.accepted, testing::IsTrue());
  EXPECT_THAT(result.diagnostic, Eq(std::nullopt));
  EXPECT_THAT(StylesheetText(document), Eq("rect { fill: lime; }"));
  EXPECT_THAT(FillOfRect(document), IsFillColor(css::RGBA(0, 255, 0, 255)));
  ExpectSameStyleAfterReload(view);
}

TEST(SVGDocument, StyleTextEditWithParsedElementChildUpdatesStylesheet) {
  source::SourceView view = OpenView(kStyleWithElementChild);
  SVGDocument& document = view.document();

  const source::SourceEditResult result = ReplaceInView(view, "red", "lime");

  EXPECT_THAT(result.accepted, testing::IsTrue());
  EXPECT_THAT(result.diagnostic, Eq(std::nullopt));
  EXPECT_THAT(StylesheetText(document), Eq("rect { fill: lime }"));
  EXPECT_THAT(FillOfRect(document), IsFillColor(css::RGBA(0, 255, 0, 255)));
  ExpectSameStyleAfterReload(view);
}

TEST(SVGDocument, ElementTypedBetweenStyleRulesKeepsBothRules) {
  source::SourceView view = OpenView(
      R"(<svg xmlns="http://www.w3.org/2000/svg">)"
      R"(<style id="s">circle { fill: blue }rect { fill: red }</style><rect id="r"/></svg>)");
  SVGDocument& document = view.document();

  const source::SourceEditResult result =
      ReplaceInView(view, "}rect", "}<g>rect { fill: blue }</g>rect");

  EXPECT_THAT(result.accepted, testing::IsTrue());
  EXPECT_THAT(result.diagnostic, Eq(std::nullopt));
  EXPECT_THAT(StylesheetText(document), Eq("circle { fill: blue }rect { fill: red }"));
  EXPECT_THAT(FillOfRect(document), IsFillColor(css::RGBA(255, 0, 0, 255)));
  ExpectSameStyleAfterReload(view);
}

TEST(SVGDocument, TextTypedAfterTheOnlyElementChildOfAStyleIsParsed) {
  source::SourceView view =
      OpenView(R"(<svg xmlns="http://www.w3.org/2000/svg">)"
               R"(<style id="s"><g>rect { fill: blue }</g></style><rect id="r"/></svg>)");
  SVGDocument& document = view.document();
  ASSERT_THAT(FillOfRect(document), IsFillColor(css::RGBA(0, 0, 0, 255)));

  const source::SourceEditResult result = ReplaceInView(view, "</g>", "</g>rect { fill: red }");

  EXPECT_THAT(result.accepted, testing::IsTrue());
  EXPECT_THAT(result.diagnostic, Eq(std::nullopt));
  EXPECT_THAT(StylesheetText(document), Eq("rect { fill: red }"));
  EXPECT_THAT(FillOfRect(document), IsFillColor(css::RGBA(255, 0, 0, 255)));
  ExpectSameStyleAfterReload(view);
}

TEST(SVGDocument, RemovedStyleTextStaysRemovedNextToAnElementChild) {
  source::SourceView view = OpenView(kStyleWithElementChild);
  SVGDocument& document = view.document();
  const auto style = xml::XMLNode::TryCast(document.querySelector("#s")->entityHandle());
  ASSERT_THAT(style->firstChild()->type(), Eq(xml::XMLNode::Type::Data));
  style->firstChild()->remove();
  ASSERT_THAT(StylesheetText(document), Eq(""));

  const source::SourceEditResult result = ReplaceInView(view, "<svg ", "<svg xmlns:x=\"urn:x\" ");

  EXPECT_THAT(result.accepted, testing::IsTrue());
  EXPECT_THAT(result.diagnostic, Eq(std::nullopt));
  EXPECT_THAT(StylesheetText(document), Eq(""));
  EXPECT_THAT(FillOfRect(document), IsFillColor(css::RGBA(0, 0, 0, 255)));
}

TEST(SVGDocument, RemovedStyleTextStaysRemoved) {
  for (const std::string_view rest : {"", "<!--c-->", "<?pi x?>"}) {
    for (const bool addNodes : {false, true}) {
      SCOPED_TRACE(testing::Message() << "'" << rest << "'" << (addNodes ? " and new nodes" : ""));
      source::SourceView view = OpenView(R"(<svg xmlns="http://www.w3.org/2000/svg"><style id="s">)"
                                         "rect { fill: red }" +
                                         std::string(rest) + R"(</style><rect id="r"/></svg>)");
      SVGDocument& document = view.document();
      auto style = xml::XMLNode::TryCast(document.querySelector("#s")->entityHandle());
      ASSERT_THAT(style->firstChild()->type(), Eq(xml::XMLNode::Type::Data));
      style->firstChild()->remove();
      if (addNodes) {
        xml::XMLDocument xmlDocument = document.xmlDocument();
        style->appendChild(xml::XMLNode::CreateCommentNode(xmlDocument, "c"));
        style->appendChild(xml::XMLNode::CreateProcessingInstructionNode(xmlDocument, "pi", "x"));
      }
      ASSERT_THAT(StylesheetText(document), Eq(""));

      const source::SourceEditResult result =
          ReplaceInView(view, "<svg ", "<svg xmlns:x=\"urn:x\" ");

      EXPECT_THAT(result.accepted, testing::IsTrue());
      EXPECT_THAT(result.diagnostic, Eq(std::nullopt));
      EXPECT_THAT(StylesheetText(document), Eq(""));
      EXPECT_THAT(FillOfRect(document), IsFillColor(css::RGBA(0, 0, 0, 255)));
    }
  }
}

TEST(SVGDocument, TextTypedIntoAnEmptiedStyleStaysWhenTheStyleIsReadAgain) {
  source::SourceView view =
      OpenView(R"(<svg xmlns="http://www.w3.org/2000/svg">)"
               R"(<style id="s">rect { fill: red }</style><rect id="r"/></svg>)");
  SVGDocument& document = view.document();
  SVGElement style = document.querySelector("#s").value();
  ASSERT_THAT(style.setTextContent(""), Succeeds());
  const std::size_t offset = view.sourceText().find("</style>");
  ASSERT_THAT(offset, testing::Ne(std::string_view::npos));
  const source::SourceEditResult typed = view.applyEdit(source::SourceEdit{
      .start = offset,
      .end = offset,
      .replacement = "rect { fill: lime }",
      .expectedVersion = view.sourceVersion(),
  });
  ASSERT_THAT(typed.accepted, testing::IsTrue());
  ASSERT_THAT(typed.diagnostic, Eq(std::nullopt));
  const auto expectTypedRule = [&view, &document](std::string_view step) {
    SCOPED_TRACE(step);
    EXPECT_THAT(StylesheetText(document), Eq("rect { fill: lime }"));
    EXPECT_THAT(FillOfRect(document), IsFillColor(css::RGBA(0, 255, 0, 255)));
    ExpectSameStyleAfterReload(view);
  };
  expectTypedRule("typed");

  EXPECT_THAT(ReplaceInView(view, "<svg ", "<svg xmlns:x=\"urn:x\" ").diagnostic, Eq(std::nullopt));
  expectTypedRule("read again");

  ASSERT_THAT(style.appendChild(SVGTitleElement::Create(document)), Succeeds());
  EXPECT_THAT(ReplaceInView(view, "<svg ", "<svg xmlns:y=\"urn:y\" ").diagnostic, Eq(std::nullopt));
  expectTypedRule("read again with an element child");
}

TEST(SVGDocument, AppendingAnElementToAStyleKeepsTheStylesheet) {
  source::SourceView view = OpenView(
      R"(<svg xmlns="http://www.w3.org/2000/svg" width="9" height="9">)"
      R"(<style id="s">rect { fill: red }</style><rect id="r" width="9" height="9"/></svg>)");
  SVGDocument& document = view.document();
  const auto draw = [](SVGDocument& drawn) {
    Renderer renderer;
    renderer.draw(drawn);
    return renderer.takeSnapshot();
  };
  const RendererBitmap before = draw(document);

  SVGTitleElement title = SVGTitleElement::Create(document);
  ASSERT_THAT(title.setTextContent("rect { fill: blue }"), Succeeds());
  ASSERT_THAT(document.querySelector("#s")->appendChild(title), Succeeds());

  EXPECT_THAT(view.sourceText(), testing::HasSubstr("<title>rect { fill: blue }</title></style>"));
  EXPECT_THAT(StylesheetText(document), Eq("rect { fill: red }"));
  ExpectSameStyleAfterReload(view);
  editor::tests::CompareBitmapToBitmap(draw(document), before, "style_child_appended",
                                       editor::tests::PixelmatchIdentityParams());
  SVGDocument reloaded = ParseSVG(view.sourceText());
  editor::tests::CompareBitmapToBitmap(draw(reloaded), before, "style_child_reloaded",
                                       editor::tests::PixelmatchIdentityParams());
}

TEST(SVGDocument, ChangesInsideASkippedStyleChildKeepTheStylesheet) {
  source::SourceView view = OpenView(kStyleWithElementChild);
  SVGDocument& document = view.document();
  SVGElement skipped = document.querySelector("#skipped").value();
  const auto expectUnchanged = [&](std::string_view step) {
    SCOPED_TRACE(step);
    EXPECT_THAT(StylesheetText(document), Eq("rect { fill: red }"));
    EXPECT_THAT(FillOfRect(document), IsFillColor(css::RGBA(255, 0, 0, 255)));
    ExpectSameStyleAfterReload(view);
  };
  expectUnchanged("parsed");

  ASSERT_THAT(ReplaceInView(view, "blue", "lime").accepted, testing::IsTrue());
  expectUnchanged("text edited in the source");

  ASSERT_THAT(skipped.setTextContent("rect { fill: white }"), Succeeds());
  expectUnchanged("text replaced");

  SVGTitleElement title = SVGTitleElement::Create(document);
  ASSERT_THAT(title.setTextContent("rect { fill: blue }"), Succeeds());
  ASSERT_THAT(skipped.appendChild(title), Succeeds());
  expectUnchanged("element added");

  title.remove();
  expectUnchanged("element removed");

  skipped.remove();
  expectUnchanged("skipped child removed");
}

TEST(SVGDocument, AttributePayloadCountsQualifiedNameBytesAtBoundary) {
  parser::SVGParser::Options options;
  options.maximumParsedPayloadSize = 4224;
  const auto makeSource = [](std::size_t nameBytes) {
    return std::string(R"(<svg xmlns="http://www.w3.org/2000/svg"><rect )") +
           std::string(nameBytes, 'a') + R"(=""/></svg>)";
  };

  SVGDocument accepted = ParseSVG(makeSource(31), options);
  const auto* acceptedBudget =
      accepted.registry().ctx().find<components::ParsedPayloadResourceBudget>();
  ASSERT_NE(acceptedBudget, nullptr);
  EXPECT_FALSE(acceptedBudget->securityStats().rejected);
  EXPECT_EQ(acceptedBudget->securityStats().attributeBytes, options.maximumParsedPayloadSize);

  SVGDocument rejected = ParseSVG(makeSource(32), options);
  const auto* rejectedBudget =
      rejected.registry().ctx().find<components::ParsedPayloadResourceBudget>();
  ASSERT_NE(rejectedBudget, nullptr);
  EXPECT_TRUE(rejectedBudget->securityStats().rejected);
  EXPECT_EQ(rejectedBudget->securityStats().attributeBytes, 2112u);
}

/// A way to put a new element into `#to`, which has the child `#old`.
struct BudgetInsertionCase {
  std::string_view name;
  Expected<void, DomError> (*insert)(SVGDocument& document, SVGElement to, const SVGElement& added);
};

void PrintTo(const BudgetInsertionCase& value, std::ostream* os) {
  *os << value.name;
}

/// The budget counts the attributes of an element from its first insertion until it is destroyed.
/// The second parameter tells whether there is a source view.
class AttributeBudgetTest : public testing::TestWithParam<std::tuple<BudgetInsertionCase, bool>> {
protected:
  /// Bytes for `x="1"`: 64 for each byte of the name and the value, and 128 for the attribute.
  static constexpr std::size_t kAttributeBytes = 256;

  void SetUp() override {
    if (std::get<1>(GetParam())) {
      auto attached = source::SourceView::Attach(document_);
      ASSERT_TRUE(attached.has_value()) << attached.error().message;
      view_.emplace(std::move(*attached));
    }
  }

  std::size_t attributeBytes() {
    return document_.registry()
        .ctx()
        .get<components::ParsedPayloadResourceBudget>()
        .securityStats()
        .attributeBytes;
  }

  /// A `<g>` with a `<rect>`, which have an attribute each.
  SVGElement newGroup() {
    SVGGElement group = SVGGElement::Create(document_);
    SVGRectElement rect = SVGRectElement::Create(document_);
    EXPECT_THAT(group.setAttribute("x", "1"), Succeeds());
    EXPECT_THAT(rect.setAttribute("x", "1"), Succeeds());
    EXPECT_THAT(group.appendChild(rect), Succeeds());
    return group;
  }

  Expected<void, DomError> insert(const SVGElement& element) {
    return std::get<0>(GetParam())
        .insert(document_, document_.querySelector("#to").value(), element);
  }

  SVGDocument document_ =
      ParseSVG(R"(<svg xmlns="http://www.w3.org/2000/svg"><g id="to"><path/></g></svg>)");
  std::optional<source::SourceView> view_;
};

TEST_P(AttributeBudgetTest, CountsAnElementFromItsInsertionToItsDestruction) {
  const std::size_t before = attributeBytes();
  std::optional<SVGElement> group = newGroup();
  EXPECT_THAT(attributeBytes(), Eq(before));

  EXPECT_THAT(insert(*group), Succeeds());
  EXPECT_THAT(attributeBytes(), Eq(before + 2 * kAttributeBytes));

  EXPECT_THAT(document_.svgElement().appendChild(*group), Succeeds());
  EXPECT_THAT(attributeBytes(), Eq(before + 2 * kAttributeBytes));

  group->remove();
  EXPECT_THAT(attributeBytes(), Eq(before + 2 * kAttributeBytes));

  EXPECT_THAT(document_.svgElement().appendChild(*group), Succeeds());
  EXPECT_THAT(attributeBytes(), Eq(before + 2 * kAttributeBytes));

  group->remove();
  group.reset();
  EXPECT_THAT(attributeBytes(), Eq(before));
}

TEST_P(AttributeBudgetTest, CountsTheStyleOfAnElementAfterItsInsertion) {
  const std::size_t before = attributeBytes();
  SVGElement group = newGroup();
  group.updateStyle("fill:red");
  EXPECT_THAT(attributeBytes(), Eq(before));

  EXPECT_THAT(insert(group), Succeeds());
  const std::size_t inserted = attributeBytes();
  EXPECT_THAT(inserted, testing::Gt(before + 2 * kAttributeBytes));

  group.remove();
  group.updateStyle("fill:blue");
  EXPECT_THAT(attributeBytes(), testing::Gt(inserted));
}

INSTANTIATE_TEST_SUITE_P(
    SVGDocument, AttributeBudgetTest,
    testing::Combine(
        testing::Values(
            BudgetInsertionCase{"AppendChild",
                                [](SVGDocument&, SVGElement to, const SVGElement& added) {
                                  return to.appendChild(added);
                                }},
            BudgetInsertionCase{"InsertBefore",
                                [](SVGDocument&, SVGElement to, const SVGElement& added) {
                                  return to.insertBefore(added, to.firstChild());
                                }},
            BudgetInsertionCase{"ReplaceChild",
                                [](SVGDocument&, SVGElement to, const SVGElement& added) {
                                  return to.replaceChild(added, to.firstChild().value());
                                }},
            BudgetInsertionCase{"InsertElement",
                                [](SVGDocument& document, SVGElement to,
                                   const SVGElement& added) -> Expected<void, DomError> {
                                  if (!document.insertElement(to, added).applied) {
                                    return Unexpected(
                                        DomError{DomErrorType::OperationError, "Not inserted"});
                                  }
                                  return {};
                                }}),
        testing::Bool()),
    [](const auto& info) {
      return std::string(std::get<0>(info.param).name) +
             (std::get<1>(info.param) ? "_Source" : "_NoSource");
    });

/// A way to give back the bytes of the long value of `<rect>`.
struct BudgetReleaseCase {
  std::string_view name;
  void (*release)(SVGDocument& document, SVGElement rect);
};

void PrintTo(const BudgetReleaseCase& value, std::ostream* os) {
  *os << value.name;
}

xml::XMLNode XmlNodeOf(const SVGElement& element) {
  return xml::XMLNode::TryCast(element.entityHandle()).value();
}

/// A document with two long values and with room for one of them. The value of the first element is
/// in use.
class SharedAttributeBudgetTest {
protected:
  explicit SharedAttributeBudgetTest(bool hasView) {
    if (hasView) {
      auto attached = source::SourceView::Attach(document_);
      EXPECT_TRUE(attached.has_value()) << attached.error().message;
      view_.emplace(std::move(*attached));
    }
    EXPECT_THAT(rect_->x(), Eq(Lengthd(5)));
    EXPECT_THAT(circle_.r(), Eq(Lengthd(0)));
  }

  static parser::SVGParser::Options options() {
    parser::SVGParser::Options result;
    // INVARIANT: A long value costs 64 bytes for each byte.
    result.maximumParsedPayloadSize = kLong.size() * 64 * 3 / 2;
    return result;
  }

  static inline const std::string kLong = std::string(2000, '0') + "5";

  SVGDocument document_ = ParseSVG(R"(<svg xmlns="http://www.w3.org/2000/svg"><rect x=")" + kLong +
                                       R"("/><circle r=")" + kLong + R"("/></svg>)",
                                   options());
  std::optional<SVGRectElement> rect_ = document_.querySelector("rect")->cast<SVGRectElement>();
  SVGCircleElement circle_ = document_.querySelector("circle")->cast<SVGCircleElement>();
  std::optional<source::SourceView> view_;
};

class AttributeBudgetReleaseTest
    : public SharedAttributeBudgetTest,
      public testing::TestWithParam<std::tuple<BudgetReleaseCase, bool>> {
protected:
  AttributeBudgetReleaseTest() : SharedAttributeBudgetTest(std::get<1>(GetParam())) {}
};

TEST_P(AttributeBudgetReleaseTest, GivesTheRoomToAnotherElement) {
  std::get<0>(GetParam()).release(document_, *rect_);
  EXPECT_THAT(circle_.r(), Eq(Lengthd(5)));
}

/// The parameter has a way to remove `<rect>`.
class AttributeBudgetRemovalTest : public AttributeBudgetReleaseTest {};

/// The room of a removed element is free for the first change after its last handle.
TEST_P(AttributeBudgetRemovalTest, GivesTheRoomToAnotherElementAfterTheLastHandle) {
  std::get<0>(GetParam()).release(document_, *rect_);
  EXPECT_THAT(circle_.r(), Eq(Lengthd(0)));

  rect_.reset();
  document_.setTime(1);
  EXPECT_THAT(circle_.r(), Eq(Lengthd(5)));
}

/// So a removed element can always get back the values that it had.
TEST_P(AttributeBudgetRemovalTest, KeepsTheRoomForAnInsertion) {
  std::get<0>(GetParam()).release(document_, *rect_);
  EXPECT_THAT(document_.svgElement().insertBefore(*rect_, circle_), Succeeds());
  EXPECT_THAT(rect_->x(), Eq(Lengthd(5)));
  EXPECT_THAT(circle_.r(), Eq(Lengthd(0)));
}

std::string BudgetReleaseCaseName(
    const testing::TestParamInfo<std::tuple<BudgetReleaseCase, bool>>& info) {
  return std::string(std::get<0>(info.param).name) +
         (std::get<1>(info.param) ? "_Source" : "_NoSource");
}

INSTANTIATE_TEST_SUITE_P(
    SVGDocument, AttributeBudgetReleaseTest,
    testing::Combine(testing::Values(BudgetReleaseCase{"ShorterValue",
                                                       [](SVGDocument&, SVGElement rect) {
                                                         EXPECT_THAT(rect.setAttribute("x", "0"),
                                                                     Succeeds());
                                                       }},
                                     BudgetReleaseCase{"RemovedAttribute",
                                                       [](SVGDocument&, SVGElement rect) {
                                                         rect.removeAttribute("x");
                                                       }}),
                     testing::Bool()),
    BudgetReleaseCaseName);

INSTANTIATE_TEST_SUITE_P(
    SVGDocument, AttributeBudgetRemovalTest,
    testing::Combine(
        testing::Values(
            BudgetReleaseCase{"Remove", [](SVGDocument&, SVGElement rect) { rect.remove(); }},
            BudgetReleaseCase{"RemoveChild",
                              [](SVGDocument& document, SVGElement rect) {
                                EXPECT_THAT(document.svgElement().removeChild(rect), Succeeds());
                              }},
            BudgetReleaseCase{"RemoveElement",
                              [](SVGDocument& document, SVGElement rect) {
                                EXPECT_TRUE(document.removeElement(rect).applied);
                              }},
            BudgetReleaseCase{"RemoveElements",
                              [](SVGDocument& document, SVGElement rect) {
                                EXPECT_TRUE(document.removeElements(std::span(&rect, 1)).applied);
                              }},
            BudgetReleaseCase{"RemoveXmlNode",
                              [](SVGDocument&, SVGElement rect) { XmlNodeOf(rect).remove(); }}),
        testing::Bool()),
    BudgetReleaseCaseName);

/// The parameter tells whether there is a source view.
class AttributeBudgetInsertionTest : public SharedAttributeBudgetTest,
                                     public testing::TestWithParam<bool> {
protected:
  AttributeBudgetInsertionTest() : SharedAttributeBudgetTest(GetParam()) {}
};

/// A copy of an element without room gets the values as soon as there is room for them.
TEST_P(AttributeBudgetInsertionTest, SetsTheValuesOfACopy) {
  const SVGElement copy = circle_.cloneNode(true);
  circle_.remove();
  EXPECT_THAT(document_.svgElement().appendChild(copy), Succeeds());
  EXPECT_THAT(copy.cast<SVGCircleElement>().r(), Eq(Lengthd(0)));

  rect_->remove();
  rect_.reset();
  document_.setTime(1);
  EXPECT_THAT(copy.cast<SVGCircleElement>().r(), Eq(Lengthd(5)));
}

/// The same for a copy that is inserted when there already is room.
TEST_P(AttributeBudgetInsertionTest, SetsTheValuesOfACopyThatHasRoom) {
  const SVGElement copy = circle_.cloneNode(true);
  circle_.remove();
  rect_->remove();
  rect_.reset();
  EXPECT_THAT(document_.svgElement().appendChild(copy), Succeeds());
  EXPECT_THAT(copy.cast<SVGCircleElement>().r(), Eq(Lengthd(5)));
}

/// A value that is set on an element without room for the others is not used either.
TEST_P(AttributeBudgetInsertionTest, UsesNoValueOfAnElementWithoutRoom) {
  (void)circle_.trySetPresentationAttribute("cx", "3");
  EXPECT_THAT(circle_.cx(), Eq(Lengthd(0)));

  EXPECT_THAT(rect_->setAttribute("y", "1"), Succeeds());
  (void)circle_.trySetPresentationAttribute("cx", "4");
  EXPECT_THAT(circle_.cx(), Eq(Lengthd(0)));
}

/// A change that gives no room to an element without room needs no new styles for the document.
TEST_P(AttributeBudgetInsertionTest, KeepsTheStylesIfAnElementStaysWithoutRoom) {
  document_.setTime(1);
  auto& renderState = EnsureRenderTreeState(document_.registry());
  renderState.hasBeenBuilt = true;

  renderState.needsFullStyleRecompute = false;
  document_.setTime(2);
  EXPECT_FALSE(renderState.needsFullStyleRecompute) << "after a change of the time";

  EXPECT_THAT(rect_->setAttribute("transform", "translate(1)"), Succeeds());
  EXPECT_FALSE(renderState.needsFullStyleRecompute) << "after a move of another element";
  EXPECT_THAT(circle_.r(), Eq(Lengthd(0)));
}

/// An element that nothing refers to is destroyed in the edit that removes it.
TEST_P(AttributeBudgetInsertionTest, SetsTheValuesInTheEditThatDestroysAnElement) {
  SVGElement group = SVGElement::CreateElement(document_, "g").value();
  EXPECT_THAT(document_.svgElement().insertBefore(group, circle_), Succeeds());
  EXPECT_THAT(group.appendChild(*rect_), Succeeds());
  rect_.reset();
  EXPECT_THAT(circle_.r(), Eq(Lengthd(0)));

  EXPECT_THAT(group.setTextContent(""), Succeeds());
  EXPECT_THAT(circle_.r(), Eq(Lengthd(5)));
}

/// The first elements get the budget, also if they are XML nodes when they are inserted.
TEST_P(AttributeBudgetInsertionTest, SetsTheValuesOfAnXmlNodeInFrontOfTheOthers) {
  xml::XMLDocument xmlDocument = document_.xmlDocument();
  xml::XMLNode added = xml::XMLNode::CreateElementNode(xmlDocument, "ellipse");
  added.setAttribute("rx", kLong);
  EXPECT_THAT(XmlNodeOf(document_.svgElement()).insertBefore(added, XmlNodeOf(*rect_)), Succeeds());

  EXPECT_THAT(document_.querySelector("ellipse")->cast<SVGEllipseElement>().rx(),
              Optional(Eq(Lengthd(5))));
  EXPECT_THAT(rect_->x(), Eq(Lengthd(0)));
}

/// The same for an XML node in an element that is inserted.
TEST_P(AttributeBudgetInsertionTest, SetsTheValuesOfAnXmlNodeInAnElement) {
  xml::XMLDocument xmlDocument = document_.xmlDocument();
  xml::XMLNode added = xml::XMLNode::CreateElementNode(xmlDocument, "ellipse");
  added.setAttribute("rx", kLong);
  const SVGElement group = SVGElement::CreateElement(document_, "g").value();
  xml::XMLNode groupNode =
      xml::XMLNode::CreateElementNodeOn(xmlDocument, group.entityHandle(), group.tagName());
  EXPECT_THAT(groupNode.appendChild(added), Succeeds());
  EXPECT_THAT(document_.svgElement().insertBefore(group, *rect_), Succeeds());

  EXPECT_THAT(document_.querySelector("ellipse")->cast<SVGEllipseElement>().rx(),
              Optional(Eq(Lengthd(5))));
  EXPECT_THAT(rect_->x(), Eq(Lengthd(0)));
}

INSTANTIATE_TEST_SUITE_P(SVGDocument, AttributeBudgetInsertionTest, testing::Bool(),
                         [](const auto& info) { return info.param ? "Source" : "NoSource"; });

/// An element that a declaration makes an SVG element is only in the document if its parent is.
TEST(SVGDocument, DeclarationOnACopyCountsNoAttributes) {
  SVGDocument document = ParseSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><g xmlns:x="urn:other"><x:rect x="5"/></g></svg>)");
  const auto& budget = document.registry().ctx().get<components::ParsedPayloadResourceBudget>();
  SVGElement copy = document.querySelector("g")->cloneNode(true);
  const SVGElement child = copy.firstChild().value();
  const std::size_t before = budget.securityStats().attributeBytes;

  EXPECT_THAT(copy.setAttribute("xmlns:x", "http://www.w3.org/2000/svg"), Succeeds());
  EXPECT_THAT(child.type(), Eq(ElementType::Rect));
  EXPECT_THAT(budget.securityStats().attributeBytes, Eq(before));
}

/// A child element that gets room does not give its text to a `<desc>` that has none.
TEST(SVGDocument, DescriptionWithoutAttributeRoomStaysEmpty) {
  const std::string longValue(2000, 'a');
  parser::SVGParser::Options options;
  options.maximumParsedPayloadSize = longValue.size() * 64 * 3 / 2;
  SVGDocument document = ParseSVG(R"(<svg xmlns="http://www.w3.org/2000/svg"><rect class=")" +
                                      longValue + R"("/><desc class=")" + longValue + longValue +
                                      R"(">Text<g class=")" + longValue + R"("/></desc></svg>)",
                                  options);
  const SVGElement group = document.querySelector("g").value();
  EXPECT_THAT(group.className(), Eq(""));

  document.querySelector("rect")->remove();
  document.setTime(1);
  EXPECT_THAT(group.className(), Eq(std::string_view(longValue)));

  const auto* description = document.querySelector("desc")
                                ->entityHandle()
                                .try_get<components::DescriptiveTextComponent>();
  EXPECT_THAT(description != nullptr ? description->text : RcString(), Eq(""));
}

/// An element whose text shares the budget for parsed values with the attributes of others.
struct BudgetContentsCase {
  std::string_view tag;
  std::string_view text;
};

void PrintTo(const BudgetContentsCase& value, std::ostream* os) {
  *os << value.tag;
}

constexpr std::array<BudgetContentsCase, 3> kBudgetContentsCases = {
    BudgetContentsCase{"text", "hello"}, BudgetContentsCase{"title", "hello"},
    BudgetContentsCase{"style", "a{x:1}"}};

/// Enough bytes to read any of \ref kBudgetContentsCases.
constexpr std::size_t kBytesToShare = 4096;

/// An attribute with one letter and this value needs all of \ref kBytesToShare: 128 bytes, and 64
/// for each byte of the name and the value.
const std::string kValueWithAllBytes = std::string((kBytesToShare - 128) / 64 - 2, '0') + "5";

/// The text or the style sheet that \p element uses, which can be empty although it has text nodes.
RcString ContentsInUse(const SVGElement& element) {
  const EntityHandle handle = element.entityHandle();
  if (const auto* text = handle.try_get<components::TextComponent>()) {
    return text->text;
  }
  if (const auto* stylesheet = handle.try_get<components::StylesheetComponent>()) {
    return stylesheet->text;
  }
  const auto* descriptive = handle.try_get<components::DescriptiveTextComponent>();
  return descriptive != nullptr ? descriptive->text : RcString();
}

TEST(SVGDocument, MaximumTreeDepthIsThatOfTheParser) {
  parser::SVGParser::Options options;
  options.maximumTreeDepth = 7;
  EXPECT_EQ(ParseSVG(R"(<svg xmlns="http://www.w3.org/2000/svg"/>)", options).maximumTreeDepth(),
            7u);
  EXPECT_GT(SVGDocument().maximumTreeDepth(), 7u);
}

/// Give \p document a budget of \p bytes for parsed values.
const components::ParsedPayloadResourceBudget& SetBudget(SVGDocument& document, std::size_t bytes) {
  auto& context = document.registry().ctx();
  context.erase<components::ParsedPayloadResourceBudget>();
  return context.emplace<components::ParsedPayloadResourceBudget>(
      components::ParsedPayloadResourceBudget::Limits{.maximumRetainedBytes = bytes});
}

class CreatedContentsBudgetTest : public testing::TestWithParam<BudgetContentsCase> {};

/// Elements that code creates have no XML node, and lose and get their contents like others.
TEST_P(CreatedContentsBudgetTest, UsesTheContentsAgainOnceThereIsRoom) {
  SVGDocument document;
  (void)SetBudget(document, kBytesToShare);
  SVGElement element = SVGElement::CreateElement(document, GetParam().tag).value();
  EXPECT_THAT(element.setTextContent(GetParam().text), Succeeds());
  EXPECT_THAT(document.svgElement().appendChild(element), Succeeds());
  EXPECT_THAT(ContentsInUse(element), Eq(GetParam().text));
  {
    SVGRectElement rect = SVGRectElement::Create(document);
    EXPECT_THAT(rect.setAttribute("x", kValueWithAllBytes), Succeeds());
    EXPECT_THAT(document.svgElement().insertBefore(rect, element), Succeeds());
    EXPECT_THAT(rect.x(), Eq(Lengthd(5)));
    EXPECT_THAT(ContentsInUse(element), Eq(""));
    rect.remove();
  }
  document.setTime(1);
  EXPECT_THAT(ContentsInUse(element), Eq(GetParam().text));
  document.setTime(2);
  EXPECT_THAT(ContentsInUse(element), Eq(GetParam().text));
}

INSTANTIATE_TEST_SUITE_P(SVGDocument, CreatedContentsBudgetTest,
                         testing::ValuesIn(kBudgetContentsCases),
                         [](const auto& info) { return std::string(info.param.tag); });

/// The parameter tells whether the `<text>` is in the document.
class AppendedTextBudgetTest : public testing::TestWithParam<bool> {};

/// As in an element of a parsed document, text that does not fit is not in use and does not count.
TEST_P(AppendedTextBudgetTest, UsesNoTextWithoutRoom) {
  SVGDocument document;
  const auto& budget = SetBudget(document, kBytesToShare);
  SVGTextElement text = SVGTextElement::Create(document);
  if (GetParam()) {
    EXPECT_THAT(document.svgElement().appendChild(text), Succeeds());
  }
  text.appendText("hello");
  EXPECT_THAT(ContentsInUse(text), Eq("hello"));
  const std::size_t bytes = budget.securityStats().projectedTextBytes;
  EXPECT_THAT(bytes, testing::Gt(0u));

  for (const std::string& added : {std::string(kBytesToShare, 'a'), std::string("b")}) {
    text.appendText(added);
    EXPECT_THAT(ContentsInUse(text), Eq(""));
    EXPECT_THAT(budget.securityStats().projectedTextBytes, Eq(0u));
  }

  EXPECT_THAT(text.setTextContent("hello"), Succeeds());
  EXPECT_THAT(ContentsInUse(text), Eq("hello"));
  EXPECT_THAT(budget.securityStats().projectedTextBytes, Eq(bytes));
}

INSTANTIATE_TEST_SUITE_P(SVGDocument, AppendedTextBudgetTest, testing::Bool(),
                         [](const auto& info) { return info.param ? "Attached" : "Detached"; });

/// The same for a copy, which gets its text once there is room.
TEST(SVGDocument, CopiedTextIsNotInUseWithoutRoom) {
  SVGDocument document;
  const auto& budget = SetBudget(document, kBytesToShare);
  const std::string moreThanHalf(kBytesToShare / 2 + 1, 'a');
  SVGTextElement text = SVGTextElement::Create(document);
  EXPECT_THAT(text.setTextContent(moreThanHalf), Succeeds());
  const std::size_t bytes = budget.securityStats().projectedTextBytes;

  const SVGElement copy = text.cloneNode(true);
  EXPECT_THAT(ContentsInUse(copy), Eq(""));
  EXPECT_THAT(budget.securityStats().projectedTextBytes, Eq(bytes));

  EXPECT_THAT(document.svgElement().appendChild(copy), Succeeds());
  EXPECT_THAT(ContentsInUse(copy), Eq(""));
  EXPECT_THAT(text.setTextContent(""), Succeeds());
  EXPECT_THAT(ContentsInUse(copy), Eq(moreThanHalf));
  EXPECT_THAT(budget.securityStats().projectedTextBytes, Eq(bytes));
}

/// The text of a style with another type than CSS leaves its room to other elements. A copy still
/// has the text.
TEST(SVGDocument, CopiesAStyleOfAnotherTypeThatGaveUpItsRoom) {
  SVGDocument document;
  const auto& budget = SetBudget(document, kBytesToShare);
  SVGStyleElement style = SVGStyleElement::Create(document);
  style.setType("text/plain");
  style.setContents("hello");
  EXPECT_THAT(document.svgElement().appendChild(style), Succeeds());
  EXPECT_THAT(budget.securityStats().stylesheetBytes, testing::Gt(0u));

  SVGRectElement rect = SVGRectElement::Create(document);
  EXPECT_THAT(rect.setAttribute("x", kValueWithAllBytes), Succeeds());
  EXPECT_THAT(document.svgElement().appendChild(rect), Succeeds());
  EXPECT_THAT(budget.securityStats().stylesheetBytes, Eq(0u));
  EXPECT_THAT(style.textContent(), Eq("hello"));
  EXPECT_THAT(style.cloneNode(true).textContent(), Eq("hello"));
}

/// An element whose contents have no room, because of an attribute in front of it. The second
/// parameter tells whether there is a source view.
class ContentsBudgetInsertionTest
    : public testing::TestWithParam<std::tuple<BudgetContentsCase, bool>> {
protected:
  ContentsBudgetInsertionTest() {
    if (std::get<1>(GetParam())) {
      auto attached = source::SourceView::Attach(document_);
      EXPECT_TRUE(attached.has_value()) << attached.error().message;
      view_.emplace(std::move(*attached));
    }
    EXPECT_THAT(ContentsInUse(element_), Eq(""));
  }

  static SVGDocument parse() {
    // INVARIANT: The declaration in `<svg>` needs 128 bytes, and 64 for each of its 31 bytes.
    parser::SVGParser::Options options;
    options.maximumParsedPayloadSize = 128 + 64 * 31 + kBytesToShare;
    const BudgetContentsCase& param = std::get<0>(GetParam());
    const std::string tag(param.tag);
    return ParseSVG(R"(<svg xmlns="http://www.w3.org/2000/svg"><rect x=")" + kValueWithAllBytes +
                        R"("/><g><)" + tag + ">" + std::string(param.text) + "</" + tag +
                        "></g></svg>",
                    options);
  }

  /// Remove \p removed, make room for the contents, and insert it again.
  void insertAgainWithRoom(SVGElement removed) {
    SVGElement parent = removed.parentElement().value();
    removed.remove();
    EXPECT_THAT(document_.querySelector("rect")->setAttribute("x", "5"), Succeeds());
    EXPECT_THAT(parent.appendChild(removed), Succeeds());
  }

  SVGDocument document_ = parse();
  SVGElement element_ = document_.querySelector(std::get<0>(GetParam()).tag).value();
  std::optional<source::SourceView> view_;
};

TEST_P(ContentsBudgetInsertionTest, UsesTheContentsOfAnElementThatIsInsertedAgain) {
  insertAgainWithRoom(element_);
  EXPECT_THAT(ContentsInUse(element_), Eq(std::get<0>(GetParam()).text));
}

TEST_P(ContentsBudgetInsertionTest, UsesTheContentsInASubtreeThatIsInsertedAgain) {
  insertAgainWithRoom(document_.querySelector("g").value());
  EXPECT_THAT(ContentsInUse(element_), Eq(std::get<0>(GetParam()).text));
}

/// The first elements get the budget, also if they are copies of an element without room.
TEST_P(ContentsBudgetInsertionTest, UsesTheContentsOfACopyInFrontOfTheAttribute) {
  const SVGRectElement rect = document_.querySelector("rect")->cast<SVGRectElement>();
  const SVGElement copy = element_.cloneNode(true);
  EXPECT_THAT(document_.svgElement().insertBefore(copy, rect), Succeeds());
  EXPECT_THAT(ContentsInUse(copy), Eq(std::get<0>(GetParam()).text));
  EXPECT_THAT(rect.x(), Eq(Lengthd(0)));
}

TEST_P(ContentsBudgetInsertionTest, UsesTheContentsOfACopyThatHasRoom) {
  element_.remove();
  EXPECT_THAT(document_.querySelector("rect")->setAttribute("x", "5"), Succeeds());
  const SVGElement copy = element_.cloneNode(true);
  EXPECT_THAT(document_.svgElement().appendChild(copy), Succeeds());
  EXPECT_THAT(ContentsInUse(copy), Eq(std::get<0>(GetParam()).text));
}

INSTANTIATE_TEST_SUITE_P(SVGDocument, ContentsBudgetInsertionTest,
                         testing::Combine(testing::ValuesIn(kBudgetContentsCases), testing::Bool()),
                         [](const auto& info) {
                           return std::string(std::get<0>(info.param).tag) +
                                  (std::get<1>(info.param) ? "_Source" : "_NoSource");
                         });

/// The parameter tells whether there is a source view.
class NewCssTypeTest : public testing::TestWithParam<bool> {
protected:
  NewCssTypeTest() {
    if (GetParam()) {
      auto attached = source::SourceView::Attach(document_);
      EXPECT_TRUE(attached.has_value()) << attached.error().message;
      view_.emplace(std::move(*attached));
    }
    EXPECT_THAT(opacity(), Optional(1.0));
  }

  std::optional<double> opacity() {
    return document_.querySelector("rect")->getComputedStyle().opacity.get();
  }

  SVGDocument document_ = ParseSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><style type="text/plain">rect{opacity:.2}</style>)"
      R"(<rect/></svg>)");
  SVGElement style_ = document_.querySelector("style").value();
  std::optional<source::SourceView> view_;
};

TEST_P(NewCssTypeTest, UsesTheParsedTextAfterASetType) {
  EXPECT_THAT(style_.setAttribute("type", "text/css"), Succeeds());
  EXPECT_THAT(opacity(), Optional(.2));
}

TEST_P(NewCssTypeTest, UsesTheParsedTextAfterARemovedType) {
  style_.removeAttribute("type");
  EXPECT_THAT(opacity(), Optional(.2));
}

INSTANTIATE_TEST_SUITE_P(SVGDocument, NewCssTypeTest, testing::Bool(),
                         [](const auto& info) { return info.param ? "Source" : "NoSource"; });

/// The parameter tells whether there is a source view.
class PrefixInLocalNameTest : public testing::TestWithParam<bool> {};

/// `setAttribute("xmlns:x", ...)` declares the prefix, although the name is not split.
TEST_P(PrefixInLocalNameTest, IsADeclaration) {
  SVGDocument document =
      ParseSVG(R"(<svg xmlns="http://www.w3.org/2000/svg" xmlns:x="http://example.test/other">)"
               R"(<g id="host"><x:rect id="e"/><g xmlns:x="urn:inner"><x:rect id="inner"/></g></g>)"
               R"(</svg>)");
  std::optional<source::SourceView> view;
  if (GetParam()) {
    auto attached = source::SourceView::Attach(document);
    ASSERT_TRUE(attached.has_value()) << attached.error().message;
    view.emplace(std::move(*attached));
  }
  SVGElement host = document.querySelector("#host").value();
  const SVGElement element = document.querySelector("#e").value();
  const SVGElement inner = document.querySelector("#inner").value();
  EXPECT_THAT(element.type(), Eq(ElementType::Unknown));

  EXPECT_THAT(host.setAttribute("xmlns:x", "http://www.w3.org/2000/svg"), Succeeds());
  EXPECT_THAT(element.type(), Eq(ElementType::Rect));
  EXPECT_THAT(inner.type(), Eq(ElementType::Unknown));

  host.removeAttribute("xmlns:x");
  EXPECT_THAT(element.type(), Eq(ElementType::Unknown));
}

INSTANTIATE_TEST_SUITE_P(SVGDocument, PrefixInLocalNameTest, testing::Bool(),
                         [](const auto& info) { return info.param ? "Source" : "NoSource"; });

/// An element move whose moved children have no public handle.
struct MoveWithoutHandlesCase {
  std::string_view name;
  std::string_view moved;  //!< Source of the moved element, whose id is "moved".
};

void PrintTo(const MoveWithoutHandlesCase& value, std::ostream* os) {
  *os << value.name;
}

class SVGDocumentMoveWithoutHandlesTest : public testing::TestWithParam<MoveWithoutHandlesCase> {
protected:
  void SetUp() override { ASSERT_THAT(typeBefore_, Optional(testing::_)); }

  /// Type of the moved element's first child element.
  std::optional<ElementType> childType() {
    const std::optional<SVGElement> child = document_.querySelector("#moved > *");
    return child ? std::optional<ElementType>(child->type()) : std::nullopt;
  }

  /// Entity number of the element with the id "child", without a handle that would keep it alive.
  std::optional<std::uint32_t> entityWithId() {
    const std::optional<SVGElement> child = document_.querySelector("#child");
    return child ? std::optional<std::uint32_t>(entt::to_integral(child->entityHandle().entity()))
                 : std::nullopt;
  }

  /// Expect the moved element at \p selector with the content it had before the move.
  void expectMovedTo(std::string_view selector) {
    EXPECT_THAT(QueriedId(document_.querySelector(selector)), Optional(Eq("moved")));
    EXPECT_THAT(view_.sourceText(), testing::HasSubstr(GetParam().moved));
    EXPECT_THAT(childType(), Eq(typeBefore_));
    EXPECT_THAT(entityWithId(), Eq(entityBefore_)) << "a child with an id must stay the same node";
    EXPECT_THAT(document_.handle()->detachedNodeState().detachedRoots.entities(),
                testing::IsEmpty())
        << "replaced nodes must be collected once the insertion ends";
  }

  source::SourceView view_ =
      OpenView(R"(<svg xmlns="http://www.w3.org/2000/svg"><g id="target"/>)" +
               std::string(GetParam().moved) + "</svg>");
  SVGDocument& document_ = view_.document();
  std::optional<ElementType> typeBefore_ = childType();
  std::optional<std::uint32_t> entityBefore_ = entityWithId();
};

TEST_P(SVGDocumentMoveWithoutHandlesTest, InsertElement) {
  const xml::ApplySourceEditResult result = document_.insertElement(
      *document_.querySelector("#target"), *document_.querySelector("#moved"));

  EXPECT_TRUE(result.applied);
  expectMovedTo("#target > #moved");
}

TEST_P(SVGDocumentMoveWithoutHandlesTest, AppendChild) {
  document_.querySelector("#target")->appendChild(*document_.querySelector("#moved"));

  expectMovedTo("#target > #moved");
}

TEST_P(SVGDocumentMoveWithoutHandlesTest, InsertBefore) {
  document_.svgElement().insertBefore(*document_.querySelector("#moved"),
                                      document_.querySelector("#target"));

  expectMovedTo("svg > #moved:first-child");
}

TEST_P(SVGDocumentMoveWithoutHandlesTest, ReplaceChild) {
  document_.svgElement().replaceChild(*document_.querySelector("#moved"),
                                      *document_.querySelector("#target"));

  EXPECT_THAT(QueriedId(document_.querySelector("#target")), Eq(std::nullopt));
  expectMovedTo("svg > #moved");
}

INSTANTIATE_TEST_SUITE_P(
    SVGDocument, SVGDocumentMoveWithoutHandlesTest,
    testing::Values(MoveWithoutHandlesCase{"NoText", R"(<g id="moved"><rect/></g>)"},
                    MoveWithoutHandlesCase{"Indented", "<g id=\"moved\">\n    <rect/>\n  </g>"},
                    MoveWithoutHandlesCase{"IndentedWithId",
                                           "<g id=\"moved\">\n    <rect id=\"child\"/>\n  </g>"},
                    MoveWithoutHandlesCase{
                        "IndentedNested",
                        "<g id=\"moved\">\n    <g id=\"child\">\n      <rect/>\n    </g>\n  </g>"},
                    MoveWithoutHandlesCase{"TextBeforeElement", R"(<g id="moved">c<rect/></g>)"},
                    MoveWithoutHandlesCase{"TextInsideChildWithId",
                                           R"(<svg id="moved"><text id="child">ab</text></svg>)"},
                    MoveWithoutHandlesCase{"TextWithSpan",
                                           R"(<text id="moved">c<tspan>d</tspan></text>)"}),
    [](const auto& info) { return std::string(info.param.name); });

TEST(SVGDocument, SourceBackedRemoveRootElementIsRefused) {
  auto view = OpenView(
      R"(<svg xmlns="http://www.w3.org/2000/svg" width="10" height="20"><rect id="child"/></svg>)");
  SVGDocument& document = view.document();
  const std::string sourceBefore(view.sourceText());

  xml::ApplySourceEditResult result = document.removeElement(document.svgElement());

  EXPECT_FALSE(result.applied);
  ASSERT_TRUE(result.diagnostic.has_value());
  EXPECT_THAT(result.diagnostic->reason, testing::HasSubstr("document root element"));
  EXPECT_EQ(view.sourceText(), sourceBefore);
  EXPECT_THAT(document.querySelector("#child"), Optional(ElementIdEq("child")));
  // Sizing the document reads the root's sized-element properties.
  EXPECT_THAT(document.canvasSize(), Vector2Eq(10, 20));
}

TEST(SVGDocument, SourceBackedRemoveOfRootThroughElementIsRefused) {
  auto view = OpenView(
      R"(<svg xmlns="http://www.w3.org/2000/svg" width="10" height="20"><rect id="child"/></svg>)");
  SVGDocument& document = view.document();
  const std::string sourceBefore(view.sourceText());

  document.svgElement().remove();

  EXPECT_EQ(view.sourceText(), sourceBefore);
  EXPECT_THAT(document.querySelector("#child"), Optional(ElementIdEq("child")));
  EXPECT_THAT(document.canvasSize(), Vector2Eq(10, 20));
}

TEST(SVGDocument, ProgrammaticRemoveRootElementIsRefused) {
  SVGDocument document;
  SVGRectElement rect = SVGRectElement::Create(document);
  rect.setId("child");
  document.svgElement().appendChild(rect);
  const Vector2i sizeBefore = document.canvasSize();

  const xml::ApplySourceEditResult result = document.removeElement(document.svgElement());
  document.svgElement().remove();

  EXPECT_FALSE(result.applied);
  ASSERT_THAT(result.diagnostic, Optional(testing::_));
  EXPECT_THAT(result.diagnostic->reason, testing::HasSubstr("document root element"));
  EXPECT_THAT(document.querySelector("#child"), Optional(ElementIdEq("child")));
  EXPECT_THAT(document.canvasSize(), Vector2Eq(sizeBefore.x, sizeBefore.y));
}

TEST(SVGDocument, TypedMutationHelperWrapsDomOperations) {
  SVGDocument document;
  SVGRectElement kept = SVGRectElement::Create(document);
  SVGRectElement inserted = SVGRectElement::Create(document);
  SVGRectElement replacement = SVGRectElement::Create(document);

  document.withWriteAccess([&](SVGDocumentMutation& mutation) {
    EXPECT_EQ(&mutation.access().registry(), &document.registry());
    mutation.setCanvasSize(64, 32);
    mutation.useAutomaticCanvasSize();
    mutation.appendChild(document.svgElement(), kept);
    mutation.setAttribute(kept, "id", "kept");
    mutation.removeAttribute(kept, "id");
    mutation.insertBefore(document.svgElement(), inserted, kept);
    mutation.replaceChild(document.svgElement(), replacement, inserted);
    mutation.removeChild(document.svgElement(), replacement);
    mutation.remove(kept);
  });

  EXPECT_EQ(document.canvasSize(), Vector2i(512, 512));
  EXPECT_EQ(document.svgElement().firstChild(), std::nullopt);
}

/**
 * Verify that the document's root element is an `<svg>` element.
 */
TEST(SVGDocument, RootElementTag) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 300 300">
      <circle id="c1" cx="150" cy="150" r="50"/>
    </svg>
  )");

  EXPECT_EQ(document.svgElement().type(), ElementType::SVG);
}

TEST(SVGDocument, ProjectsKnownElementTypes) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg">
      <a id="anchor"><tspan id="anchor-tspan">link</tspan></a>
      <circle id="circle"/>
      <clipPath id="clip"><rect id="clip-rect"/></clipPath>
      <defs id="defs"/>
      <ellipse id="ellipse"/>
      <filter id="filter"><feGaussianBlur id="blur"/></filter>
      <g id="group"/>
      <line id="line"/>
      <path id="path"/>
      <polygon id="polygon"/>
      <polyline id="polyline"/>
      <rect id="rect"/>
      <style id="style">rect { fill: red; }</style>
      <switch id="switch"/>
      <text id="text"><tspan id="tspan">hello</tspan></text>
      <custom id="custom"/>
    </svg>
  )");

  EXPECT_EQ(document.querySelector("#anchor")->type(), ElementType::A);
  EXPECT_EQ(document.querySelector("#circle")->type(), ElementType::Circle);
  EXPECT_EQ(document.querySelector("#clip")->type(), ElementType::ClipPath);
  EXPECT_EQ(document.querySelector("#defs")->type(), ElementType::Defs);
  EXPECT_EQ(document.querySelector("#ellipse")->type(), ElementType::Ellipse);
  EXPECT_EQ(document.querySelector("#filter")->type(), TypeInThisBuild(ElementType::Filter));
  EXPECT_EQ(document.querySelector("#blur")->type(), TypeInThisBuild(ElementType::FeGaussianBlur));
  EXPECT_EQ(document.querySelector("#group")->type(), ElementType::G);
  EXPECT_EQ(document.querySelector("#line")->type(), ElementType::Line);
  EXPECT_EQ(document.querySelector("#path")->type(), ElementType::Path);
  EXPECT_EQ(document.querySelector("#polygon")->type(), ElementType::Polygon);
  EXPECT_EQ(document.querySelector("#polyline")->type(), ElementType::Polyline);
  EXPECT_EQ(document.querySelector("#rect")->type(), ElementType::Rect);
  EXPECT_EQ(document.querySelector("#style")->type(), ElementType::Style);
  EXPECT_EQ(document.querySelector("#switch")->type(), ElementType::Switch);
  EXPECT_EQ(document.querySelector("#text")->type(), ElementType::Text);
  EXPECT_EQ(document.querySelector("#tspan")->type(), ElementType::TSpan);
  EXPECT_EQ(document.querySelector("#custom")->type(), ElementType::Unknown);

  EXPECT_TRUE(
      document.querySelector("#anchor")->entityHandle().all_of<components::TextComponent>());
  EXPECT_TRUE(
      document.querySelector("#text")->entityHandle().all_of<components::TextRootComponent>());
  EXPECT_TRUE(
      document.querySelector("#style")->entityHandle().all_of<components::StylesheetComponent>());
}

/**
 * Verify that the width() and height() accessors reflect the canvas size.
 */
TEST(SVGDocument, WidthHeightAccessors) {
  SVGDocument doc;
  doc.setCanvasSize(123, 456);
  EXPECT_EQ(doc.width(), 123);
  EXPECT_EQ(doc.height(), 456);
}

/**
 * Verify that when the viewBox and canvas size are identical,
 * the `canvasFromDocumentTransform()` is the identity transform.
 */
TEST(SVGDocument, CanvasFromDocumentTransformIdentity) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 200 200">
    </svg>
  )");

  const Transform2d transform = document.canvasFromDocumentTransform();
  EXPECT_TRUE(transform.isIdentity()) << "transform=" << transform;
}

/**
 * Verify that when the canvas size differs from the viewBox, \c canvasFromDocumentTransform()
 * returns a transformation in `destinationFromSource` notation that maps coordinates from the
 * document's viewBox (source) to the canvas-scaled output space (destination).
 *
 * For a viewBox of 200×200 and a canvas size of 100×200, the transformation scales the x-coordinate
 * by 0.5 (i.e. a point (50, 100) in the viewBox is mapped to (25, 100) in canvas space),
 * while the y-coordinate remains unchanged.
 */
TEST(SVGDocument, CanvasFromDocumentTransformScaling) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 200 200" width="100" height="200">
    </svg>
  )");

  const Transform2d transform = document.canvasFromDocumentTransform();
  EXPECT_EQ(transform.transformPosition(Vector2d(50, 100)), Vector2d(25, 100));
}

/**
 * Verify that the equality operator distinguishes between different documents.
 *
 * Documents referencing the same underlying registry (via copy construction) compare equal,
 * while independently created documents are not equal.
 */
TEST(SVGDocument, EqualityOperator) {
  SVGDocument doc1;
  SVGDocument doc2 =
      doc1.svgElement().ownerDocument();  // Should refer to the same underlying registry.
  EXPECT_TRUE(doc1 == doc2);

  SVGDocument doc3;
  EXPECT_FALSE(doc1 == doc3);
}

/**
 * Verify that more advanced query selectors work correctly.
 *
 * This includes using attribute selectors and descendant combinators.
 */
TEST(SVGDocument, QuerySelectorAdvanced) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 400 400">
       <g id="group1">
           <rect id="r1" x="10" y="10" width="50" height="50" data-type="foo"/>
       </g>
       <g id="group2">
           <rect id="r2" x="70" y="10" width="50" height="50" data-type="bar"/>
       </g>
    </svg>
  )");
  // Query by attribute.
  EXPECT_THAT(document.querySelector("[data-type='bar']"), Optional(ElementIdEq("r2")));
  // Query using descendant combinator and id selectors.
  EXPECT_THAT(document.querySelector("svg > g#group1 > rect"), Optional(ElementIdEq("r1")));
}

TEST(SVGDocument, RetiringAnUnmappedDuplicateIdKeepsTheMappedElement) {
  auto document = ParseSVG(
      "<svg xmlns='http://www.w3.org/2000/svg'><rect id='same'/><circle id='same'/></svg>");
  auto first = document.querySelector("rect");
  auto duplicate = document.querySelector("circle");
  ASSERT_TRUE(first.has_value());
  ASSERT_TRUE(duplicate.has_value());
  auto& context = document.registry().ctx().get<components::SVGDocumentContext>();
  EXPECT_EQ(context.getEntityById(RcString("same")), first->entityHandle().entity());
  duplicate->setId("other");
  EXPECT_EQ(context.getEntityById(RcString("same")), first->entityHandle().entity());
  first->setId("moved");
  EXPECT_EQ(context.getEntityById(RcString("same")), Entity(entt::null));
  EXPECT_EQ(context.getEntityById(RcString("moved")), first->entityHandle().entity());
}

TEST(SVGDocument, AttachedReplacementIdSurvivesRetainedDetachedNodeCollection) {
  SVGDocument document;
  auto root = document.svgElement();
  std::optional<SVGRectElement> original = SVGRectElement::Create(document);
  root.appendChild(*original);
  original->setId("same");
  const Entity originalEntity = original->entityHandle().entity();
  root.removeChild(*original);
  ASSERT_TRUE(document.registry().valid(originalEntity));

  auto replacement = SVGRectElement::Create(document);
  root.appendChild(replacement);
  replacement.setId("same");
  auto& context = document.registry().ctx().get<components::SVGDocumentContext>();
  EXPECT_EQ(context.getEntityById(RcString("same")), replacement.entityHandle().entity());
  original.reset();
  EXPECT_FALSE(document.registry().valid(originalEntity));
  EXPECT_EQ(context.getEntityById(RcString("same")), replacement.entityHandle().entity());
}

TEST(SVGDocument, DetachedDuplicateIdCannotDisplaceAttachedMapping) {
  SVGDocument document;
  auto attached = SVGRectElement::Create(document);
  document.svgElement().appendChild(attached);
  attached.setId("same");
  {
    auto detached = SVGRectElement::Create(document);
    detached.setId("same");
    auto& context = document.registry().ctx().get<components::SVGDocumentContext>();
    EXPECT_EQ(context.getEntityById(RcString("same")), attached.entityHandle().entity());
  }
  auto& context = document.registry().ctx().get<components::SVGDocumentContext>();
  EXPECT_EQ(context.getEntityById(RcString("same")), attached.entityHandle().entity());
}

TEST(SVGDocument, AnimationReferenceBudgetIsSharedAndSticky) {
  auto document =
      ParseSVG("<svg xmlns='http://www.w3.org/2000/svg'><g><g><rect id='r'/></g></g></svg>");
  components::AnimationResourceBudget budget;
  ASSERT_EQ(
      budget.reserveReferenceWork(components::AnimationResourceBudget::kMaximumReferenceWork - 32),
      true);
  EXPECT_EQ(components::FindAnimationReference(document.registry(), "missing", budget),
            Entity(entt::null));
  EXPECT_EQ(budget.rejected(), false);
  EXPECT_LT(budget.remainingReferenceWork(), 32u);
  EXPECT_EQ(components::FindAnimationReference(document.registry(), "missing", budget),
            Entity(entt::null));
  EXPECT_EQ(budget.rejected(), true);
  EXPECT_EQ(components::FindAnimationReference(document.registry(), "r", budget),
            Entity(entt::null));
}

TEST(SVGDocument, AnimationReferenceBudgetRejectsLongIdBeforeLookup) {
  SVGDocument document;
  components::AnimationResourceBudget budget;
  const std::string id(components::AnimationResourceBudget::kMaximumReferenceWork + 1, 'x');
  EXPECT_EQ(components::FindAnimationReference(document.registry(), id, budget),
            Entity(entt::null));
  EXPECT_EQ(budget.rejected(), true);
  EXPECT_EQ(budget.remainingReferenceWork(),
            components::AnimationResourceBudget::kMaximumReferenceWork);
}

/// Number of animations in the documents of these tests.
constexpr int kAnimationCount = 100;

/// An id of 511 bytes, so that all ids have the same length.
/// @param prefix Seven characters.
/// @param index Number that makes the id unique, below 1000.
std::string LongId(std::string_view prefix, int index) {
  return std::string(prefix) + std::to_string(1000 + index) + std::string(500, 'x');
}

TEST(SVGDocument, AnimationReferenceExhaustionDoesNotPublishPartialEvents) {
  std::string source =
      "<svg xmlns='http://www.w3.org/2000/svg'><rect id='button'>"
      "<set id='first' attributeName='width' to='12' begin='button.click' dur='2s'/>";
  for (int i = 0; i < kAnimationCount; ++i) {
    source += "<set id='" + LongId("present", i) + "' attributeName='width' to='8' begin='" +
              LongId("missing", i) + ".click' dur='2s'/>";
  }
  source += "</rect></svg>";
  auto document = ParseSVG(source);
  const auto target = document.querySelector("#button");
  const auto first = document.querySelector("#first");
  ASSERT_THAT(target, testing::Ne(std::nullopt));
  ASSERT_THAT(first, testing::Ne(std::nullopt));
  EXPECT_EQ(document.dispatchAnimationEvent("click", *target), false);
  const auto& state = first->entityHandle().get<components::AnimationStateComponent>();
  EXPECT_THAT(state.eventBeginTimes, testing::IsEmpty());
  EXPECT_THAT(state.eventEndTimes, testing::IsEmpty());
}

TEST(SVGDocument, AnimationFullHistoryDoesNotPartiallyAcceptAnotherTarget) {
  auto document = ParseSVG(
      "<svg xmlns='http://www.w3.org/2000/svg'><rect id='button'>"
      "<set id='first' attributeName='width' to='12' begin='button.click' dur='1s'/>"
      "<set id='full' attributeName='width' to='8' begin='button.click' dur='1s'/></rect></svg>");
  const auto target = document.querySelector("#button");
  const auto first = document.querySelector("#first");
  const auto full = document.querySelector("#full");
  ASSERT_THAT(target, testing::Ne(std::nullopt));
  ASSERT_THAT(first, testing::Ne(std::nullopt));
  ASSERT_THAT(full, testing::Ne(std::nullopt));
  auto& fullState = full->entityHandle().get_or_emplace<components::AnimationStateComponent>();
  for (int i = 0; i < 1024; ++i) {
    fullState.eventBeginTimes.push_back(i);
  }
  document.setTime(2048);
  EXPECT_EQ(document.dispatchAnimationEvent("click", *target), false);
  EXPECT_THAT(first->entityHandle().get<components::AnimationStateComponent>().eventBeginTimes,
              testing::IsEmpty());
  EXPECT_THAT(fullState.eventBeginTimes, testing::SizeIs(1024));
  EXPECT_EQ(fullState.eventBeginTimes.back(), 1023);
}

TEST(SVGDocument, AnimationHistoryAllocationExhaustionDoesNotPublishEvents) {
  std::string source = "<svg xmlns='http://www.w3.org/2000/svg'><rect id='button'>";
  for (int i = 0; i < 600; ++i) {
    source += "<set attributeName='width' to='8' begin='button.click' dur='1s'/>";
  }
  source += "</rect></svg>";
  auto document = ParseSVG(source);
  const auto target = document.querySelector("#button");
  ASSERT_THAT(target, testing::Ne(std::nullopt));
  EXPECT_EQ(document.dispatchAnimationEvent("click", *target), false);
  for (const auto& [entity, state] :
       document.registry().view<components::AnimationStateComponent>().each()) {
    SCOPED_TRACE(static_cast<unsigned>(entity));
    EXPECT_THAT(state.eventBeginTimes, testing::IsEmpty());
    EXPECT_THAT(state.eventEndTimes, testing::IsEmpty());
  }
}

TEST(SVGDocument, AnimationTimingSourceIdsNamesSyncbaseEventAndRepeatSources) {
  EXPECT_THAT(AnimationTimingSourceIds("a.end; 2s; b.click + 1s; c.repeat(2)"),
              testing::ElementsAre("a", "b", "c"));
  EXPECT_THAT(AnimationTimingSourceIds("0s; indefinite"), testing::IsEmpty());
  EXPECT_THAT(AnimationTimingSourceIds("click"), testing::IsEmpty())
      << "an event on the animation's own target names no id";
  EXPECT_THAT(AnimationTimingSourceIds("a.end +"), testing::IsEmpty()) << "an invalid list";
}

TEST(SVGDocument, AnimationTimingSourceReferencesRetainDecodedIdRanges) {
  constexpr std::string_view value = " a.end; 2s; r.one.click + 1s; escaped&name.repeat(2); click";
  const std::size_t a = value.find("a.end");
  const std::size_t dotted = value.find("r.one.click");
  const std::size_t escaped = value.find("escaped&name.repeat");

  EXPECT_THAT(AnimationTimingSourceReferences(value),
              testing::ElementsAre(TimingReferenceIs("a", a, a + 1),
                                   TimingReferenceIs("r.one", dotted, dotted + 5),
                                   TimingReferenceIs("escaped&name", escaped, escaped + 12)));
}

TEST(SVGDocument, AnimationTimingSourceReferencesOmitValuesWithoutParsedSources) {
  EXPECT_THAT(AnimationTimingSourceReferences("0s; indefinite; click; source.end +"),
              testing::IsEmpty());
}

TEST(SVGDocument, AnimationTimingSourceReferencesRejectOverBudgetListsAsAWhole) {
  std::string list = "source.click";
  for (std::size_t i = 0; i < 1024; ++i) {
    list += ";0s";
  }
  EXPECT_THAT(AnimationTimingSourceReferences(list), testing::IsEmpty());
}

TEST(SVGDocument, AnimationTargetQueryUsesAttachedIdentityAndNamespace) {
  auto document = ParseSVG(
      "<svg xmlns='http://www.w3.org/2000/svg'><rect id='r'/><circle id='r'/>"
      "<set href='#r' attributeName='opacity' to='0.5'/>"
      "<g id='foreign'><set xmlns='urn:foreign' attributeName='opacity' to='0.5'/></g></svg>");
  auto first = document.querySelector("rect");
  auto duplicate = document.querySelector("circle");
  auto foreign = document.querySelector("#foreign");
  ASSERT_THAT(first, testing::Ne(std::nullopt));
  ASSERT_THAT(duplicate, testing::Ne(std::nullopt));
  ASSERT_THAT(foreign, testing::Ne(std::nullopt));
  EXPECT_EQ(IsAnimationTarget(*first), true);
  EXPECT_EQ(IsAnimationTarget(*duplicate), false);
  EXPECT_EQ(IsAnimationTarget(*foreign), false);
  ASSERT_TRUE(document.removeElement(*first).applied);
  EXPECT_EQ(IsAnimationTarget(*first), false);
  EXPECT_EQ(IsAnimationTarget(*duplicate), true);
}

TEST(SVGDocument, AnimatedAttributeValuesReportsParsedValueLists) {
  auto document = ParseSVG(
      "<svg xmlns='http://www.w3.org/2000/svg'><rect id='r'>"
      "<animate id='keyframes' attributeName='fill' from='red' to='url(#g)' by='blue' "
      "values='url(#a) ; green;url(#b)' dur='1s'/>"
      "<animate id='fromTo' attributeName='stroke' from='red' to='blue' dur='1s'/>"
      "<set id='set' attributeName='fill' to='url(#g)'/>"
      "<set id='emptySet' attributeName='fill'/>"
      "</rect></svg>");
  const auto element = [&document](const char* selector) {
    const auto found = document.querySelector(selector);
    EXPECT_THAT(found, testing::Ne(std::nullopt)) << selector;
    return *found;
  };

  EXPECT_THAT(AnimatedAttributeValues(element("#keyframes")),
              testing::Optional(SVGAnimatedAttributeValues{
                  .attributeName = "fill",
                  .values = {"red", "url(#g)", "blue", "url(#a)", "green", "url(#b)"}}));
  EXPECT_THAT(AnimatedAttributeValues(element("#fromTo")),
              testing::Optional(SVGAnimatedAttributeValues{.attributeName = "stroke",
                                                           .values = {"red", "blue"}}));
  EXPECT_THAT(AnimatedAttributeValues(element("#set")),
              testing::Optional(
                  SVGAnimatedAttributeValues{.attributeName = "fill", .values = {"url(#g)"}}));
  EXPECT_THAT(AnimatedAttributeValues(element("#emptySet")),
              testing::Optional(SVGAnimatedAttributeValues{.attributeName = "fill", .values = {}}));
  EXPECT_EQ(AnimatedAttributeValues(element("#r")), std::nullopt);
}

TEST(SVGDocument, AnimationTargetQueryObservesHrefEditsBeforeSampling) {
  const std::pair<const char*, const char*> declarations[] = {
      {"set", "attributeName='opacity' to='0.5'"},
      {"animate", "attributeName='opacity' to='0.5' dur='1s'"},
      {"animateTransform", "attributeName='transform' type='translate' to='10' dur='1s'"},
      {"animateMotion", "path='M0 0H10' dur='1s'"},
  };
  for (const auto& [tag, attributes] : declarations) {
    SCOPED_TRACE(tag);
    auto view = OpenView(
        "<svg xmlns='http://www.w3.org/2000/svg' xmlns:xlink='http://www.w3.org/1999/xlink'>"
        "<rect id='a'/><circle id='b'/><g id='parent'><" +
        std::string(tag) + " id='animation' href='#a' " + attributes + "/></g></svg>");
    SVGDocument& document = view.document();
    auto animation = document.querySelector("#animation");
    const auto first = document.querySelector("#a");
    const auto second = document.querySelector("#b");
    const auto parent = document.querySelector("#parent");
    ASSERT_TRUE(animation && first && second && parent);
    EXPECT_TRUE(IsAnimationTarget(*first));
    animation->setAttribute("href", "#b");
    EXPECT_FALSE(IsAnimationTarget(*first));
    EXPECT_TRUE(IsAnimationTarget(*second));
    animation->setAttribute(xml::XMLQualifiedNameRef("xlink", "href"), "#a");
    animation->setAttribute("href", "");
    EXPECT_FALSE(IsAnimationTarget(*first));
    EXPECT_FALSE(IsAnimationTarget(*second));
    EXPECT_FALSE(IsAnimationTarget(*parent));
    animation->removeAttribute("href");
    EXPECT_TRUE(IsAnimationTarget(*first));
    animation->removeAttribute(xml::XMLQualifiedNameRef("xlink", "href"));
    const std::string source(view.sourceText());
    EXPECT_FALSE(IsAnimationTarget(*first));
    EXPECT_FALSE(IsAnimationTarget(*second));
    EXPECT_TRUE(IsAnimationTarget(*parent));
    EXPECT_EQ(view.sourceText(), source);
  }
}

TEST(SVGDocument, AnimationTargetQueryConservativelyProtectsOnReferenceExhaustion) {
  std::string source =
      "<svg xmlns='http://www.w3.org/2000/svg'><rect id='target'/><rect id='unnamed'/>";
  for (int i = 0; i < kAnimationCount; ++i) {
    source += "<set id='" + LongId("present", i) + "' href='#" + LongId("missing", i) +
              "' attributeName='width' to='8'/>";
  }
  source += "<set href='#target' attributeName='width' to='12'/></svg>";
  auto document = ParseSVG(source);
  const auto target = document.querySelector("#target");
  ASSERT_THAT(target, testing::Ne(std::nullopt));
  EXPECT_EQ(IsAnimationTarget(*target), true);
  // No animation names this one.
  const auto unnamed = document.querySelector("#unnamed");
  ASSERT_THAT(unnamed, testing::Ne(std::nullopt));
  EXPECT_EQ(IsAnimationTarget(*unnamed), true);
}

TEST(SVGDocument, AnimationTargetQueryConservativelyProtectsOnDeclarationOverflow) {
  std::string source = "<svg xmlns='http://www.w3.org/2000/svg'><rect id='target'/>";
  for (int i = 0; i < 4097; ++i) {
    source += "<set attributeName='opacity' to='1'/>";
  }
  source += "</svg>";
  auto document = ParseSVG(source);
  const auto target = document.querySelector("#target");
  ASSERT_THAT(target, testing::Ne(std::nullopt));
  EXPECT_EQ(IsAnimationTarget(*target), true);
}

TEST(SVGDocument, AnimationControlsAndLifecyclePreserveSourceAndClock) {
  constexpr std::string_view source = R"svg(
    <svg xmlns="http://www.w3.org/2000/svg"><rect>
      <animate id="a" attributeName="width" from="0" to="100" begin="indefinite" dur="1s" repeatCount="3"/>
    </rect></svg>)svg";
  parser::SVGParser::Options options;
  options.enableExperimental = true;
  auto view = OpenView(source, options);
  SVGDocument& document = view.document();
  auto animation = document.querySelector("#a");
  ASSERT_THAT(animation, testing::Ne(std::nullopt));
  document.setTime(1);
  EXPECT_EQ(document.beginAnimation(*animation), true);
  auto batch = document.animationEvents(0, 5);
  EXPECT_EQ(batch.complete, true);
  ASSERT_THAT(batch.events, testing::SizeIs(4));
  EXPECT_THAT(
      batch.events,
      testing::ElementsAre(
          testing::AllOf(testing::Field(&SVGAnimationEvent::type, SVGAnimationEvent::Type::Begin),
                         testing::Field(&SVGAnimationEvent::time, 1)),
          testing::AllOf(testing::Field(&SVGAnimationEvent::type, SVGAnimationEvent::Type::Repeat),
                         testing::Field(&SVGAnimationEvent::time, 2)),
          testing::AllOf(testing::Field(&SVGAnimationEvent::repeatIndex, 2),
                         testing::Field(&SVGAnimationEvent::time, 3)),
          testing::AllOf(testing::Field(&SVGAnimationEvent::type, SVGAnimationEvent::Type::End),
                         testing::Field(&SVGAnimationEvent::time, 4))));
  document.setTime(2.5);
  EXPECT_EQ(document.endAnimation(*animation), true);
  batch = document.animationEvents(2, 5);
  ASSERT_THAT(batch.events, testing::SizeIs(1));
  EXPECT_EQ(batch.events.front().time, 2.5);
  EXPECT_EQ(document.currentTime(), 2.5);
  EXPECT_EQ(view.sourceText(), source);
}

TEST(SVGDocument, EndAnimationBeforeBeginSchedulesEndTime) {
  constexpr std::string_view source = R"svg(
    <svg xmlns="http://www.w3.org/2000/svg"><rect>
      <set id="a" attributeName="fill" to="red" begin="indefinite" dur="10s"/>
    </rect></svg>)svg";
  parser::SVGParser::Options options;
  options.enableExperimental = true;
  const auto matchInterval = [](double beginTime, double endTime) {
    return testing::ElementsAre(
        testing::AllOf(testing::Field(&SVGAnimationEvent::type, SVGAnimationEvent::Type::Begin),
                       testing::Field(&SVGAnimationEvent::time, beginTime)),
        testing::AllOf(testing::Field(&SVGAnimationEvent::type, SVGAnimationEvent::Type::End),
                       testing::Field(&SVGAnimationEvent::time, endTime)));
  };

  auto beginThenEnd = ParseSVG(source, options);
  auto firstAnimation = beginThenEnd.querySelector("#a");
  ASSERT_THAT(firstAnimation, testing::Optional(testing::_));
  EXPECT_TRUE(beginThenEnd.beginAnimation(*firstAnimation, 2));
  EXPECT_TRUE(beginThenEnd.endAnimation(*firstAnimation, 4));
  const auto firstBatch = beginThenEnd.animationEvents(0, 12);
  EXPECT_TRUE(firstBatch.complete);
  EXPECT_THAT(firstBatch.events, matchInterval(2.0, 4.0));

  auto endThenBegin = ParseSVG(source, options);
  auto secondAnimation = endThenBegin.querySelector("#a");
  ASSERT_THAT(secondAnimation, testing::Optional(testing::_));
  EXPECT_TRUE(endThenBegin.endAnimation(*secondAnimation, 4));
  EXPECT_TRUE(endThenBegin.beginAnimation(*secondAnimation, 2));
  const auto secondBatch = endThenBegin.animationEvents(0, 12);
  EXPECT_TRUE(secondBatch.complete);
  EXPECT_THAT(secondBatch.events, matchInterval(2.0, 4.0));
}

TEST(SVGDocument, AnimationControlsRejectForeignDetachedAndSecureTargets) {
  parser::SVGParser::Options options;
  options.enableExperimental = true;
  constexpr std::string_view source = R"svg(<svg xmlns="http://www.w3.org/2000/svg">
    <rect id="r"><set id="a" attributeName="fill" to="red" begin="focus"/></rect></svg>)svg";
  auto first = ParseSVG(source, options);
  auto second = ParseSVG(source, options);
  auto local = first.querySelector("#a");
  auto foreign = second.querySelector("#a");
  ASSERT_THAT(local, testing::Ne(std::nullopt));
  ASSERT_THAT(foreign, testing::Ne(std::nullopt));
  EXPECT_EQ(first.beginAnimation(*foreign), false);
  local->remove();
  EXPECT_EQ(first.beginAnimation(*local), false);
  ParseWarningSink warnings;
  SVGDocument::Settings settings;
  settings.processingMode = ProcessingMode::SecureAnimated;
  auto secure = parser::SVGParser::ParseSVG(source, warnings, options, std::move(settings));
  ASSERT_THAT(secure, NoParseError());
  auto animation = secure.result().querySelector("#a");
  ASSERT_THAT(animation, testing::Ne(std::nullopt));
  EXPECT_EQ(secure.result().beginAnimation(*animation), false);
  EXPECT_EQ(secure.result().dispatchAnimationEvent("focus", *animation), false);
}

TEST(SVGDocument, AnimationLifecycleQueryFailsClosedOnExcessiveEvents) {
  parser::SVGParser::Options options;
  options.enableExperimental = true;
  auto document = ParseSVG(R"svg(<svg xmlns="http://www.w3.org/2000/svg"><rect>
    <set attributeName="fill" to="red" dur="0.001s" repeatCount="indefinite"/>
    </rect></svg>)svg",
                           options);
  const auto batch = document.animationEvents(-1, 100);
  EXPECT_EQ(batch.complete, false);
  EXPECT_THAT(batch.events, testing::IsEmpty());
}

TEST(SVGDocument, AnimationLifecycleQueryRejectsNonprogressingRepeatTimes) {
  auto document = ParseSVG(R"svg(<svg xmlns="http://www.w3.org/2000/svg"><rect>
    <animate attributeName="width" from="0" to="100" begin="1s" dur="1e-300s" repeatCount="indefinite"/>
    </rect></svg>)svg");
  const auto batch = document.animationEvents(1, 2);
  EXPECT_EQ(batch.complete, false);
  EXPECT_THAT(batch.events, testing::IsEmpty());
}

TEST(SVGDocument, AnimationNamespaceRoundtripDiscardsOldEventSessionOnlyOnUpdate) {
  auto document = ParseSVG(
      "<svg xmlns='http://www.w3.org/2000/svg'><rect id='button'>"
      "<set id='animation' attributeName='width' to='12' begin='button.click' dur='2s' "
      "restart='never'/></rect></svg>");
  const auto target = document.querySelector("#button");
  auto animation = document.querySelector("#animation");
  ASSERT_THAT(target, testing::Ne(std::nullopt));
  ASSERT_THAT(animation, testing::Ne(std::nullopt));
  EXPECT_EQ(document.dispatchAnimationEvent("click", *target), true);
  animation->setAttribute("xmlns", "urn:foreign");
  EXPECT_EQ(IsAnimationTarget(*target), false);
  EXPECT_THAT(animation->entityHandle().get<components::AnimationStateComponent>().eventBeginTimes,
              testing::ElementsAre(0.0));
  EXPECT_THAT(document.animationEvents(-1, 3).events, testing::IsEmpty());
  EXPECT_EQ(animation->entityHandle().try_get<components::AnimationStateComponent>(), nullptr);
  animation->removeAttribute("xmlns");
  EXPECT_THAT(document.animationEvents(-1, 3).events, testing::IsEmpty());
  document.setTime(4);
  EXPECT_EQ(document.dispatchAnimationEvent("click", *target), true);
  EXPECT_THAT(animation->entityHandle().get<components::AnimationStateComponent>().eventBeginTimes,
              testing::ElementsAre(4.0));
}

TEST(SVGDocument, AnimationControlsRejectRetainedForeignNamespaceHandle) {
  auto document = ParseSVG(R"svg(<svg xmlns="http://www.w3.org/2000/svg"><rect>
    <animate id="a" attributeName="width" from="0" to="100" dur="1s" begin="indefinite"/>
    </rect></svg>)svg");
  auto animation = document.querySelector("#a").value();
  animation.setAttribute("xmlns", "urn:foreign");
  EXPECT_EQ(document.beginAnimation(animation), false);
  EXPECT_EQ(document.endAnimation(animation), false);
  animation.removeAttribute("xmlns");
  EXPECT_EQ(document.beginAnimation(animation), true);
}

namespace {

std::string MakeTwoFrameGifDataUri(uint16_t delayCs, uint16_t loopCount) {
  GifEncoder encoder({.width = 2, .height = 2, .loopCount = loopCount});
  const std::vector<uint8_t> red = {255, 0, 0, 255, 255, 0, 0, 255, 255, 0, 0, 255, 255, 0, 0, 255};
  const std::vector<uint8_t> green = {0, 255, 0, 255, 0, 255, 0, 255,
                                      0, 255, 0, 255, 0, 255, 0, 255};
  EXPECT_TRUE(encoder.addFrame(red, 0, delayCs));
  EXPECT_TRUE(encoder.addFrame(green, 0, delayCs));
  return "data:image/gif;base64," + EncodeBase64Data(encoder.finish());
}

std::optional<double> NextAnimationFrameTime(SVGDocument& document) {
  return document.withWriteAccess([](DocumentWriteAccess& access) {
    return components::AnimationSystem().nextAnimationFrameTime(access.registry());
  });
}

}  // namespace

TEST(SVGDocument, AnimationSystemNextFrameTimeSkipsDiscreteHoldsAcrossSeeks) {
  auto doc = ParseSVG(R"(<svg xmlns="http://www.w3.org/2000/svg"><rect>
    <animate attributeName="fill" values="red;blue;green" keyTimes="0;.25;.75"
             dur="4s" repeatCount="2" calcMode="discrete"/></rect></svg>)");
  for (auto [time, next] : {std::pair{0.0, 1.0}, {1.0, 3.0}, {3.5, 4.0}, {6.0, 7.0}, {0.5, 1.0}}) {
    doc.setTime(time);
    EXPECT_THAT(NextAnimationFrameTime(doc), testing::Optional(testing::DoubleEq(next)));
  }
  doc.setTime(8.0);
  EXPECT_EQ(NextAnimationFrameTime(doc), std::nullopt);
}

TEST(SVGDocument, AnimationSystemNextFrameTimeCoversStaticSmilGifAndSecureStatic) {
  {
    auto staticDoc = ParseSVG(
        R"svg(<svg xmlns="http://www.w3.org/2000/svg"><rect width="10" height="10"/></svg>)svg");
    EXPECT_THAT(NextAnimationFrameTime(staticDoc), testing::Eq(std::nullopt));
  }

  {
    auto setDoc =
        ParseSVG(R"svg(<svg xmlns="http://www.w3.org/2000/svg"><rect width="10" height="10">
      <set attributeName="fill" to="green" begin="0.5s" dur="1s"/>
    </rect></svg>)svg");
    EXPECT_THAT(NextAnimationFrameTime(setDoc), testing::Optional(testing::DoubleEq(0.5)));
    setDoc.setTime(0.5);
    EXPECT_THAT(NextAnimationFrameTime(setDoc), testing::Optional(testing::DoubleEq(1.5)));
    setDoc.setTime(1.5);
    EXPECT_THAT(NextAnimationFrameTime(setDoc), testing::Eq(std::nullopt));
  }

  {
    auto animateDoc =
        ParseSVG(R"svg(<svg xmlns="http://www.w3.org/2000/svg"><rect width="10" height="10">
      <animate attributeName="opacity" from="1" to="0" begin="0.25s" dur="1s"/>
    </rect></svg>)svg");
    EXPECT_THAT(NextAnimationFrameTime(animateDoc), testing::Optional(testing::DoubleEq(0.25)));
    animateDoc.setTime(0.5);
    EXPECT_THAT(NextAnimationFrameTime(animateDoc), testing::Optional(testing::DoubleEq(0.5)));
    animateDoc.setTime(1.25);
    EXPECT_THAT(NextAnimationFrameTime(animateDoc), testing::Eq(std::nullopt));
  }

  // Combined <set> and finite-loop animated GIF (N=1 -> 2 plays: 0..0.1, 0.1..0.2, 0.2..0.3, hold).
  {
    const std::string gifUri = MakeTwoFrameGifDataUri(/*delayCs=*/10, /*loopCount=*/1);
    auto combined = ParseSVG(
        "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"10\" height=\"10\">"
        "<rect width=\"10\" height=\"10\"><set attributeName=\"fill\" to=\"blue\" begin=\"0.25s\" "
        "dur=\"1s\"/></rect>"
        "<image width=\"2\" height=\"2\" href=\"" +
        gifUri + "\"/></svg>");
    EXPECT_THAT(NextAnimationFrameTime(combined), testing::Optional(testing::DoubleEq(0.1)));
    combined.setTime(0.2);
    EXPECT_THAT(NextAnimationFrameTime(combined), testing::Optional(testing::DoubleEq(0.25)));
    combined.setTime(0.25);
    EXPECT_THAT(NextAnimationFrameTime(combined), testing::Optional(testing::DoubleEq(0.3)));
    combined.setTime(0.3);
    EXPECT_THAT(NextAnimationFrameTime(combined), testing::Optional(testing::DoubleEq(1.25)));
    combined.setTime(1.25);
    EXPECT_THAT(NextAnimationFrameTime(combined), testing::Eq(std::nullopt));
  }

  // SecureStatic documents never report animation boundaries.
  {
    const std::string gifUri = MakeTwoFrameGifDataUri(/*delayCs=*/10, /*loopCount=*/0);
    const std::string svg =
        "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"10\" height=\"10\">"
        "<image width=\"2\" height=\"2\" href=\"" +
        gifUri + "\"/></svg>";
    ParseWarningSink warnings;
    SVGDocument::Settings settings;
    settings.processingMode = ProcessingMode::SecureStatic;
    auto parsed = parser::SVGParser::ParseSVG(svg, warnings, {}, std::move(settings));
    ASSERT_FALSE(parsed.hasError());
    EXPECT_THAT(NextAnimationFrameTime(parsed.result()), testing::Eq(std::nullopt));
  }

  // Active dur="indefinite" does not interpolate, so it sleeps until end (remove) or stays idle
  // (freeze) rather than returning currentTime.
  {
    auto removeDoc =
        ParseSVG(R"svg(<svg xmlns="http://www.w3.org/2000/svg"><rect width="10" height="10">
      <animate attributeName="opacity" from="1" to="0" begin="0s" dur="indefinite" end="2s"
               fill="remove"/>
    </rect></svg>)svg");
    EXPECT_THAT(NextAnimationFrameTime(removeDoc), testing::Optional(testing::DoubleEq(2.0)));

    auto freezeDoc =
        ParseSVG(R"svg(<svg xmlns="http://www.w3.org/2000/svg"><rect width="10" height="10">
      <animate attributeName="opacity" from="1" to="0" begin="0s" dur="indefinite" end="2s"
               fill="freeze"/>
    </rect></svg>)svg");
    EXPECT_THAT(NextAnimationFrameTime(freezeDoc), testing::Eq(std::nullopt));
  }

  // Inline SVG <image> sub-documents are static, so the query does not load them.
  {
    auto svgImageDoc = ParseSVG(
        R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="10" height="10">
      <image width="10" height="10"
             href="data:image/svg+xml;utf8,%3Csvg%20xmlns='http://www.w3.org/2000/svg'%20width='4'%20height='4'%3E%3Crect%20width='4'%20height='4'%20fill='green'/%3E%3C/svg%3E"/>
    </svg>)svg");
    if (kThreadingEnabled) {
      svgImageDoc.setThreadingMode(ThreadingMode::ConcurrentDom);
    }
    EXPECT_THAT(NextAnimationFrameTime(svgImageDoc), testing::Eq(std::nullopt));
  }
}

TEST(SVGDocument, SharedGifTimelineSynchronizesMultipleImages) {
  const std::string gifUri = MakeTwoFrameGifDataUri(/*delayCs=*/10, /*loopCount=*/1);
  auto doc = ParseSVG(
      "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"10\" height=\"10\">"
      "<image id=\"a\" x=\"0\" y=\"0\" width=\"2\" height=\"2\" href=\"" +
      gifUri +
      "\"/>"
      "<image id=\"b\" x=\"4\" y=\"0\" width=\"2\" height=\"2\" href=\"" +
      gifUri + "\"/></svg>");
  EXPECT_THAT(NextAnimationFrameTime(doc), testing::Optional(testing::DoubleEq(0.1)));
  doc.setTime(0.1);
  EXPECT_THAT(NextAnimationFrameTime(doc), testing::Optional(testing::DoubleEq(0.2)));
  doc.setTime(0.3);
  EXPECT_THAT(NextAnimationFrameTime(doc), testing::Eq(std::nullopt));
  doc.restartAnimations();
  EXPECT_DOUBLE_EQ(doc.currentTime(), 0.0);
  EXPECT_THAT(NextAnimationFrameTime(doc), testing::Optional(testing::DoubleEq(0.1)));
}

TEST(SVGDocument, HitTestOnNeverDrawnDocumentLeavesPendingRenderInvalidationFalse) {
  auto document = ParseSVG(
      R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="32" height="32">
        <rect id="shape" x="4" y="4" width="16" height="16" fill="red"/>
      </svg>)svg");
  EXPECT_THAT(document.hasPendingRenderInvalidation(), testing::IsFalse());

  DonnerController controller(document);
  EXPECT_THAT(controller.findIntersecting(Vector2d(10, 10)), Optional(ElementIdEq("shape")));
  EXPECT_THAT(document.hasPendingRenderInvalidation(), testing::IsFalse());
}

TEST(SVGDocument, HitTestPreservesPendingRenderInvalidationUntilDraw) {
  auto document = ParseSVG(
      R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="32" height="32">
        <rect id="shape" x="4" y="4" width="16" height="16" fill="red"/>
      </svg>)svg");
  Renderer renderer;
  renderer.draw(document);
  ASSERT_THAT(document.hasPendingRenderInvalidation(), testing::IsFalse());

  auto shape = document.querySelector("#shape");
  ASSERT_THAT(shape, Optional(ElementIdEq("shape")));

  DonnerController controller(document);
  auto verifyEditPreservedAcrossHitTests = [&](const char* label, const Vector2d& point,
                                               std::string_view expectedId) {
    SCOPED_TRACE(label);
    ASSERT_THAT(document.hasPendingRenderInvalidation(), testing::IsTrue());
    EXPECT_THAT(controller.findIntersecting(point), Optional(ElementIdEq(expectedId)));
    EXPECT_THAT(document.hasPendingRenderInvalidation(), testing::IsTrue());
    EXPECT_THAT(document.preflightFontResourcesForElement(*shape).status,
                Eq(FontResourcePreflight::Status::NeedsRender));
    EXPECT_THAT(controller.findAllIntersecting(point), testing::Not(testing::IsEmpty()));
    EXPECT_THAT(document.hasPendingRenderInvalidation(), testing::IsTrue());
    EXPECT_THAT(controller.cursorAt(point), Optional(testing::_));
    EXPECT_THAT(document.hasPendingRenderInvalidation(), testing::IsTrue());
    const auto snapshot = controller.captureHitTest();
    ASSERT_THAT(snapshot, testing::NotNull());
    EXPECT_THAT(snapshot->findIntersecting(point), Optional(ElementIdEq(expectedId)));
    EXPECT_THAT(document.hasPendingRenderInvalidation(), testing::IsTrue());

    const auto& state = document.registry().ctx().get<components::RenderTreeState>();
    const uint64_t fullBefore = state.counters.fullRebuilds;
    const uint64_t retainedBefore = state.counters.retainedUpdates;
    const uint64_t instancesBefore = state.counters.instanceRebuilds;
    for (int i = 0; i < 3; ++i) {
      EXPECT_THAT(controller.findIntersecting(point), Optional(ElementIdEq(expectedId)));
      EXPECT_THAT(document.hasPendingRenderInvalidation(), testing::IsTrue());
    }
    EXPECT_THAT(state.counters.fullRebuilds, Eq(fullBefore));
    EXPECT_THAT(state.counters.retainedUpdates, Eq(retainedBefore));
    EXPECT_THAT(state.counters.instanceRebuilds, Eq(instancesBefore));

    renderer.draw(document);
    EXPECT_THAT(document.hasPendingRenderInvalidation(), testing::IsFalse());
    EXPECT_THAT(document.preflightFontResourcesForElement(*shape).status,
                testing::Ne(FontResourcePreflight::Status::NeedsRender));
  };

  shape->setAttribute("fill", "blue");
  verifyEditPreservedAcrossHitTests("fill-edit", Vector2d(10, 10), "shape");

  shape->setAttribute("x", "8");
  verifyEditPreservedAcrossHitTests("geometry-edit", Vector2d(14, 10), "shape");

  SVGRectElement added = SVGRectElement::Create(document);
  added.setId("added");
  added.setX(Lengthd(2));
  added.setY(Lengthd(2));
  added.setWidth(Lengthd(6));
  added.setHeight(Lengthd(6));
  added.setStyle("fill: green");
  document.svgElement().appendChild(added);
  verifyEditPreservedAcrossHitTests("structural-edit", Vector2d(4, 4), "added");
}

TEST(SVGDocument, DirectEnsureComputedComponentsRebuildsInstancesOnNextDraw) {
  auto document = ParseSVG(
      R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="16" height="16">
        <rect id="shape" x="0" y="0" width="16" height="16" fill="red"/>
      </svg>)svg");

  {
    ParseWarningSink warnings;
    components::RenderingContext context(document.registry());
    context.ensureComputedComponents(warnings);
  }
  EXPECT_THAT(document.hasPendingRenderInvalidation(), testing::IsFalse());

  Renderer renderer;
  renderer.draw(document);
  EXPECT_THAT(document.hasPendingRenderInvalidation(), testing::IsFalse());
  EXPECT_THAT(document.registry().view<components::RenderingInstanceComponent>().empty(),
              testing::IsFalse());

  SVGRectElement added = SVGRectElement::Create(document);
  added.setId("overlay");
  added.setX(Lengthd(0));
  added.setY(Lengthd(0));
  added.setWidth(Lengthd(16));
  added.setHeight(Lengthd(16));
  added.setStyle("fill: blue");
  document.svgElement().appendChild(added);
  ASSERT_THAT(document.hasPendingRenderInvalidation(), testing::IsTrue());

  {
    ParseWarningSink warnings;
    components::RenderingContext context(document.registry());
    context.ensureComputedComponents(warnings);
  }
  EXPECT_THAT(document.hasPendingRenderInvalidation(), testing::IsTrue());
  EXPECT_THAT(document.registry().view<components::RenderingInstanceComponent>().empty(),
              testing::IsTrue());

  renderer.draw(document);
  EXPECT_THAT(document.hasPendingRenderInvalidation(), testing::IsFalse());
  EXPECT_THAT(document.registry().view<components::RenderingInstanceComponent>().empty(),
              testing::IsFalse());
}

TEST(SVGDocument, SettledTransformReplacedWithCssVariableInvalidatesHitTestAndDraw) {
  auto document = ParseSVG(
      R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="64" height="32" style="--shift: translate(24px, 0px)">
        <rect id="shape" x="4" y="4" width="12" height="12" transform="translate(8, 0)" fill="red"/>
      </svg>)svg");
  Renderer renderer;
  renderer.draw(document);
  ASSERT_THAT(document.hasPendingRenderInvalidation(), testing::IsFalse());

  auto shape = document.querySelector("#shape");
  ASSERT_THAT(shape, Optional(ElementIdEq("shape")));

  DonnerController controller(document);
  EXPECT_THAT(controller.findIntersecting(Vector2d(16, 10)), Optional(ElementIdEq("shape")));
  EXPECT_THAT(controller.findIntersecting(Vector2d(32, 10)), Eq(std::nullopt));

  shape->setAttribute("transform", "var(--shift)");
  EXPECT_THAT(document.hasPendingRenderInvalidation(), testing::IsTrue());
  EXPECT_THAT(controller.findIntersecting(Vector2d(16, 10)), Eq(std::nullopt));
  EXPECT_THAT(controller.findIntersecting(Vector2d(32, 10)), Optional(ElementIdEq("shape")));
  EXPECT_THAT(document.hasPendingRenderInvalidation(), testing::IsTrue());

  renderer.draw(document);
  EXPECT_THAT(document.hasPendingRenderInvalidation(), testing::IsFalse());
}

TEST(SVGDocument, RemoveElementsBatchesSourceFiltersForeignConcurrentDomAndSupportsProgrammatic) {
  auto view = OpenView(
      R"svg(<svg xmlns="http://www.w3.org/2000/svg"><g id="grp"><rect id="nested" width="4" height="4"/></g><rect id="r1" width="4" height="4"/><rect id="keep" width="4" height="4"/></svg>)svg");
  SVGDocument& document = view.document();

  // Foreign element from a ConcurrentDom document must be filtered before touching its handle.
  SVGDocument foreignDoc;
  if (kThreadingEnabled) {
    foreignDoc.setThreadingMode(ThreadingMode::ConcurrentDom);
  }
  SVGElement foreignRect = [&]() {
    auto writeAccess = foreignDoc.writeAccess();
    SVGRectElement rect = SVGRectElement::Create(foreignDoc);
    foreignDoc.svgElement().appendChild(rect);
    return SVGElement(rect);
  }();

  const SVGElement grp = document.querySelector("#grp").value();
  const SVGElement nested = document.querySelector("#nested").value();
  const SVGElement r1 = document.querySelector("#r1").value();
  const SVGElement root = document.svgElement();

  document.registry().clear<components::DirtyFlagsComponent>();
  const std::uint64_t versionBefore = view.sourceVersion();

  const std::vector<SVGElement> batch = {foreignRect, root, r1, nested, grp, r1};
  const xml::ApplySourceEditResult result = document.removeElements(batch);

  ASSERT_TRUE(result.applied);
  EXPECT_EQ(view.sourceVersion(), versionBefore + 1);
  EXPECT_EQ(
      view.sourceText(),
      R"svg(<svg xmlns="http://www.w3.org/2000/svg"><rect id="keep" width="4" height="4"/></svg>)svg");
  EXPECT_THAT(document.querySelector("#grp"), Eq(std::nullopt));
  EXPECT_THAT(document.querySelector("#nested"), Eq(std::nullopt));
  EXPECT_THAT(document.querySelector("#r1"), Eq(std::nullopt));
  EXPECT_THAT(document.querySelector("#keep"), Optional(ElementIdEq("keep")));
  EXPECT_TRUE(root.entityHandle().all_of<components::DirtyFlagsComponent>());

  // Programmatic (non-source-backed) fallback removes surviving elements and marks parent dirty.
  SVGDocument programmatic;
  SVGRectElement p1 = SVGRectElement::Create(programmatic);
  p1.setId("p1");
  SVGRectElement p2 = SVGRectElement::Create(programmatic);
  p2.setId("p2");
  SVGRectElement pKeep = SVGRectElement::Create(programmatic);
  pKeep.setId("pKeep");
  programmatic.svgElement().appendChild(p1);
  programmatic.svgElement().appendChild(p2);
  programmatic.svgElement().appendChild(pKeep);
  programmatic.registry().clear<components::DirtyFlagsComponent>();

  const std::vector<SVGElement> progBatch = {programmatic.svgElement(), p1, p2, p1};
  const xml::ApplySourceEditResult progResult = programmatic.removeElements(progBatch);
  EXPECT_TRUE(progResult.applied);
  EXPECT_THAT(programmatic.querySelector("#p1"), Eq(std::nullopt));
  EXPECT_THAT(programmatic.querySelector("#p2"), Eq(std::nullopt));
  EXPECT_THAT(programmatic.querySelector("#pKeep"), Optional(ElementIdEq("pKeep")));
  EXPECT_TRUE(programmatic.svgElement().entityHandle().all_of<components::DirtyFlagsComponent>());
}

TEST(SVGDocument, SettingsOwnUserAgentStylesheetAcrossLocalBufferLifetime) {
  auto makeSettingsFromTemporaryBuffer = []() {
    std::string localStylesheet =
        "@namespace url(http://www.w3.org/2000/svg);\n"
        "/* exceed small-string inline storage so Settings must own heap bytes */\n"
        "rect { opacity: 0.25; }\n";
    SVGDocument::Settings settings;
    settings.userAgentStylesheet = localStylesheet;
    localStylesheet.assign(localStylesheet.size(), 'x');
    return settings;
  };

  ParseWarningSink warnings = ParseWarningSink::Disabled();
  auto parsed = parser::SVGParser::ParseSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><rect id="r" width="10" height="10"/></svg>)",
      warnings, parser::SVGParser::Options{}, makeSettingsFromTemporaryBuffer());
  ASSERT_THAT(parsed, NoParseError());
  SVGDocument parsedDoc = std::move(parsed).result();
  const SVGElement parsedRect = parsedDoc.querySelector("#r").value();
  EXPECT_THAT(parsedRect.getComputedStyle().opacity.get(), Optional(0.25));

  SVGDocument constructedDoc(makeSettingsFromTemporaryBuffer());
  SVGRectElement constructedRect = SVGRectElement::Create(constructedDoc);
  constructedDoc.svgElement().appendChild(constructedRect);
  EXPECT_THAT(constructedRect.getComputedStyle().opacity.get(), Optional(0.25));
}

// An element without an id keeps its entity and typed state when a sibling is inserted before it,
// and structural selectors are evaluated again for the elements that remain.
}  // namespace donner::svg
