/// @file
/// Changes that are made through \ref donner::xml::XMLNode to an element of an SVG document
/// (#3429).

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include "donner/base/ParseWarningSink.h"
#include "donner/base/xml/XMLDocument.h"
#include "donner/base/xml/XMLNode.h"
#include "donner/base/xml/XMLParser.h"
#include "donner/editor/tests/BitmapGoldenCompare.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/parser/SVGParser.h"
#include "donner/svg/renderer/tests/RendererTestUtils.h"
#include "donner/svg/resources/ResourceLoaderInterface.h"
#include "donner/svg/source/SourceView.h"
#include "donner/svg/source/tests/SourceViewTestUtils.h"
#include "donner/svg/tests/DocumentParityCheck.h"

namespace donner::svg::tests {
namespace {

using testing::Each;
using testing::Eq;
using testing::IsEmpty;
using testing::Le;
using testing::Ne;
using testing::Optional;
using testing::Pair;

/// How the changed document is used.
enum class Setup {
  WithView,          ///< It has a source view.
  WithoutView,       ///< It has no source view, and nothing asked for its XML document.
  AfterXmlDocument,  ///< It has no source view, but \ref SVGDocument::xmlDocument was called.
};

std::string SetupName(Setup setup) {
  switch (setup) {
    case Setup::WithView: return "WithView";
    case Setup::WithoutView: return "WithoutView";
    case Setup::AfterXmlDocument: return "AfterXmlDocument";
  }
  return "";
}

std::ostream& operator<<(std::ostream& os, Setup setup) {
  return os << SetupName(setup);
}

struct EditCase {
  std::string name;
  std::string content;
  /// Changes the element with the ID `e`.
  void (*edit)(xml::XMLNode element, xml::XMLDocument& document);
  /// Content of a file with the result.
  std::string expected;
  /// Selectors that must match an element afterwards, and those that must not.
  std::vector<std::string> matching;
  std::vector<std::string> notMatching;

  friend std::ostream& operator<<(std::ostream& os, const EditCase& param) {
    return os << param.name;
  }
};

const std::vector<EditCase>& EditCases() {
  constexpr std::string_view kRules =
      "<style>#n{stroke:blue} .a{fill:lime} .b{fill:red} [class=b]{stroke-width:3}</style>";
  constexpr std::string_view kRect = "<rect id=\"e\" class=\"a\" width=\"5\" height=\"10\"/>";
  constexpr std::string_view kShape = "<rect width=\"12\" height=\"12\"/>";
  static const std::vector<EditCase> kCases = {
      {"SetAttributes",
       std::string(kRules) + std::string(kRect),
       [](xml::XMLNode element, xml::XMLDocument&) {
         element.setAttribute("width", "15");
         element.setAttribute("id", "n");
         element.setAttribute("class", "b");
       },
       std::string(kRules) + "<rect id=\"n\" class=\"b\" width=\"15\" height=\"10\"/>",
       {"#n", ".b", "[class=b]", "[width='15']"},
       {"#e", ".a", "[class=a]"}},
      {"RemoveAttributes",
       std::string(kRules) + std::string(kRect),
       [](xml::XMLNode element, xml::XMLDocument&) {
         element.removeAttribute("width");
         element.removeAttribute("id");
         element.removeAttribute("class");
       },
       std::string(kRules) + "<rect height=\"10\"/>",
       {"rect"},
       {"#e", ".a", "[class=a]", "[width]"}},
      {"SetText",
       "<text id=\"e\" y=\"12\" font-size=\"8\">One</text>",
       [](xml::XMLNode element, xml::XMLDocument&) {
         element.firstChild().value().setValue("Two words");
       },
       "<text id=\"e\" y=\"12\" font-size=\"8\">Two words</text>",
       {"#e"},
       {}},
      {"AppendText",
       "<text id=\"e\" y=\"12\" font-size=\"8\">One</text>",
       [](xml::XMLNode element, xml::XMLDocument& document) {
         element.appendChild(xml::XMLNode::CreateDataNode(document, "Two words"));
       },
       "<text id=\"e\" y=\"12\" font-size=\"8\">OneTwo words</text>",
       {"#e"},
       {}},
      {"RemoveText",
       "<text id=\"e\" y=\"12\" font-size=\"8\">One</text>",
       [](xml::XMLNode element, xml::XMLDocument&) {
         element.removeChild(element.firstChild().value());
       },
       "<text id=\"e\" y=\"12\" font-size=\"8\"/>",
       {"#e:empty"},
       {}},
      {"SetStylesheet",
       "<style id=\"e\">rect{fill:blue}</style>" + std::string(kShape),
       [](xml::XMLNode element, xml::XMLDocument&) {
         element.firstChild().value().setValue("rect { fill: red }");
       },
       "<style id=\"e\">rect { fill: red }</style>" + std::string(kShape),
       {"#e"},
       {}},
      {"AppendStylesheet",
       "<style id=\"e\">rect{fill:blue;stroke:lime}</style>" + std::string(kShape),
       [](xml::XMLNode element, xml::XMLDocument& document) {
         element.appendChild(xml::XMLNode::CreateDataNode(document, "rect { fill: red }"));
       },
       "<style id=\"e\">rect{fill:blue;stroke:lime}rect { fill: red }</style>" +
           std::string(kShape),
       {"#e"},
       {}},
  };
  return kCases;
}

std::string InSvg(std::string_view content) {
  return R"(<svg xmlns="http://www.w3.org/2000/svg" width="24" height="16">)" +
         std::string(content) + "</svg>";
}

SVGDocument ParseSvg(std::string_view content) {
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  ParseResult<SVGDocument> parsed = parser::SVGParser::ParseSVG(InSvg(content), warnings);
  EXPECT_FALSE(parsed.hasError()) << parsed.error();
  return std::move(parsed).result();
}

source::SourceView OpenView(std::string_view content) {
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  ParseResult<source::SourceView> opened = source::SourceView::Open(InSvg(content), warnings);
  EXPECT_FALSE(opened.hasError()) << opened.error();
  return std::move(opened).result();
}

using EditParam = std::tuple<EditCase, Setup, bool>;

/// The result of a change is the document that a file with the same content gives.
class XmlNodeEditTest : public testing::TestWithParam<EditParam> {
protected:
  XmlNodeEditTest() : expected_(ParseSvg(edit().expected)), document_(open()) {
    if (std::get<2>(GetParam())) {
      (void)RenderDocumentWithActiveBackend(document_);
    }
    if (std::get<1>(GetParam()) == Setup::AfterXmlDocument) {
      (void)document_.xmlDocument();
    }
    revision_ = document_.handle()->revision();
  }

  static const EditCase& edit() { return std::get<0>(GetParam()); }

  /// Make the change. This does not call \ref SVGDocument::xmlDocument.
  void applyEdit() {
    const SVGElement element = document_.querySelector("#e").value();
    xml::XMLDocument xmlDocument =
        xml::internal::EnsureXMLDocumentFromRegistry(document_.handle()->sharedRegistry());
    edit().edit(xml::XMLNode::TryCast(element.entityHandle()).value(), xmlDocument);
  }

private:
  SVGDocument open() {
    if (std::get<1>(GetParam()) != Setup::WithView) {
      return ParseSvg(edit().content);
    }
    view_.emplace(OpenView(edit().content));
    return view_->document();
  }

  std::optional<source::SourceView> view_;

protected:
  SVGDocument expected_;
  SVGDocument document_;
  std::uint64_t revision_ = 0;
};

TEST_P(XmlNodeEditTest, UpdatesTheSvgState) {
  applyEdit();

  DocumentParityOptions options;
  options.checkNodePositions = false;
  const ParityReport report = CompareDocumentsParity(document_, expected_, revision_, options);
  EXPECT_THAT(report.mismatches, IsEmpty()) << report;
}

TEST_P(XmlNodeEditTest, UpdatesTheSelectors) {
  applyEdit();

  for (const std::string& selector : edit().matching) {
    EXPECT_THAT(document_.querySelector(selector), Ne(std::nullopt)) << selector;
  }
  for (const std::string& selector : edit().notMatching) {
    EXPECT_THAT(document_.querySelector(selector), Eq(std::nullopt)) << selector;
  }
}

TEST_P(XmlNodeEditTest, UpdatesThePicture) {
  applyEdit();

  editor::tests::CompareBitmapToBitmap(
      RenderDocumentWithActiveBackend(document_), RenderDocumentWithActiveBackend(expected_),
      "xml-node-edit-" + edit().name, editor::tests::PixelmatchIdentityParams());
}

/// The cases have different pictures, so the comparison above can fail.
TEST_P(XmlNodeEditTest, HasAVisibleEffect) {
  if (edit().content.starts_with("<text") &&
      !ActiveRendererSupportsFeature(RendererBackendFeature::Text)) {
    GTEST_SKIP() << "This backend does not draw text.";
  }
  SVGDocument original = ParseSvg(edit().content);
  const RendererBitmap before = RenderDocumentWithActiveBackend(original);
  const RendererBitmap after = RenderDocumentWithActiveBackend(expected_);
  EXPECT_THAT(before.pixels == after.pixels, testing::IsFalse());
}

std::string EditName(const testing::TestParamInfo<EditParam>& info) {
  return std::get<0>(info.param).name + "_" + SetupName(std::get<1>(info.param)) +
         (std::get<2>(info.param) ? "_AfterDrawing" : "_BeforeDrawing");
}

INSTANTIATE_TEST_SUITE_P(Edits, XmlNodeEditTest,
                         testing::Combine(testing::ValuesIn(EditCases()),
                                          testing::Values(Setup::WithView, Setup::WithoutView,
                                                          Setup::AfterXmlDocument),
                                          testing::Bool()),
                         EditName);

struct AppliedOnceCase {
  std::string name;
  source::TextEdit edit;
  source::TextEdit undo;

  friend std::ostream& operator<<(std::ostream& os, const AppliedOnceCase& param) {
    return os << param.name;
  }
};

constexpr std::string_view kElementWithAttributes =
    "<rect id=\"e\" class=\"a\" width=\"5\" style=\"fill:red\"/>";

class SourceEditAppliesOnceTest : public testing::TestWithParam<AppliedOnceCase> {};

/// Each changed attribute is applied, and only once.
TEST_P(SourceEditAppliesOnceTest, ForEachAttribute) {
  source::SourceView view = OpenView(kElementWithAttributes);
  const std::uint64_t revision = view.document().handle()->revision();
  const auto counts = source::CountAttributeChanges(view.document());

  EXPECT_THAT(source::ApplyToPane(view, GetParam().edit), source::IsAccepted());

  EXPECT_THAT(*counts, Each(Pair(testing::_, Le(1))));
  EXPECT_THAT(source::DifferencesFromFreshParse(view, revision), testing::IsEmpty());
}

/// An edit that is done and undone again and again does not use up the budget for parsed values.
TEST_P(SourceEditAppliesOnceTest, KeepsTheBudgetInEveryRound) {
  source::SourceView view = OpenView(kElementWithAttributes);
  const auto applyRound = [&view] {
    EXPECT_THAT(source::ApplyToPane(view, GetParam().edit), source::IsAccepted());
    EXPECT_THAT(source::ApplyToPane(view, GetParam().undo), source::IsAccepted());
  };

  applyRound();
  const std::size_t bytes = source::BytesOfParsedValues(view.document());
  for (int i = 0; i < 10; ++i) {
    applyRound();
  }

  EXPECT_THAT(source::BytesOfParsedValues(view.document()), Eq(bytes));
}

INSTANTIATE_TEST_SUITE_P(
    Edits, SourceEditAppliesOnceTest,
    testing::Values(
        AppliedOnceCase{
            "ChangedAttribute", {"width=\"5\"", "width=\"15\""}, {"width=\"15\"", "width=\"5\""}},
        AppliedOnceCase{"SeveralAttributes",
                        {"id=\"e\" class=\"a\" width=\"5\" style=\"fill:red\"",
                         "id=\"n\" class=\"b\" width=\"15\" style=\"fill:blue\" height=\"9\""},
                        {"id=\"n\" class=\"b\" width=\"15\" style=\"fill:blue\" height=\"9\"",
                         "id=\"e\" class=\"a\" width=\"5\" style=\"fill:red\""}},
        AppliedOnceCase{"RemovedAttributes",
                        {" class=\"a\" width=\"5\"", ""},
                        {" style=", " class=\"a\" width=\"5\" style="}},
        AppliedOnceCase{"NewElement",
                        {"/></svg>", "/><circle id=\"n\" r=\"4\"/></svg>"},
                        {"<circle id=\"n\" r=\"4\"/>", ""}},
        AppliedOnceCase{"RenamedElement", {"<rect", "<circle"}, {"<circle", "<rect"}}),
    [](const testing::TestParamInfo<AppliedOnceCase>& info) { return info.param.name; });

struct DrawnCase {
  std::string name;
  std::string content;
  source::TextEdit edit;

  friend std::ostream& operator<<(std::ostream& os, const DrawnCase& param) {
    return os << param.name;
  }
};

class SourceEditAfterDrawingTest : public testing::TestWithParam<DrawnCase> {};

/// Nothing that was computed for the first picture stays in the second one.
TEST_P(SourceEditAfterDrawingTest, UpdatesThePicture) {
  const DrawnCase& param = GetParam();
  source::SourceView view = OpenView(param.content);
  const RendererBitmap before = RenderDocumentWithActiveBackend(view.document());

  EXPECT_THAT(source::ApplyToPane(view, param.edit), source::IsAccepted());

  SVGDocument expected = ParseSvg(source::ApplyToText(param.content, param.edit));
  const RendererBitmap picture = RenderDocumentWithActiveBackend(expected);
  editor::tests::CompareBitmapToBitmap(RenderDocumentWithActiveBackend(view.document()), picture,
                                       "source-edit-after-drawing-" + param.name,
                                       editor::tests::PixelmatchIdentityParams());
  if (!param.content.starts_with("<text") ||
      ActiveRendererSupportsFeature(RendererBackendFeature::Text)) {
    EXPECT_THAT(before.pixels == picture.pixels, testing::IsFalse());
  }
}

INSTANTIATE_TEST_SUITE_P(
    Edits, SourceEditAfterDrawingTest,
    testing::Values(DrawnCase{"TextInSpan",
                              "<text y=\"12\" font-size=\"8\">a<tspan>two</tspan>b</text>",
                              {"two", "W"}},
                    DrawnCase{"PositionOfSpan",
                              "<text y=\"12\" font-size=\"8\">a<tspan dx=\"1\">b</tspan>c</text>",
                              {"dx=\"1\"", "dx=\"5\""}},
                    DrawnCase{"RemovedSpan",
                              "<text y=\"12\" font-size=\"8\">a<tspan>two</tspan>b</text>",
                              {"<tspan>two</tspan>", ""}},
                    DrawnCase{
                        "UsedShape",
                        "<defs><rect id=\"r\" width=\"5\" height=\"9\"/></defs><use href=\"#r\"/>",
                        {"width=\"5\"", "width=\"15\""}},
                    DrawnCase{"GradientStop",
                              "<linearGradient id=\"g\"><stop stop-color=\"red\"/></linearGradient>"
                              "<rect width=\"9\" height=\"9\" fill=\"url(#g)\"/>",
                              {"red", "blue"}}),
    [](const testing::TestParamInfo<DrawnCase>& info) { return info.param.name; });

struct AnimatedCase {
  std::string name;
  std::string animated;
  std::string result;  ///< The same picture without animation.

  friend std::ostream& operator<<(std::ostream& os, const AnimatedCase& param) {
    return os << param.name;
  }
};

class AnimationWithASourceTest : public testing::TestWithParam<AnimatedCase> {};

/// An animation changes the picture, but neither the attributes nor the source.
TEST_P(AnimationWithASourceTest, KeepsTheSource) {
  source::SourceView view = OpenView(GetParam().animated);
  const source::ViewState before = source::StateOf(view);
  SVGDocument expected = ParseSvg(GetParam().result);

  view.document().setTime(1);

  editor::tests::CompareBitmapToBitmap(
      RenderDocumentWithActiveBackend(view.document()), RenderDocumentWithActiveBackend(expected),
      "animation-with-a-source-" + GetParam().name, editor::tests::PixelmatchIdentityParams());
  EXPECT_THAT(view.sourceText(), Eq(before.sourceText));
  EXPECT_THAT(view.paneText(), Eq(before.paneText));
  EXPECT_THAT(source::DescribeRanges(view), Eq(before.ranges));
}

INSTANTIATE_TEST_SUITE_P(
    Attributes, AnimationWithASourceTest,
    testing::Values(
        AnimatedCase{"Length",
                     "<rect width=\"5\" height=\"9\"><set attributeName=\"width\" to=\"15\" "
                     "begin=\"0s\" dur=\"9s\"/></rect>",
                     "<rect width=\"15\" height=\"9\"/>"},
        AnimatedCase{"Paint",
                     "<rect width=\"9\" height=\"9\" fill=\"red\"><set attributeName=\"fill\" "
                     "to=\"blue\" begin=\"0s\" dur=\"9s\"/></rect>",
                     "<rect width=\"9\" height=\"9\" fill=\"blue\"/>"},
        AnimatedCase{"Path",
                     "<path d=\"M0 0H4V9H0z\"><set attributeName=\"d\" to=\"M0 0H14V9H0z\" "
                     "begin=\"0s\" dur=\"9s\"/></path>",
                     "<path d=\"M0 0H14V9H0z\"/>"}),
    [](const testing::TestParamInfo<AnimatedCase>& info) { return info.param.name; });

/// Gives the same SVG file for the URL `external.svg`, and nothing for others.
class ExternalFileLoader final : public ResourceLoaderInterface {
public:
  explicit ExternalFileLoader(std::string file) : file_(std::move(file)) {}

  std::variant<std::vector<uint8_t>, ResourceLoaderError> fetchExternalResource(
      std::string_view url) override {
    if (url != "external.svg") {
      return ResourceLoaderError::NotFound;
    }
    return std::vector<uint8_t>(file_.begin(), file_.end());
  }

private:
  std::string file_;
};

struct ExternalUseCase {
  std::string name;
  std::string content;
  std::string file;    ///< Content of `external.svg`.
  std::string result;  ///< The same picture without another file.

  friend std::ostream& operator<<(std::ostream& os, const ExternalUseCase& param) {
    return os << param.name;
  }
};

class ExternalUseWithASourceTest : public testing::TestWithParam<ExternalUseCase> {};

/// The elements of the other file are drawn, but they are neither in the source nor in the way of
/// later edits.
TEST_P(ExternalUseWithASourceTest, KeepsTheSource) {
  SVGDocument::Settings settings;
  settings.resourceLoader = std::make_unique<ExternalFileLoader>(source::InSvg(GetParam().file));
  source::SourceView view =
      source::OpenView(source::InSvg(GetParam().content), /*options=*/{}, std::move(settings));
  const source::ViewState before = source::StateOf(view);
  SVGDocument expected = ParseSvg(GetParam().result);

  editor::tests::CompareBitmapToBitmap(
      RenderDocumentWithActiveBackend(view.document()), RenderDocumentWithActiveBackend(expected),
      "external-use-with-a-source-" + GetParam().name, editor::tests::PixelmatchIdentityParams());
  EXPECT_THAT(view.sourceText(), Eq(before.sourceText));
  EXPECT_THAT(view.paneText(), Eq(before.paneText));
  EXPECT_THAT(source::DescribeRanges(view), Eq(before.ranges));

  EXPECT_THAT(source::ApplyToPane(view, {"id=\"u\"", "id=\"v\""}), source::IsAccepted());
  EXPECT_THAT(source::DescribeRanges(view), Eq(before.ranges));
}

INSTANTIATE_TEST_SUITE_P(
    Files, ExternalUseWithASourceTest,
    testing::Values(
        ExternalUseCase{"InheritedFill", "<use id=\"u\" href=\"external.svg#r\" fill=\"blue\"/>",
                        "<rect id=\"r\" width=\"9\" height=\"9\"/>",
                        "<rect width=\"9\" height=\"9\" fill=\"blue\"/>"},
        ExternalUseCase{"TwoUsesOfAGroup",
                        "<use id=\"u\" href=\"external.svg#g\"/>"
                        "<use href=\"external.svg#g\" x=\"10\"/>",
                        "<g id=\"g\"><rect width=\"4\" height=\"9\" fill=\"lime\"/></g>",
                        "<rect width=\"4\" height=\"9\" fill=\"lime\"/>"
                        "<rect x=\"10\" width=\"4\" height=\"9\" fill=\"lime\"/>"},
        ExternalUseCase{"StyledByTheFile", "<use id=\"u\" href=\"external.svg#r\"/>",
                        "<style>rect{fill:red}</style><rect id=\"r\" width=\"9\" height=\"9\"/>",
                        "<rect width=\"9\" height=\"9\" fill=\"red\"/>"}),
    [](const testing::TestParamInfo<ExternalUseCase>& info) { return info.param.name; });

/// Text that is removed in the source is not drawn, as with a change of the node.
TEST(XmlNodeEdits, TextRemovedInTheSourceIsNotDrawn) {
  source::SourceView view = OpenView("<text y=\"12\" font-size=\"8\">One</text>");
  SVGDocument expected = ParseSvg("<text y=\"12\" font-size=\"8\"></text>");
  EXPECT_THAT(source::ApplyToPane(view, {"One", ""}), source::IsAccepted());
  editor::tests::CompareBitmapToBitmap(
      RenderDocumentWithActiveBackend(view.document()), RenderDocumentWithActiveBackend(expected),
      "text-removed-in-source", editor::tests::PixelmatchIdentityParams());
}

/// A document without SVG has only names, values and text.
TEST(XmlNodeEdits, ChangeAPlainXmlDocument) {
  auto parsed = xml::XMLParser::Parse("<rect id=\"e\" width=\"5\">One</rect>");
  ASSERT_FALSE(parsed.hasError());
  xml::XMLDocument document = std::move(parsed.result());
  xml::XMLNode element = document.root().firstChild().value();

  element.setAttribute("width", "not a number");
  element.removeAttribute("id");
  element.firstChild()->setValue("Two");
  element.appendChild(xml::XMLNode::CreateDataNode(document, " words"));

  EXPECT_THAT(element.getAttribute("width"), Optional(Eq("not a number")));
  EXPECT_THAT(element.getAttribute("id"), Eq(std::nullopt));
  EXPECT_THAT(element.firstChild()->value(), Optional(Eq("Two")));
  EXPECT_THAT(element.lastChild()->value(), Optional(Eq(" words")));
  element.removeChild(element.firstChild().value());
  EXPECT_THAT(element.firstChild()->value(), Optional(Eq(" words")));
}

}  // namespace
}  // namespace donner::svg::tests
