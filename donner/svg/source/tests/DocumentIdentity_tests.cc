/// @file
/// What stays the same when the source of a document changes: the document, its elements and its
/// settings.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <ostream>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include "donner/base/xml/XMLNode.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/components/DocumentResourceFamilyBudget.h"
#include "donner/svg/components/resources/ResourceManagerContext.h"
#include "donner/svg/core/ProcessingMode.h"
#include "donner/svg/properties/PropertyRegistry.h"
#include "donner/svg/resources/ResourceLoaderInterface.h"
#include "donner/svg/source/SourceView.h"
#include "donner/svg/source/tests/SourceViewTestUtils.h"

namespace donner::svg::source {
namespace {

using testing::Contains;
using testing::ElementsAre;
using testing::Eq;
using testing::IsEmpty;
using testing::Le;
using testing::Optional;

std::string CaseName(const auto& info) {
  return info.param.name;
}

struct PlaceCase {
  std::string name;
  TextEdit edit;

  friend std::ostream& operator<<(std::ostream& os, const PlaceCase& param) {
    return os << param.name;
  }
};

struct PrologCase {
  std::string name;
  std::string prolog;

  friend std::ostream& operator<<(std::ostream& os, const PrologCase& param) {
    return os << param.name;
  }
};

/// Many elements that no edit of these tests touches.
std::string ManyElements() {
  std::string elements;
  for (int i = 0; i < 400; ++i) {
    elements += "<path class=\"c\"/>";
  }
  return elements;
}

/// \p prolog, then a document with many elements.
std::string LargeSource(const std::string& prolog) {
  return prolog + "<!--start--><svg xmlns=\"http://www.w3.org/2000/svg\" width=\"100\">" +
         "<rect id=\"r\" x=\"1\"/><text id=\"t\">hi</text><g id=\"many\">" + ManyElements() +
         "</g></svg><!--end-->";
}

class EditKeepsDocumentTest
    : public testing::TestWithParam<std::tuple<PrologCase, PlaceCase, bool>> {};

/// Only the changed part is read, and all other elements stay, wherever the edit is. While the user
/// types, the editor lets everything that needs more wait for a pause.
TEST_P(EditKeepsDocumentTest, AndReadsOnlyTheChangedPart) {
  const auto& [prolog, place, whileTyping] = GetParam();
  SourceView view = OpenView(LargeSource(prolog.prolog));
  const SVGElement root = view.document().svgElement();
  const SVGElement many = view.document().querySelector("#many").value();
  const SVGElement last = many.lastChild().value();
  const std::uint64_t revision = view.document().handle()->revision();
  view.resetBytesReadForTesting();

  EXPECT_THAT(ApplyToPane(view, place.edit, whileTyping), IsAccepted());

  EXPECT_THAT(view.bytesReadForTesting(), Le(2000u));
  EXPECT_THAT(view.document().svgElement(), IsElement(root));
  EXPECT_THAT(view.document().querySelector("#many"), Optional(IsElement(many)));
  EXPECT_THAT(view.document().querySelector("#many")->lastChild(), Optional(IsElement(last)));
  EXPECT_THAT(DifferencesAfterSourceEdits(view, revision), IsEmpty());
}

std::string PlaceName(const testing::TestParamInfo<std::tuple<PrologCase, PlaceCase, bool>>& info) {
  return std::get<0>(info.param).name + "_" + std::get<1>(info.param).name +
         (std::get<2>(info.param) ? "_WhileTyping" : "_AtOnce");
}

INSTANTIATE_TEST_SUITE_P(
    Places, EditKeepsDocumentTest,
    testing::Combine(
        testing::Values(PrologCase{"NoDoctype", ""},
                        PrologCase{"Doctype", "<!DOCTYPE svg [<!ENTITY e \"f\">]>"}),
        testing::Values(
            PlaceCase{"RootAttribute", {"width=\"100\"", "width=\"200\""}},
            PlaceCase{"NewRootAttribute", {"width=\"100\"", "width=\"100\" height=\"50\""}},
            PlaceCase{"RootClosingTag", {"</svg>", "</svg >"}},
            PlaceCase{"CommentBeforeTheRoot", {"<!--start-->", "<!--begin-->"}},
            PlaceCase{"CommentBehindTheRoot", {"<!--end-->", "<!--end-->\n"}},
            PlaceCase{"Attribute", {"x=\"1\"", "x=\"2\""}}, PlaceCase{"Text", {"hi", "hello"}},
            PlaceCase{"NewElement", {"<rect", "<circle/><rect"}}),
        testing::Bool()),
    PlaceName);

struct DraftCase {
  std::string name;
  TextEdit typed;
  TextEdit repaired;

  friend std::ostream& operator<<(std::ostream& os, const DraftCase& param) {
    return os << param.name;
  }
};

class DraftKeepsDocumentTest : public testing::TestWithParam<DraftCase> {};

/// Neither text that is not valid nor its repair replaces the document.
TEST_P(DraftKeepsDocumentTest, WhenTypedAndWhenRepaired) {
  SourceView view = OpenView(LargeSource(""));
  const SVGElement many = view.document().querySelector("#many").value();

  EXPECT_THAT(ApplyToPane(view, GetParam().typed), IsSyntaxDraft());
  EXPECT_THAT(view.document().querySelector("#many"), Optional(IsElement(many)));

  EXPECT_THAT(ApplyToPane(view, GetParam().repaired), IsAccepted());
  EXPECT_THAT(view.document().querySelector("#many"), Optional(IsElement(many)));
}

INSTANTIATE_TEST_SUITE_P(
    Drafts, DraftKeepsDocumentTest,
    testing::Values(DraftCase{"ElementWithoutEnd", {"<rect", "<b><rect"}, {"<b><rect", "<rect"}},
                    DraftCase{"QuoteInTheRootTag",
                              {"width=\"100\"", "width=\"100"},
                              {"width=\"100", "width=\"100\""}},
                    DraftCase{"RootWithoutEnd", {"</svg>", ""}, {"<!--end-->", "</svg><!--end-->"}},
                    DraftCase{"CommentBeforeTheRoot",
                              {"<!--start-->", "<!--start"},
                              {"<!--start", "<!--start-->"}}),
    CaseName<testing::TestParamInfo<DraftCase>>);

/// Records what a document asks for.
class RecordingLoader final : public ResourceLoaderInterface {
public:
  explicit RecordingLoader(std::shared_ptr<std::vector<std::string>> requests)
      : requests_(std::move(requests)) {}

  std::variant<std::vector<uint8_t>, ResourceLoaderError> fetchExternalResource(
      std::string_view url) override {
    requests_->emplace_back(url);
    return ResourceLoaderError::NotFound;
  }

private:
  std::shared_ptr<std::vector<std::string>> requests_;
};

constexpr std::string_view kDoctype = "<!DOCTYPE svg [<!ENTITY e \"f\">]>";

/// Change the value of an entity. It can change every part of the file, so the whole file is read,
/// but the document stays the same.
void EditTheEntity(SourceView& view) {
  const DocumentState* const state = view.document().handle().get();
  const SVGElement root = view.document().svgElement();
  EXPECT_THAT(ApplyToPane(view, {"\"f\"", "\"g\""}), IsAccepted());
  EXPECT_THAT(view.document().handle().get(), Eq(state));
  EXPECT_THAT(view.document().svgElement(), IsElement(root));
  EXPECT_THAT(DifferencesInNodes(view), IsEmpty());
}

TEST(DocumentSettings, KeepTheProcessingModeWhenTheWholeFileIsRead) {
  SVGDocument::Settings settings;
  settings.processingMode = ProcessingMode::SecureStatic;
  SourceView view =
      OpenView(std::string(kDoctype) + InSvg("<a class=\"&e;\"/>"), {}, std::move(settings));
  EXPECT_THAT(
      view.document().registry().ctx().get<components::ResourceManagerContext>().processingMode(),
      Eq(ProcessingMode::SecureStatic));
  EditTheEntity(view);
  EXPECT_THAT(
      view.document().registry().ctx().get<components::ResourceManagerContext>().processingMode(),
      Eq(ProcessingMode::SecureStatic));
}

TEST(DocumentSettings, KeepTheResourceLoaderWhenTheWholeFileIsRead) {
  const auto requests = std::make_shared<std::vector<std::string>>();
  SVGDocument::Settings settings;
  settings.resourceLoader = std::make_unique<RecordingLoader>(requests);
  SourceView view =
      OpenView(std::string(kDoctype) + InSvg("<style>@import url(\"a.css\");</style>"), {},
               std::move(settings));
  (void)view.document().preflightFontResourcesForElement(view.document().svgElement());
  EXPECT_THAT(*requests, Contains("a.css"));
  EditTheEntity(view);
  // The document stays the same, so it does not ask for the first file again.
  EXPECT_THAT(ApplyToPane(view, {"a.css", "b.css"}), IsAccepted());
  (void)view.document().preflightFontResourcesForElement(view.document().svgElement());
  EXPECT_THAT(*requests, ElementsAre("a.css", "b.css"));
}

TEST(DocumentSettings, KeepTheUserAgentStylesheetWhenTheWholeFileIsRead) {
  SVGDocument::Settings settings;
  settings.userAgentStylesheet =
      "@namespace url(http://www.w3.org/2000/svg);\nrect { opacity: 0.25; }\n";
  SourceView view =
      OpenView(std::string(kDoctype) + InSvg("<rect id=\"r\"/>"), {}, std::move(settings));
  EXPECT_THAT(view.document().querySelector("#r")->getComputedStyle().opacity.get(),
              Optional(0.25));
  EditTheEntity(view);
  EXPECT_THAT(view.document().querySelector("#r")->getComputedStyle().opacity.get(),
              Optional(0.25));
}

TEST(DocumentSettings, KeepTheResourceBudgetWhenTheWholeFileIsRead) {
  const auto budget = std::make_shared<components::DocumentResourceFamilyBudget>();
  SVGDocument::Settings settings;
  settings.resourceFamilyBudget = budget;
  SourceView view = OpenView(std::string(kDoctype) + InSvg("<a/>"), {}, std::move(settings));
  EXPECT_THAT(
      view.document().registry().ctx().get<components::DocumentResourceFamilyContext>().budget,
      Eq(budget));
  EditTheEntity(view);
  EXPECT_THAT(
      view.document().registry().ctx().get<components::DocumentResourceFamilyContext>().budget,
      Eq(budget));
}

struct DataCase {
  std::string name;
  std::string before;
  std::string after;

  friend std::ostream& operator<<(std::ostream& os, const DataCase& param) {
    return os << param.name;
  }
};

class SetValueOfDataNodeTest : public testing::TestWithParam<DataCase> {};

/// The kind of a node stays the same when its value changes, in the tree and in the source.
TEST_P(SetValueOfDataNodeTest, KeepsTheMarkup) {
  SourceView view = OpenView(InSvg("<text id=\"t\">" + GetParam().before + "</text>"));
  const SVGElement text = view.document().querySelector("#t").value();
  xml::XMLNode node = xml::XMLNode::TryCast(text.entityHandle())->firstChild().value();
  const xml::XMLNode::Type type = node.type();
  const std::uint64_t revision = view.document().handle()->revision();

  node.setValue("b < c");

  EXPECT_THAT(node.type(), Eq(type));
  EXPECT_THAT(node.value(), Optional(Eq("b < c")));
  EXPECT_THAT(view.sourceText(), Eq(InSvg("<text id=\"t\">" + GetParam().after + "</text>")));
  EXPECT_THAT(DifferencesFromFreshParse(view, revision), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(Nodes, SetValueOfDataNodeTest,
                         testing::Values(DataCase{"Text", "a", "b &lt; c"},
                                         DataCase{"CData", "<![CDATA[a]]>", "<![CDATA[b < c]]>"},
                                         DataCase{"Comment", "<!--a-->", "<!--b < c-->"},
                                         DataCase{"ProcessingInstruction", "<?p a?>",
                                                  "<?p b < c?>"}),
                         CaseName<testing::TestParamInfo<DataCase>>);

struct RefusedValueCase {
  std::string name;
  std::string content;
  std::string value;

  friend std::ostream& operator<<(std::ostream& os, const RefusedValueCase& param) {
    return os << param.name;
  }
};

class RefusedValueOfDataNodeTest : public testing::TestWithParam<RefusedValueCase> {};

/// A value that would end the node early cannot be written, so nothing changes.
TEST_P(RefusedValueOfDataNodeTest, ChangesNothing) {
  SourceView view = OpenView(InSvg("<text id=\"t\">" + GetParam().content + "</text>"));
  const SVGElement text = view.document().querySelector("#t").value();
  const ViewState before = StateOf(view);
  xml::XMLNode node = xml::XMLNode::TryCast(text.entityHandle())->firstChild().value();
  node.setValue(std::string_view(GetParam().value));
  EXPECT_THAT(node.value(), Optional(Eq("a")));
  EXPECT_THAT(StateOf(view), Eq(before));
}

INSTANTIATE_TEST_SUITE_P(Nodes, RefusedValueOfDataNodeTest,
                         testing::Values(RefusedValueCase{"EndOfComment", "<!--a-->", "b--><c/>"},
                                         RefusedValueCase{"EndOfInstruction", "<?p a?>",
                                                          "b?><c/>"}),
                         CaseName<testing::TestParamInfo<RefusedValueCase>>);

}  // namespace
}  // namespace donner::svg::source
