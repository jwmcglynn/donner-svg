/// @file
/// Structured CSS edits while the source pane has text that the document has not accepted.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <utility>

#include "donner/editor/DocumentSyncController.h"
#include "donner/editor/EditorApp.h"
#include "donner/editor/ImGuiIncludes.h"
#include "donner/editor/SelectTool.h"
#include "donner/editor/StructuredCssEdit.h"
#include "donner/editor/TextEditor.h"
#include "donner/svg/parser/SVGParser.h"

namespace donner::editor {
namespace {

constexpr std::string_view kSvg = R"svg(<svg xmlns="http://www.w3.org/2000/svg">
<style>#a { fill: red; } #b { fill: blue; }</style>
<g id="a" style="stroke: red; opacity: 1"><rect id="b" width="10" height="10"/></g>
<style>#c { fill: green; }</style>
<circle id="c" r="5"/>
</svg>)svg";

/// Text that is not valid XML in front of a tag or a CSS rule.
constexpr std::string_view kBrokenText = "<x y\n";

/// \p text with its first \p from replaced by \p to.
std::string Replaced(std::string text, std::string_view from, std::string_view to) {
  const std::size_t offset = text.find(from);
  EXPECT_NE(offset, std::string::npos) << from;
  if (offset != std::string::npos) {
    text.replace(offset, from.size(), to);
  }
  return text;
}

class StructuredCssDraftsTest : public testing::Test {
protected:
  void SetUp() override {
    imguiContext_ = ImGui::CreateContext();
    ImGui::GetIO().Fonts->AddFontDefault();
    text_.setText(kSvg);
    ASSERT_THAT(text_.getText(), testing::Eq(kSvg));
    ASSERT_TRUE(app_.loadFromString(kSvg));
    sync_.handleTextEdits(app_, text_, /*deltaSeconds=*/0.0f);
  }

  void TearDown() override { ImGui::DestroyContext(imguiContext_); }

  /// Type \p typed in front of \p before, and wait for the pause that sends it to the document.
  void typeBrokenText(std::string_view typed, std::string_view before) {
    const std::size_t offset = text_.getText().find(before);
    ASSERT_NE(offset, std::string::npos) << before;
    text_.setCursorPosition(text_.getCoordinatesAtByteOffset(offset));
    text_.insertText(typed);
    sync_.handleTextEdits(app_, text_, /*deltaSeconds=*/0.0f);
    sync_.handleTextEdits(app_, text_, /*deltaSeconds=*/0.2f);
    ASSERT_TRUE(app_.document().hasDrafts());
    ASSERT_THAT(app_.document().sourceText(), testing::Eq(kSvg));
    ASSERT_THAT(app_.document().paneText(), testing::Eq(text_.getText()));
  }

  /// CSS item at the first \p css of the document.
  std::optional<StructuredCssTarget> targetAt(std::string_view css) {
    const std::string source(app_.document().sourceText());
    return FindStructuredCssTarget(app_, source, source.find(css));
  }

  /// Give the value at the first \p css of the document the new \p value.
  bool replaceValueAt(std::string_view css, std::string_view value) {
    const std::optional<StructuredCssTarget> target = targetAt(css);
    EXPECT_THAT(target, testing::Ne(std::nullopt)) << css;
    return target.has_value() &&
           ApplyStructuredCssEdit(app_, sync_, text_, *target, StructuredCssOperation::ReplaceValue,
                                  value);
  }

  /// Move the rule at \p from next to the rule at \p to.
  bool moveRule(std::string_view from, std::string_view to, bool after) {
    const std::optional<StructuredCssTarget> source = targetAt(from);
    const std::optional<StructuredCssTarget> destination = targetAt(to);
    EXPECT_THAT(source, testing::Ne(std::nullopt)) << from;
    EXPECT_THAT(destination, testing::Ne(std::nullopt)) << to;
    return source.has_value() && destination.has_value() &&
           MoveStructuredCss(app_, sync_, text_, *source, *destination, after);
  }

  void expectText(std::string_view document, std::string_view pane) {
    EXPECT_THAT(app_.document().sourceText(), testing::Eq(document));
    EXPECT_THAT(app_.document().paneText(), testing::Eq(pane));
    EXPECT_THAT(text_.getText(), testing::Eq(pane));
  }

  /// Undo the last edit, and bring the result into the pane.
  void undo() {
    app_.undo();
    ASSERT_TRUE(app_.flushFrame());
    SelectTool tool;
    sync_.applyPendingWritebacks(app_, tool, text_);
  }

  /// Make an edit that is larger than a document can be, and expect that nothing changes.
  void expectThatATooLargeValueChangesNothing() {
    const std::string pane = text_.getText();

    EXPECT_FALSE(replaceValueAt(
        "red; }", std::string(svg::parser::SVGParser::kDefaultMaximumInputSize, 'x')));

    EXPECT_THAT(app_.document().sourceText(), testing::Eq(kSvg));
    EXPECT_TRUE(app_.document().paneText() == pane)
        << "The pane has " << app_.document().paneText().size() << " bytes instead of "
        << pane.size();
    EXPECT_FALSE(app_.document().sourceView().hasLimitError());
  }

  ImGuiContext* imguiContext_ = nullptr;
  EditorApp app_;
  TextEditor text_;
  DocumentSyncController sync_{std::string(kSvg)};
};

TEST_F(StructuredCssDraftsTest, BrokenTextInAStyleElementProtectsOnlyItsRules) {
  ASSERT_NO_FATAL_FAILURE(typeBrokenText(kBrokenText, "#b {"));
  const std::string pane = text_.getText();

  EXPECT_FALSE(replaceValueAt("red; }", "tan"));
  EXPECT_FALSE(moveRule("#a {", "#c {", /*after=*/true));
  EXPECT_FALSE(moveRule("#c {", "#a {", /*after=*/false));
  expectText(kSvg, pane);

  EXPECT_TRUE(replaceValueAt("green; }", "tan"));
  expectText(Replaced(std::string(kSvg), "green", "tan"), Replaced(pane, "green", "tan"));
}

TEST_F(StructuredCssDraftsTest, BrokenTextInATagProtectsOnlyItsStyleAttribute) {
  ASSERT_NO_FATAL_FAILURE(typeBrokenText(" broken", "><rect"));
  const std::string pane = text_.getText();

  EXPECT_FALSE(replaceValueAt("red; opacity", "tan"));
  expectText(kSvg, pane);

  EXPECT_TRUE(replaceValueAt("red; }", "tan"));
  expectText(Replaced(std::string(kSvg), "fill: red", "fill: tan"),
             Replaced(pane, "fill: red", "fill: tan"));
}

TEST_F(StructuredCssDraftsTest, EachPartOfAStyleAttributeFindsItsValue) {
  constexpr std::string_view kValue = "stroke: red; opacity: 1";
  constexpr std::string_view kSpacedSvg = R"svg(<svg xmlns="http://www.w3.org/2000/svg">
<g style = 'stroke: red; opacity: 1'/>
</svg>)svg";
  for (const std::string_view svg : {kSvg, kSpacedSvg}) {
    ASSERT_TRUE(app_.loadFromString(svg));
    const std::size_t nameStart = svg.find("style", svg.find("<g "));
    const std::size_t valueStart = svg.find(kValue);
    const std::size_t valueEnd = valueStart + kValue.size();
    const SourceByteRange valueRange{valueStart, valueEnd};
    // From the first letter of the name to the closing quote.
    for (std::size_t offset = nameStart; offset <= valueEnd; ++offset) {
      EXPECT_THAT(FindStructuredCssTarget(app_, svg, offset),
                  testing::Optional(
                      testing::AllOf(testing::Field(&StructuredCssTarget::inlineStyle, true),
                                     testing::Field(&StructuredCssTarget::rule, valueRange))))
          << "offset " << offset << ": " << svg.substr(nameStart, offset + 1 - nameStart);
    }
  }
}

TEST_F(StructuredCssDraftsTest, TextOutsideAStyleAttributeFindsNothing) {
  const std::size_t nameStart = kSvg.find("style=");
  const std::size_t behindQuote = kSvg.find("><rect");
  const std::size_t betweenElements = kSvg.find("\n<g id");
  for (const std::size_t offset :
       {kSvg.find("id=\"a\""), nameStart - 1, behindQuote, betweenElements}) {
    EXPECT_THAT(FindStructuredCssTarget(app_, kSvg, offset), testing::Eq(std::nullopt))
        << "offset " << offset << ": " << kSvg.substr(offset, 10);
  }
}

TEST_F(StructuredCssDraftsTest, RefusedEditChangesNothing) {
  expectThatATooLargeValueChangesNothing();
}

TEST_F(StructuredCssDraftsTest, RefusedEditKeepsTheBrokenText) {
  ASSERT_NO_FATAL_FAILURE(typeBrokenText(kBrokenText, "<circle"));
  expectThatATooLargeValueChangesNothing();
}

/// Where the broken text of a test is.
struct BrokenTextPlace {
  std::string_view name;    ///< Name of the place in the test's name.
  std::string_view before;  ///< Text that the broken text is typed in front of.
};

void PrintTo(const BrokenTextPlace& place, std::ostream* os) {
  *os << place.name;
}

/// Broken text outside each `<style>` element and each tag with a `style` attribute.
class StructuredCssBesideBrokenTextTest : public StructuredCssDraftsTest,
                                          public testing::WithParamInterface<BrokenTextPlace> {
protected:
  void SetUp() override {
    ASSERT_NO_FATAL_FAILURE(StructuredCssDraftsTest::SetUp());
    ASSERT_NO_FATAL_FAILURE(typeBrokenText(kBrokenText, GetParam().before));
    pane_ = text_.getText();
  }

  /// Expect that undo brings back the document and the pane with the broken text.
  void expectThatUndoRestoresAll() {
    ASSERT_NO_FATAL_FAILURE(undo());
    expectText(kSvg, pane_);
    EXPECT_TRUE(app_.document().hasDrafts());
  }

  /// Text of the pane before the edit.
  std::string pane_;
};

TEST_P(StructuredCssBesideBrokenTextTest, ChangesARule) {
  EXPECT_TRUE(replaceValueAt("red; }", "tan"));

  expectText(Replaced(std::string(kSvg), "fill: red", "fill: tan"),
             Replaced(pane_, "fill: red", "fill: tan"));
  expectThatUndoRestoresAll();
}

TEST_P(StructuredCssBesideBrokenTextTest, ChangesAStyleAttribute) {
  EXPECT_TRUE(replaceValueAt("red; opacity", "tan"));

  expectText(Replaced(std::string(kSvg), "stroke: red", "stroke: tan"),
             Replaced(pane_, "stroke: red", "stroke: tan"));
  expectThatUndoRestoresAll();
}

TEST_P(StructuredCssBesideBrokenTextTest, MovesARuleToAnotherStyleElement) {
  EXPECT_TRUE(moveRule("#a {", "#c {", /*after=*/true));

  const auto moved = [](std::string text) {
    return Replaced(Replaced(std::move(text), "#a { fill: red; }", ""), "#c { fill: green; }",
                    "#c { fill: green; } #a { fill: red; }");
  };
  expectText(moved(std::string(kSvg)), moved(pane_));
  expectThatUndoRestoresAll();
}

TEST_P(StructuredCssBesideBrokenTextTest, MovesTheOnlyRuleOfAStyleElement) {
  EXPECT_TRUE(moveRule("#c {", "#a {", /*after=*/false));

  const auto moved = [](std::string text) {
    return Replaced(Replaced(std::move(text), "#c { fill: green; }", ""), "#a { fill: red; }",
                    "#c { fill: green; } #a { fill: red; }");
  };
  expectText(moved(std::string(kSvg)), moved(pane_));
  expectThatUndoRestoresAll();
}

INSTANTIATE_TEST_SUITE_P(Places, StructuredCssBesideBrokenTextTest,
                         testing::Values(BrokenTextPlace{"InFrontOfAStyle", "<style>#a"},
                                         BrokenTextPlace{"BehindAStyle", "\n<g id"},
                                         BrokenTextPlace{"InFrontOfATag", "<g id"},
                                         BrokenTextPlace{"BehindATag", "<rect"},
                                         BrokenTextPlace{"BetweenTheStyles", "<style>#c"},
                                         BrokenTextPlace{"BehindAll", "</svg>"}),
                         [](const testing::TestParamInfo<BrokenTextPlace>& info) {
                           return std::string(info.param.name);
                         });

}  // namespace
}  // namespace donner::editor
