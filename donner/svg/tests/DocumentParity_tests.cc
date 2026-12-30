/// @file
/// Document parity tests verifying that an edited SVGDocument backed by SourceView matches a
/// fresh parse of its source across tree structure, text content, typed SVG state, and document
/// revision.

#include <gmock/gmock.h>
#include <gtest/gtest-spi.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "donner/base/DomError.h"
#include "donner/base/Length.h"
#include "donner/base/ParseWarningSink.h"
#include "donner/base/Transform.h"
#include "donner/base/tests/DomErrorTestUtils.h"
#include "donner/base/xml/XMLDocument.h"
#include "donner/base/xml/XMLNode.h"
#include "donner/base/xml/XMLParser.h"
#include "donner/base/xml/XMLWriter.h"
#include "donner/editor/tests/BitmapGoldenCompare.h"
#include "donner/svg/AllSVGElements.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/components/DescriptiveTextComponent.h"
#include "donner/svg/components/filter/FilterPrimitiveComponent.h"
#include "donner/svg/components/shape/RectComponent.h"
#include "donner/svg/parser/SVGParser.h"
#include "donner/svg/renderer/tests/RendererTestUtils.h"
#include "donner/svg/source/SourceView.h"
#include "donner/svg/tests/DocumentParityCheck.h"

namespace donner::svg::tests {
namespace {

using testing::Eq;
using testing::HasSubstr;
using testing::IsEmpty;
using testing::Not;
using testing::Optional;

/// Open \p source through SourceView with \p options and assert no fatal parse error.
source::SourceView MustOpenSVG(std::string_view source, parser::SVGParser::Options options = {}) {
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  source::SourceView::Options viewOptions;
  viewOptions.parseOptions = options;
  viewOptions.maximumSourceSize = options.maximumInputSize;
  auto opened = source::SourceView::Open(source, warnings, viewOptions);
  EXPECT_FALSE(opened.hasError()) << (opened.hasError() ? opened.error().reason.str() : "");
  source::SourceView view = std::move(opened.result());
  view.document().setCanvasSize(16, 16);
  return view;
}

/// Parse \p source with lean SVGParser::ParseSVG and assert no fatal parse error.
SVGDocument MustParseSVG(std::string_view source, parser::SVGParser::Options options = {}) {
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  auto parsed = parser::SVGParser::ParseSVG(source, warnings, options);
  EXPECT_FALSE(parsed.hasError()) << (parsed.hasError() ? parsed.error().reason.str() : "");
  SVGDocument doc = std::move(parsed.result());
  doc.setCanvasSize(16, 16);
  return doc;
}

/// Apply a SourceView edit replacing the first occurrence of \p needle with \p replacement.
source::SourceEditResult ReplaceFirstInSource(source::SourceView& view, std::string_view needle,
                                              std::string_view replacement) {
  const std::string pane = view.paneText();
  const std::size_t pos = pane.find(needle);
  if (pos == std::string::npos) {
    ADD_FAILURE() << "needle not found in document source: " << needle;
    return {};
  }
  return view.applyEdit(source::SourceEdit{
      .start = pos,
      .end = pos + needle.size(),
      .replacement = std::string(replacement),
  });
}

void ExpectParityOk(const ParityReport& report) {
  EXPECT_THAT(report.mismatches, IsEmpty()) << report;
}

void ExpectKnownFailure(int issueNumber, std::string_view label,
                        const std::function<void()>& checkFn) {
  testing::TestPartResultArray failures;
  {
    testing::ScopedFakeTestPartResultReporter capture(
        testing::ScopedFakeTestPartResultReporter::INTERCEPT_ONLY_CURRENT_THREAD, &failures);
    checkFn();
  }
  if (failures.size() == 0) {
    ADD_FAILURE() << "Known failure #" << issueNumber << " (" << label
                  << ") now passes document parity; remove it from the known-failure list.";
  }
}

void ExpectRenderedPixelsMatchFreshParse(source::SourceView& view, std::string_view label,
                                         parser::SVGParser::Options options = {}) {
  SVGDocument fresh = MustParseSVG(view.sourceText(), options);
  const RendererBitmap actual = RenderDocumentWithActiveBackend(view.document());
  const RendererBitmap expected = RenderDocumentWithActiveBackend(fresh);
  editor::tests::CompareBitmapToBitmap(actual, expected, label,
                                       editor::tests::PixelmatchIdentityParams());
}

// =============================================================================
// 1. Comparator & Ratchet Self-Tests
// =============================================================================

TEST(DocumentParityComparatorSelfTest, FailsWhenTreeIsBrokenOnPurpose) {
  SVGDocument edited =
      MustParseSVG(R"(<svg xmlns="http://www.w3.org/2000/svg"><rect id="r"/></svg>)");
  SVGDocument fresh =
      MustParseSVG(R"(<svg xmlns="http://www.w3.org/2000/svg"><rect id="r"/></svg>)");

  auto rectNode = edited.xmlDocument().root().firstChild()->firstChild();
  ASSERT_THAT(rectNode, Optional(testing::_));
  rectNode->setAttribute("data-corrupted", "1");

  DocumentParityOptions opts;
  opts.checkText = false;
  opts.checkTypedState = false;
  opts.checkNodePositions = false;
  opts.checkRevision = false;

  EXPECT_NONFATAL_FAILURE(
      ExpectParityOk(CompareDocumentsParity(edited, fresh, edited.handle()->revision(), opts)),
      "[Tree]");
}

TEST(DocumentParityComparatorSelfTest, FailsWhenTextIsBrokenOnPurpose) {
  SVGDocument edited =
      MustParseSVG(R"(<svg xmlns="http://www.w3.org/2000/svg"><title id="t">hello</title></svg>)");
  SVGDocument fresh =
      MustParseSVG(R"(<svg xmlns="http://www.w3.org/2000/svg"><title id="t">hello</title></svg>)");

  auto title = edited.querySelector("#t");
  ASSERT_THAT(title, Optional(testing::_));
  (void)title->setTextContent("corrupted");

  DocumentParityOptions opts;
  opts.checkTree = false;
  opts.checkTypedState = false;
  opts.checkNodePositions = false;
  opts.checkRevision = false;

  EXPECT_NONFATAL_FAILURE(
      ExpectParityOk(CompareDocumentsParity(edited, fresh, edited.handle()->revision(), opts)),
      "[Text]");
}

TEST(DocumentParityComparatorSelfTest, FailsWhenTypedStateIsBrokenOnPurpose) {
  SVGDocument edited = MustParseSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><rect id="r" width="5" height="5"/></svg>)");
  SVGDocument fresh = MustParseSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><rect id="r" width="5" height="5"/></svg>)");

  auto rect = edited.querySelector("#r");
  ASSERT_THAT(rect, Optional(testing::_));
  rect->cast<SVGRectElement>().setWidth(Lengthd(99, Lengthd::Unit::None));

  DocumentParityOptions opts;
  opts.checkTree = false;
  opts.checkText = false;
  opts.checkNodePositions = false;
  opts.checkRevision = false;

  EXPECT_NONFATAL_FAILURE(
      ExpectParityOk(CompareDocumentsParity(edited, fresh, edited.handle()->revision(), opts)),
      "[TypedState]");
}

TEST(DocumentParityComparatorSelfTest, FailsWhenNodePositionsAreBrokenOnPurpose) {
  constexpr std::string_view kSource =
      R"(<svg xmlns="http://www.w3.org/2000/svg"><rect id="r" width="5"/></svg>)";
  xml::XMLParser::Options xmlOpts;
  xmlOpts.trackSourceOffsets = true;
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  SVGDocument edited = parser::SVGParser::ParseXMLDocument(
                           xml::XMLParser::Parse(kSource, xmlOpts).result(), warnings)
                           .result();
  SVGDocument fresh = parser::SVGParser::ParseXMLDocument(
                          xml::XMLParser::Parse(kSource, xmlOpts).result(), warnings)
                          .result();

  auto rectNode = edited.xmlDocument().root().firstChild()->firstChild();
  ASSERT_THAT(rectNode, Optional(testing::_));
  rectNode->setOpeningTagLocation(SourceRange{FileOffset::Offset(0), FileOffset::Offset(1)});

  DocumentParityOptions opts;
  opts.checkTree = false;
  opts.checkText = false;
  opts.checkTypedState = false;
  opts.checkRevision = false;

  EXPECT_NONFATAL_FAILURE(
      ExpectParityOk(CompareDocumentsParity(edited, fresh, edited.handle()->revision(), opts)),
      "[NodePositions]");
}

TEST(DocumentParityComparatorSelfTest, FailsWhenRevisionIsBrokenOnPurpose) {
  SVGDocument edited =
      MustParseSVG(R"(<svg xmlns="http://www.w3.org/2000/svg"><rect id="r" width="5"/></svg>)");
  SVGDocument fresh =
      MustParseSVG(R"(<svg xmlns="http://www.w3.org/2000/svg"><rect id="r" width="5"/></svg>)");

  DocumentParityOptions opts;
  opts.checkTree = false;
  opts.checkText = false;
  opts.checkTypedState = false;
  opts.checkNodePositions = false;
  opts.expectMutation = true;

  EXPECT_NONFATAL_FAILURE(
      ExpectParityOk(CompareDocumentsParity(edited, fresh, edited.handle()->revision(), opts)),
      "[Revision]");
}

TEST(DocumentParityComparatorSelfTest, FailsWhenKnownFailureUnexpectedlyPasses) {
  EXPECT_NONFATAL_FAILURE(
      ExpectKnownFailure(999999, "synthetic-passing-case", []() { /* no failure */ }),
      "now passes document parity");
}

TEST(DocumentParityComparatorSelfTest, FailsOnRadialGradientTypedGetterMismatch) {
  SVGDocument edited = MustParseSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><defs><radialGradient id="rg" cx="0.2" r="0.5"/></defs></svg>)");
  SVGDocument fresh = MustParseSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><defs><radialGradient id="rg" cx="0.2" r="0.5"/></defs></svg>)");

  auto gradient = edited.querySelector("#rg");
  ASSERT_THAT(gradient, Optional(testing::_));
  gradient->cast<SVGRadialGradientElement>().setCx(Lengthd(0.8, Lengthd::Unit::None));

  DocumentParityOptions opts;
  opts.checkTree = false;
  opts.checkText = false;
  opts.checkNodePositions = false;
  opts.checkRevision = false;

  EXPECT_NONFATAL_FAILURE(
      ExpectParityOk(CompareDocumentsParity(edited, fresh, edited.handle()->revision(), opts)),
      "[TypedState]");
}

TEST(DocumentParityComparatorSelfTest, FailsWhenRectWidthDiffersBeyondSixDigits) {
  SVGDocument edited = MustParseSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><rect id="r" width="1.000001" height="5"/></svg>)");
  SVGDocument fresh = MustParseSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><rect id="r" width="1.000001" height="5"/></svg>)");

  auto rect = edited.querySelector("#r");
  ASSERT_THAT(rect, Optional(testing::_));
  rect->cast<SVGRectElement>().setWidth(Lengthd(1.000002, Lengthd::Unit::None));

  DocumentParityOptions opts;
  opts.checkTree = false;
  opts.checkText = false;
  opts.checkNodePositions = false;
  opts.checkRevision = false;
  opts.checkPreparedRenderState = false;

  EXPECT_NONFATAL_FAILURE(
      ExpectParityOk(CompareDocumentsParity(edited, fresh, edited.handle()->revision(), opts)),
      "[TypedState]");
}

TEST(DocumentParityComparatorSelfTest, FailsOnFilterPrimitiveSubregionMismatch) {
  if (!BuildHasFilters()) {
    GTEST_SKIP() << "This build has no filter elements";
  }
  SVGDocument edited = MustParseSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><defs><filter id="f"><feOffset id="o" dx="1" width="10"/></filter></defs></svg>)");
  SVGDocument fresh = MustParseSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><defs><filter id="f"><feOffset id="o" dx="1" width="10"/></filter></defs></svg>)");

  auto offset = edited.querySelector("#o");
  ASSERT_THAT(offset, Optional(testing::_));
  offset->entityHandle().get<components::FilterPrimitiveComponent>().width = Lengthd(25);

  DocumentParityOptions opts;
  opts.checkTree = false;
  opts.checkText = false;
  opts.checkNodePositions = false;
  opts.checkRevision = false;
  opts.checkPreparedRenderState = false;

  EXPECT_NONFATAL_FAILURE(
      ExpectParityOk(CompareDocumentsParity(edited, fresh, edited.handle()->revision(), opts)),
      "[TypedState]");
}

// =============================================================================
// 2. Baseline Positive Parity Cases
// =============================================================================

TEST(DocumentParityTests, StructuredAttributeSetAndRemoveMatchFreshParseAndPixels) {
  source::SourceView view = MustOpenSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg" width="16" height="16"><rect id="r" x="2" y="2" width="6" height="6" fill="red"/></svg>)");
  SVGDocument& doc = view.document();
  auto rect = doc.querySelector("#r");
  ASSERT_THAT(rect, Optional(testing::_));

  const std::uint64_t revBeforeSet = doc.handle()->revision();
  const auto setResult = doc.setElementAttribute(*rect, "fill", "blue");
  EXPECT_TRUE(setResult.applied);
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, revBeforeSet, view.sourceText()));
  ExpectRenderedPixelsMatchFreshParse(view, "structured-attr-set-fill");

  const std::uint64_t revBeforeRemove = doc.handle()->revision();
  const auto removeResult = doc.removeElementAttribute(*rect, "x");
  EXPECT_TRUE(removeResult.applied);
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, revBeforeRemove, view.sourceText()));
  ExpectRenderedPixelsMatchFreshParse(view, "structured-attr-remove-x");
}

TEST(DocumentParityTests, StructuredInsertAndRemoveElementMatchFreshParseAndPixels) {
  source::SourceView view = MustOpenSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg" width="16" height="16"><g id="g"><rect id="a" width="4" height="4" fill="red"/></g></svg>)");
  SVGDocument& doc = view.document();
  auto group = doc.querySelector("#g");
  ASSERT_THAT(group, Optional(testing::_));

  SVGCircleElement circle = SVGCircleElement::Create(doc);
  ASSERT_TRUE(circle.setAttribute("id", "b").has_value());
  ASSERT_TRUE(circle.setAttribute("cx", "10").has_value());
  ASSERT_TRUE(circle.setAttribute("cy", "10").has_value());
  ASSERT_TRUE(circle.setAttribute("r", "4").has_value());
  ASSERT_TRUE(circle.setAttribute("fill", "green").has_value());

  const std::uint64_t revBeforeInsert = doc.handle()->revision();
  const auto insertResult = doc.insertElement(*group, circle);
  EXPECT_TRUE(insertResult.applied);
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, revBeforeInsert, view.sourceText()));
  ExpectRenderedPixelsMatchFreshParse(view, "structured-insert-circle");

  const std::uint64_t revBeforeRemove = doc.handle()->revision();
  const auto removeResult = doc.removeElement(circle);
  EXPECT_TRUE(removeResult.applied);
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, revBeforeRemove, view.sourceText()));
  ExpectRenderedPixelsMatchFreshParse(view, "structured-remove-circle");
}

TEST(DocumentParityTests, SourceAttributeAndSubtreeEditMatchFreshParseAndPixels) {
  source::SourceView view = MustOpenSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg" width="16" height="16"><rect id="r" x="1" y="1" width="8" height="8" fill="red"/></svg>)");
  SVGDocument& doc = view.document();

  const std::uint64_t revBeforeAttr = doc.handle()->revision();
  const auto attrResult = ReplaceFirstInSource(view, R"(fill="red")", R"(fill="lime")");
  EXPECT_TRUE(attrResult.accepted);
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, revBeforeAttr, view.sourceText()));
  ExpectRenderedPixelsMatchFreshParse(view, "source-edit-attr-fill");

  const std::uint64_t revBeforeSubtree = doc.handle()->revision();
  const auto subResult =
      ReplaceFirstInSource(view, R"(<rect id="r" x="1" y="1" width="8" height="8" fill="lime"/>)",
                           R"(<circle id="c" cx="8" cy="8" r="6" fill="blue"/>)");
  EXPECT_TRUE(subResult.accepted);
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, revBeforeSubtree, view.sourceText()));
  ExpectRenderedPixelsMatchFreshParse(view, "source-edit-subtree-circle");
}

// =============================================================================
// 3. Edits That Need Care (All Enforced Through SourceView)
// =============================================================================

TEST(DocumentParityTests, CareCase_TextThatBecomesOneEntityReference) {
  source::SourceView view = MustOpenSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><text id="t">a&amp;l<tspan id="b"/>t;</text></svg>)");
  SVGDocument& doc = view.document();
  const std::uint64_t beforeRev = doc.handle()->revision();
  auto tspan = doc.querySelector("#b");
  ASSERT_THAT(tspan, Optional(testing::_));
  (void)doc.removeElement(*tspan);
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev, view.sourceText()));
}

TEST(DocumentParityTests, CareCase_AdjacentTextNodesEqualSingleCoalescedTextNode) {
  SVGDocument edited =
      MustParseSVG(R"(<svg xmlns="http://www.w3.org/2000/svg"><g id="g"><rect/></g></svg>)");
  SVGDocument fresh =
      MustParseSVG(R"(<svg xmlns="http://www.w3.org/2000/svg"><g id="g"><rect/></g></svg>)");

  auto editedG = edited.xmlDocument().root().firstChild()->firstChild();
  auto freshG = fresh.xmlDocument().root().firstChild()->firstChild();
  ASSERT_THAT(editedG, Optional(testing::_));
  ASSERT_THAT(freshG, Optional(testing::_));

  xml::XMLDocument editedXml = edited.xmlDocument();
  xml::XMLDocument freshXml = fresh.xmlDocument();
  const auto editedRect = editedG->firstChild();
  EXPECT_TRUE(editedG->insertBefore(xml::XMLNode::CreateDataNode(editedXml, "hel"), editedRect)
                  .has_value());
  EXPECT_TRUE(
      editedG->insertBefore(xml::XMLNode::CreateDataNode(editedXml, "lo"), editedRect).has_value());
  EXPECT_TRUE(
      freshG->insertBefore(xml::XMLNode::CreateDataNode(freshXml, "hello"), freshG->firstChild())
          .has_value());

  DocumentParityOptions opts;
  opts.checkNodePositions = false;
  opts.checkRevision = false;
  ExpectParityOk(CompareDocumentsParity(edited, fresh, edited.handle()->revision(), opts));
}

TEST(DocumentParityTests, CareCase_OpenedCommentSwallowsFollowingElements) {
  source::SourceView view = MustOpenSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><rect id="a" width="4" height="4"/><rect id="b" width="4" height="4"/></svg>)");
  SVGDocument& doc = view.document();
  (void)ReplaceFirstInSource(view, R"(<rect id="a")", R"(<!--<rect id="a")");
  const std::uint64_t beforeCloseRev = doc.handle()->revision();
  const auto res = ReplaceFirstInSource(view, R"(</svg>)", R"(--></svg>)");
  EXPECT_TRUE(res.accepted);
  EXPECT_TRUE(view.hasCleanSourceProjection());
  EXPECT_THAT(doc.querySelector("rect"), Eq(std::nullopt));
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeCloseRev, view.sourceText()));
}

TEST(DocumentParityTests, CareCase_OutsideRootElementCommentsAndWhitespace) {
  source::SourceView view = MustOpenSVG(
      R"(<!--lead--><svg xmlns="http://www.w3.org/2000/svg"><rect id="r" width="4" height="4"/></svg>)");
  SVGDocument& doc = view.document();
  const std::uint64_t beforeRev = doc.handle()->revision();
  const auto res = ReplaceFirstInSource(view, "<!--lead-->", "<!--updated-->\n");
  EXPECT_TRUE(res.accepted);
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev, view.sourceText()));
}

TEST(DocumentParityTests, CareCase_ChangedXmlnsReprojectsSubtreeElementTypes) {
  source::SourceView view = MustOpenSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><g xmlns="urn:foreign"><rect id="c" width="4" height="4"/></g></svg>)");
  SVGDocument& doc = view.document();
  const std::uint64_t beforeRev = doc.handle()->revision();
  const auto res = ReplaceFirstInSource(view, R"( xmlns="urn:foreign")", "");
  EXPECT_TRUE(res.accepted);
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev, view.sourceText()));
}

TEST(DocumentParityTests, CareCase_DoctypeAndEntityEditReparses) {
  source::SourceView view = MustOpenSVG(
      R"(<!DOCTYPE svg [<!ENTITY v "red">]><svg xmlns="http://www.w3.org/2000/svg"><rect id="r" width="4" height="4" fill="&v;"/></svg>)");
  SVGDocument& doc = view.document();
  const std::uint64_t beforeRev = doc.handle()->revision();
  const auto res = ReplaceFirstInSource(view, R"(<!ENTITY v "red">)", R"(<!ENTITY v "blue">)");
  EXPECT_TRUE(res.accepted);
  EXPECT_TRUE(view.hasCleanSourceProjection());
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev, view.sourceText()));
}

// =============================================================================
// 4. Regression Cases (Zero Known Failures Remaining)
// =============================================================================

TEST(DocumentParityTests, Issue3269_MoveParsedElementUndoesTypedSetter) {
  source::SourceView view = MustOpenSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><g id="to"/><use id="u" href="#a"/></svg>)");
  SVGDocument& doc = view.document();
  const std::uint64_t beforeRev = doc.handle()->revision();
  auto use = doc.querySelector("#u")->cast<SVGUseElement>();
  use.setHref("#b");
  ASSERT_TRUE(doc.querySelector("#to")->appendChild(use).has_value());
  EXPECT_THAT(use.href(), Eq("#b"));
  EXPECT_THAT(use.getAttribute("href"), Optional(Eq("#b")));
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev, view.sourceText()));
}

/// The other quote makes one element of the two, and the rest is text. The second element is no
/// longer in the document, so a change of it does not change the source.
TEST(DocumentParityTests, Issue3273_OtherQuoteJoinsTwoElements) {
  source::SourceView view =
      MustOpenSVG(R"(<svg xmlns="http://www.w3.org/2000/svg"><rect a="1"/><rect b="' />"/></svg>)");
  SVGDocument& doc = view.document();
  const std::uint64_t beforeRev = doc.handle()->revision();
  auto first = doc.svgElement().firstChild();
  ASSERT_THAT(first, Optional(testing::_));
  auto second = first->nextSibling();
  ASSERT_THAT(second, Optional(testing::_));

  EXPECT_TRUE(ReplaceFirstInSource(view, R"(a="1")", R"(a='1")").accepted);
  EXPECT_TRUE(view.hasCleanSourceProjection());
  EXPECT_THAT(first->getAttribute("a"), Optional(Eq("1\"/><rect b=\"")));
  EXPECT_THAT(second->parentElement(), Eq(std::nullopt));
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev, view.sourceText()));

  const std::string sourceBefore(view.sourceText());
  EXPECT_TRUE(doc.setElementAttribute(*second, "b", "z").applied);
  EXPECT_THAT(second->getAttribute("b"), Optional(Eq("z")));
  EXPECT_THAT(std::string(view.sourceText()), Eq(sourceBefore));
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev, view.sourceText()));
}

TEST(DocumentParityTests, Issue3279_DomSettersUpdateSourceText) {
  source::SourceView view = MustOpenSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><style id="s">rect{fill:red}</style><rect id="a" class="c" style="fill:red"/><use id="u" href="#a"/><text id="t">old</text></svg>)");
  SVGDocument& doc = view.document();
  const std::uint64_t beforeRev = doc.handle()->revision();
  auto rect = doc.querySelector("#a").value();
  rect.setId("b");
  rect.setClassName("d");
  rect.setStyle("fill:lime");
  doc.querySelector("#u")->cast<SVGUseElement>().setHref("#b");
  doc.querySelector("#t")->cast<SVGTextElement>().appendText("more");
  doc.querySelector("#s")->cast<SVGStyleElement>().setContents("rect{fill:blue}");
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev, view.sourceText()));
}

TEST(DocumentParityTests, Issue3280_SetAttributeAfterTypedSetter) {
  source::SourceView view = MustOpenSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><rect id="r" width="1" height="2"/></svg>)");
  SVGDocument& doc = view.document();
  const std::uint64_t beforeRev = doc.handle()->revision();
  auto rect = doc.querySelector("#r")->cast<SVGRectElement>();
  rect.setWidth(Lengthd(7, Lengthd::Unit::None));
  ASSERT_TRUE(rect.setAttribute("width", "3").has_value());
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev, view.sourceText()));
}

TEST(DocumentParityTests, Issue3296_SplittingSelfClosingTagPreservesNewElement) {
  source::SourceView view = MustOpenSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><rect id="q" x="1" y="2"/><circle id="r" r="2"/></svg>)");
  SVGDocument& doc = view.document();
  auto first = doc.querySelector("#q").value();
  const std::uint64_t beforeRev = doc.handle()->revision();
  (void)ReplaceFirstInSource(view, R"(1" y)", R"(1"/><rect y)");
  (void)doc.removeElement(first);
  EXPECT_THAT(std::string(view.sourceText()), testing::HasSubstr(R"(<rect y="2"/>)"));
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev, view.sourceText()));
}

TEST(DocumentParityTests, Issue3309_PatternLengthEditedDuringAnimation) {
  source::SourceView view = MustOpenSVG(
      R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="16" height="16"><style>pattern { width: 6px; }</style><defs><pattern id="p" patternUnits="userSpaceOnUse" width="4" height="16"><set attributeName="width" to="8" dur="1s"/><rect width="2" height="16" fill="red"/></pattern></defs><rect width="16" height="16" fill="url(#p)"/></svg>)svg");
  SVGDocument& doc = view.document();
  doc.setTime(0.5);
  (void)RenderDocumentWithActiveBackend(doc);

  const std::uint64_t beforeRev = doc.handle()->revision();
  (void)doc.querySelector("#p")->setAttribute("width", "12");
  doc.setTime(2.0);
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev, view.sourceText()));

  SVGDocument fresh = MustParseSVG(view.sourceText());
  fresh.setTime(2.0);
  const RendererBitmap actual = RenderDocumentWithActiveBackend(doc);
  const RendererBitmap expected = RenderDocumentWithActiveBackend(fresh);
  editor::tests::CompareBitmapToBitmap(actual, expected, "issue-3309-pattern-width",
                                       editor::tests::PixelmatchIdentityParams());
}

TEST(DocumentParityTests, Issue3328_RemovedElementHasNoSourcePosition) {
  source::SourceView view =
      MustOpenSVG(R"(<svg xmlns="http://www.w3.org/2000/svg"><rect id="a"/><rect id="b"/></svg>)");
  SVGDocument& doc = view.document();
  SVGElement oldFirst = doc.querySelector("#a").value();
  oldFirst.remove();
  EXPECT_THAT(view.nodeRange(oldFirst), Eq(std::nullopt));
  const std::string sourceBefore(view.sourceText());
  (void)ReplaceFirstInSource(view, R"(<rect id="b"/>)", R"(<circle id="c"/><rect id="b"/>)");
  EXPECT_THAT(view.nodeRange(oldFirst), Eq(std::nullopt));
  EXPECT_NE(std::string(view.sourceText()), sourceBefore);
}

TEST(DocumentParityTests, Issue3409_SourceEditWithInvalidAttributeKeepsChildren) {
  source::SourceView view =
      MustOpenSVG(R"(<svg xmlns="http://www.w3.org/2000/svg"><g id="g"><rect/></g></svg>)");
  SVGDocument& doc = view.document();
  const std::uint64_t beforeRev = doc.handle()->revision();
  const auto res = ReplaceFirstInSource(
      view, "<rect/>",
      R"(<g id="a" fill="%%"><rect id="c" width="4"/></g><rect id="b" width="5"/>)");
  EXPECT_TRUE(res.accepted);
  EXPECT_THAT(res.diagnostic, Not(Eq(std::nullopt)));
  EXPECT_THAT(doc.querySelector("#a > #c"), Not(Eq(std::nullopt)));
  EXPECT_THAT(doc.querySelector("#g > #b"), Not(Eq(std::nullopt)));
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev, view.sourceText()));
}

TEST(DocumentParityTests, Issue3409_SourceEditWithInvalidAttributesKeepsTexts) {
  source::SourceView view = MustOpenSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><g><text id="t">old</text></g></svg>)");
  SVGDocument& doc = view.document();
  const std::uint64_t beforeRev = doc.handle()->revision();
  const auto res =
      ReplaceFirstInSource(view, R"(<text id="t">old</text>)",
                           R"(<text id="t" fill="%%">new</text><text id="u" fill="%%">u</text>)");
  EXPECT_TRUE(res.accepted);
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev, view.sourceText()));
}

TEST(DocumentParityTests, Issue3409_NestedInvalidAttributesKeepAllDescendants) {
  source::SourceView view = MustOpenSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><g id="host"><rect id="old"/><g id="kept"><rect id="inner" width="3"/></g></g></svg>)");
  SVGDocument& doc = view.document();
  const SVGElement kept = doc.querySelector("#kept").value();
  const SVGElement inner = doc.querySelector("#inner").value();
  const std::uint64_t beforeRev = doc.handle()->revision();
  const auto res = ReplaceFirstInSource(
      view, R"(<rect id="old"/>)",
      R"(<g fill="%%"><g stroke="%%"><text fill="%%">a<tspan fill="%%">b</tspan></text></g><rect id="c" width="bad"/><rect id="d" width="4"/></g>)");
  EXPECT_TRUE(res.accepted);
  EXPECT_THAT(doc.querySelector("text > tspan"), Not(Eq(std::nullopt)));
  EXPECT_THAT(doc.querySelector("#d"), Not(Eq(std::nullopt)));
  EXPECT_THAT(doc.querySelector("#kept"), Optional(Eq(kept))) << "The untouched group was replaced";
  EXPECT_THAT(doc.querySelector("#inner"), Optional(Eq(inner)))
      << "The untouched rect was replaced";
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev, view.sourceText()));
}

TEST(DocumentParityTests, Issue3409_InsertedElementWithInvalidAttributeIsDrawn) {
  source::SourceView view = MustOpenSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><g><rect id="old" width="4" height="4"/></g></svg>)");
  // Clear the dirty flags of the parse, so that only the edit can cause the next style update.
  (void)RenderDocumentWithActiveBackend(view.document());
  const auto res = ReplaceFirstInSource(
      view, R"(<rect id="old")",
      R"(<rect id="new" x="8" width="8" height="8" stroke="%%" fill="red"/><rect id="old")");
  EXPECT_TRUE(res.accepted);
  EXPECT_THAT(res.diagnostic, Not(Eq(std::nullopt)));
  ExpectRenderedPixelsMatchFreshParse(view, "issue3409-invalid-attribute-insert");
}

TEST(DocumentParityTests, Issue3409_NamespaceEditWithInvalidAttribute) {
  source::SourceView view = MustOpenSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><g xmlns="urn:x" fill="%%"><rect id="c"/></g></svg>)");
  SVGDocument& doc = view.document();
  const std::uint64_t beforeRev = doc.handle()->revision();
  (void)ReplaceFirstInSource(view, R"( xmlns="urn:x")", "");
  EXPECT_THAT(doc.querySelector("#c"), Not(Eq(std::nullopt)));
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev, view.sourceText()));
}

/// The element that \p selector matches. The test ends if there is none.
SVGElement Find(source::SourceView& view, std::string_view selector) {
  return view.document().querySelector(selector).value();
}

/// Create a `<tspan>` with \p id that is not in the document yet.
SVGTSpanElement CreateTSpan(source::SourceView& view, std::string_view id) {
  SVGTSpanElement span = SVGTSpanElement::Create(view.document());
  EXPECT_TRUE(span.setAttribute("id", id).has_value());
  return span;
}

/// Attributes of a `<text>` that change how it draws white space. With each of them, a line break
/// between two words is visible.
constexpr std::string_view kWhitespaceAttributes[] = {
    "",
    R"(xml:space="preserve")",
    R"(xml:space="default")",
    R"(style="white-space: pre")",
    R"(style="white-space: nowrap")",
};

TEST(DocumentParityTests, Issue3410_MovingTspanKeepsWhitespaceInSource) {
  for (const std::string_view attribute : kWhitespaceAttributes) {
    SCOPED_TRACE(attribute);
    source::SourceView view =
        MustOpenSVG("<svg xmlns=\"http://www.w3.org/2000/svg\"><text id=\"t\" x=\"10\" y=\"40\" " +
                    std::string(attribute) +
                    ">Hel\n  <tspan id=\"b\">x</tspan>you</text><text id=\"o\"/></svg>");
    SVGDocument& doc = view.document();
    const SVGElement span = Find(view, "#b");
    const std::uint64_t beforeRev = doc.handle()->revision();
    EXPECT_TRUE(Find(view, "#o").appendChild(span).has_value());
    EXPECT_THAT(Find(view, "#t").textContent(), Eq("Hel\n  you"));
    EXPECT_THAT(view.sourceText(), HasSubstr(">Hel\n  you</text>"));
    EXPECT_THAT(doc.querySelector("#o > #b"), Optional(Eq(span)))
        << "The moved element was replaced";
    ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev, view.sourceText()));
  }
}

TEST(DocumentParityTests, Issue3410_InsertingTspanKeepsWhitespaceInSource) {
  for (const std::string_view attribute : kWhitespaceAttributes) {
    SCOPED_TRACE(attribute);
    source::SourceView view = MustOpenSVG(
        "<svg xmlns=\"http://www.w3.org/2000/svg\">\n  <text id=\"t\" x=\"10\" y=\"40\" " +
        std::string(attribute) + ">a\n    <tspan id=\"b\">b</tspan>\n  </text>\n" +
        "  <text id=\"empty\"/>\n</svg>");
    SVGDocument& doc = view.document();
    const std::uint64_t beforeRev = doc.handle()->revision();
    SVGElement text = Find(view, "#t");
    const RcString content = text.textContent();
    EXPECT_TRUE(text.insertBefore(CreateTSpan(view, "first"), Find(view, "#b")).has_value());
    EXPECT_TRUE(text.appendChild(CreateTSpan(view, "last")).has_value());
    EXPECT_TRUE(Find(view, "#empty").appendChild(CreateTSpan(view, "only")).has_value());
    EXPECT_THAT(text.textContent(), Eq(content));
    ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev, view.sourceText()));
  }
}

TEST(DocumentParityTests, Issue3410_LinkInTextKeepsWhitespaceInSource) {
  source::SourceView view = MustOpenSVG(
      "<svg xmlns=\"http://www.w3.org/2000/svg\"><text id=\"t\" x=\"10\" y=\"40\">x\n"
      "  <a id=\"a\">y\n    <tspan id=\"b\">b</tspan>z\n  </a></text><text id=\"o\"/></svg>");
  SVGDocument& doc = view.document();
  const std::uint64_t beforeRev = doc.handle()->revision();
  SVGElement link = Find(view, "#a");
  EXPECT_TRUE(link.insertBefore(CreateTSpan(view, "first"), Find(view, "#b")).has_value());
  EXPECT_TRUE(link.appendChild(CreateTSpan(view, "last")).has_value());
  EXPECT_THAT(view.sourceText(),
              HasSubstr(">y\n    <tspan id=\"first\"/><tspan id=\"b\">b</tspan>z\n"
                        "  <tspan id=\"last\"/></a>"));
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev, view.sourceText()));

  const std::uint64_t beforeMove = doc.handle()->revision();
  EXPECT_TRUE(Find(view, "#o").appendChild(Find(view, "#b")).has_value());
  EXPECT_THAT(view.sourceText(),
              HasSubstr(">y\n    <tspan id=\"first\"/>z\n  <tspan id=\"last\"/></a>"));
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeMove, view.sourceText()));
}

TEST(DocumentParityTests, Issue3410_ElementsWithoutDrawnTextKeepWhitespaceInSource) {
  for (const std::string_view tag : {"title", "desc", "metadata", "style"}) {
    SCOPED_TRACE(tag);
    const std::string name(tag);
    source::SourceView view = MustOpenSVG("<svg xmlns=\"http://www.w3.org/2000/svg\"><" + name +
                                          " id=\"d\">a{}\n</" + name + "></svg>");
    SVGElement description = Find(view, "#d");
    EXPECT_TRUE(description.appendChild(CreateTSpan(view, "s")).has_value());
    EXPECT_THAT(description.textContent(), Eq("a{}\n"));
    SVGDocument fresh = MustParseSVG(view.sourceText());
    EXPECT_THAT(fresh.querySelector("#d")->textContent(), Eq("a{}\n"));
  }
}

TEST(DocumentParityTests, Issue3410_MovingTspanOutOfTextAndBackRestoresSource) {
  source::SourceView view = MustOpenSVG(
      "<svg xmlns=\"http://www.w3.org/2000/svg\">\n  <text id=\"t\" x=\"10\" y=\"40\">Hel\n"
      "    <tspan id=\"b\">x</tspan><tspan id=\"c\"/></text>\n"
      "  <g id=\"g\">\n    <rect/>\n  </g>\n</svg>");
  SVGDocument& doc = view.document();
  const std::string sourceBefore(view.sourceText());
  const SVGElement span = Find(view, "#b");
  EXPECT_TRUE(Find(view, "#g").appendChild(span).has_value());
  EXPECT_THAT(view.sourceText(), HasSubstr("<rect/>\n    <tspan id=\"b\">"));
  EXPECT_THAT(view.sourceText(), HasSubstr("Hel\n    <tspan id=\"c\"/>"));

  const std::uint64_t beforeUndo = doc.handle()->revision();
  EXPECT_TRUE(Find(view, "#t").insertBefore(span, Find(view, "#c")).has_value());
  EXPECT_THAT(view.sourceText(), Eq(sourceBefore));
  EXPECT_THAT(doc.querySelector("#t > #b"), Optional(Eq(span))) << "The moved element was replaced";
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeUndo, view.sourceText()));
}

TEST(DocumentParityTests, Issue3410_MovedTspanWithNewNamespaceDeclarationKeepsWhitespace) {
  // The prefix of the tspan has another meaning in `#to`, so the move adds a declaration. The
  // invalid attribute must not stop the update of the tspan in it.
  const std::string from =
      "<text id=\"t\" x=\"10\" y=\"40\">Hel\n  <s:tspan id=\"b\" fill=\"%%\">"
      "<s:tspan id=\"c\">x</s:tspan></s:tspan>you</text>";
  const std::string to =
      "<text id=\"to\" x=\"10\" y=\"80\" xmlns:s=\"urn:n\">a\n  <tspan id=\"d\">d</tspan>\n</text>";
  for (const std::string& texts : {from + to, to + from}) {
    SCOPED_TRACE(texts);
    source::SourceView view = MustOpenSVG(
        "<svg xmlns=\"http://www.w3.org/2000/svg\" xmlns:s=\"http://www.w3.org/2000/svg\">" +
        texts + "</svg>");
    SVGDocument& doc = view.document();
    const SVGElement span = Find(view, "#b");
    const std::uint64_t beforeRev = doc.handle()->revision();
    EXPECT_TRUE(Find(view, "#to").insertBefore(span, Find(view, "#d")).has_value());
    EXPECT_THAT(view.sourceText(), HasSubstr(">Hel\n  you</text>"));
    EXPECT_THAT(view.sourceText(),
                HasSubstr(">a\n  <s:tspan id=\"b\" fill=\"%%\" "
                          "xmlns:s=\"http://www.w3.org/2000/svg\"><s:tspan id=\"c\">x</s:tspan>"
                          "</s:tspan><tspan id=\"d\">d</tspan>\n</text>"));
    EXPECT_THAT(doc.querySelector("#to > #b"), Optional(Eq(span)))
        << "The moved element was replaced";
    ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev, view.sourceText()));
  }
}

TEST(DocumentParityTests, Issue3410_InsertedTspanWithNewPrefixKeepsWhitespace) {
  source::SourceView view = MustOpenSVG(
      "<s:svg xmlns:s=\"http://www.w3.org/2000/svg\"><s:text id=\"t\" x=\"10\" y=\"40\">a\n"
      "  <s:tspan id=\"b\">b</s:tspan>\n</s:text></s:svg>");
  SVGDocument& doc = view.document();
  const std::uint64_t beforeRev = doc.handle()->revision();
  SVGTSpanElement outer = CreateTSpan(view, "outer");
  EXPECT_TRUE(outer.setAttribute("fill", "%%").has_value());
  EXPECT_TRUE(outer.appendChild(CreateTSpan(view, "inner")).has_value());
  EXPECT_TRUE(Find(view, "#t").insertBefore(outer, Find(view, "#b")).has_value());
  EXPECT_THAT(view.sourceText(), HasSubstr(">a\n  <s:tspan "));
  EXPECT_THAT(view.sourceText(),
              HasSubstr("<s:tspan id=\"inner\"/></s:tspan><s:tspan id=\"b\">b</s:tspan>\n<"));
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev, view.sourceText()));
}

/// White space between shapes is not drawn, whatever `xml:space` says.
TEST(DocumentParityTests, Issue3410_InsertedShapeKeepsItsOwnLine) {
  for (const std::string_view attribute : {"", R"( xml:space="preserve")"}) {
    SCOPED_TRACE(attribute);
    source::SourceView view =
        MustOpenSVG("<svg xmlns=\"http://www.w3.org/2000/svg\"" + std::string(attribute) +
                    ">\n  <a id=\"a\">\n    <rect id=\"r\"/>\n  </a>\n</svg>");
    SVGDocument& doc = view.document();
    const std::uint64_t beforeRev = doc.handle()->revision();
    SVGRectElement rect = SVGRectElement::Create(doc);
    EXPECT_TRUE(rect.setAttribute("id", "n").has_value());
    EXPECT_TRUE(Find(view, "#a").insertBefore(rect, Find(view, "#r")).has_value());
    EXPECT_THAT(view.sourceText(), HasSubstr("\n    <rect id=\"n\"/>\n    <rect id=\"r\"/>\n"));
    EXPECT_THAT(doc.querySelector("#a > #n + #r"), Not(Eq(std::nullopt)));
    ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev, view.sourceText()));
  }
}

TEST(DocumentParityTests, Issue3411_TextOverContentLimitMatchesFreshParse) {
  parser::SVGParser::Options opts;
  opts.maximumContentProjectionChunks = 5;
  source::SourceView view = MustOpenSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><text id="t" x="10" y="40">a<tspan id="p">P</tspan>WWW<tspan id="q">Q</tspan></text></svg>)",
      opts);
  SVGDocument& doc = view.document();
  const std::uint64_t beforeRev = doc.handle()->revision();
  (void)ReplaceFirstInSource(view, "</text>", "<tspan/>b<tspan/>c</text>");
  DocumentParityOptions parityOpts;
  parityOpts.parseOptions = opts;
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev, view.sourceText(), parityOpts));
}

TEST(DocumentParityTests, Issue3429_XmlNodeMutationUpdatesSvgState) {
  source::SourceView view = MustOpenSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><rect id="r" class="a" width="5" height="10"/></svg>)");
  SVGDocument& doc = view.document();
  const std::uint64_t beforeRev = doc.handle()->revision();
  xml::XMLNode rectNode = doc.xmlDocument().root().firstChild()->firstChild().value();
  rectNode.setAttribute("width", "15");
  rectNode.setAttribute("id", "n");
  rectNode.setAttribute("class", "b");
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev, view.sourceText()));
}

TEST(DocumentParityTests, Issue3458_AppendingAnAncestorIsAnErrorAndLeavesNoCycle) {
  constexpr std::string_view kSource = R"(<svg><g id="p"><rect id="c"/></g></svg>)";
  auto parsed = xml::XMLParser::Parse(kSource);
  ASSERT_FALSE(parsed.hasError());
  xml::XMLDocument xmlDoc = std::move(parsed.result());
  xml::XMLNode p = xmlDoc.root().firstChild()->firstChild().value();
  xml::XMLNode c = p.firstChild().value();

  EXPECT_THAT(c.appendChild(p), IsDomError(DomErrorType::HierarchyRequestError));

  // With a cycle, writing the node would not end.
  ASSERT_THAT(c.firstChild(), Eq(std::nullopt));
  EXPECT_THAT(p.firstChild(), Optional(Eq(c)));
  EXPECT_THAT(xml::WriteXmlNode(p), HoldsValue(Eq(R"(<g id="p"><rect id="c"/></g>)")));
  EXPECT_THAT(xml::WriteXmlDocument(xmlDoc), HoldsValue(Eq(kSource)));
}

TEST(DocumentParityTests, Issue3459_SetAttributeRejectsInvalidName) {
  source::SourceView view =
      MustOpenSVG(R"(<svg xmlns="http://www.w3.org/2000/svg"><rect id="c"/></svg>)");
  SVGDocument& doc = view.document();
  const std::string sourceBefore(view.sourceText());
  const std::uint64_t beforeRev = doc.handle()->revision();
  for (const std::string_view badName : {"a b", "", "x><y"}) {
    const auto res = doc.querySelector("#c")->setAttribute(xml::XMLQualifiedNameRef(badName), "v");
    ASSERT_FALSE(res.has_value()) << "name=" << badName;
    EXPECT_THAT(res.error().type, Eq(DomErrorType::InvalidCharacterError));
  }
  EXPECT_THAT(std::string(view.sourceText()), Eq(sourceBefore));
  DocumentParityOptions opts;
  opts.expectMutation = false;
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev, view.sourceText(), opts));

  SVGDocument builtDoc;
  SVGRectElement builtRect = SVGRectElement::Create(builtDoc);
  ASSERT_TRUE(builtDoc.svgElement().appendChild(builtRect).has_value());
  for (const std::string_view badName : {"a b", "", "x><y"}) {
    const auto res = builtRect.setAttribute(xml::XMLQualifiedNameRef(badName), "v");
    ASSERT_FALSE(res.has_value()) << "name=" << badName;
    EXPECT_THAT(res.error().type, Eq(DomErrorType::InvalidCharacterError));
  }
}

TEST(DocumentParityTests, Issue3494_ParentUpdatesAfterChildRepaired) {
  source::SourceView view =
      MustOpenSVG(R"(<svg xmlns="http://www.w3.org/2000/svg"><g>x</g></svg>)");
  SVGDocument& doc = view.document();
  const std::size_t groupPos = view.paneText().find("<g>x</g>");
  ASSERT_THAT(groupPos, testing::Ne(std::string::npos));
  const std::size_t afterX = groupPos + 4;
  (void)view.applyEdit(source::SourceEdit{.start = afterX, .end = afterX, .replacement = "<"});
  EXPECT_TRUE(view.hasDrafts());

  const std::uint64_t beforeEditRev = doc.handle()->revision();
  const std::size_t closeSvg = view.paneText().find("</svg>");
  ASSERT_THAT(closeSvg, testing::Ne(std::string::npos));
  const source::SourceEditResult insertResult = view.applyEdit(
      source::SourceEdit{.start = closeSvg, .end = closeSvg, .replacement = "<rect/>"});
  EXPECT_TRUE(insertResult.accepted);
  const std::uint64_t afterRectRev = doc.handle()->revision();
  EXPECT_GT(afterRectRev, beforeEditRev);

  const source::SourceEditResult repairResult =
      view.applyEdit(source::SourceEdit{.start = afterX, .end = afterX + 1, .replacement = ""});
  EXPECT_TRUE(repairResult.accepted);
  EXPECT_EQ(doc.handle()->revision(), afterRectRev);
  EXPECT_THAT(std::string(view.sourceText()),
              Eq(R"(<svg xmlns="http://www.w3.org/2000/svg"><g>x</g><rect/></svg>)"));
  EXPECT_TRUE(view.hasCleanSourceProjection());
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeEditRev, view.sourceText()));
}

TEST(DocumentParityTests, Issue3500_XmlNodeMoveWrittenToSourceOnce) {
  source::SourceView view =
      MustOpenSVG(R"(<svg xmlns="http://www.w3.org/2000/svg"><g id="to"><rect id="r"/></g></svg>)");
  SVGDocument& doc = view.document();
  const std::uint64_t beforeRev = doc.handle()->revision();
  SVGGElement wrapper = SVGGElement::Create(doc);
  xml::XMLDocument xmlDoc = doc.xmlDocument();
  xml::XMLNode wrapperNode = xml::XMLNode::CreateElementNodeOn(xmlDoc, wrapper.entityHandle(), "g");
  xml::XMLNode rectNode = doc.xmlDocument().root().firstChild()->firstChild()->firstChild().value();
  wrapperNode.appendChild(rectNode);
  ASSERT_TRUE(doc.svgElement().appendChild(wrapper).has_value());
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev, view.sourceText()));
}

TEST(DocumentParityTests, Issue3501_XmlnsEditKeepsStyleRulesAfterComment) {
  source::SourceView view = MustOpenSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><g id="g"><style>rect{opacity:.2}<!--x--><![CDATA[rect{stroke-width:3}]]></style><rect/></g></svg>)");
  SVGDocument& doc = view.document();
  const std::uint64_t beforeRev = doc.handle()->revision();
  (void)ReplaceFirstInSource(view, "<g id", R"(<g xmlns:x="http://example.test/x" id)");
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev, view.sourceText()));
}

TEST(DocumentParityTests, Issue3502_NodeLimitReplacementIgnoresRemovedNodes) {
  parser::SVGParser::Options opts;
  opts.maximumTreeNodes = 12;
  source::SourceView view = MustOpenSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><g id="g"><rect/><rect/><rect/><rect/><rect/><rect/></g></svg>)",
      opts);
  SVGDocument& doc = view.document();
  std::vector<SVGElement> retainedHandles;
  for (std::optional<SVGElement> child = doc.querySelector("#g")->firstChild(); child;
       child = child->nextSibling()) {
    retainedHandles.push_back(*child);
  }
  const std::uint64_t beforeRev = doc.handle()->revision();
  const auto res = ReplaceFirstInSource(view, "<rect/><rect/><rect/><rect/><rect/><rect/>",
                                        "<circle/><circle/><circle/><circle/><circle/><circle/>");
  EXPECT_TRUE(res.accepted);
  DocumentParityOptions parityOpts;
  parityOpts.parseOptions = opts;
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev, view.sourceText(), parityOpts));
}

TEST(DocumentParityTests, Issue3568_MovingElementMatchesFreshParse) {
  source::SourceView view = MustOpenSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><g id="to"/><g id="moved"> <rect/> </g></svg>)");
  SVGDocument& doc = view.document();
  const std::uint64_t beforeRev = doc.handle()->revision();
  ASSERT_TRUE(doc.querySelector("#to")->appendChild(*doc.querySelector("#moved")).has_value());
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev, view.sourceText()));
}

TEST(DocumentParityTests, Issue3604_StyleSetTextContentWhileNonCss) {
  source::SourceView view = MustOpenSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><style>rect { fill: red }</style><rect/></svg>)");
  SVGDocument& doc = view.document();
  const std::uint64_t beforeRev = doc.handle()->revision();
  auto style = doc.querySelector("style")->cast<SVGStyleElement>();
  style.setType("text/x");
  (void)style.setTextContent("");
  style.setType("text/css");
  EXPECT_THAT(style.textContent(), Eq(""));
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev, view.sourceText()));
}

TEST(DocumentParityTests, Issue3611_WhitespaceEditInEmptyGroupSucceeds) {
  source::SourceView view =
      MustOpenSVG(R"(<svg xmlns="http://www.w3.org/2000/svg"><g> </g><rect id="a"/></svg>)");
  SVGDocument& doc = view.document();
  const std::uint64_t beforeRev = doc.handle()->revision();
  const auto res = ReplaceFirstInSource(view, "<g> </g>", "<g>  </g>");
  EXPECT_TRUE(res.accepted);
  EXPECT_THAT(res.diagnostic, Eq(std::nullopt));
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev, view.sourceText()));
}

TEST(DocumentParityTests, Issue3631_RenamingClosingTagFirstMatchesFreshParse) {
  source::SourceView view = MustOpenSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><g id="e"> <rect width="8" height="8"/> </g><circle r="3"/></svg>)");
  SVGDocument& doc = view.document();
  (void)ReplaceFirstInSource(view, "</g>", "</defs>");
  const std::uint64_t beforeSecondRev = doc.handle()->revision();
  const auto res = ReplaceFirstInSource(view, "<g ", "<defs ");
  EXPECT_TRUE(res.accepted);
  EXPECT_TRUE(view.hasCleanSourceProjection());
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeSecondRev, view.sourceText()));
}

TEST(DocumentParityTests, Issue3634_RemoveAndReinsertGroupPreservesTextAndComments) {
  source::SourceView view = MustOpenSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><g id="to"/><g id="x"><!--c-->a<rect/>b</g></svg>)");
  SVGDocument& doc = view.document();
  const std::uint64_t beforeRev = doc.handle()->revision();
  SVGElement element = doc.querySelector("#x").value();
  element.remove();
  ASSERT_TRUE(doc.querySelector("#to")->appendChild(element).has_value());
  EXPECT_THAT(std::string(view.sourceText()), testing::HasSubstr("<!--c-->a<rect/>b"));
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev, view.sourceText()));
}

TEST(DocumentParityTests, Issue3639_ReplaceChildRefusesAtomicallyOnSourceLimit) {
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  source::SourceView::Options viewOpts;
  viewOpts.maximumSourceSize = 82;
  auto opened = source::SourceView::Open(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><rect id="old"/><rect id="last"/></svg>)",
      warnings, viewOpts);
  ASSERT_FALSE(opened.hasError());
  source::SourceView view = std::move(opened.result());
  SVGDocument& doc = view.document();

  SVGElement line = SVGLineElement::Create(doc);
  line.setId("very_long_replacement_id");
  const std::string sourceBefore(view.sourceText());
  const std::uint64_t revBefore = doc.handle()->revision();
  const auto res = doc.svgElement().replaceChild(line, doc.querySelector("#old").value());
  EXPECT_FALSE(res.has_value());
  EXPECT_THAT(std::string(view.sourceText()), Eq(sourceBefore));
  DocumentParityOptions opts;
  opts.expectMutation = false;
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, revBefore, view.sourceText(), opts));
}

TEST(DocumentParityTests, Issue3691_DescriptiveTextContentOrderWithChildren) {
  SVGDocument doc = MustParseSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><desc id="d">a<text>b</text>c</desc></svg>)");
  EXPECT_THAT(doc.querySelector("#d")->cast<SVGDescElement>().textContent(), Eq("abc"));
}

TEST(DocumentParityTests, Issue3698_SourceTextEditRaisesDocumentRevision) {
  source::SourceView view =
      MustOpenSVG(R"(<svg xmlns="http://www.w3.org/2000/svg"><text id="e">old</text></svg>)");
  SVGDocument& doc = view.document();
  const std::uint64_t beforeRev = doc.handle()->revision();
  const auto res = ReplaceFirstInSource(view, "old", "new");
  EXPECT_TRUE(res.accepted);
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev, view.sourceText()));
}

TEST(DocumentParityTests, Issue3703_RemoveAfterSplitTextElementPreservesNextElement) {
  source::SourceView view = MustOpenSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><text id="t">a<tspan/>b</text></svg>)");
  SVGDocument& doc = view.document();
  (void)ReplaceFirstInSource(view, "b", "b</text><text id=\"u\">");
  const std::uint64_t beforeRemoveRev = doc.handle()->revision();
  doc.querySelector("#t")->remove();
  EXPECT_THAT(std::string(view.sourceText()), testing::HasSubstr(R"(<text id="u">)"));
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRemoveRev, view.sourceText()));
}

TEST(DocumentParityTests, Issue3704_SetElementTextContentRefusesOnError) {
  source::SourceView view =
      MustOpenSVG(R"(<svg xmlns="http://www.w3.org/2000/svg"><g id="g"/></svg>)");
  SVGDocument& doc = view.document();
  const std::string sourceBefore(view.sourceText());
  const std::uint64_t revBefore = doc.handle()->revision();
  const auto res = doc.setElementTextContent(doc.querySelector("#g").value(), "hello");
  EXPECT_FALSE(res.applied);
  EXPECT_THAT(std::string(view.sourceText()), Eq(sourceBefore));
  DocumentParityOptions opts;
  opts.expectMutation = false;
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, revBefore, view.sourceText(), opts));
}

TEST(DocumentParityTests, Issue3705_ReplaceTextSpansInStyleWithCommentKeepsRules) {
  source::SourceView view = MustOpenSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><style id="s">#a{fill:red}<!--c-->#a{stroke:red}</style><rect id="b"/></svg>)");
  SVGDocument& doc = view.document();
  const std::uint64_t beforeRev = doc.handle()->revision();
  SVGStyleElement style = doc.querySelector("#s")->cast<SVGStyleElement>();
  const std::optional<SourceRange> content = view.valueRange(style);
  ASSERT_TRUE(content.has_value());
  const std::size_t base = *content->start.offset;
  ASSERT_TRUE(
      view.applyEdit(source::SourceEdit{.start = base + 20, .end = base + 22, .replacement = "#b"})
          .accepted);
  ASSERT_TRUE(
      view.applyEdit(source::SourceEdit{.start = base, .end = base + 2, .replacement = "#b"})
          .accepted);
  EXPECT_THAT(std::string(view.sourceText()),
              testing::HasSubstr("#b{fill:red}<!--c-->#b{stroke:red}"));
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev, view.sourceText()));
}

TEST(DocumentParityTests, Issue3706_RootClosingTagRepairKeepsElementSourcePosition) {
  auto breakAndUndo = []() {
    source::SourceView view =
        MustOpenSVG(R"(<svg xmlns="http://www.w3.org/2000/svg"><title id="t">q</title></svg>)");
    (void)ReplaceFirstInSource(view, "</title></", "<");
    (void)ReplaceFirstInSource(view, "<svg>", "</title></svg>");
    return view;
  };

  {
    source::SourceView view = breakAndUndo();
    EXPECT_TRUE(view.hasCleanSourceProjection());
    const std::uint64_t beforeRev = view.document().handle()->revision();
    auto res = view.document().querySelector("#t")->setTextContent("x");
    EXPECT_TRUE(res.has_value());
    ExpectParityOk(
        CompareEditedDocumentToFreshParse(view.document(), beforeRev, view.sourceText()));
  }
  {
    source::SourceView view = breakAndUndo();
    EXPECT_TRUE(view.hasCleanSourceProjection());
    const std::uint64_t beforeRev = view.document().handle()->revision();
    auto res = view.document().querySelector("#t")->setAttribute("class", "c");
    EXPECT_TRUE(res.has_value());
    ExpectParityOk(
        CompareEditedDocumentToFreshParse(view.document(), beforeRev, view.sourceText()));
  }
  {
    source::SourceView view = breakAndUndo();
    EXPECT_TRUE(view.hasCleanSourceProjection());
    const std::uint64_t beforeRev = view.document().handle()->revision();
    view.document().querySelector("#t")->remove();
    ExpectParityOk(
        CompareEditedDocumentToFreshParse(view.document(), beforeRev, view.sourceText()));
  }
  {
    source::SourceView view = breakAndUndo();
    EXPECT_TRUE(view.hasCleanSourceProjection());
    const std::uint64_t beforeRev = view.document().handle()->revision();
    const auto res =
        view.document().setElementTextContent(view.document().querySelector("#t").value(), "x");
    EXPECT_TRUE(res.applied);
    ExpectParityOk(
        CompareEditedDocumentToFreshParse(view.document(), beforeRev, view.sourceText()));
  }
}

TEST(DocumentParityTests, ComparatorSynchronizesAnimationTimeWithFreshParse) {
  source::SourceView view = MustOpenSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg" width="16" height="16"><rect id="r" width="4" height="4" fill="red"><set attributeName="fill" to="lime" dur="2s"/></rect></svg>)");
  SVGDocument& doc = view.document();
  doc.setTime(0.5);
  const std::uint64_t beforeRev = doc.handle()->revision();
  const auto res = doc.setElementAttribute(*doc.querySelector("#r"), "opacity", "0.8");
  EXPECT_TRUE(res.applied);
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev, view.sourceText()));
}

TEST(DocumentParityTests, ComparatorReportsDifferingRenderInstanceValues) {
  SVGDocument edited = MustParseSVG(
      R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="16" height="16"><rect id="r" width="4" height="4" transform="translate(2 3)"/></svg>)svg");
  SVGDocument fresh = MustParseSVG(
      R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="16" height="16"><rect id="r" width="4" height="4" transform="translate(5 7)"/></svg>)svg");
  DocumentParityOptions opts;
  opts.checkRevision = false;
  const ParityReport report = CompareDocumentsParity(edited, fresh, 0, opts);
  EXPECT_TRUE(report.hasCategory(ParityMismatchCategory::TypedState));
  EXPECT_THAT(
      testing::PrintToString(report),
      testing::AllOf(testing::HasSubstr("render/instances"),
                     testing::HasSubstr("first diff at [1]"), testing::HasSubstr("actual="),
                     testing::HasSubstr("expected="), testing::HasSubstr("matrix(1 0 0 1 2 3)"),
                     testing::HasSubstr("matrix(1 0 0 1 5 7)")));
}

TEST(DocumentParityComparatorSelfTest, FailsOnSameLengthDifferentPolygonAndPolylinePoints) {
  DocumentParityOptions opts;
  opts.checkTree = false;

  {
    constexpr std::string_view kPolygonSvg =
        R"(<svg xmlns="http://www.w3.org/2000/svg"><polygon id="pg" points="0,0 4,0 4,4"/></svg>)";
    SVGDocument edited = MustParseSVG(kPolygonSvg);
    SVGDocument fresh = MustParseSVG(kPolygonSvg);
    const std::uint64_t beforeRev = edited.handle()->revision();
    edited.querySelector("#pg")->cast<SVGPolygonElement>().setPoints(
        {Vector2d(0, 0), Vector2d(4, 0), Vector2d(8, 9)});
    const ParityReport report = CompareDocumentsParity(edited, fresh, beforeRev, opts);
    EXPECT_TRUE(report.hasCategory(ParityMismatchCategory::TypedState));
    EXPECT_THAT(testing::PrintToString(report),
                testing::AllOf(testing::HasSubstr("polygon(points=[0,0 4,0 8,9])"),
                               testing::HasSubstr("polygon(points=[0,0 4,0 4,4])")));
  }

  {
    constexpr std::string_view kPolylineSvg =
        R"(<svg xmlns="http://www.w3.org/2000/svg"><polyline id="pl" points="0,0 4,0 4,4"/></svg>)";
    SVGDocument edited = MustParseSVG(kPolylineSvg);
    SVGDocument fresh = MustParseSVG(kPolylineSvg);
    const std::uint64_t beforeRev = edited.handle()->revision();
    edited.querySelector("#pl")->cast<SVGPolylineElement>().setPoints(
        {Vector2d(0, 0), Vector2d(7, 2), Vector2d(4, 4)});
    const ParityReport report = CompareDocumentsParity(edited, fresh, beforeRev, opts);
    EXPECT_TRUE(report.hasCategory(ParityMismatchCategory::TypedState));
    EXPECT_THAT(testing::PrintToString(report),
                testing::AllOf(testing::HasSubstr("polyline(points=[0,0 7,2 4,4])"),
                               testing::HasSubstr("polyline(points=[0,0 4,0 4,4])")));
  }
}

}  // namespace
}  // namespace donner::svg::tests
