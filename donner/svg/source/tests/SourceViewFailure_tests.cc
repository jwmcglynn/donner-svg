#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <string>
#include <string_view>

#include "donner/base/FileOffset.h"
#include "donner/base/ParseDiagnostic.h"
#include "donner/base/ParseWarningSink.h"
#include "donner/svg/AllSVGElements.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/source/SourceDraft.h"
#include "donner/svg/source/SourceView.h"

namespace donner::svg::source {
namespace {

using testing::Eq;
using testing::HasSubstr;
using testing::IsFalse;
using testing::IsTrue;

SourceView OpenOrFail(std::string_view text, const SourceView::Options& options = {}) {
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  ParseResult<SourceView> opened = SourceView::Open(text, warnings, options);
  EXPECT_FALSE(opened.hasError()) << (opened.hasError() ? opened.error().reason.str() : "");
  return std::move(opened).result();
}

TEST(SourceViewFailureTests, RefusesAttributeEditContainingCustomEntityReference) {
  constexpr std::string_view kSvg =
      "<!DOCTYPE svg [<!ENTITY badge \"10\">]>\n"
      R"(<svg xmlns="http://www.w3.org/2000/svg"><rect id="r" width="&badge;"/></svg>)";
  SourceView view = OpenOrFail(kSvg);
  const std::string beforeText(view.sourceText());
  SVGElement rect = view.document().querySelector("#r").value();

  EXPECT_THAT(rect.setAttribute("width", "42").has_value(), IsFalse());
  EXPECT_THAT(view.sourceText(), Eq(beforeText));
  EXPECT_THAT(view.paneText(), Eq(beforeText));
  EXPECT_THAT(rect.getAttribute("width"), testing::Optional(Eq("10")));
  EXPECT_THAT(view.verifyLengthSumsForTesting(), IsTrue());
}

TEST(SourceViewFailureTests, RefusesCanvasEditExceedingMaximumSourceSize) {
  constexpr std::string_view kSvg =
      R"(<svg xmlns="http://www.w3.org/2000/svg"><rect id="r" width="1"/></svg>)";
  SourceView::Options options;
  options.maximumSourceSize = kSvg.size() + 4;
  SourceView view = OpenOrFail(kSvg, options);
  const std::string beforeText(view.sourceText());
  SVGElement rect = view.document().querySelector("#r").value();

  EXPECT_THAT(rect.setAttribute("width", "1234567890").has_value(), IsFalse());
  EXPECT_THAT(view.sourceText(), Eq(beforeText));
  EXPECT_THAT(view.paneText(), Eq(beforeText));
  EXPECT_THAT(rect.getAttribute("width"), testing::Optional(Eq("1")));
  EXPECT_THAT(view.verifyLengthSumsForTesting(), IsTrue());
}

TEST(SourceViewFailureTests, DetachedNamespaceChangeDropsCachedRawBytes) {
  constexpr std::string_view kSvg =
      R"(<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink">)"
      R"(<g id="a"><rect id="r" xlink:href='#x'/></g><g id="b"/></svg>)";
  SourceView view = OpenOrFail(kSvg);
  SVGElement rect = view.document().querySelector("#r").value();
  SVGElement target = view.document().querySelector("#b").value();

  rect.remove();
  ASSERT_THAT(rect.setAttribute("xmlns:xlink", "https://example.invalid/ns").has_value(), IsTrue());
  ASSERT_THAT(target.appendChild(rect).has_value(), IsTrue());
  EXPECT_THAT(view.sourceText(), HasSubstr(R"(xmlns:xlink="https://example.invalid/ns")"));
  EXPECT_THAT(view.sourceText(), HasSubstr(R"(xlink:href="#x")"));
  EXPECT_THAT(view.verifyLengthSumsForTesting(), IsTrue());
}

TEST(SourceViewFailureTests, SourceDraftListMergesOverlapsShiftsAndBuildsPaneText) {
  constexpr std::string_view kDoc = R"(<svg><rect width="10"/></svg>)";
  SourceDraftList list;
  SourceDraft first;
  first.start = 18;
  first.end = 20;
  first.text = "10??";
  first.diagnostic = ParseDiagnostic::Error(
      "Bad attribute", SourceRange{FileOffset::Offset(18), FileOffset::Offset(20)});
  list.insertOrMerge(kDoc, std::move(first));
  EXPECT_THAT(list.overlaps(18, 20), IsTrue());
  EXPECT_THAT(list.overlaps(10, 12), IsFalse());
  EXPECT_THAT(list.buildPaneText(kDoc), Eq(R"(<svg><rect width="10??"/></svg>)"));

  // Non-overlapping edit before the draft shifts it forward cleanly.
  list.shiftAfterDocumentEdit(5, 0, 2);
  EXPECT_THAT(list.entries().front().start, Eq(20u));
  EXPECT_THAT(list.entries().front().end, Eq(22u));

  // Reverting a draft back to accepted bytes drops it completely.
  SourceDraft revert;
  revert.start = 18;
  revert.end = 20;
  revert.text = "10";
  list.clear();
  list.insertOrMerge(kDoc, std::move(revert));
  EXPECT_THAT(list.empty(), IsTrue());
}

TEST(SourceViewFailureTests, MovingAcrossChangedNamespaceReSerializesInsteadOfReusingRawBytes) {
  constexpr std::string_view kSvg = R"(<svg xmlns="http://www.w3.org/2000/svg">)"
                                    R"(<g id="a" xmlns:p="urn:one"><rect id="r" p:k='v'/></g>)"
                                    R"(<g id="b" xmlns:p="urn:two"/></svg>)";
  SourceView view = OpenOrFail(kSvg);
  SVGElement rect = view.document().querySelector("#r").value();
  SVGElement target = view.document().querySelector("#b").value();

  rect.remove();
  ASSERT_THAT(target.appendChild(rect).has_value(), IsTrue());
  EXPECT_THAT(view.sourceText(), HasSubstr(R"(p:k="v")"));
  EXPECT_THAT(view.verifyLengthSumsForTesting(), IsTrue());
}

TEST(SourceViewFailureTests, RefusesCanvasAttributeEditOverlappingActiveDraft) {
  constexpr std::string_view kSvg =
      R"(<svg xmlns="http://www.w3.org/2000/svg"><rect id="r" width="10"/></svg>)";
  SourceView view = OpenOrFail(kSvg);
  const std::size_t valPos = view.sourceText().find("10");
  const SourceEditResult draftRes = view.applyEdit(SourceEdit{
      .start = valPos,
      .end = valPos + 3,
      .replacement = "10",
  });
  ASSERT_THAT(draftRes.keptAsDraft, IsTrue());
  const std::string beforeAccepted(view.sourceText());
  const std::string beforePane(view.paneText());

  SVGElement rect = view.document().querySelector("#r").value();
  EXPECT_THAT(rect.setAttribute("width", "99").has_value(), IsFalse());
  EXPECT_THAT(view.sourceText(), Eq(beforeAccepted));
  EXPECT_THAT(view.paneText(), Eq(beforePane));
  EXPECT_THAT(rect.getAttribute("width"), testing::Optional(Eq("10")));
  EXPECT_THAT(view.verifyLengthSumsForTesting(), IsTrue());
}

}  // namespace
}  // namespace donner::svg::source
