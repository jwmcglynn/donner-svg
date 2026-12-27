#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <string>
#include <string_view>

#include "donner/base/ParseWarningSink.h"
#include "donner/svg/AllSVGElements.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/source/SourceView.h"

namespace donner::svg::source {
namespace {

using testing::Eq;
using testing::HasSubstr;
using testing::IsFalse;
using testing::IsTrue;
using testing::Lt;
using testing::Ne;
using testing::Optional;

SourceView OpenOrFail(std::string_view text, const SourceView::Options& options = {}) {
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  ParseResult<SourceView> opened = SourceView::Open(text, warnings, options);
  EXPECT_FALSE(opened.hasError()) << (opened.hasError() ? opened.error().reason.str() : "");
  return std::move(opened).result();
}

SourceEditResult ReplaceFirst(SourceView& view, std::string_view needle,
                              std::string_view replacement, bool deferDraftRetry = false) {
  const std::string pane = view.paneText();
  const std::size_t pos = pane.find(needle);
  EXPECT_NE(pos, std::string::npos) << "Needle not found: " << needle;
  if (pos == std::string::npos) {
    return SourceEditResult{.refused = true};
  }
  return view.applyEdit(SourceEdit{
      .start = pos,
      .end = pos + needle.size(),
      .replacement = std::string(replacement),
      .expectedVersion = view.sourceVersion(),
      .deferDraftRetry = deferDraftRetry,
  });
}

TEST(SourceToCanvasTests, AttributeEditPreservesEntityIdentityAndVerifyLengths) {
  SourceView view = OpenOrFail(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><g><rect id="r" width="10" height="20"/></g></svg>)");
  const SVGElement before = view.document().querySelector("#r").value();
  const SourceEditResult result = ReplaceFirst(view, R"(width="10")", R"(width="42")");

  EXPECT_THAT(result.accepted, IsTrue());
  EXPECT_THAT(result.keptAsDraft, IsFalse());
  EXPECT_THAT(view.hasCleanSourceProjection(), IsTrue());
  EXPECT_THAT(view.verifyLengthSumsForTesting(), IsTrue());
  const SVGElement after = view.document().querySelector("#r").value();
  EXPECT_THAT(after.unsafeEntityHandle().entity(), Eq(before.unsafeEntityHandle().entity()));
  EXPECT_THAT(after.getAttribute("width"), Optional(Eq("42")));
}

TEST(SourceToCanvasTests, BoundedReadsInLargeDocumentDoNotScanUntouchedSiblings) {
  std::string svg = R"(<svg xmlns="http://www.w3.org/2000/svg">)";
  for (int i = 0; i < 1000; ++i) {
    svg += R"(<rect id="r)" + std::to_string(i) + R"(" x="1" y="2" width="3" height="4"/>)";
  }
  svg += "</svg>";
  ASSERT_GT(svg.size(), 40000u);

  SourceView view = OpenOrFail(svg);
  view.resetBytesReadForTesting();

  const SourceEditResult result = ReplaceFirst(view, R"(id="r500" x="1")", R"(id="r500" x="99")");
  EXPECT_THAT(result.accepted, IsTrue());
  EXPECT_THAT(view.bytesReadForTesting(), Lt(4096u));
  EXPECT_THAT(view.verifyLengthSumsForTesting(), IsTrue());
  EXPECT_THAT(view.document().querySelector("#r500")->getAttribute("x"), Optional(Eq("99")));
}

TEST(SourceToCanvasTests, OpeningTagEditOnLargeGroupKeepsChildrenAndBoundedReads) {
  std::string svg = R"(<svg xmlns="http://www.w3.org/2000/svg"><g id="big" opacity="1">)";
  for (int i = 0; i < 1000; ++i) {
    svg += R"(<circle id="c)" + std::to_string(i) + R"(" r="2"/>)";
  }
  svg += "</g></svg>";
  SourceView view = OpenOrFail(svg);
  const SVGElement child500 = view.document().querySelector("#c500").value();
  view.resetBytesReadForTesting();

  const SourceEditResult result = ReplaceFirst(view, R"(opacity="1")", R"(opacity="0.5")");
  EXPECT_THAT(result.accepted, IsTrue());
  EXPECT_THAT(view.bytesReadForTesting(), Lt(4096u));
  EXPECT_THAT(view.verifyLengthSumsForTesting(), IsTrue());
  EXPECT_THAT(view.document().querySelector("#c500")->unsafeEntityHandle().entity(),
              Eq(child500.unsafeEntityHandle().entity()));
  EXPECT_THAT(view.document().querySelector("#big")->getAttribute("opacity"), Optional(Eq("0.5")));
}

TEST(SourceToCanvasTests, SplitsSelfClosingTagAndRespectsNodeLimit) {
  SourceView view =
      OpenOrFail(R"(<svg xmlns="http://www.w3.org/2000/svg"><q a="1" b="2"/><r/></svg>)");
  const SourceEditResult split = ReplaceFirst(view, R"(" b)", R"("/><q b)");
  EXPECT_THAT(split.accepted, IsTrue());
  EXPECT_THAT(view.sourceText(),
              Eq(R"(<svg xmlns="http://www.w3.org/2000/svg"><q a="1"/><q b="2"/><r/></svg>)"));
  EXPECT_THAT(view.verifyLengthSumsForTesting(), IsTrue());

  SourceView::Options limitedOpts;
  limitedOpts.parseOptions.maximumTreeNodes = 3;
  SourceView limited = OpenOrFail(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><q a="1" b="2"/><r/></svg>)", limitedOpts);
  const std::string beforeText(limited.sourceText());
  const SourceEditResult refused = ReplaceFirst(limited, R"(" b)", R"("/><q b)");
  EXPECT_THAT(refused.accepted, IsFalse());
  EXPECT_THAT(refused.keptAsDraft, IsTrue());
  EXPECT_THAT(refused.limitExceeded, IsTrue());
  EXPECT_THAT(limited.hasLimitError(), IsTrue());
  EXPECT_THAT(limited.sourceText(), Eq(beforeText));
}

TEST(SourceToCanvasTests, InsertsIntoEmptyElementAndExpandsSelfClosingInOneOrTwoEdits) {
  for (const std::string_view src : {
           R"(<svg xmlns="http://www.w3.org/2000/svg"></svg>)",
           R"(<svg xmlns="http://www.w3.org/2000/svg"><g></g></svg>)",
       }) {
    SourceView view = OpenOrFail(src);
    const std::size_t insertPos = view.sourceText().find("></") + 1;
    const SourceEditResult res = view.applyEdit(SourceEdit{
        .start = insertPos,
        .end = insertPos,
        .replacement = "<rect id=\"n\"/>",
    });
    EXPECT_THAT(res.accepted, IsTrue());
    EXPECT_THAT(view.document().querySelector("#n"), Ne(std::nullopt));
    EXPECT_THAT(view.verifyLengthSumsForTesting(), IsTrue());
  }

  SourceView expand = OpenOrFail(R"(<svg xmlns="http://www.w3.org/2000/svg"><q/><r/></svg>)");
  const SourceEditResult one = ReplaceFirst(expand, "/>", "></q>");
  EXPECT_THAT(one.accepted, IsTrue());
  EXPECT_THAT(expand.sourceText(),
              Eq(R"(<svg xmlns="http://www.w3.org/2000/svg"><q></q><r/></svg>)"));
  EXPECT_THAT(expand.verifyLengthSumsForTesting(), IsTrue());

  SourceView twoEdit = OpenOrFail(R"(<svg xmlns="http://www.w3.org/2000/svg"><q/><r/></svg>)");
  const std::size_t beforeR = twoEdit.sourceText().find("<r");
  const SourceEditResult first =
      twoEdit.applyEdit(SourceEdit{.start = beforeR, .end = beforeR, .replacement = "</q>"});
  EXPECT_THAT(first.keptAsDraft, IsTrue());
  const SourceEditResult second = ReplaceFirst(twoEdit, "/>", ">");
  EXPECT_THAT(second.accepted, IsTrue());
  EXPECT_THAT(twoEdit.hasDrafts(), IsFalse());
  EXPECT_THAT(twoEdit.sourceText(),
              Eq(R"(<svg xmlns="http://www.w3.org/2000/svg"><q></q><r/></svg>)"));
  EXPECT_THAT(twoEdit.verifyLengthSumsForTesting(), IsTrue());
}

TEST(SourceToCanvasTests, InvalidAttributeAppliesRemainingAttributesAndChildrenAndMarksDirty) {
  SourceView view =
      OpenOrFail(R"(<svg xmlns="http://www.w3.org/2000/svg"><g id="g"><rect/></g></svg>)");
  const SourceEditResult res = ReplaceFirst(
      view, "<rect/>",
      R"(<g id="a" fill="%%" opacity=".5" transform="bad("><rect id="c" width="4"/></g>)"
      R"(<rect id="b" width="5"/>)");

  EXPECT_THAT(res.accepted, IsTrue());
  EXPECT_THAT(res.keptAsDraft, IsFalse());
  EXPECT_THAT(res.diagnostic, Ne(std::nullopt));
  ASSERT_THAT(view.document().querySelector("#c"), Ne(std::nullopt));
  EXPECT_THAT(view.document().querySelector("#a")->getAttribute("opacity"), Optional(Eq(".5")));
  EXPECT_THAT(view.document().querySelector("#c")->getAttribute("width"), Optional(Eq("4")));
  EXPECT_THAT(view.document().querySelector("#b")->getAttribute("width"), Optional(Eq("5")));
  EXPECT_THAT(view.verifyLengthSumsForTesting(), IsTrue());
}

TEST(SourceToCanvasTests, BrokenDraftDoesNotBlockUnrelatedCanvasEdit) {
  SourceView view = OpenOrFail(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><rect id="a" width="10"/><rect id="b" width="20"/></svg>)");
  const SourceEditResult broken =
      ReplaceFirst(view, R"(id="a" width="10")", R"(id="a" width="10" =bad)");
  EXPECT_THAT(broken.keptAsDraft, IsTrue());
  EXPECT_THAT(view.hasDrafts(), IsTrue());

  SVGElement b = view.document().querySelector("#b").value();
  EXPECT_THAT(b.setAttribute("width", "99").has_value(), IsTrue());
  EXPECT_THAT(view.sourceText(), HasSubstr(R"(id="b" width="99")"));
  EXPECT_THAT(view.paneText(), HasSubstr(R"(id="a" width="10" =bad)"));
  EXPECT_THAT(view.hasDrafts(), IsTrue());
  EXPECT_THAT(view.verifyLengthSumsForTesting(), IsTrue());
}

TEST(SourceToCanvasTests, RenameElementKeepsChildren) {
  SourceView view = OpenOrFail(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><g id="p"><rect id="child" width="5"/></g></svg>)");
  const SVGElement childBefore = view.document().querySelector("#child").value();
  const std::string src(view.sourceText());
  const std::size_t openG = src.find("<g");
  const SourceEditResult r1 =
      view.applyEdit(SourceEdit{.start = openG + 1, .end = openG + 2, .replacement = "a"});
  EXPECT_THAT(r1.keptAsDraft, IsTrue());
  const std::size_t closeG = view.paneText().find("</g>");
  const SourceEditResult r2 =
      view.applyEdit(SourceEdit{.start = closeG + 2, .end = closeG + 3, .replacement = "a"});
  EXPECT_THAT(r2.accepted, IsTrue());
  EXPECT_THAT(view.hasDrafts(), IsFalse());
  EXPECT_THAT(view.document().querySelector("#child")->unsafeEntityHandle().entity(),
              Eq(childBefore.unsafeEntityHandle().entity()));
  EXPECT_THAT(view.verifyLengthSumsForTesting(), IsTrue());
}

TEST(SourceToCanvasTests, RenameElementWithTextAndChildDoesNotDuplicateText) {
  SourceView view = OpenOrFail(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><g id="p">hello<rect id="c"/></g></svg>)");
  const SVGElement childBefore = view.document().querySelector("#c").value();
  const std::string src(view.sourceText());
  const std::size_t openG = src.find("<g");
  EXPECT_THAT(view.applyEdit(SourceEdit{.start = openG + 1, .end = openG + 2, .replacement = "a"})
                  .keptAsDraft,
              IsTrue());
  const std::size_t closeG = view.paneText().find("</g>");
  const SourceEditResult r2 =
      view.applyEdit(SourceEdit{.start = closeG + 2, .end = closeG + 3, .replacement = "a"});
  EXPECT_THAT(r2.accepted, IsTrue());
  EXPECT_THAT(
      view.sourceText(),
      Eq(R"(<svg xmlns="http://www.w3.org/2000/svg"><a id="p">hello<rect id="c"/></a></svg>)"));
  EXPECT_THAT(view.document().querySelector("#c")->unsafeEntityHandle().entity(),
              Eq(childBefore.unsafeEntityHandle().entity()));
  EXPECT_THAT(view.verifyLengthSumsForTesting(), IsTrue());
}

TEST(SourceToCanvasTests, SplittingRootElementStaysDraftAndLeavesTreeUnchanged) {
  SourceView view = OpenOrFail(R"(<svg xmlns="http://www.w3.org/2000/svg" a="1" b="2"/>)");
  const std::string beforeText(view.sourceText());
  const SourceEditResult res = ReplaceFirst(view, R"(" b)", R"("/><svg b)");
  EXPECT_THAT(res.accepted, IsFalse());
  EXPECT_THAT(res.keptAsDraft, IsTrue());
  EXPECT_THAT(view.sourceText(), Eq(beforeText));
  EXPECT_THAT(view.verifyLengthSumsForTesting(), IsTrue());
}

TEST(SourceToCanvasTests, TracksAndRepairsTwoIndependentDraftsSeparately) {
  SourceView view = OpenOrFail(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><rect id="a" width="1"/><rect id="b" width="2"/></svg>)");
  EXPECT_THAT(ReplaceFirst(view, R"(id="a" width="1")", R"(id="a" width="1)").keptAsDraft,
              IsTrue());
  EXPECT_THAT(ReplaceFirst(view, R"(id="b" width="2")", R"(id="b" width="2)").keptAsDraft,
              IsTrue());
  EXPECT_THAT(view.drafts().entries().size(), Eq(2u));

  const SourceEditResult fixFirst =
      ReplaceFirst(view, R"(id="a" width="1)", R"(id="a" width="10")");
  EXPECT_THAT(fixFirst.accepted, IsTrue());
  EXPECT_THAT(view.drafts().entries().size(), Eq(1u));
  EXPECT_THAT(view.document().querySelector("#a")->getAttribute("width"), Optional(Eq("10")));

  const SourceEditResult fixSecond =
      ReplaceFirst(view, R"(id="b" width="2)", R"(id="b" width="20")");
  EXPECT_THAT(fixSecond.accepted, IsTrue());
  EXPECT_THAT(view.hasDrafts(), IsFalse());
  EXPECT_THAT(view.document().querySelector("#b")->getAttribute("width"), Optional(Eq("20")));
  EXPECT_THAT(view.verifyLengthSumsForTesting(), IsTrue());
}

TEST(SourceToCanvasTests, NamespaceRebindingWithInvalidAttributeUpdatesChildren) {
  SourceView view = OpenOrFail(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><g xmlns="urn:x" fill="%%"><rect id="c"/></g></svg>)");
  const SourceEditResult res = ReplaceFirst(view, R"( xmlns="urn:x")", "");
  EXPECT_THAT(res.accepted, IsTrue());
  EXPECT_THAT(view.document().querySelector("#c")->type(), Eq(ElementType::Rect));
  EXPECT_THAT(view.verifyLengthSumsForTesting(), IsTrue());
}

TEST(SourceToCanvasTests, InvalidAttributeOnTextElementStillUpdatesText) {
  SourceView view =
      OpenOrFail(R"(<svg xmlns="http://www.w3.org/2000/svg"><g><text id="t">old</text></g></svg>)");
  const SourceEditResult res =
      ReplaceFirst(view, R"(<text id="t">old</text>)",
                   R"(<text id="t" fill="%%">new</text><text id="u" fill="%%">u</text>)");
  EXPECT_THAT(res.accepted, IsTrue());
  EXPECT_THAT(res.diagnostic, Ne(std::nullopt));
  EXPECT_THAT(view.document().querySelector("#t")->cast<SVGTextElement>().textContent(), Eq("new"));
  ASSERT_THAT(view.document().querySelector("#u"), Ne(std::nullopt));
  EXPECT_THAT(view.document().querySelector("#u")->cast<SVGTextElement>().textContent(), Eq("u"));
  EXPECT_THAT(view.verifyLengthSumsForTesting(), IsTrue());
}

}  // namespace
}  // namespace donner::svg::source
