#include "donner/svg/SVGScriptElement.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <string>
#include <string_view>
#include <utility>

#include "donner/base/ParseWarningSink.h"
#include "donner/base/tests/DomErrorTestUtils.h"
#include "donner/base/tests/ParseResultTestUtils.h"
#include "donner/base/xml/XMLNode.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGSVGElement.h"
#include "donner/svg/parser/SVGParser.h"
#include "donner/svg/renderer/tests/RendererTestUtils.h"
#include "donner/svg/source/SourceView.h"
#include "donner/svg/tests/ParserTestUtils.h"

using testing::Eq;
using testing::IsEmpty;
using testing::Ne;
using testing::Optional;

namespace donner::svg {
namespace {

/// Parse \p contents as the children of a root element. Expects no error and no warning.
SVGDocument Parse(std::string_view contents) {
  const std::string source =
      R"(<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink">)" +
      std::string(contents) + "</svg>";
  ParseWarningSink warnings;
  ParseResult<SVGDocument> result = parser::SVGParser::ParseSVG(source, warnings);
  EXPECT_THAT(result, NoParseError());
  EXPECT_THAT(warnings.warnings(), IsEmpty());
  return std::move(result).result();
}

/// Like \ref Parse, with a view of the source.
source::SourceView OpenView(std::string_view contents) {
  Expected<source::SourceView, DomError> view = source::SourceView::Attach(Parse(contents));
  EXPECT_TRUE(view.has_value()) << view.error().message;
  return std::move(*view);
}

SVGScriptElement Script(const SVGDocument& document) {
  return SVGDocument(document).querySelector("script").value().cast<SVGScriptElement>();
}

}  // namespace

TEST(SVGScriptElementTests, KeepsItsText) {
  const SVGDocument document = Parse("<script>a = 1;<![CDATA[if (a < 2 && a) {}]]></script>");
  EXPECT_THAT(Script(document).type(), Eq(ElementType::Script));
  EXPECT_THAT(Script(document).textContent(), Eq("a = 1;if (a < 2 && a) {}"));
}

TEST(SVGScriptElementTests, KeepsTheLineBreaksAroundCData) {
  const SVGDocument document = Parse("<script>\n<![CDATA[a()]]>\n</script>");
  EXPECT_THAT(Script(document).textContent(), Eq("\na()\n"));
}

TEST(SVGScriptElementTests, SetTextContentEditsTheSource) {
  source::SourceView view = OpenView("<script>old()</script>");
  SVGDocument& document = view.document();
  EXPECT_THAT(Script(document).setTextContent("a < b"), Succeeds());
  EXPECT_THAT(Script(document).textContent(), Eq("a < b"));
  EXPECT_THAT(view.sourceText(), testing::HasSubstr("<script>a &lt; b</script>"));
}

TEST(SVGScriptElementTests, CreatedElementIsWrittenWithItsText) {
  source::SourceView view = OpenView("<g/>");
  SVGDocument& document = view.document();
  SVGScriptElement script = SVGScriptElement::Create(document);
  EXPECT_THAT(script.textContent(), Eq(""));
  EXPECT_THAT(script.setTextContent("run()"), Succeeds());
  document.svgElement().appendChild(script);

  EXPECT_THAT(Script(document).textContent(), Eq("run()"));
  EXPECT_THAT(view.sourceText(), testing::HasSubstr("<script>run()</script>"));
}

TEST(SVGScriptElementTests, SourceEditChangesTheText) {
  source::SourceView view = OpenView("<script>old()</script>");
  const SVGScriptElement script = Script(view.document());
  const std::size_t start = view.sourceText().find("old");
  EXPECT_TRUE(
      view.applyEdit(source::SourceEdit{.start = start, .end = start + 3, .replacement = "new"})
          .accepted);
  EXPECT_THAT(script.textContent(), Eq("new()"));
}

TEST(SVGScriptElementTests, RemovingCDataKeepsTheLineBreaksWithAndWithoutAView) {
  constexpr std::string_view kSource = "<script>\n  <![CDATA[a()]]>\n</script>";
  const auto removeCData = [](SVGDocument& document) {
    xml::XMLNode::TryCast(Script(document).entityHandle())->firstChild()->nextSibling()->remove();
    return Script(document).textContent();
  };
  SVGDocument document = Parse(kSource);
  EXPECT_THAT(removeCData(document), Eq("\n  \n"));
  source::SourceView view = OpenView(kSource);
  EXPECT_THAT(removeCData(view.document()), Eq("\n  \n"));
}

TEST(SVGScriptElementTests, CloneHasTheText) {
  SVGDocument document = Parse(R"(<script type="module">run()</script>)");
  const SVGElement copy = Script(document).cloneNode(/*deep=*/true);
  EXPECT_THAT(copy.textContent(), Eq("run()"));
  EXPECT_THAT(copy.cast<SVGScriptElement>().scriptType(), Eq("module"));
}

TEST(SVGScriptElementTests, Type) {
  const SVGDocument document = Parse("<script/>");
  SVGScriptElement script = Script(document);
  EXPECT_THAT(script.scriptType(), Eq(""));
  script.setType("text/javascript");
  EXPECT_THAT(script.scriptType(), Eq("text/javascript"));
  EXPECT_THAT(script.getAttribute("type"), Optional(Eq("text/javascript")));
}

TEST(SVGScriptElementTests, HrefPrefersTheAttributeWithoutPrefix) {
  EXPECT_THAT(Script(Parse("<script/>")).href(), Eq(std::nullopt));
  EXPECT_THAT(Script(Parse(R"(<script xlink:href="old.js"/>)")).href(), Optional(Eq("old.js")));

  const SVGDocument document = Parse(R"(<script xlink:href="old.js" href="new.js"/>)");
  SVGScriptElement script = Script(document);
  EXPECT_THAT(script.href(), Optional(Eq("new.js")));

  script.setHref("other.js");
  EXPECT_THAT(script.href(), Optional(Eq("other.js")));
  script.setHref(std::nullopt);
  EXPECT_THAT(script.href(), Eq(std::nullopt));
}

/// Neither the text nor a shape in the element is drawn, also if the document asks for it.
TEST(SVGScriptElementTests, IsNeverRendered) {
  constexpr std::string_view kShape = R"(<rect x="4" y="4" width="8" height="8" fill="black"/>)";
  const auto render = [](std::string_view contents) {
    return RendererTestUtils::renderToAsciiImage(contents).generated;
  };
  EXPECT_THAT(
      render(std::string(kShape) +
             R"(<script style="display: inline">run()<circle r="16" fill="black"/></script>)"),
      Eq(render(kShape)));
  EXPECT_THAT(render(kShape), Ne(render("")));
}

}  // namespace donner::svg
