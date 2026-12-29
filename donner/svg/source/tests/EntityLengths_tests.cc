/// @file
/// Positions and edits in documents where a reference has no node, or where the value of an entity
/// looks like the end of the document type declaration.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

#include "donner/base/FileOffset.h"
#include "donner/base/xml/XMLDocument.h"
#include "donner/base/xml/XMLNode.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/source/SourceView.h"
#include "donner/svg/source/tests/SourceViewTestUtils.h"

namespace donner::svg::source {
namespace {

using testing::Eq;
using testing::IsEmpty;
using testing::Optional;

constexpr std::string_view kElement = "<a id=\"x\" fill=\"red\"/>";

/// A document with the entity `n`, whose content holds \ref kElement.
struct EntityCase {
  std::string name;
  std::string declarations;
  std::string content;
  /// Edits before the one of \ref kElement.
  std::vector<TextEdit> edits = {};

  friend std::ostream& operator<<(std::ostream& os, const EntityCase& param) {
    return os << param.name;
  }
};

std::string SourceOf(const EntityCase& param) {
  return "<!DOCTYPE svg [" + param.declarations + "]>" + InSvg(param.content);
}

/// The text of \p view at the position of \p node.
std::optional<std::string> TextAt(const SourceView& view, const xml::XMLNode& node) {
  const std::optional<SourceRange> range = node.getNodeLocation();
  if (!range) {
    return std::nullopt;
  }
  const std::size_t start = range->start.offset.value();
  return std::string(view.sourceText().substr(start, range->end.offset.value() - start));
}

class EntityLengthsTest : public testing::TestWithParam<EntityCase> {};

TEST_P(EntityLengthsTest, ElementHasItsPosition) {
  const SourceView view = OpenView(SourceOf(GetParam()));
  SVGDocument document = view.document();
  const SVGElement element = document.querySelector("#x").value();
  EXPECT_THAT(TextAt(view, xml::XMLNode::TryCast(element.entityHandle()).value()),
              Optional(Eq(kElement)));
}

/// The document of the view stays the same, also after an edit of the text with the reference.
TEST_P(EntityLengthsTest, EditsKeepTheElement) {
  SourceView view = OpenView(SourceOf(GetParam()));
  const SVGElement element = view.document().querySelector("#x").value();
  std::vector<TextEdit> edits = GetParam().edits;
  edits.push_back({"fill=\"red\"", "fill=\"blue\""});
  for (const TextEdit& edit : edits) {
    SCOPED_TRACE(edit.needle + " -> " + edit.replacement);
    const std::string expected = ApplyToText(std::string(view.sourceText()), edit);
    EXPECT_THAT(ApplyToPane(view, edit), IsAccepted());
    EXPECT_THAT(view.sourceText(), Eq(expected));
    EXPECT_THAT(view.document().querySelector("#x"), Optional(IsElement(element)));
    EXPECT_THAT(DifferencesAfterSourceEdits(view, 0), IsEmpty());
  }
  EXPECT_THAT(element.getAttribute("fill"), Optional(Eq("blue")));
}

std::string CaseName(const testing::TestParamInfo<EntityCase>& info) {
  return info.param.name;
}

INSTANTIATE_TEST_SUITE_P(
    EmptyEntity, EntityLengthsTest,
    testing::Values(
        EntityCase{"InFrontOfAnElement", "<!ENTITY n \"\">", "&n;" + std::string(kElement)},
        EntityCase{"BehindAnElement", "<!ENTITY n \"\">", std::string(kElement) + "&n;"},
        EntityCase{"TwoReferences", "<!ENTITY n \"\">", "&n;&n;" + std::string(kElement)},
        EntityCase{"InFrontOfAComment", "<!ENTITY n \"\">", "&n;<!--c-->" + std::string(kElement)},
        EntityCase{"InFrontOfText", "<!ENTITY n \"\">", "<b/>&n;text" + std::string(kElement)},
        EntityCase{"Nested", "<!ENTITY m \"\"><!ENTITY n \"&m;\">", "&n;" + std::string(kElement)},
        EntityCase{"OnlyContent",
                   "<!ENTITY n \"\">",
                   "<g>&n;</g>" + std::string(kElement),
                   {{"<g>", "<g class=\"c\">"}, {"&n;</g>", "&n;<b/></g>"}, {"&n;", ""}}},
        EntityCase{"AtTheEndOfAGroup",
                   "<!ENTITY n \"\">",
                   "<g><b/>&n;</g>&n;" + std::string(kElement),
                   {{"&n;</g>", "&n;&n;</g>"}, {"<b/>", "<b/>text"}, {"</g>&n;", "</g>"}}}),
    CaseName);

INSTANTIATE_TEST_SUITE_P(
    EntityWithElementAndText, EntityLengthsTest,
    testing::Values(EntityCase{"OnlyContent",
                               "<!ENTITY n \"<b/>text\">",
                               "<g>&n;</g>" + std::string(kElement),
                               {{"</g>", "<c/></g>"}}},
                    EntityCase{"InFrontOfText",
                               "<!ENTITY n \"<b/>text\">",
                               "<g>&n;more</g>" + std::string(kElement),
                               {{"more", "words"}, {"</g>", "<c/></g>"}}},
                    EntityCase{"TextFirst",
                               "<!ENTITY n \"text<b/>\">",
                               "<g>&n;</g>" + std::string(kElement),
                               {{"</g>", "<c/></g>"}, {"&n;<c/>", "&n; more<c/>"}}},
                    EntityCase{"TextFirstAndTextBehind",
                               "<!ENTITY n \"text<b/>\">",
                               "<g>&n;\r\nmore &amp; more<c/>&n;end</g>" + std::string(kElement),
                               {{"end", "END"}, {"more<", "less<"}}},
                    EntityCase{
                        "BetweenTexts",
                        "<!ENTITY n \"in<b/>side\">",
                        "<g>one &n; two</g>" + std::string(kElement),
                        {{"one", "three"}, {"two", "four"}, {"</g>", "<c/></g>"}, {"three ", ""}}},
                    EntityCase{"BehindAnEmptyReference", "<!ENTITY m \"\"><!ENTITY n \"<b/>text\">",
                               "<g><c/>&m;</g>&n;" + std::string(kElement)}),
    CaseName);

INSTANTIATE_TEST_SUITE_P(
    EntityWithMarkup, EntityLengthsTest,
    testing::Values(EntityCase{"OpeningBracket", "<!ENTITY n \"[\">", std::string(kElement)},
                    EntityCase{"ClosingBracket", "<!ENTITY n \"]\">", std::string(kElement)},
                    EntityCase{"EndOfTheDeclaration", "<!ENTITY n \"]>\">", std::string(kElement)}),
    CaseName);

/// The position of a comment between the declaration and the root element.
TEST(EntityLengths, CommentBehindADeclarationWithABracketHasItsPosition) {
  const SourceView view = OpenView("<!DOCTYPE svg [<!ENTITY n \"[\">]><!--c-->" + InSvg(kElement));
  const xml::XMLNode root = SVGDocument(view.document()).xmlDocument().root();
  std::vector<std::string> comments;
  for (std::optional<xml::XMLNode> child = root.firstChild(); child; child = child->nextSibling()) {
    if (child->type() == xml::XMLNode::Type::Comment) {
      comments.push_back(TextAt(view, *child).value_or("no position"));
    }
  }
  EXPECT_THAT(comments, testing::ElementsAre("<!--c-->"));
}

}  // namespace
}  // namespace donner::svg::source
