/// @file
/// Document parity tests verifying that an edited SVGDocument matches a fresh parse of its source
/// across tree structure, text content, typed SVG state, node source positions, and document
/// revision. Known open defects are tracked by GitHub issue number with a ratchet that fails if a
/// listed case starts passing.

#include <gmock/gmock.h>
#include <gtest/gtest-spi.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "donner/base/Length.h"
#include "donner/base/ParseWarningSink.h"
#include "donner/base/Transform.h"
#include "donner/base/tests/DomErrorTestUtils.h"
#include "donner/base/xml/XMLDocument.h"
#include "donner/base/xml/XMLNode.h"
#include "donner/base/xml/XMLParser.h"
#include "donner/base/xml/XMLSourceStore.h"
#include "donner/editor/tests/BitmapGoldenCompare.h"
#include "donner/svg/AllSVGElements.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/components/DescriptiveTextComponent.h"
#include "donner/svg/components/filter/FilterPrimitiveComponent.h"
#include "donner/svg/components/shape/RectComponent.h"
#include "donner/svg/parser/SVGParser.h"
#include "donner/svg/renderer/tests/RendererTestUtils.h"
#include "donner/svg/tests/DocumentParityCheck.h"
#include "donner/svg/tests/ParserTestUtils.h"

namespace donner::svg::tests {
namespace {

using testing::Eq;
using testing::Gt;
using testing::IsEmpty;
using testing::Not;
using testing::Optional;

/// Parse \p source with \p options and assert no fatal parse error.
SVGDocument MustParseSVG(std::string_view source, parser::SVGParser::Options options = {}) {
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  auto parsed = parser::SVGParser::ParseSVG(source, warnings, options);
  EXPECT_FALSE(parsed.hasError()) << (parsed.hasError() ? parsed.error().reason.str() : "");
  SVGDocument doc = std::move(parsed.result());
  doc.setCanvasSize(16, 16);
  return doc;
}

/// Apply an incremental source edit replacing the first occurrence of \p needle with \p
/// replacement.
xml::ApplySourceEditResult ReplaceFirstInSource(SVGDocument& document, std::string_view needle,
                                                std::string_view replacement) {
  const std::string_view source = document.source();
  const std::size_t pos = source.find(needle);
  if (pos == std::string_view::npos) {
    ADD_FAILURE() << "needle not found in document source: " << needle;
    return {};
  }
  return document.applySourceEdit(xml::XMLEditIntent{
      .range = SourceRange{FileOffset::Offset(pos), FileOffset::Offset(pos + needle.size())},
      .replacement = replacement,
      .sourceVersion = document.sourceVersion(),
  });
}

/// Emit a GoogleTest non-fatal failure if \p report contains any mismatch.
void ExpectParityOk(const ParityReport& report) {
  EXPECT_THAT(report.mismatches, IsEmpty()) << report;
}

/// Run a parity check that is currently expected to fail due to open issue \p issueNumber.
/// Fails the test if the case unexpectedly passes, so the known-failure list can only shrink.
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

/// Compare rendered pixels of \p edited against a fresh parse of `edited.source()` using the
/// canonical identity pixelmatch comparator.
void ExpectRenderedPixelsMatchFreshParse(SVGDocument& edited, std::string_view label,
                                         parser::SVGParser::Options options = {}) {
  SVGDocument fresh = MustParseSVG(edited.source(), options);
  const RendererBitmap actual = RenderDocumentWithActiveBackend(edited);
  const RendererBitmap expected = RenderDocumentWithActiveBackend(fresh);
  editor::tests::CompareBitmapToBitmap(actual, expected, label,
                                       editor::tests::PixelmatchIdentityParams());
}

// =============================================================================
// 1. Comparator & Ratchet Self-Tests
//    Prove that breaking each of the five parity dimensions (tree, text, typed
//    state, node positions, revision) or fixing a listed known failure causes
//    the test to fail.
// =============================================================================

TEST(DocumentParityComparatorSelfTest, FailsWhenTreeIsBrokenOnPurpose) {
  SVGDocument edited =
      MustParseSVG(R"(<svg xmlns="http://www.w3.org/2000/svg"><rect id="r"/></svg>)");
  SVGDocument fresh =
      MustParseSVG(R"(<svg xmlns="http://www.w3.org/2000/svg"><rect id="r"/></svg>)");

  // Mutate an XML attribute on edited without updating fresh.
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
  SVGDocument edited =
      MustParseSVG(R"(<svg xmlns="http://www.w3.org/2000/svg"><rect id="r" width="5"/></svg>)");
  SVGDocument fresh =
      MustParseSVG(R"(<svg xmlns="http://www.w3.org/2000/svg"><rect id="r" width="5"/></svg>)");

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

  // Revision did not advance past current revision, so the revision check must fail.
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
// 2. Baseline Positive Parity Cases (DOM edits, Source edits, Sampled Pixels)
// =============================================================================

TEST(DocumentParityTests, StructuredAttributeSetAndRemoveMatchFreshParseAndPixels) {
  SVGDocument doc = MustParseSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg" width="16" height="16"><rect id="r" x="2" y="2" width="6" height="6" fill="red"/></svg>)");
  auto rect = doc.querySelector("#r");
  ASSERT_THAT(rect, Optional(testing::_));

  const std::uint64_t revBeforeSet = doc.handle()->revision();
  const auto setResult = doc.setElementAttribute(*rect, "fill", "blue");
  EXPECT_TRUE(setResult.applied);
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, revBeforeSet));
  ExpectRenderedPixelsMatchFreshParse(doc, "structured-attr-set-fill");

  const std::uint64_t revBeforeRemove = doc.handle()->revision();
  const auto removeResult = doc.removeElementAttribute(*rect, "x");
  EXPECT_TRUE(removeResult.applied);
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, revBeforeRemove));
  ExpectRenderedPixelsMatchFreshParse(doc, "structured-attr-remove-x");
}

TEST(DocumentParityTests, StructuredInsertAndRemoveElementMatchFreshParseAndPixels) {
  SVGDocument doc = MustParseSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg" width="16" height="16"><g id="g"><rect id="a" width="4" height="4" fill="red"/></g></svg>)");
  auto group = doc.querySelector("#g");
  ASSERT_THAT(group, Optional(testing::_));

  SVGCircleElement circle = SVGCircleElement::Create(doc);
  circle.setAttribute("id", "b");
  circle.setAttribute("cx", "10");
  circle.setAttribute("cy", "10");
  circle.setAttribute("r", "4");
  circle.setAttribute("fill", "green");

  const std::uint64_t revBeforeInsert = doc.handle()->revision();
  const auto insertResult = doc.insertElement(*group, circle);
  EXPECT_TRUE(insertResult.applied);
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, revBeforeInsert));
  ExpectRenderedPixelsMatchFreshParse(doc, "structured-insert-circle");

  const std::uint64_t revBeforeRemove = doc.handle()->revision();
  const auto removeResult = doc.removeElement(circle);
  EXPECT_TRUE(removeResult.applied);
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, revBeforeRemove));
  ExpectRenderedPixelsMatchFreshParse(doc, "structured-remove-circle");
}

TEST(DocumentParityTests, SourceAttributeAndSubtreeEditMatchFreshParseAndPixels) {
  SVGDocument doc = MustParseSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg" width="16" height="16"><rect id="r" x="1" y="1" width="8" height="8" fill="red"/></svg>)");

  const std::uint64_t revBeforeAttr = doc.handle()->revision();
  const auto attrResult = ReplaceFirstInSource(doc, R"(fill="red")", R"(fill="lime")");
  EXPECT_TRUE(attrResult.applied);
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, revBeforeAttr));
  ExpectRenderedPixelsMatchFreshParse(doc, "source-edit-attr-fill");

  const std::uint64_t revBeforeSubtree = doc.handle()->revision();
  const auto subResult =
      ReplaceFirstInSource(doc, R"(<rect id="r" x="1" y="1" width="8" height="8" fill="lime"/>)",
                           R"(<circle id="c" cx="8" cy="8" r="6" fill="blue"/>)");
  EXPECT_TRUE(subResult.applied);
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, revBeforeSubtree));
  ExpectRenderedPixelsMatchFreshParse(doc, "source-edit-subtree-circle");
}

// =============================================================================
// 3. Edits That Need Care
// =============================================================================

TEST(DocumentParityTests, CareCase_TextThatBecomesOneEntityReference) {
  ExpectKnownFailure(3707, "CareCase_TextThatBecomesOneEntityReference", []() {
    SVGDocument doc = MustParseSVG(
        R"(<svg xmlns="http://www.w3.org/2000/svg"><text id="t">a&amp;l<tspan id="b"/>t;</text></svg>)");
    const std::uint64_t beforeRev = doc.handle()->revision();
    auto tspan = doc.querySelector("#b");
    ASSERT_THAT(tspan, Optional(testing::_));
    (void)doc.removeElement(*tspan);
    ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev));
  });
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
  EXPECT_THAT(editedG->insertBefore(xml::XMLNode::CreateDataNode(editedXml, "hel"), editedRect),
              Succeeds());
  EXPECT_THAT(editedG->insertBefore(xml::XMLNode::CreateDataNode(editedXml, "lo"), editedRect),
              Succeeds());
  EXPECT_THAT(
      freshG->insertBefore(xml::XMLNode::CreateDataNode(freshXml, "hello"), freshG->firstChild()),
      Succeeds());

  DocumentParityOptions opts;
  opts.checkNodePositions = false;
  opts.checkRevision = false;
  ExpectParityOk(CompareDocumentsParity(edited, fresh, edited.handle()->revision(), opts));
}

TEST(DocumentParityTests, CareCase_OpenedCommentSwallowsFollowingElements) {
  SVGDocument doc = MustParseSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><rect id="a" width="4" height="4"/><rect id="b" width="4" height="4"/></svg>)");
  (void)ReplaceFirstInSource(doc, R"(<rect id="a")", R"(<!--<rect id="a")");
  const std::uint64_t beforeCloseRev = doc.handle()->revision();
  const auto res = ReplaceFirstInSource(doc, R"(</svg>)", R"(--></svg>)");
  EXPECT_THAT(res, WasApplied());
  EXPECT_THAT(doc.querySelector("rect"), Eq(std::nullopt));
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeCloseRev));
}

/// How much of the source an edit replaces, besides what it changes.
enum class EditExtent {
  Smallest,       //!< Nothing. Text that is the same on both sides counts as in front of the edit.
  SmallestAtEnd,  //!< Nothing. Text that is the same on both sides counts as behind the edit.
  StartOfTags,    //!< From the start of the tag in front to the end of the next tag name.
  WholeTags,      //!< The tags around the change.
  WholeSource,    //!< All of the source.
};

void PrintTo(EditExtent extent, std::ostream* os) {
  switch (extent) {
    case EditExtent::Smallest: *os << "Smallest"; return;
    case EditExtent::SmallestAtEnd: *os << "SmallestAtEnd"; return;
    case EditExtent::StartOfTags: *os << "StartOfTags"; return;
    case EditExtent::WholeTags: *os << "WholeTags"; return;
    case EditExtent::WholeSource: *os << "WholeSource"; return;
  }
}

/// Change the source of \p doc to \p newSource with one edit.
xml::ApplySourceEditResult ChangeSource(SVGDocument& doc, std::string_view newSource,
                                        EditExtent extent) {
  const std::string old(doc.source());
  const std::size_t shorter = std::min(old.size(), newSource.size());
  const auto commonPrefix = [&](std::size_t limit) {
    std::size_t length = 0;
    while (length < limit && old[length] == newSource[length]) {
      ++length;
    }
    return length;
  };
  const auto commonSuffix = [&](std::size_t limit) {
    std::size_t length = 0;
    while (length < limit &&
           old[old.size() - length - 1] == newSource[newSource.size() - length - 1]) {
      ++length;
    }
    return length;
  };

  std::size_t suffix = extent == EditExtent::SmallestAtEnd ? commonSuffix(shorter) : 0;
  std::size_t start = commonPrefix(shorter - suffix);
  if (extent != EditExtent::SmallestAtEnd) {
    suffix = commonSuffix(shorter - start);
  }
  std::size_t end = old.size() - suffix;
  if (extent == EditExtent::StartOfTags || extent == EditExtent::WholeTags) {
    start = old.rfind('<', start);
    end = extent == EditExtent::WholeTags ? old.find('>', end) + 1 : old.find_first_of(" >", end);
  } else if (extent == EditExtent::WholeSource) {
    start = 0;
    end = old.size();
  }

  const std::size_t newEnd = newSource.size() - (old.size() - end);
  return doc.applySourceEdit(xml::XMLEditIntent{
      .range = SourceRange{FileOffset::Offset(start), FileOffset::Offset(end)},
      .replacement = newSource.substr(start, newEnd - start),
      .sourceVersion = doc.sourceVersion(),
  });
}

/// Edits of the content of the root element that add, remove or move the ends of a comment.
struct CommentEditCase {
  std::string_view name;
  std::vector<std::string_view> contents;  //!< The content at first, and after each edit.
  std::vector<std::string_view> kept;      //!< Elements that stay the same object.
};

void PrintTo(const CommentEditCase& value, std::ostream* os) {
  *os << value.name;
}

class CommentEditTests : public testing::TestWithParam<std::tuple<CommentEditCase, EditExtent>> {};

TEST_P(CommentEditTests, Issue3708_MatchesFreshParse) {
  const auto& [editCase, extent] = GetParam();
  const auto withRoot = [](std::string_view content) {
    return "<svg xmlns=\"http://www.w3.org/2000/svg\">" + std::string(content) + "</svg>";
  };
  SVGDocument doc = MustParseSVG(withRoot(editCase.contents.front()));
  std::vector<SVGElement> kept;
  for (const std::string_view selector : editCase.kept) {
    const std::optional<SVGElement> element = doc.querySelector(selector);
    ASSERT_THAT(element, Optional(testing::_)) << selector;
    kept.push_back(*element);
  }

  for (std::size_t i = 1; i < editCase.contents.size(); ++i) {
    const std::string source = withRoot(editCase.contents[i]);
    SCOPED_TRACE(source);
    const std::uint64_t beforeRev = doc.handle()->revision();
    const xml::ApplySourceEditResult result = ChangeSource(doc, source, extent);
    ASSERT_THAT(result, WasApplied());
    ASSERT_THAT(std::string(doc.source()), Eq(source));
    EXPECT_THAT(result.scope, Not(Eq(xml::ReparseScope::Document)));

    ParseWarningSink disabled = ParseWarningSink::Disabled();
    if (!parser::SVGParser::ParseSVG(source, disabled).hasError()) {
      EXPECT_THAT(result.diagnostic, Eq(std::nullopt));
      EXPECT_THAT(doc.xmlDocument().sourceDiagnostic(), Eq(std::nullopt));
      ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev));
    } else {
      EXPECT_THAT(doc.xmlDocument().sourceDiagnostic(), Not(Eq(std::nullopt)));
    }
  }

  for (std::size_t i = 0; i < kept.size(); ++i) {
    EXPECT_THAT(doc.querySelector(editCase.kept[i]), Optional(IsElement(kept[i])));
  }
}

INSTANTIATE_TEST_SUITE_P(
    CommentEdits, CommentEditTests,
    testing::Combine(
        testing::Values(
            CommentEditCase{"OpenThenClose",
                            {R"(<rect id="a"/><rect id="b"/><rect id="c"/>)",
                             R"(<!--<rect id="a"/><rect id="b"/><rect id="c"/>)",
                             R"(<!--<rect id="a"/><rect id="b"/>--><rect id="c"/>)"},
                            {"#c"}},
            CommentEditCase{
                "OpenThenCloseAtEndOfRoot",
                {R"(<rect id="a"/><rect id="b"/>)", R"(<rect id="a"/><!--<rect id="b"/>)",
                 R"(<rect id="a"/><!--<rect id="b"/>-->)"},
                {"#a"}},
            CommentEditCase{"CloseThenOpen",
                            {R"(<rect id="a"/><rect id="b"/><rect id="c"/>)",
                             R"(<rect id="a"/><rect id="b"/>--><rect id="c"/>)",
                             R"(<!--<rect id="a"/><rect id="b"/>--><rect id="c"/>)"},
                            {"#c"}},
            CommentEditCase{"RemoveStartThenEnd",
                            {R"(<!--<rect id="a"/><rect id="b"/>--><rect id="c"/>)",
                             R"(<rect id="a"/><rect id="b"/>--><rect id="c"/>)",
                             R"(<rect id="a"/><rect id="b"/><rect id="c"/>)"},
                            {"#c"}},
            CommentEditCase{
                "RemoveStartThenEndAtEndOfRoot",
                {R"(<rect id="a"/><!--<rect id="b"/>-->)", R"(<rect id="a"/><rect id="b"/>-->)",
                 R"(<rect id="a"/><rect id="b"/>)"},
                {"#a"}},
            CommentEditCase{"RemoveEndThenStart",
                            {R"(<!--<rect id="a"/><rect id="b"/>--><rect id="c"/>)",
                             R"(<!--<rect id="a"/><rect id="b"/><rect id="c"/>)",
                             R"(<rect id="a"/><rect id="b"/><rect id="c"/>)"},
                            {"#c"}},
            CommentEditCase{"OpenAndUndo",
                            {R"(<rect id="a"/><rect id="b"/><rect id="c"/>)",
                             R"(<!--<rect id="a"/><rect id="b"/><rect id="c"/>)",
                             R"(<rect id="a"/><rect id="b"/><rect id="c"/>)"},
                            {"#a", "#b", "#c"}},
            CommentEditCase{"BothEndsAtOnce",
                            {R"(<rect id="a"/><rect id="b"/><rect id="c"/>)",
                             R"(<rect id="a"/><!--<rect id="b"/>--><rect id="c"/>)",
                             R"(<rect id="a"/><rect id="b"/><rect id="c"/>)"},
                            {"#a", "#c"}},
            CommentEditCase{"OnSeparateLines",
                            {"\n  <rect id='a'/>\n  <rect id='b'/>\n  <rect id='c'/>\n",
                             "\n  <!--<rect id='a'/>\n  <rect id='b'/>\n  <rect id='c'/>\n",
                             "\n  <!--<rect id='a'/>\n  <rect id='b'/>-->\n  <rect id='c'/>\n",
                             "\n  <rect id='a'/>\n  <rect id='b'/>-->\n  <rect id='c'/>\n",
                             "\n  <rect id='a'/>\n  <rect id='b'/>\n  <rect id='c'/>\n"},
                            {"#c"}},
            CommentEditCase{
                "TypedOneCharacterAtATime",
                {"\n<rect id='a'/>\n<rect id='b'/>\n", "\n<<rect id='a'/>\n<rect id='b'/>\n",
                 "\n<!<rect id='a'/>\n<rect id='b'/>\n", "\n<!-<rect id='a'/>\n<rect id='b'/>\n",
                 "\n<!--<rect id='a'/>\n<rect id='b'/>\n",
                 "\n<!--<rect id='a'/>-\n<rect id='b'/>\n",
                 "\n<!--<rect id='a'/>--\n<rect id='b'/>\n",
                 "\n<!--<rect id='a'/>-->\n<rect id='b'/>\n"},
                {"#b"}},
            CommentEditCase{"InsideGroup",
                            {R"(<g id="g"><rect id="a"/><rect id="b"/></g><rect id="c"/>)",
                             R"(<g id="g"><rect id="a"/><!--<rect id="b"/></g><rect id="c"/>)",
                             R"(<g id="g"><rect id="a"/><!--<rect id="b"/>--></g><rect id="c"/>)",
                             R"(<g id="g"><rect id="a"/><rect id="b"/>--></g><rect id="c"/>)",
                             R"(<g id="g"><rect id="a"/><rect id="b"/></g><rect id="c"/>)"},
                            {"#g", "#a", "#c"}},
            CommentEditCase{"AroundGroup",
                            {R"(<g id="g"><rect id="a"/></g><rect id="c"/>)",
                             R"(<!--<g id="g"><rect id="a"/></g><rect id="c"/>)",
                             R"(<!--<g id="g"><rect id="a"/></g>--><rect id="c"/>)",
                             R"(<!--<g id="g"><rect id="a"/></g><rect id="c"/>)",
                             R"(<g id="g"><rect id="a"/></g><rect id="c"/>)"},
                            {"#c"}},
            CommentEditCase{"AroundTspan",
                            {R"(<text id="t">a<tspan id="s">b</tspan>c</text>)",
                             R"(<text id="t">a<!--<tspan id="s">b</tspan>c</text>)",
                             R"(<text id="t">a<!--<tspan id="s">b</tspan>-->c</text>)",
                             R"(<text id="t">a<tspan id="s">b</tspan>-->c</text>)",
                             R"(<text id="t">a<tspan id="s">b</tspan>c</text>)"},
                            {"#t"}},
            CommentEditCase{"MoveEnd",
                            {R"(<!--<rect id="a"/><rect id="b"/>--><rect id="c"/>)",
                             R"(<!--<rect id="a"/>--><rect id="b"/>--><rect id="c"/>)",
                             R"(<!--<rect id="a"/>--><rect id="b"/><rect id="c"/>)"},
                            {"#c"}},
            CommentEditCase{"OpenBeforeOtherComment",
                            {R"(<rect id="a"/><!--note--><rect id="c"/>)",
                             R"(<!--<rect id="a"/><!--note--><rect id="c"/>)",
                             R"(<rect id="a"/><!--note--><rect id="c"/>)"},
                            {"#c"}}),
        testing::Values(EditExtent::Smallest, EditExtent::SmallestAtEnd, EditExtent::StartOfTags,
                        EditExtent::WholeTags, EditExtent::WholeSource)),
    [](const testing::TestParamInfo<CommentEditTests::ParamType>& info) {
      return std::string(std::get<0>(info.param).name) + "_" +
             testing::PrintToString(std::get<1>(info.param));
    });

// The positions of the root tags follow the changes that the document writes into its source.
TEST(DocumentParityTests, WholeSourceEditsAfterDomChangesKeepTheirScope) {
  SVGDocument doc = MustParseSVG(R"(<svg xmlns="http://www.w3.org/2000/svg"/>)");
  SVGElement root = doc.svgElement();
  SVGElement rect = SVGRectElement::Create(doc);
  ASSERT_THAT(rect.setAttribute("id", "a"), Succeeds());
  ASSERT_THAT(root.insertBefore(rect, std::nullopt), Succeeds());
  ASSERT_THAT(root.setAttribute("id", "root"), Succeeds());
  ASSERT_THAT(root.insertBefore(SVGCircleElement::Create(doc), std::nullopt), Succeeds());

  const std::string opened = [&] {
    std::string source(doc.source());
    return source.insert(source.find("<circle"), "<!--");
  }();
  const std::string closed = [&] {
    std::string source = opened;
    return source.insert(source.find("</svg>"), "-->");
  }();
  for (const std::string& source : {opened, closed}) {
    SCOPED_TRACE(source);
    const std::uint64_t beforeRev = doc.handle()->revision();
    const xml::ApplySourceEditResult result = ChangeSource(doc, source, EditExtent::WholeSource);
    ASSERT_THAT(result, WasApplied());
    EXPECT_THAT(std::string(doc.source()), Eq(source));
    EXPECT_THAT(result.scope, Eq(xml::ReparseScope::ElementSubtree));
    if (source == closed) {
      ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev));
    }
  }
  EXPECT_THAT(doc.querySelector("#a"), Optional(IsElement(rect)));
  EXPECT_THAT(doc.querySelector("circle"), Eq(std::nullopt));
}

// Only the edits that add the two ends of the comment parse the content of the root element.
TEST(DocumentParityTests, EditsWhileACommentIsOpenKeepTheirScope) {
  using xml::ReparseScope;
  SVGDocument doc = MustParseSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><rect id="a" width="7"/><g id="g"><rect id="b" height="9"/></g><text id="t">hi</text></svg>)");
  EXPECT_THAT(ReplaceFirstInSource(doc, R"(rect id="a")", R"(!--<rect id="a")").scope,
              Eq(ReparseScope::ElementSubtree));
  ASSERT_THAT(doc.xmlDocument().sourceDiagnostic(), Not(Eq(std::nullopt)));

  for (const auto& [before, after, scope] :
       std::vector<std::tuple<std::string_view, std::string_view, ReparseScope>>{
           {"7", "8", ReparseScope::AttributeValue},
           {"9", "5", ReparseScope::AttributeValue},
           {" height", R"( y="4" height)", ReparseScope::OpeningTag},
           {"hi", "ho", ReparseScope::TextNode},
           {" width", R"( y="6" width)", ReparseScope::OpeningTag},
           {"!--<", "!--x<", ReparseScope::OpeningTag}}) {
    SCOPED_TRACE(after);
    const auto result = ReplaceFirstInSource(doc, before, after);
    EXPECT_THAT(result, WasApplied());
    EXPECT_THAT(result.scope, Eq(scope));
  }

  const std::uint64_t beforeRev = doc.handle()->revision();
  EXPECT_THAT(ReplaceFirstInSource(doc, "<g", "--><g").scope, Eq(ReparseScope::ElementSubtree));
  EXPECT_THAT(doc.xmlDocument().sourceDiagnostic(), Eq(std::nullopt));
  EXPECT_THAT(doc.querySelector("#a"), Eq(std::nullopt));
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev));
}

TEST(DocumentParityTests, CareCase_OutsideRootElementCommentsAndWhitespace) {
  SVGDocument doc = MustParseSVG(
      R"(<!--lead--><svg xmlns="http://www.w3.org/2000/svg"><rect id="r" width="4" height="4"/></svg>)");
  const std::uint64_t beforeRev = doc.handle()->revision();
  const auto res = ReplaceFirstInSource(doc, "<!--lead-->", "<!--updated-->\n");
  EXPECT_TRUE(res.applied);
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev));
}

TEST(DocumentParityTests, CareCase_ChangedXmlnsReprojectsSubtreeElementTypes) {
  SVGDocument doc = MustParseSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><g xmlns="urn:foreign"><rect id="c" width="4" height="4"/></g></svg>)");
  const std::uint64_t beforeRev = doc.handle()->revision();
  const auto res = ReplaceFirstInSource(doc, R"( xmlns="urn:foreign")", "");
  EXPECT_TRUE(res.applied);
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev));
}

TEST(DocumentParityTests, CareCase_DoctypeAndEntityEditReparses) {
  ExpectKnownFailure(3709, "CareCase_DoctypeAndEntityEditReparses", []() {
    SVGDocument doc = MustParseSVG(
        R"(<!DOCTYPE svg [<!ENTITY v "red">]><svg xmlns="http://www.w3.org/2000/svg"><rect id="r" width="4" height="4" fill="&v;"/></svg>)");
    const std::uint64_t beforeRev = doc.handle()->revision();
    const auto res = ReplaceFirstInSource(doc, R"(<!ENTITY v "red">)", R"(<!ENTITY v "blue">)");
    EXPECT_TRUE(res.applied);
    ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev));
  });
}

// =============================================================================
// 4. Open Evidence Issues (Ratcheted Known Failures & Live Regression Checks)
// =============================================================================

TEST(DocumentParityTests, Issue3269_MoveParsedElementUndoesTypedSetter) {
  SVGDocument doc = MustParseSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><g id="to"/><use id="u" href="#a"/></svg>)");
  const std::uint64_t beforeRev = doc.handle()->revision();
  auto use = doc.querySelector("#u")->cast<SVGUseElement>();
  use.setHref("#b");
  doc.querySelector("#to")->appendChild(use);
  EXPECT_THAT(use.href(), Eq("#b"));
  EXPECT_THAT(use.getAttribute("href"), Optional(Eq("#b")));
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev));
}

TEST(DocumentParityTests, Issue3273_UnbalancedQuoteLetsAttrEditWriteWrongTag) {
  ExpectKnownFailure(3273, "Issue3273_UnbalancedQuoteLetsAttrEditWriteWrongTag", []() {
    SVGDocument doc = MustParseSVG(
        R"(<svg xmlns="http://www.w3.org/2000/svg"><rect a="1"/><rect b="' />"/></svg>)");
    auto first = doc.svgElement().firstChild();
    ASSERT_THAT(first, Optional(testing::_));
    auto second = first->nextSibling();
    ASSERT_THAT(second, Optional(testing::_));

    (void)ReplaceFirstInSource(doc, R"(a="1")", R"(a='1")");
    const std::string sourceBefore = std::string(doc.source());
    const auto attrRes = doc.setElementAttribute(*second, "b", "z");
    // Expected: edit on second element is refused because its bytes are now inside the first tag.
    EXPECT_FALSE(attrRes.applied);
    EXPECT_THAT(std::string(doc.source()), Eq(sourceBefore));
  });
}

TEST(DocumentParityTests, Issue3278_TypedSettersDoNotUpdateContentAttribute) {
  {
    SVGDocument doc = MustParseSVG(
        R"(<svg xmlns="http://www.w3.org/2000/svg"><rect id="r" width="1" height="2" rx="1"/></svg>)");
    const std::uint64_t beforeRev = doc.handle()->revision();
    auto rect = doc.querySelector("#r")->cast<SVGRectElement>();
    rect.setWidth(Lengthd(7, Lengthd::Unit::None));
    rect.setRx(std::nullopt);
    ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev));
  }

  {
    SVGDocument doc = MustParseSVG(
        R"(<svg xmlns="http://www.w3.org/2000/svg"><defs><linearGradient id="g" x1="1"><stop id="s" offset="0.1"/></linearGradient></defs></svg>)");
    const std::uint64_t beforeRev = doc.handle()->revision();
    doc.querySelector("#g")->cast<SVGLinearGradientElement>().setX1(
        Lengthd(7, Lengthd::Unit::None));
    doc.querySelector("#s")->cast<SVGStopElement>().setOffset(0.5f);
    ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev));
  }
}

TEST(DocumentParityTests, Issue3279_DomSettersDoNotUpdateSourceText) {
  ExpectKnownFailure(3279, "Issue3279_SetIdClassStyleHrefAppendAndStyleContents", []() {
    SVGDocument doc = MustParseSVG(
        R"(<svg xmlns="http://www.w3.org/2000/svg"><style id="s">rect{fill:red}</style><rect id="a" class="c" style="fill:red"/><use id="u" href="#a"/><text id="t">old</text></svg>)");
    const std::uint64_t beforeRev = doc.handle()->revision();
    auto rect = doc.querySelector("#a").value();
    rect.setId("b");
    rect.setClassName("d");
    rect.setStyle("fill:lime");
    doc.querySelector("#u")->cast<SVGUseElement>().setHref("#b");
    doc.querySelector("#t")->cast<SVGTextElement>().appendText("more");
    doc.querySelector("#s")->cast<SVGStyleElement>().setContents("rect{fill:blue}");
    ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev));
  });
}

TEST(DocumentParityTests, Issue3280_SetAttributeIgnoredAfterTypedSetter) {
  SVGDocument doc = MustParseSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><rect id="r" width="1" height="2"/></svg>)");
  const std::uint64_t beforeRev = doc.handle()->revision();
  auto rect = doc.querySelector("#r")->cast<SVGRectElement>();
  rect.setWidth(Lengthd(7, Lengthd::Unit::None));
  rect.setAttribute("width", "3");
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev));
}

TEST(DocumentParityTests, Issue3296_SplittingSelfClosingTagPreservesNewElement) {
  SVGDocument doc = MustParseSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><rect id="q" x="1" y="2"/><circle id="r" r="2"/></svg>)");
  auto first = doc.querySelector("#q").value();
  const std::uint64_t beforeRev = doc.handle()->revision();
  (void)ReplaceFirstInSource(doc, R"(1" y)", R"(1"/><rect y)");
  (void)doc.removeElement(first);
  EXPECT_THAT(std::string(doc.source()), testing::HasSubstr(R"(<rect y="2"/>)"));
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev));
}

TEST(DocumentParityTests, Issue3309_PatternLengthEditedDuringAnimation) {
  SVGDocument doc = MustParseSVG(
      R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="16" height="16"><style>pattern { width: 6px; }</style><defs><pattern id="p" patternUnits="userSpaceOnUse" width="4" height="16"><set attributeName="width" to="8" dur="1s"/><rect width="2" height="16" fill="red"/></pattern></defs><rect width="16" height="16" fill="url(#p)"/></svg>)svg");
  doc.setTime(0.5);
  (void)RenderDocumentWithActiveBackend(doc);

  const std::uint64_t beforeRev = doc.handle()->revision();
  (void)doc.querySelector("#p")->setAttribute("width", "12");
  doc.setTime(2.0);
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev));

  SVGDocument fresh = MustParseSVG(doc.source());
  fresh.setTime(2.0);
  const RendererBitmap actual = RenderDocumentWithActiveBackend(doc);
  const RendererBitmap expected = RenderDocumentWithActiveBackend(fresh);
  editor::tests::CompareBitmapToBitmap(actual, expected, "issue-3309-pattern-width",
                                       editor::tests::PixelmatchIdentityParams());
}

TEST(DocumentParityTests, Issue3328_RemovedXmlNodeKeepsStaleSourcePosition) {
  ExpectKnownFailure(3328, "Issue3328_RemovedXmlNodeKeepsStaleSourcePosition", []() {
    auto parsed = xml::XMLParser::Parse(R"(<svg><r n="a"/><r n="b"/></svg>)");
    ASSERT_FALSE(parsed.hasError());
    xml::XMLDocument xmlDoc = std::move(parsed.result());
    xml::XMLNode svg = xmlDoc.root().firstChild().value();
    xml::XMLNode oldFirst = svg.firstChild().value();
    oldFirst.remove();

    const std::string_view src = xmlDoc.source();
    const std::size_t pos = src.find(R"(<r n="b"/>)");
    ASSERT_NE(pos, std::string_view::npos);
    (void)xmlDoc.applySourceEdit(xml::XMLEditIntent{
        .range = SourceRange{FileOffset::Offset(pos), FileOffset::Offset(pos)},
        .replacement = "<c/>",
        .sourceVersion = xmlDoc.sourceVersion(),
    });

    const std::string sourceBefore = std::string(xmlDoc.source());
    const auto remRes = xmlDoc.removeNode(oldFirst);
    EXPECT_FALSE(remRes.applied);
    EXPECT_THAT(std::string(xmlDoc.source()), Eq(sourceBefore));
  });
}

TEST(DocumentParityTests, Issue3409_SourceEditWithInvalidAttributeKeepsChildren) {
  SVGDocument doc =
      MustParseSVG(R"(<svg xmlns="http://www.w3.org/2000/svg"><g id="g"><rect/></g></svg>)");
  const std::uint64_t beforeRev = doc.handle()->revision();
  const auto res = ReplaceFirstInSource(
      doc, "<rect/>",
      R"(<g id="a" fill="%%"><rect id="c" width="4"/></g><rect id="b" width="5"/>)");
  EXPECT_THAT(res, WasApplied());
  EXPECT_THAT(res.diagnostic, Not(Eq(std::nullopt)));
  EXPECT_THAT(doc.querySelector("#a > #c"), Not(Eq(std::nullopt)));
  EXPECT_THAT(doc.querySelector("#g > #b"), Not(Eq(std::nullopt)));
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev));
}

TEST(DocumentParityTests, Issue3409_SourceEditWithInvalidAttributesKeepsTexts) {
  SVGDocument doc = MustParseSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><g><text id="t">old</text></g></svg>)");
  const std::uint64_t beforeRev = doc.handle()->revision();
  (void)ReplaceFirstInSource(doc, R"(<text id="t">old</text>)",
                             R"(<text id="t" fill="%%">new</text><text id="u" fill="%%">u</text>)");
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev));
}

TEST(DocumentParityTests, Issue3409_NestedInvalidAttributesKeepAllDescendants) {
  SVGDocument doc = MustParseSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><g id="host"><rect id="old"/><g id="kept"><rect id="inner" width="3"/></g></g></svg>)");
  const SVGElement kept = doc.querySelector("#kept").value();
  const SVGElement inner = doc.querySelector("#inner").value();
  const std::uint64_t beforeRev = doc.handle()->revision();
  const auto res = ReplaceFirstInSource(
      doc, R"(<rect id="old"/>)",
      R"(<g fill="%%"><g stroke="%%"><text fill="%%">a<tspan fill="%%">b</tspan></text></g><rect id="c" width="bad"/><rect id="d" width="4"/></g>)");
  EXPECT_THAT(res, WasApplied());
  EXPECT_THAT(doc.querySelector("text > tspan"), Not(Eq(std::nullopt)));
  EXPECT_THAT(doc.querySelector("#d"), Not(Eq(std::nullopt)));
  EXPECT_THAT(doc.querySelector("#kept"), Optional(IsElement(kept)));
  EXPECT_THAT(doc.querySelector("#inner"), Optional(IsElement(inner)));
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev));
}

TEST(DocumentParityTests, Issue3409_InsertedElementWithInvalidAttributeIsDrawn) {
  SVGDocument doc = MustParseSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><g><rect id="old" width="4" height="4"/></g></svg>)");
  // Clear the dirty flags of the parse, so that only the edit can cause the next style update.
  (void)RenderDocumentWithActiveBackend(doc);
  const auto res = ReplaceFirstInSource(
      doc, R"(<rect id="old")",
      R"(<rect id="new" x="8" width="8" height="8" stroke="%%" fill="red"/><rect id="old")");
  EXPECT_THAT(res, WasApplied());
  EXPECT_THAT(res.diagnostic, Not(Eq(std::nullopt)));
  ExpectRenderedPixelsMatchFreshParse(doc, "issue3409-invalid-attribute-insert");
}

TEST(DocumentParityTests, Issue3409_NamespaceEditWithInvalidAttribute) {
  SVGDocument doc = MustParseSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><g xmlns="urn:x" fill="%%"><rect id="c"/></g></svg>)");
  const std::uint64_t beforeRev = doc.handle()->revision();
  (void)ReplaceFirstInSource(doc, R"( xmlns="urn:x")", "");
  EXPECT_THAT(doc.querySelector("#c"), Not(Eq(std::nullopt)));
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev));
}

/// Check that \p doc, including its text, matches a fresh parse of its source.
void ExpectSameTextAsFreshParse(SVGDocument& doc, std::uint64_t beforeRev) {
  DocumentParityOptions options;
  // The value range of an element covers only one of its texts. It differs from a fresh parse after
  // two texts became neighbors, which has nothing to do with the white space.
  options.checkNodePositions = false;
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev, options));
}

/// Create a `<tspan>` with \p id that is not in the document yet.
SVGTSpanElement CreateTSpan(SVGDocument& doc, std::string_view id) {
  SVGTSpanElement span = SVGTSpanElement::Create(doc);
  span.setAttribute("id", id);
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
    SVGDocument doc =
        MustParseSVG("<svg xmlns=\"http://www.w3.org/2000/svg\"><text id=\"t\" x=\"10\" y=\"40\" " +
                     std::string(attribute) +
                     ">Hel\n  <tspan id=\"b\">x</tspan>you</text><text id=\"o\"/></svg>");
    SVGElement span = doc.querySelector("#b").value();
    const std::uint64_t beforeRev = doc.handle()->revision();
    doc.querySelector("#o")->appendChild(span);
    EXPECT_THAT(doc.querySelector("#t")->textContent(), Eq("Hel\n  you"));
    EXPECT_THAT(std::string(doc.source()), testing::HasSubstr(">Hel\n  you</text>"));
    EXPECT_THAT(doc.querySelector("#o > #b"), Optional(IsElement(span)));
    ExpectSameTextAsFreshParse(doc, beforeRev);
  }
}

TEST(DocumentParityTests, Issue3410_InsertingTspanKeepsWhitespaceInSource) {
  for (const std::string_view attribute : kWhitespaceAttributes) {
    SCOPED_TRACE(attribute);
    SVGDocument doc = MustParseSVG(
        "<svg xmlns=\"http://www.w3.org/2000/svg\">\n  <text id=\"t\" x=\"10\" y=\"40\" " +
        std::string(attribute) + ">a\n    <tspan id=\"b\">b</tspan>\n  </text>\n" +
        "  <text id=\"empty\"/>\n</svg>");
    const std::uint64_t beforeRev = doc.handle()->revision();
    SVGElement text = *doc.querySelector("#t");
    const RcString content = text.textContent();
    text.insertBefore(CreateTSpan(doc, "first"), doc.querySelector("#b"));
    text.appendChild(CreateTSpan(doc, "last"));
    doc.querySelector("#empty")->appendChild(CreateTSpan(doc, "only"));
    EXPECT_THAT(text.textContent(), Eq(content));
    ExpectSameTextAsFreshParse(doc, beforeRev);
  }
}

TEST(DocumentParityTests, Issue3410_LinkInTextKeepsWhitespaceInSource) {
  SVGDocument doc = MustParseSVG(
      "<svg xmlns=\"http://www.w3.org/2000/svg\"><text id=\"t\" x=\"10\" y=\"40\">x\n"
      "  <a id=\"a\">y\n    <tspan id=\"b\">b</tspan>z\n  </a></text><text id=\"o\"/></svg>");
  const std::uint64_t beforeRev = doc.handle()->revision();
  SVGElement link = *doc.querySelector("#a");
  link.insertBefore(CreateTSpan(doc, "first"), doc.querySelector("#b"));
  link.appendChild(CreateTSpan(doc, "last"));
  ExpectSameTextAsFreshParse(doc, beforeRev);

  const std::uint64_t beforeMove = doc.handle()->revision();
  doc.querySelector("#o")->appendChild(*doc.querySelector("#b"));
  ExpectSameTextAsFreshParse(doc, beforeMove);
}

TEST(DocumentParityTests, Issue3410_ElementsWithoutDrawnTextKeepWhitespaceInSource) {
  for (const std::string_view tag : {"title", "desc", "metadata", "style"}) {
    SCOPED_TRACE(tag);
    const std::string name(tag);
    SVGDocument doc = MustParseSVG("<svg xmlns=\"http://www.w3.org/2000/svg\"><" + name +
                                   " id=\"d\">a{}\n</" + name + "></svg>");
    SVGElement description = *doc.querySelector("#d");
    description.appendChild(CreateTSpan(doc, "s"));
    EXPECT_THAT(description.textContent(), Eq("a{}\n"));
    SVGDocument fresh = MustParseSVG(doc.source());
    EXPECT_THAT(fresh.querySelector("#d")->textContent(), Eq("a{}\n"));
  }
}

TEST(DocumentParityTests, Issue3410_MovingTspanOutOfTextAndBackRestoresSource) {
  SVGDocument doc = MustParseSVG(
      "<svg xmlns=\"http://www.w3.org/2000/svg\">\n  <text id=\"t\" x=\"10\" y=\"40\">Hel\n"
      "    <tspan id=\"b\">x</tspan><tspan id=\"c\"/></text>\n"
      "  <g id=\"g\">\n    <rect/>\n  </g>\n</svg>");
  const std::string sourceBefore(doc.source());
  SVGElement span = doc.querySelector("#b").value();
  doc.querySelector("#g")->appendChild(span);
  EXPECT_THAT(std::string(doc.source()), testing::HasSubstr("<rect/>\n    <tspan id=\"b\">"));
  EXPECT_THAT(std::string(doc.source()), testing::HasSubstr("Hel\n    <tspan id=\"c\"/>"));

  const std::uint64_t beforeUndo = doc.handle()->revision();
  doc.querySelector("#t")->insertBefore(span, doc.querySelector("#c"));
  EXPECT_THAT(std::string(doc.source()), Eq(sourceBefore));
  EXPECT_THAT(doc.querySelector("#t > #b"), Optional(IsElement(span)));
  ExpectSameTextAsFreshParse(doc, beforeUndo);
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
    SVGDocument doc = MustParseSVG(
        "<svg xmlns=\"http://www.w3.org/2000/svg\" xmlns:s=\"http://www.w3.org/2000/svg\">" +
        texts + "</svg>");
    SVGElement span = doc.querySelector("#b").value();
    const std::uint64_t beforeRev = doc.handle()->revision();
    doc.querySelector("#to")->insertBefore(span, doc.querySelector("#d"));
    EXPECT_THAT(std::string(doc.source()), testing::HasSubstr(">Hel\n  you</text>"));
    EXPECT_THAT(
        std::string(doc.source()),
        testing::HasSubstr(">a\n  <s:tspan id=\"b\" fill=\"%%\" "
                           "xmlns:s=\"http://www.w3.org/2000/svg\"><s:tspan id=\"c\">x</s:tspan>"
                           "</s:tspan><tspan id=\"d\">d</tspan>\n</text>"));
    EXPECT_THAT(doc.querySelector("#to > #b"), Optional(IsElement(span)));
    ExpectSameTextAsFreshParse(doc, beforeRev);
  }
}

TEST(DocumentParityTests, Issue3410_InsertedTspanWithNewPrefixKeepsWhitespace) {
  SVGDocument doc = MustParseSVG(
      "<s:svg xmlns:s=\"http://www.w3.org/2000/svg\"><s:text id=\"t\" x=\"10\" y=\"40\">a\n"
      "  <s:tspan id=\"b\">b</s:tspan>\n</s:text></s:svg>");
  const std::uint64_t beforeRev = doc.handle()->revision();
  SVGTSpanElement outer = CreateTSpan(doc, "outer");
  outer.setAttribute("fill", "%%");
  outer.appendChild(CreateTSpan(doc, "inner"));
  doc.querySelector("#t")->insertBefore(outer, doc.querySelector("#b"));
  EXPECT_THAT(std::string(doc.source()), testing::HasSubstr(">a\n  <s:tspan "));
  EXPECT_THAT(
      std::string(doc.source()),
      testing::HasSubstr("<s:tspan id=\"inner\"/></s:tspan><s:tspan id=\"b\">b</s:tspan>\n<"));
  ExpectSameTextAsFreshParse(doc, beforeRev);
}

/// The line break that an insertion adds between shapes is only in the source. A fresh parse has a
/// text node for it that the edited document lacks, so this does not compare the two.
TEST(DocumentParityTests, Issue3410_InsertedShapeKeepsItsOwnLine) {
  for (const std::string_view attribute : {"", R"( xml:space="preserve")"}) {
    SCOPED_TRACE(attribute);
    SVGDocument doc =
        MustParseSVG("<svg xmlns=\"http://www.w3.org/2000/svg\"" + std::string(attribute) +
                     ">\n  <a id=\"a\">\n    <rect id=\"r\"/>\n  </a>\n</svg>");
    SVGRectElement rect = SVGRectElement::Create(doc);
    rect.setAttribute("id", "n");
    doc.querySelector("#a")->insertBefore(rect, doc.querySelector("#r"));
    EXPECT_THAT(std::string(doc.source()),
                testing::HasSubstr("\n    <rect id=\"n\"/>\n    <rect id=\"r\"/>\n"));
    EXPECT_THAT(doc.querySelector("#a > #n + #r"), Not(Eq(std::nullopt)));
  }
}

TEST(DocumentParityTests, Issue3411_TextOverContentLimitReordersText) {
  parser::SVGParser::Options opts;
  opts.maximumContentProjectionChunks = 5;
  SVGDocument doc = MustParseSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><text id="t" x="10" y="40">a<tspan id="p">P</tspan>WWW<tspan id="q">Q</tspan></text></svg>)",
      opts);
  const std::uint64_t beforeRev = doc.handle()->revision();
  (void)ReplaceFirstInSource(doc, "</text>", "<tspan/>b<tspan/>c</text>");
  DocumentParityOptions parityOpts;
  parityOpts.parseOptions = opts;
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev, parityOpts));
}

TEST(DocumentParityTests, Issue3429_XmlNodeMutationDoesNotUpdateSvgState) {
  ExpectKnownFailure(3429, "Issue3429_XmlNodeMutationDoesNotUpdateSvgState", []() {
    SVGDocument doc = MustParseSVG(
        R"(<svg xmlns="http://www.w3.org/2000/svg"><rect id="r" class="a" width="5" height="10"/></svg>)");
    const std::uint64_t beforeRev = doc.handle()->revision();
    xml::XMLNode rectNode = doc.xmlDocument().root().firstChild()->firstChild().value();
    rectNode.setAttribute("width", "15");
    rectNode.setAttribute("id", "n");
    rectNode.setAttribute("class", "b");
    ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev));
  });
}

TEST(DocumentParityTests, Issue3458_XmlNodeAncestorAppendLeavesCycle) {
  auto parsed = xml::XMLParser::Parse(R"(<svg><g id="p"><rect id="c"/></g></svg>)");
  ASSERT_FALSE(parsed.hasError());
  xml::XMLDocument xmlDoc = std::move(parsed.result());
  xml::XMLNode p = xmlDoc.root().firstChild()->firstChild().value();
  xml::XMLNode c = p.firstChild().value();
  c.appendChild(p);
  // Ancestor insertion is rejected; p must still be parent of c, not child of c.
  EXPECT_THAT(c.firstChild(), Eq(std::nullopt));
  EXPECT_THAT(p.firstChild(), Optional(Eq(c)));
}

TEST(DocumentParityTests, Issue3459_SetAttributeRejectsInvalidName) {
  SVGDocument doc = MustParseSVG(R"(<svg xmlns="http://www.w3.org/2000/svg"><rect id="c"/></svg>)");
  const std::string sourceBefore = std::string(doc.source());
  const std::uint64_t beforeRev = doc.handle()->revision();
  for (const std::string_view badName : {"a b", "", "x><y"}) {
    const auto res = doc.querySelector("#c")->setAttribute(xml::XMLQualifiedNameRef(badName), "v");
    ASSERT_FALSE(res.has_value()) << "name=" << badName;
    EXPECT_THAT(res.error().type, Eq(DomErrorType::InvalidCharacterError));
  }
  EXPECT_THAT(std::string(doc.source()), Eq(sourceBefore));
  DocumentParityOptions opts;
  opts.expectMutation = false;
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev, opts));

  SVGDocument builtDoc;
  SVGRectElement builtRect = SVGRectElement::Create(builtDoc);
  builtDoc.svgElement().appendChild(builtRect);
  for (const std::string_view badName : {"a b", "", "x><y"}) {
    const auto res = builtRect.setAttribute(xml::XMLQualifiedNameRef(badName), "v");
    ASSERT_FALSE(res.has_value()) << "name=" << badName;
    EXPECT_THAT(res.error().type, Eq(DomErrorType::InvalidCharacterError));
  }
}

TEST(DocumentParityTests, Issue3494_ParentKeepsOldContentAfterChildRepaired) {
  ExpectKnownFailure(3494, "Issue3494_ParentKeepsOldContentAfterChildRepaired", []() {
    SVGDocument doc = MustParseSVG(R"(<svg xmlns="http://www.w3.org/2000/svg"><g>x</g></svg>)");
    const std::size_t groupPos = doc.source().find("<g>x</g>");
    ASSERT_THAT(groupPos, testing::Ne(std::string_view::npos));
    const std::size_t afterX = groupPos + 4;
    (void)doc.applySourceEdit(xml::XMLEditIntent{
        .range = SourceRange{FileOffset::Offset(afterX), FileOffset::Offset(afterX)},
        .replacement = "<",
        .sourceVersion = doc.sourceVersion(),
    });
    EXPECT_THAT(doc.xmlDocument().sourceDiagnostic(), testing::Ne(std::nullopt));

    const std::size_t closeSvg = doc.source().find("</svg>");
    ASSERT_THAT(closeSvg, testing::Ne(std::string_view::npos));
    (void)doc.applySourceEdit(xml::XMLEditIntent{
        .range = SourceRange{FileOffset::Offset(closeSvg), FileOffset::Offset(closeSvg)},
        .replacement = "<rect/>",
        .sourceVersion = doc.sourceVersion(),
    });

    const std::uint64_t beforeRepairRev = doc.handle()->revision();
    (void)doc.applySourceEdit(xml::XMLEditIntent{
        .range = SourceRange{FileOffset::Offset(afterX), FileOffset::Offset(afterX + 1)},
        .replacement = "",
        .sourceVersion = doc.sourceVersion(),
    });
    EXPECT_THAT(std::string(doc.source()),
                Eq(R"(<svg xmlns="http://www.w3.org/2000/svg"><g>x</g><rect/></svg>)"));
    EXPECT_THAT(doc.xmlDocument().sourceDiagnostic(), Eq(std::nullopt));
    ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRepairRev));
  });
}

TEST(DocumentParityTests, Issue3500_XmlNodeMoveWrittenToSourceTwice) {
  ExpectKnownFailure(3500, "Issue3500_XmlNodeMoveWrittenToSourceTwice", []() {
    SVGDocument doc = MustParseSVG(
        R"(<svg xmlns="http://www.w3.org/2000/svg"><g id="to"><rect id="r"/></g></svg>)");
    const std::uint64_t beforeRev = doc.handle()->revision();
    SVGGElement wrapper = SVGGElement::Create(doc);
    xml::XMLDocument xmlDoc = doc.xmlDocument();
    xml::XMLNode wrapperNode =
        xml::XMLNode::CreateElementNodeOn(xmlDoc, wrapper.entityHandle(), "g");
    xml::XMLNode rectNode =
        doc.xmlDocument().root().firstChild()->firstChild()->firstChild().value();
    wrapperNode.appendChild(rectNode);
    doc.svgElement().appendChild(wrapper);
    ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev));
  });
}

TEST(DocumentParityTests, Issue3501_XmlnsEditDropsStyleRulesAfterComment) {
  SVGDocument doc = MustParseSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><g id="g"><style>rect{opacity:.2}<!--x--><![CDATA[rect{stroke-width:3}]]></style><rect/></g></svg>)");
  const std::uint64_t beforeRev = doc.handle()->revision();
  (void)ReplaceFirstInSource(doc, "<g id", R"(<g xmlns:x="http://example.test/x" id)");
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev));
}

TEST(DocumentParityTests, Issue3502_NodeLimitReplacementCountsRemovedNodes) {
  ExpectKnownFailure(3502, "Issue3502_NodeLimitReplacementCountsRemovedNodes", []() {
    parser::SVGParser::Options opts;
    opts.maximumTreeNodes = 12;
    SVGDocument doc = MustParseSVG(
        R"(<svg xmlns="http://www.w3.org/2000/svg"><g id="g"><rect/><rect/><rect/><rect/><rect/><rect/></g></svg>)",
        opts);
    // Hold handles to the replaced elements, as editor panels or selection do.
    std::vector<SVGElement> retainedHandles;
    for (std::optional<SVGElement> child = doc.querySelector("#g")->firstChild(); child;
         child = child->nextSibling()) {
      retainedHandles.push_back(*child);
    }
    const std::uint64_t beforeRev = doc.handle()->revision();
    const auto res = ReplaceFirstInSource(doc, "<rect/><rect/><rect/><rect/><rect/><rect/>",
                                          "<circle/><circle/><circle/><circle/><circle/><circle/>");
    EXPECT_TRUE(res.applied);
    DocumentParityOptions parityOpts;
    parityOpts.parseOptions = opts;
    ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev, parityOpts));
  });
}

TEST(DocumentParityTests, Issue3568_MovingElementAddsWhitespaceNodesToXmlTree) {
  SVGDocument doc = MustParseSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><g id="to"/><g id="moved"> <rect/> </g></svg>)");
  const std::uint64_t beforeRev = doc.handle()->revision();
  doc.querySelector("#to")->appendChild(*doc.querySelector("#moved"));
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev));
}

TEST(DocumentParityTests, Issue3604_StyleSetTextContentIgnoredWhileNonCss) {
  SVGDocument doc = MustParseSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><style>rect { fill: red }</style><rect/></svg>)");
  const std::uint64_t beforeRev = doc.handle()->revision();
  auto style = doc.querySelector("style")->cast<SVGStyleElement>();
  style.setType("text/x");
  (void)style.setTextContent("");
  style.setType("text/css");
  EXPECT_THAT(style.textContent(), Eq(""));
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev));
}

TEST(DocumentParityTests, Issue3611_WhitespaceEditInEmptyGroupReportsError) {
  SVGDocument doc =
      MustParseSVG(R"(<svg xmlns="http://www.w3.org/2000/svg"><g> </g><rect id="a"/></svg>)");
  const std::uint64_t beforeRev = doc.handle()->revision();
  const auto res = ReplaceFirstInSource(doc, "<g> </g>", "<g>  </g>");
  EXPECT_TRUE(res.applied);
  EXPECT_THAT(res.diagnostic, Eq(std::nullopt));
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev));
}

TEST(DocumentParityTests, Issue3631_RenamingClosingTagFirstKeepsOldElement) {
  ExpectKnownFailure(3631, "Issue3631_RenamingClosingTagFirstKeepsOldElement", []() {
    SVGDocument doc = MustParseSVG(
        R"(<svg xmlns="http://www.w3.org/2000/svg"><g id="e"> <rect width="8" height="8"/> </g><circle r="3"/></svg>)");
    (void)ReplaceFirstInSource(doc, "</g>", "</defs>");
    const std::uint64_t beforeSecondRev = doc.handle()->revision();
    const auto res = ReplaceFirstInSource(doc, "<g ", "<defs ");
    EXPECT_TRUE(res.applied);
    EXPECT_THAT(doc.xmlDocument().sourceDiagnostic(), Eq(std::nullopt));
    ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeSecondRev));
  });
}

TEST(DocumentParityTests, Issue3634_RemoveAndReinsertGroupLosesTextAndComments) {
  SVGDocument doc = MustParseSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><g id="to"/><g id="x"><!--c-->a<rect/>b</g></svg>)");
  const std::uint64_t beforeRev = doc.handle()->revision();
  SVGElement element = doc.querySelector("#x").value();
  element.remove();
  doc.querySelector("#to")->appendChild(element);
  EXPECT_THAT(std::string(doc.source()), testing::HasSubstr("<!--c-->a<rect/>b"));
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev));
}

TEST(DocumentParityTests, Issue3639_ReplaceChildKeepsBothOnSourceAnchorLimit) {
  ExpectKnownFailure(3639, "Issue3639_ReplaceChildKeepsBothOnSourceAnchorLimit", []() {
    SVGDocument doc = MustParseSVG(
        R"(<svg xmlns="http://www.w3.org/2000/svg"><rect id="old"/><rect id="last"/></svg>)");
    SVGElement line = SVGLineElement::Create(doc);
    line.setId("new");

    xml::XMLDocument xmlDoc = doc.xmlDocument();
    xml::XMLSourceStore* store = xmlDoc.sourceStore();
    ASSERT_NE(store, nullptr);
    xml::XMLSourceStore::ResourceLimits limits = store->resourceLimits();
    limits.maximumAnchorUpdateWorkPerEdit = store->resourceStats().liveAnchorCount;
    ASSERT_TRUE(store->setResourceLimits(limits));

    const std::string sourceBefore = std::string(doc.source());
    const std::uint64_t revBefore = doc.handle()->revision();
    doc.svgElement().replaceChild(line, doc.querySelector("#old").value());
    // Expected: atomic refusal leaves both source and tree unchanged.
    EXPECT_THAT(std::string(doc.source()), Eq(sourceBefore));
    DocumentParityOptions opts;
    opts.expectMutation = false;
    ExpectParityOk(CompareEditedDocumentToFreshParse(doc, revBefore, opts));
  });
}

TEST(DocumentParityTests, Issue3691_DescriptiveTextContentOrderWithChildren) {
  SVGDocument doc = MustParseSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><desc id="d">a<text>b</text>c</desc></svg>)");
  EXPECT_THAT(doc.querySelector("#d")->cast<SVGDescElement>().textContent(), Eq("abc"));
}

TEST(DocumentParityTests, Issue3698_SourceTextEditRaisesDocumentRevision) {
  SVGDocument doc =
      MustParseSVG(R"(<svg xmlns="http://www.w3.org/2000/svg"><text id="e">old</text></svg>)");
  const std::uint64_t beforeRev = doc.handle()->revision();
  const auto res = ReplaceFirstInSource(doc, "old", "new");
  EXPECT_TRUE(res.applied);
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev));
}

TEST(DocumentParityTests, Issue3703_RemoveAfterSplitTextElementDeletesNextElement) {
  ExpectKnownFailure(3703, "Issue3703_RemoveAfterSplitTextElementDeletesNextElement", []() {
    SVGDocument doc = MustParseSVG(
        R"(<svg xmlns="http://www.w3.org/2000/svg"><text id="t">a<tspan/>b</text></svg>)");
    (void)ReplaceFirstInSource(doc, "b", "b</text><text id=\"u\">");
    const std::uint64_t beforeRemoveRev = doc.handle()->revision();
    doc.querySelector("#t")->remove();
    EXPECT_THAT(std::string(doc.source()), testing::HasSubstr(R"(<text id="u">)"));
    ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRemoveRev));
  });
}

TEST(DocumentParityTests, Issue3704_SetElementTextContentMutatesSourceOnError) {
  SVGDocument doc = MustParseSVG(R"(<svg xmlns="http://www.w3.org/2000/svg"><g id="g"/></svg>)");
  const std::string sourceBefore = std::string(doc.source());
  const std::uint64_t revBefore = doc.handle()->revision();
  const auto res = doc.setElementTextContent(doc.querySelector("#g").value(), "hello");
  EXPECT_FALSE(res.applied);
  EXPECT_THAT(std::string(doc.source()), Eq(sourceBefore));
  DocumentParityOptions opts;
  opts.expectMutation = false;
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, revBefore, opts));
}

TEST(DocumentParityTests, Issue3705_ReplaceTextSpansInStyleWithCommentDropsRules) {
  SVGDocument doc = MustParseSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><style id="s">#a{fill:red}<!--c-->#a{stroke:red}</style><rect id="b"/></svg>)");
  const std::uint64_t beforeRev = doc.handle()->revision();
  // "#a{fill:red}" is 12 bytes and "<!--c-->" is 8 bytes, so the second "#a" starts at byte 20.
  const xml::XMLTextSpanEdit edits[2] = {
      xml::XMLTextSpanEdit{.startOffset = 0, .endOffset = 2, .replacement = "#b"},
      xml::XMLTextSpanEdit{.startOffset = 20, .endOffset = 22, .replacement = "#b"},
  };
  const auto res = doc.replaceElementTextSpans(doc.querySelector("#s").value(), edits);
  EXPECT_TRUE(res.applied);
  EXPECT_THAT(res.diagnostic, Eq(std::nullopt));
  EXPECT_THAT(std::string(doc.source()), testing::HasSubstr("#b{fill:red}<!--c-->#b{stroke:red}"));
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev));
}

TEST(DocumentParityTests, Issue3706_RootClosingTagRepairLeavesElementWithoutSourcePosition) {
  auto breakAndUndo = []() {
    SVGDocument doc =
        MustParseSVG(R"(<svg xmlns="http://www.w3.org/2000/svg"><title id="t">q</title></svg>)");
    (void)ReplaceFirstInSource(doc, "</title></", "<");
    (void)ReplaceFirstInSource(doc, "<svg>", "</title></svg>");
    return doc;
  };

  ExpectKnownFailure(3706, "Issue3706_SetTextContent", [&]() {
    SVGDocument doc = breakAndUndo();
    EXPECT_THAT(doc.xmlDocument().sourceDiagnostic(), Eq(std::nullopt));
    const std::uint64_t beforeRev = doc.handle()->revision();
    auto res = doc.querySelector("#t")->setTextContent("x");
    EXPECT_TRUE(res.has_value());
    ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev));
  });

  ExpectKnownFailure(3706, "Issue3706_SetAttribute", [&]() {
    SVGDocument doc = breakAndUndo();
    EXPECT_THAT(doc.xmlDocument().sourceDiagnostic(), Eq(std::nullopt));
    const std::uint64_t beforeRev = doc.handle()->revision();
    auto res = doc.querySelector("#t")->setAttribute("class", "c");
    EXPECT_TRUE(res.has_value());
    ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev));
  });

  ExpectKnownFailure(3706, "Issue3706_Remove", [&]() {
    SVGDocument doc = breakAndUndo();
    EXPECT_THAT(doc.xmlDocument().sourceDiagnostic(), Eq(std::nullopt));
    const std::uint64_t beforeRev = doc.handle()->revision();
    doc.querySelector("#t")->remove();
    ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev));
  });

  ExpectKnownFailure(3706, "Issue3706_SetElementTextContent", [&]() {
    SVGDocument doc = breakAndUndo();
    EXPECT_THAT(doc.xmlDocument().sourceDiagnostic(), Eq(std::nullopt));
    const std::uint64_t beforeRev = doc.handle()->revision();
    const auto res = doc.setElementTextContent(doc.querySelector("#t").value(), "x");
    EXPECT_TRUE(res.applied);
    ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev));
  });
}

TEST(DocumentParityTests, ComparatorSynchronizesAnimationTimeWithFreshParse) {
  SVGDocument doc = MustParseSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg" width="16" height="16"><rect id="r" width="4" height="4" fill="red"><set attributeName="fill" to="lime" dur="2s"/></rect></svg>)");
  doc.setTime(0.5);
  const std::uint64_t beforeRev = doc.handle()->revision();
  const auto res = doc.setElementAttribute(*doc.querySelector("#r"), "opacity", "0.8");
  EXPECT_TRUE(res.applied);
  ExpectParityOk(CompareEditedDocumentToFreshParse(doc, beforeRev));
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
