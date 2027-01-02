#include "donner/svg/source/SourceView.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <chrono>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "donner/base/ParseWarningSink.h"
#include "donner/base/xml/XMLNode.h"
#include "donner/svg/AllSVGElements.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/parser/SVGParser.h"

namespace donner::svg::source {
namespace {

using testing::ElementsAre;
using testing::Eq;
using testing::HasSubstr;
using testing::Not;
using testing::Optional;

SourceView OpenOrFail(std::string_view text) {
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  ParseResult<SourceView> opened = SourceView::Open(text, warnings);
  EXPECT_FALSE(opened.hasError()) << (opened.hasError() ? opened.error().reason.str() : "");
  return std::move(opened).result();
}

TEST(SourceViewTests, OpenAndVerifyLengthSums) {
  constexpr std::string_view kSvg =
      R"(<svg xmlns="http://www.w3.org/2000/svg" width="100" height="80">)"
      R"(<rect id="r" x="1" y="2" width="10" height="20"/>)"
      R"(<g id="g"><circle id="c" r="5"/></g></svg>)";
  SourceView view = OpenOrFail(kSvg);
  EXPECT_THAT(view.sourceText(), Eq(kSvg));
  EXPECT_TRUE(view.hasCleanSourceProjection());
  EXPECT_TRUE(view.verifyLengthSumsForTesting());
}

TEST(SourceViewTests, SetAndRemoveAttributeUpdateOnlyTouchedBytesAndPreserveLengths) {
  constexpr std::string_view kSvg =
      R"(<svg xmlns="http://www.w3.org/2000/svg"><rect id="r" width="10" height="20"/></svg>)";
  SourceView view = OpenOrFail(kSvg);
  SVGElement rect = view.document().querySelector("#r").value();

  ASSERT_TRUE(rect.setAttribute("width", "250").has_value());
  EXPECT_THAT(view.sourceText(), HasSubstr(R"(width="250")"));
  EXPECT_TRUE(view.verifyLengthSumsForTesting());

  ASSERT_TRUE(rect.setAttribute("fill", "red").has_value());
  EXPECT_THAT(view.sourceText(), HasSubstr(R"(fill="red")"));
  EXPECT_TRUE(view.verifyLengthSumsForTesting());

  rect.removeAttribute("height");
  EXPECT_THAT(view.sourceText(), Not(HasSubstr("height=")));
  EXPECT_TRUE(view.verifyLengthSumsForTesting());
}

TEST(SourceViewTests, InsertIntoSelfClosingElementExpandsClosingTag) {
  constexpr std::string_view kSvg = R"(<svg xmlns="http://www.w3.org/2000/svg"><g id="g"/></svg>)";
  SourceView view = OpenOrFail(kSvg);
  SVGElement group = view.document().querySelector("#g").value();
  SVGRectElement rect = SVGRectElement::Create(view.document());
  ASSERT_TRUE(rect.setAttribute("width", "5").has_value());

  ASSERT_TRUE(group.appendChild(rect).has_value());
  EXPECT_THAT(
      view.sourceText(),
      Eq(R"(<svg xmlns="http://www.w3.org/2000/svg"><g id="g"><rect width="5"/></g></svg>)"));
  EXPECT_TRUE(view.verifyLengthSumsForTesting());
}

TEST(SourceViewTests, MovePreservesCachedRawBytesAndDropsCacheOnDetachedEdit) {
  constexpr std::string_view kSvg =
      R"(<svg xmlns="http://www.w3.org/2000/svg"><g id="a"><rect id="r" width='10'/></g>)"
      R"(<g id="b"/></svg>)";
  SourceView view = OpenOrFail(kSvg);
  SVGElement rect = view.document().querySelector("#r").value();
  SVGElement target = view.document().querySelector("#b").value();

  // Removing and re-inserting unchanged keeps exact original single-quoted bytes.
  rect.remove();
  ASSERT_TRUE(target.appendChild(rect).has_value());
  EXPECT_THAT(view.sourceText(), HasSubstr(R"(<rect id="r" width='10'/>)"));
  EXPECT_TRUE(view.verifyLengthSumsForTesting());

  // Editing while detached invalidates the raw-byte cache so re-insertion re-serializes.
  rect.remove();
  ASSERT_TRUE(rect.setAttribute("width", "99").has_value());
  ASSERT_TRUE(target.appendChild(rect).has_value());
  EXPECT_THAT(view.sourceText(), HasSubstr(R"(width="99")"));
  EXPECT_TRUE(view.verifyLengthSumsForTesting());
}

TEST(SourceViewTests, AttachFromEmbeddedDocumentPreservesLiveHandles) {
  SVGDocument doc;
  SVGRectElement rect = SVGRectElement::Create(doc);
  ASSERT_TRUE(rect.setAttribute("id", "live").has_value());
  ASSERT_TRUE(rect.setAttribute("width", "12").has_value());
  ASSERT_TRUE(doc.svgElement().appendChild(rect).has_value());

  Expected<SourceView, DomError> attached = SourceView::Attach(std::move(doc));
  ASSERT_TRUE(attached.has_value()) << attached.error();
  EXPECT_THAT(attached->sourceText(), HasSubstr(R"(id="live")"));
  EXPECT_TRUE(attached->verifyLengthSumsForTesting());

  ASSERT_TRUE(rect.setAttribute("width", "34").has_value());
  EXPECT_THAT(attached->sourceText(), HasSubstr(R"(width="34")"));
  EXPECT_TRUE(attached->verifyLengthSumsForTesting());
}

TEST(SourceViewTests, MovePreservesObserverRegistration) {
  SourceView first = OpenOrFail(R"(<svg xmlns="http://www.w3.org/2000/svg"><rect id="r"/></svg>)");
  SourceView moved = std::move(first);
  SVGElement rect = moved.document().querySelector("#r").value();
  ASSERT_TRUE(rect.setAttribute("fill", "blue").has_value());
  EXPECT_THAT(moved.sourceText(), HasSubstr(R"(fill="blue")"));
}

TEST(SourceViewTests, MoveCarriesIndentOutsideTextAndPreservesInsideText) {
  SourceView view = OpenOrFail(
      "<svg xmlns=\"http://www.w3.org/2000/svg\">\n"
      "  <a/>\n"
      "  <b/>\n"
      "  <c/>\n"
      "</svg>");
  SVGElement svg = view.document().svgElement();
  SVGElement a = svg.firstChild().value();
  ASSERT_TRUE(svg.appendChild(a).has_value());
  EXPECT_THAT(view.sourceText(), Eq("<svg xmlns=\"http://www.w3.org/2000/svg\">\n"
                                    "  <b/>\n"
                                    "  <c/>\n"
                                    "  <a/>\n"
                                    "</svg>"));
  EXPECT_TRUE(view.verifyLengthSumsForTesting());

  SourceView textView = OpenOrFail(
      "<svg xmlns=\"http://www.w3.org/2000/svg\"><text id=\"t\" x=\"10\" y=\"40\">Hel\n"
      "  <tspan id=\"b\">x</tspan>you</text><text id=\"o\"/></svg>");
  SVGElement tspan = textView.document().querySelector("#b").value();
  SVGElement other = textView.document().querySelector("#o").value();
  ASSERT_TRUE(other.appendChild(tspan).has_value());
  EXPECT_THAT(textView.sourceText(), HasSubstr("Hel\n  you"));
  EXPECT_TRUE(textView.verifyLengthSumsForTesting());
}

TEST(SourceViewTests, RemovingChildBetweenTextRunsGivesParentTheRangeOfTheJoinedText) {
  SourceView view = OpenOrFail(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><text id="t">a&amp;l<tspan id="b"/>t;</text></svg>)");
  const SVGElement text = view.document().querySelector("#t").value();

  view.document().querySelector("#b").value().remove();

  ASSERT_THAT(view.sourceText(),
              Eq(R"(<svg xmlns="http://www.w3.org/2000/svg"><text id="t">a&amp;lt;</text></svg>)"));
  const SourceRange expected{FileOffset::Offset(53), FileOffset::Offset(62)};
  EXPECT_THAT(view.valueRange(text), Optional(Eq(expected)));

  const std::optional<xml::XMLNode> node = xml::XMLNode::TryCast(text.unsafeEntityHandle());
  ASSERT_TRUE(node.has_value());
  EXPECT_THAT(node->getValueLocation(), Optional(Eq(expected)));

  // A fresh load of the same text agrees.
  SourceView fresh = OpenOrFail(view.sourceText());
  EXPECT_THAT(fresh.valueRange(fresh.document().querySelector("#t").value()),
              Optional(Eq(expected)));
  EXPECT_TRUE(view.verifyLengthSumsForTesting());
}

TEST(SourceViewTests, ValueRangesLeaveOutDelimiters) {
  SourceView view = OpenOrFail(
      R"(<!--before--><?pi p v?><svg xmlns="http://www.w3.org/2000/svg"><!--note--><![CDATA[data]]><?name  value?><?bare?><?n:a?b c ?>text<g/></svg><!--after-->)");
  const auto valuesFrom = [&view](std::optional<xml::XMLNode> node) {
    std::vector<std::string> values;
    for (; node; node = node->nextSibling()) {
      const std::optional<SourceRange> range = node->getValueLocation();
      values.emplace_back(range
                              ? view.sourceText().substr(*range->start.offset,
                                                         *range->end.offset - *range->start.offset)
                              : "none");
    }
    return values;
  };
  const xml::XMLNode root = view.document().xmlDocument().root();
  EXPECT_THAT(valuesFrom(root.firstChild()), ElementsAre("before", "p v", testing::_, "after"));
  EXPECT_THAT(
      valuesFrom(xml::XMLNode::TryCast(view.document().svgElement().entityHandle())->firstChild()),
      ElementsAre("note", "data", "value", "", "?b c ", "text", "none"));
}

TEST(SourceViewTests, OpenWithProcessingInstructionPreservesLengths) {
  constexpr std::string_view kSvg =
      R"(<svg xmlns="http://www.w3.org/2000/svg"><?target data?><rect id="r" width="5"/></svg>)";
  SourceView view = OpenOrFail(kSvg);
  EXPECT_TRUE(view.verifyLengthSumsForTesting());
  SVGElement rect = view.document().querySelector("#r").value();
  ASSERT_TRUE(rect.setAttribute("width", "15").has_value());
  EXPECT_THAT(view.sourceText(), HasSubstr(R"(width="15")"));
  EXPECT_TRUE(view.verifyLengthSumsForTesting());
}

TEST(SourceViewTests, MapStylesheetRangeTranslatesLocalOffsetsToFileBytes) {
  constexpr std::string_view kSvg =
      R"(<svg xmlns="http://www.w3.org/2000/svg"><style>rect { fill: red; }</style><rect/></svg>)";
  SourceView view = OpenOrFail(kSvg);
  SVGStyleElement style = view.document().querySelector("style")->cast<SVGStyleElement>();
  const std::optional<SourceRange> mapped =
      view.mapStylesheetRange(style, SourceRange{FileOffset::Offset(7), FileOffset::Offset(11)});
  ASSERT_TRUE(mapped.has_value());
  const std::size_t start = *mapped->start.offset;
  const std::size_t end = *mapped->end.offset;
  EXPECT_THAT(view.sourceText().substr(start, end - start), Eq("fill"));

  // These rules are not in the source.
  ASSERT_THAT(style.setRules("a { } rect { fill: red }"), testing::Ne(std::nullopt));
  EXPECT_THAT(
      view.mapStylesheetRange(style, SourceRange{FileOffset::Offset(7), FileOffset::Offset(11)}),
      Eq(std::nullopt));
}

TEST(SourceViewTests, MovingElementPreservesChildReplacedAfterXmlNodeAppend) {
  constexpr std::string_view kSvg =
      R"(<svg xmlns="http://www.w3.org/2000/svg"><g id="g"/><g id="dest"/></svg>)";
  SourceView view = OpenOrFail(kSvg);
  SVGDocument& document = view.document();
  SVGElement g = document.querySelector("#g").value();
  SVGElement dest = document.querySelector("#dest").value();

  SVGElement second = SVGCircleElement::Create(document);
  second.setAttribute("id", "second").value();

  xml::XMLDocument xmlDoc = document.xmlDocument();
  xml::XMLNode gNode = xml::XMLNode::TryCast(g.entityHandle()).value();
  xml::XMLNode firstNode = xml::XMLNode::CreateElementNode(xmlDoc, "rect");
  firstNode.setAttribute("id", "first");
  gNode.appendChild(firstNode);
  SVGElement first = document.querySelector("#first").value();

  ASSERT_TRUE(g.replaceChild(second, first).has_value());
  ASSERT_TRUE(dest.insertBefore(g, std::nullopt).has_value());

  ASSERT_TRUE(g.firstChild().has_value());
  EXPECT_THAT(g.firstChild()->id(), Eq("second"));
  EXPECT_THAT(second.parentElement(), testing::Optional(Eq(g)));
  EXPECT_THAT(g.parentElement(), testing::Optional(Eq(dest)));
  EXPECT_THAT(view.sourceText(), Eq(R"(<svg xmlns="http://www.w3.org/2000/svg"><g id="dest">)"
                                    R"(<g id="g"><circle id="second"/></g></g></svg>)"));
  EXPECT_TRUE(view.verifyLengthSumsForTesting());
}

TEST(SourceViewTests, MoveExistingElementsIntoDetachedGroupAndInsertUndo) {
  constexpr std::string_view kSvg =
      R"(<svg xmlns="http://www.w3.org/2000/svg"><rect id="a"/><rect id="b"/><circle id="c"/></svg>)";
  SourceView view = OpenOrFail(kSvg);
  SVGDocument& document = view.document();
  const std::string initialSource(view.sourceText());
  (void)view.takePendingByteDeltas();

  SVGElement root = document.svgElement();
  SVGElement a = document.querySelector("#a").value();
  SVGElement b = document.querySelector("#b").value();
  SVGElement c = document.querySelector("#c").value();

  SVGGElement group = SVGGElement::Create(document);
  ASSERT_TRUE(group.setAttribute("id", "g").has_value());
  ASSERT_TRUE(group.appendChild(b).has_value());
  ASSERT_TRUE(group.insertBefore(a, b).has_value());
  ASSERT_TRUE(root.insertBefore(group, c).has_value());

  const std::vector<SourceByteDelta> deltas = view.takePendingByteDeltas();
  ASSERT_FALSE(deltas.empty());

  EXPECT_THAT(group.parentElement(), testing::Optional(Eq(root)));
  EXPECT_THAT(a.parentElement(), testing::Optional(Eq(group)));
  EXPECT_THAT(b.parentElement(), testing::Optional(Eq(group)));
  EXPECT_THAT(c.parentElement(), testing::Optional(Eq(root)));
  EXPECT_THAT(group.firstChild(), testing::Optional(Eq(a)));
  EXPECT_THAT(a.nextSibling(), testing::Optional(Eq(b)));
  EXPECT_THAT(group.nextSibling(), testing::Optional(Eq(c)));
  EXPECT_THAT(view.sourceText(),
              Eq(R"(<svg xmlns="http://www.w3.org/2000/svg">)"
                 R"(<g id="g"><rect id="a"/><rect id="b"/></g><circle id="c"/></svg>)"));
  EXPECT_TRUE(view.verifyLengthSumsForTesting());

  // Undo by replacing the document text with the initial source restores source and tree.
  std::string beforeUndo(view.sourceText());
  const SourceEditResult undone = view.applyEdit(SourceEdit{
      .start = 0,
      .end = view.sourceText().size(),
      .replacement = initialSource,
  });
  ASSERT_TRUE(undone.accepted) << (undone.diagnostic ? undone.diagnostic->reason.str() : "");
  const SVGElement restoredRoot = document.svgElement();
  EXPECT_THAT(view.sourceText(), Eq(initialSource));
  EXPECT_THAT(document.querySelector("#a").value().parentElement(),
              testing::Optional(Eq(restoredRoot)));
  EXPECT_THAT(document.querySelector("#b").value().parentElement(),
              testing::Optional(Eq(restoredRoot)));
  EXPECT_THAT(document.querySelector("#c").value().parentElement(),
              testing::Optional(Eq(restoredRoot)));
  EXPECT_THAT(document.querySelector("#g"), Eq(std::nullopt));
  EXPECT_TRUE(view.verifyLengthSumsForTesting());
  EXPECT_NE(beforeUndo, initialSource);
}

TEST(SourceViewTests, MoveExistingElementsIntoNestedDetachedGroupsAndInsertUndo) {
  constexpr std::string_view kSvg =
      R"(<svg xmlns="http://www.w3.org/2000/svg"><rect id="a"/><rect id="b"/><circle id="c"/></svg>)";
  SourceView view = OpenOrFail(kSvg);
  SVGDocument& document = view.document();
  const std::string initialSource(view.sourceText());
  (void)view.takePendingByteDeltas();

  SVGElement root = document.svgElement();
  SVGElement a = document.querySelector("#a").value();
  SVGElement b = document.querySelector("#b").value();
  SVGElement c = document.querySelector("#c").value();

  SVGGElement outer = SVGGElement::Create(document);
  ASSERT_TRUE(outer.setAttribute("id", "outer").has_value());
  SVGGElement inner = SVGGElement::Create(document);
  ASSERT_TRUE(inner.setAttribute("id", "inner").has_value());

  ASSERT_TRUE(inner.appendChild(b).has_value());
  ASSERT_TRUE(inner.insertBefore(a, b).has_value());
  ASSERT_TRUE(outer.appendChild(inner).has_value());
  ASSERT_TRUE(outer.appendChild(c).has_value());
  ASSERT_TRUE(root.appendChild(outer).has_value());

  const std::vector<SourceByteDelta> deltas = view.takePendingByteDeltas();
  ASSERT_FALSE(deltas.empty());

  EXPECT_THAT(outer.parentElement(), testing::Optional(Eq(root)));
  EXPECT_THAT(inner.parentElement(), testing::Optional(Eq(outer)));
  EXPECT_THAT(a.parentElement(), testing::Optional(Eq(inner)));
  EXPECT_THAT(b.parentElement(), testing::Optional(Eq(inner)));
  EXPECT_THAT(c.parentElement(), testing::Optional(Eq(outer)));
  EXPECT_THAT(inner.firstChild(), testing::Optional(Eq(a)));
  EXPECT_THAT(a.nextSibling(), testing::Optional(Eq(b)));
  EXPECT_THAT(inner.nextSibling(), testing::Optional(Eq(c)));
  EXPECT_THAT(view.sourceText(),
              Eq(R"(<svg xmlns="http://www.w3.org/2000/svg">)"
                 R"(<g id="outer"><g id="inner"><rect id="a"/><rect id="b"/></g>)"
                 R"(<circle id="c"/></g></svg>)"));
  EXPECT_TRUE(view.verifyLengthSumsForTesting());

  const SourceEditResult undone = view.applyEdit(SourceEdit{
      .start = 0,
      .end = view.sourceText().size(),
      .replacement = initialSource,
  });
  ASSERT_TRUE(undone.accepted) << (undone.diagnostic ? undone.diagnostic->reason.str() : "");
  const SVGElement restoredRoot = document.svgElement();
  EXPECT_THAT(view.sourceText(), Eq(initialSource));
  EXPECT_THAT(document.querySelector("#a").value().parentElement(),
              testing::Optional(Eq(restoredRoot)));
  EXPECT_THAT(document.querySelector("#b").value().parentElement(),
              testing::Optional(Eq(restoredRoot)));
  EXPECT_THAT(document.querySelector("#c").value().parentElement(),
              testing::Optional(Eq(restoredRoot)));
  EXPECT_THAT(document.querySelector("#outer"), Eq(std::nullopt));
  EXPECT_THAT(document.querySelector("#inner"), Eq(std::nullopt));
  EXPECT_TRUE(view.verifyLengthSumsForTesting());
}

/// Layout and number of the sibling elements.
using SiblingEditScalingTest = testing::TestWithParam<std::tuple<bool, std::size_t>>;

TEST_P(SiblingEditScalingTest, ReadsFewBytesAtTheStartTheMiddleAndTheEnd) {
  const auto [indented, count] = GetParam();
  constexpr int kOps = 20;
  std::string svg = R"(<svg xmlns="http://www.w3.org/2000/svg">)";
  if (indented) {
    svg.push_back('\n');
  }
  for (std::size_t i = 0; i < count; ++i) {
    if (indented) {
      svg.append("  ");
    }
    svg.append(R"(<rect id="r)");
    svg.append(std::to_string(i));
    svg.append(R"(" width="4" height="4"/>)");
    if (indented) {
      svg.push_back('\n');
    }
  }
  svg.append("</svg>");

  SourceView view = OpenOrFail(svg);
  SVGDocument& doc = view.document();
  SVGElement root = doc.svgElement();
  const auto first = doc.querySelector("#r0").value();
  const auto mid = doc.querySelector("#r" + std::to_string(count / 2)).value();
  const auto last = doc.querySelector("#r" + std::to_string(count - 1)).value();
  const auto measureDom = [&](std::optional<SVGElement> ref) -> double {
    SVGRectElement added = SVGRectElement::Create(doc);
    (void)added.setAttribute("width", "1");
    view.resetBytesReadForTesting();
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < kOps; ++i) {
      EXPECT_TRUE(root.insertBefore(added, ref).has_value());
      EXPECT_TRUE(root.removeChild(added).has_value());
    }
    const auto elapsed = std::chrono::steady_clock::now() - start;
    EXPECT_THAT(view.bytesReadForTesting(), Eq(0u)) << "a DOM edit does not read the source";
    EXPECT_TRUE(view.verifyLengthSumsForTesting());
    return std::chrono::duration<double, std::micro>(elapsed).count() / static_cast<double>(kOps);
  };
  const double domStartUs = measureDom(first);
  const double domMidUs = measureDom(mid);
  const double domEndUs = measureDom(last.nextSibling());

  const auto measureSrc = [&](std::size_t index) -> std::pair<double, std::uint64_t> {
    const std::string needleOld = R"(id="r)" + std::to_string(index) + R"(" width="4")";
    const std::string needleNew = R"(id="r)" + std::to_string(index) + R"(" width="5")";
    const std::size_t pos = view.sourceText().find(needleOld);
    EXPECT_NE(pos, std::string_view::npos);
    view.resetBytesReadForTesting();
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < kOps; ++i) {
      const std::string_view from = (i % 2 == 0) ? needleOld : needleNew;
      const std::string_view to = (i % 2 == 0) ? needleNew : needleOld;
      const SourceEditResult res = view.applyEdit(SourceEdit{
          .start = pos,
          .end = pos + from.size(),
          .replacement = std::string(to),
      });
      EXPECT_TRUE(res.accepted);
    }
    const auto elapsed = std::chrono::steady_clock::now() - start;
    const std::uint64_t bytesPerOp = view.bytesReadForTesting() / static_cast<std::uint64_t>(kOps);
    EXPECT_LT(bytesPerOp, 4096u);
    EXPECT_TRUE(view.verifyLengthSumsForTesting());
    return {std::chrono::duration<double, std::micro>(elapsed).count() / static_cast<double>(kOps),
            bytesPerOp};
  };
  const auto [srcStartUs, srcStartB] = measureSrc(0);
  const auto [srcMidUs, srcMidB] = measureSrc(count / 2);
  const auto [srcEndUs, srcEndB] = measureSrc(count - 1);
  std::cout << "| " << (indented ? "indented" : "unindented") << " | " << count << " | "
            << domStartUs << " | " << domMidUs << " | " << domEndUs << " | " << srcStartUs << " ("
            << srcStartB << ") | " << srcMidUs << " (" << srcMidB << ") | " << srcEndUs << " ("
            << srcEndB << ") |\n";
}

INSTANTIATE_TEST_SUITE_P(Layouts, SiblingEditScalingTest,
                         testing::Combine(testing::Bool(),
                                          testing::Values(std::size_t{1000}, std::size_t{2000},
                                                          std::size_t{4000}, std::size_t{8000})),
                         [](const testing::TestParamInfo<SiblingEditScalingTest::ParamType>& info) {
                           return std::string(std::get<0>(info.param) ? "Indented" : "Unindented") +
                                  std::to_string(std::get<1>(info.param));
                         });

/// Number of children of the element whose tag is edited.
using WideElementTagEditTest = testing::TestWithParam<std::size_t>;

TEST_P(WideElementTagEditTest, ReadsFewBytes) {
  const std::size_t count = GetParam();
  const int ops = count >= 60000 ? 4 : 20;
  std::string svg = R"(<svg xmlns="http://www.w3.org/2000/svg"><g id="wide" opacity="0.5">)";
  for (std::size_t i = 0; i < count; ++i) {
    svg.append(R"(<rect width="1"/>)");
  }
  svg.append("</g></svg>");
  SourceView view = OpenOrFail(svg);
  const std::string needleA = R"(opacity="0.5")";
  const std::string needleB = R"(opacity="0.7")";
  const std::size_t pos = view.sourceText().find(needleA);
  ASSERT_NE(pos, std::string_view::npos);
  view.resetBytesReadForTesting();
  const auto start = std::chrono::steady_clock::now();
  for (int i = 0; i < ops; ++i) {
    const SourceEditResult res = view.applyEdit(SourceEdit{
        .start = pos,
        .end = pos + needleA.size(),
        .replacement = std::string((i % 2 == 0) ? needleB : needleA),
    });
    EXPECT_TRUE(res.accepted);
  }
  const double usPerOp =
      std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count() /
      static_cast<double>(ops);
  const std::uint64_t bytesPerOp = view.bytesReadForTesting() / static_cast<std::uint64_t>(ops);
  EXPECT_LT(bytesPerOp, 4096u);
  EXPECT_TRUE(view.verifyLengthSumsForTesting());
  std::cout << "| wide-open-tag | " << count << " | " << usPerOp << " us/op (" << bytesPerOp
            << " B) |\n";
}

INSTANTIATE_TEST_SUITE_P(Children, WideElementTagEditTest,
                         testing::Values(std::size_t{1000}, std::size_t{8000}, std::size_t{60000}),
                         testing::PrintToStringParamName());

TEST(SourceViewTests, ReorderedIdsDiffLinearly) {
  constexpr std::size_t kCount = 16000;
  std::string svg = R"(<svg xmlns="http://www.w3.org/2000/svg"><g id="p">)";
  std::string reversed;
  for (std::size_t i = 0; i < kCount; ++i) {
    svg.append(R"(<rect id="r)" + std::to_string(i) + R"("/>)");
  }
  svg.append("</g></svg>");
  for (std::size_t i = kCount; i > 0; --i) {
    reversed.append(R"(<rect id="r)" + std::to_string(i - 1) + R"("/>)");
  }
  SourceView view = OpenOrFail(svg);
  const std::size_t start = view.sourceText().find(R"(<rect id="r0"/>)");
  const std::size_t end = view.sourceText().find("</g>");
  ASSERT_NE(start, std::string_view::npos);
  ASSERT_NE(end, std::string_view::npos);
  const SourceEditResult res = view.applyEdit(SourceEdit{
      .start = start,
      .end = end,
      .replacement = reversed,
  });
  EXPECT_TRUE(res.accepted);
  EXPECT_TRUE(view.verifyLengthSumsForTesting());
  EXPECT_LE(view.nodesComparedForTesting(), 4 * kCount);
}

/// Equal ids are not valid, but a document can have them.
TEST(SourceViewTests, ReorderedEqualIdsDiffLinearly) {
  constexpr std::size_t kCount = 1000;
  const auto element = [](std::size_t i) {
    return R"(<rect id="same" x=")" + std::to_string(i) + R"("/>)";
  };
  std::string elements;
  std::string reversed;
  for (std::size_t i = 0; i < kCount; ++i) {
    elements += element(i);
    reversed += element(kCount - 1 - i);
  }
  SourceView view =
      OpenOrFail(R"(<svg xmlns="http://www.w3.org/2000/svg"><g>)" + elements + "</g></svg>");
  const std::size_t start = view.sourceText().find("<rect");
  const SourceEditResult res = view.applyEdit(SourceEdit{
      .start = start,
      .end = start + elements.size(),
      .replacement = reversed,
  });
  EXPECT_TRUE(res.accepted);
  EXPECT_TRUE(view.verifyLengthSumsForTesting());
  EXPECT_LE(view.nodesComparedForTesting(), 4 * kCount);
}

/// The elements between two drafts that become valid together are not read again. Each of the
/// comments between them is.
TEST(SourceViewTests, NewParentOfManyNodesDiffsInLogarithmicSteps) {
  constexpr std::size_t kCount = 1000;
  std::string content;
  for (std::size_t i = 0; i < kCount; ++i) {
    content += "<rect/><!--c-->";
  }
  SourceView view =
      OpenOrFail(R"(<svg xmlns="http://www.w3.org/2000/svg"><g>)" + content + "</g></svg>");
  const std::size_t start = view.sourceText().find("<rect");
  EXPECT_FALSE(
      view.applyEdit(SourceEdit{.start = start, .end = start, .replacement = "<a>"}).accepted);
  const std::size_t end = start + std::string_view("<a>").size() + content.size();
  EXPECT_TRUE(view.applyEdit(SourceEdit{.start = end, .end = end, .replacement = "</a>"}).accepted);
  EXPECT_TRUE(view.verifyLengthSumsForTesting());
  // Two binary searches in 1,000 parts take less than 25 steps.
  EXPECT_LE(view.nodesComparedForTesting(), 30 * kCount);
}

}  // namespace
}  // namespace donner::svg::source
