/// @file
/// Texts and stylesheets after source edits.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <tuple>
#include <variant>
#include <vector>

#include "donner/base/Length.h"
#include "donner/base/tests/DomErrorTestUtils.h"
#include "donner/base/xml/XMLNode.h"
#include "donner/base/xml/components/TreeMutationContext.h"
#include "donner/css/Selector.h"
#include "donner/css/Stylesheet.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/SVGStyleElement.h"
#include "donner/svg/SVGStyleQuery.h"
#include "donner/svg/SVGTSpanElement.h"
#include "donner/svg/components/StylesheetComponent.h"
#include "donner/svg/components/text/TextComponent.h"
#include "donner/svg/properties/PropertyRegistry.h"
#include "donner/svg/source/SourceView.h"
#include "donner/svg/source/tests/SourceViewTestUtils.h"

namespace donner::svg::source {
namespace {

using testing::ElementsAre;
using testing::Eq;
using testing::HasSubstr;
using testing::IsEmpty;
using testing::Le;
using testing::Ne;
using testing::Not;
using testing::Optional;

SVGElement Find(SVGDocument& document, std::string_view selector) {
  return document.querySelector(selector).value();
}

struct TextCase {
  std::string name;
  std::string content;  ///< Content of the element.
  TextEdit edit;        ///< Edit of the content.
  std::string text;     ///< Text of the element and its descendants afterwards.

  friend std::ostream& operator<<(std::ostream& os, const TextCase& param) {
    return os << param.name;
  }
};

using TextParam = std::tuple<TextCase, std::string>;

/// The second parameter is the tag name.
class TextEditTest : public testing::TestWithParam<TextParam> {};

TEST_P(TextEditTest, ReachesTheSameElement) {
  const auto& [param, tag] = GetParam();
  SourceView view =
      OpenView(InSvg("<g><" + tag + " id=\"e\">" + param.content + "</" + tag + "></g>"));
  const SVGElement element = Find(view.document(), "#e");
  EXPECT_THAT(ApplyToPane(view, param.edit), IsAccepted());
  EXPECT_THAT(Find(view.document(), "#e"), IsElement(element));
  EXPECT_THAT(element.textContent(), Eq(param.text));
  EXPECT_THAT(DifferencesAfterSourceEdits(view, 0), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    Edits, TextEditTest,
    testing::Combine(
        testing::Values(
            TextCase{"Text", "Hello", {"Hello", "World"}, "World"},
            TextCase{"CData", "<![CDATA[Hello]]>", {"Hello", "World"}, "World"},
            TextCase{"CDataRemoved", "<![CDATA[Hello]]>", {"<![CDATA[Hello]]>", ""}, ""},
            TextCase{"CDataBehindText", "one<![CDATA[two]]>", {"two", "TWO"}, "oneTWO"},
            TextCase{"CDataAdded", "Hello", {"Hello", "Hello<![CDATA[, all]]>"}, "Hello, all"},
            TextCase{"BeforeComment", "first<!--c-->last", {"first", "new"}, "newlast"},
            TextCase{"BehindComment", "first<!--c-->last", {"last", "new"}, "firstnew"}),
        testing::Values("text", "a", "title", "desc", "metadata", "style", "g", "custom")),
    [](const testing::TestParamInfo<TextParam>& info) {
      return std::get<0>(info.param).name + "_" + std::get<1>(info.param);
    });

INSTANTIATE_TEST_SUITE_P(
    Spans, TextEditTest,
    testing::Combine(
        testing::Values(
            TextCase{"BeforeSpan", "one<tspan>two</tspan>three", {"one", "ONE"}, "ONEtwothree"},
            TextCase{"InSpan", "one<tspan>two</tspan>three", {"two", "TWO"}, "oneTWOthree"},
            TextCase{"BehindSpan", "one<tspan>two</tspan>three", {"three", ""}, "onetwo"},
            TextCase{"OnlySpan", "<tspan>two</tspan>", {"two", "TWO"}, "TWO"},
            TextCase{"NewSpans",
                     "one",
                     {"one", "<tspan>a</tspan>b<tspan>c</tspan>d<![CDATA[e]]>"},
                     "abcde"}),
        testing::Values("text", "a")),
    [](const testing::TestParamInfo<TextParam>& info) {
      return std::get<0>(info.param).name + "_" + std::get<1>(info.param);
    });

/// A new element and one whose namespace changes have the text of the source.
class NewTextElementTest : public testing::TestWithParam<std::string> {};

TEST_P(NewTextElementTest, HasItsText) {
  const std::string& tag = GetParam();
  SourceView view = OpenView(InSvg("<g><rect/></g>"));
  EXPECT_THAT(ApplyToPane(view, {"<rect/>", "<" + tag + " id=\"e\">Hello</" + tag + ">"}),
              IsAccepted());
  EXPECT_THAT(Find(view.document(), "#e").textContent(), Eq("Hello"));
  EXPECT_THAT(DifferencesAfterSourceEdits(view, 0), IsEmpty());
  EXPECT_THAT(ApplyToPane(view, {"Hello", "World"}), IsAccepted());
  EXPECT_THAT(DifferencesAfterSourceEdits(view, 0), IsEmpty());
}

TEST_P(NewTextElementTest, HasItsTextInAnotherNamespace) {
  const std::string& tag = GetParam();
  SourceView view = OpenView(InSvg("<g xmlns:x=\"http://example.test/other\"><x:" + tag +
                                   " id=\"e\">Hello</x:" + tag + "></g>"));
  EXPECT_THAT(ApplyToPane(view, {"http://example.test/other", "http://www.w3.org/2000/svg"}),
              IsAccepted());
  EXPECT_THAT(Find(view.document(), "#e").textContent(), Eq("Hello"));
  EXPECT_THAT(DifferencesAfterSourceEdits(view, 0), IsEmpty());
  EXPECT_THAT(ApplyToPane(view, {"Hello", "World"}), IsAccepted());
  EXPECT_THAT(DifferencesAfterSourceEdits(view, 0), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(Tags, NewTextElementTest,
                         testing::Values("text", "a", "title", "desc", "metadata", "style"),
                         [](const testing::TestParamInfo<std::string>& info) {
                           return info.param;
                         });

/// An edit after which a text has more parts than the options allow.
struct LongTextCase {
  std::string name;
  std::string tag;
  std::string content;
  TextEdit edit;
  std::size_t maximumChunks = 0;  ///< Limit of the parts of a text.

  friend std::ostream& operator<<(std::ostream& os, const LongTextCase& param) {
    return os << param.name;
  }
};

class TextWithTooManyPartsTest : public testing::TestWithParam<LongTextCase> {};

/// Such a text still opens, with a warning, so the edit does the same.
TEST_P(TextWithTooManyPartsTest, IsTheSameAsInANewDocument) {
  const LongTextCase& param = GetParam();
  SourceView::Options options;
  options.parseOptions.maximumContentProjectionChunks = param.maximumChunks;
  const std::string text =
      InSvg("<" + param.tag + " id=\"e\">" + param.content + "</" + param.tag + ">");
  SourceView view = OpenView(text, options);
  const std::size_t bytes = BytesOfParsedValues(view.document());

  const SourceEditResult result = ApplyToPane(view, param.edit);
  EXPECT_THAT(result, IsAccepted());
  EXPECT_THAT(result.diagnostic, Ne(std::nullopt));
  EXPECT_THAT(view.sourceText(), Eq(ApplyToText(text, param.edit)));
  EXPECT_THAT(DifferencesAfterSourceEdits(view, 0, options), IsEmpty());
  SourceView parsed = OpenView(view.sourceText(), options);
  EXPECT_THAT(BytesOfParsedValues(view.document()), Eq(BytesOfParsedValues(parsed.document())));

  EXPECT_THAT(ApplyToPane(view, {param.edit.replacement, param.edit.needle}), IsAccepted());
  EXPECT_THAT(BytesOfParsedValues(view.document()), Eq(bytes));
  EXPECT_THAT(DifferencesAfterSourceEdits(view, 0, options), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    Limits, TextWithTooManyPartsTest,
    testing::Values(
        LongTextCase{"Title", "title", "Hello", {"Hello", "Hello<![CDATA[, all]]>"}, 1},
        LongTextCase{"Description", "desc", "Hello", {"Hello", "Hello<![CDATA[, all]]>"}, 1},
        LongTextCase{"Metadata", "metadata", "Hello", {"Hello", "Hello<![CDATA[, all]]>"}, 1},
        LongTextCase{"Text",
                     "text",
                     "stable<tspan/><tspan/>",
                     {"stable", "new<tspan/><tspan/><tspan/><tspan/>"},
                     3}),
    [](const testing::TestParamInfo<LongTextCase>& info) { return info.param.name; });

/// A text that changes next to a new element is read again, although neither is a child of the
/// other.
struct ChangeNextToANewElementCase {
  std::string name;
  std::string content;
  TextEdit edit;

  friend std::ostream& operator<<(std::ostream& os, const ChangeNextToANewElementCase& param) {
    return os << param.name;
  }
};

class ChangeNextToANewElementTest : public testing::TestWithParam<ChangeNextToANewElementCase> {};

TEST_P(ChangeNextToANewElementTest, IsTheSameAsInANewDocument) {
  SourceView view = OpenView(InSvg(GetParam().content));
  EXPECT_THAT(ApplyToPane(view, GetParam().edit), IsAccepted());
  EXPECT_THAT(DifferencesAfterSourceEdits(view, 0), IsEmpty());
  SourceView parsed = OpenView(view.sourceText());
  EXPECT_THAT(BytesOfParsedValues(view.document()), Eq(BytesOfParsedValues(parsed.document())));
}

INSTANTIATE_TEST_SUITE_P(
    Edits, ChangeNextToANewElementTest,
    testing::Values(
        ChangeNextToANewElementCase{"NestedText",
                                    "<text>a<tspan>b</tspan></text>",
                                    {"b</tspan></text>", "c<a/></tspan></text><rect/>"}},
        ChangeNextToANewElementCase{
            "Title", "<g><title>a</title></g>", {"a</title></g>", "b</title></g><rect/>"}}),
    [](const testing::TestParamInfo<ChangeNextToANewElementCase>& info) {
      return info.param.name;
    });

/// A text whose child element moves away has the parts of its own text that are left.
TEST(SourceContents, TextReadsItsPartsAgainAfterAKeptChildMovedAway) {
  SourceView view = OpenView(InSvg("<text id=\"t\"><tspan>a</tspan><tspan>c</tspan>z</text>"));
  const SVGElement text = Find(view.document(), "#t");
  const SVGElement kept = text.lastChild().value();
  EXPECT_THAT(ApplyToPane(view, {"a</tspan>", "a"}), IsSyntaxDraft());
  EXPECT_THAT(ApplyToPane(view, {"z", "</tspan>z"}), IsAccepted());

  EXPECT_THAT(view.sourceText(),
              Eq(InSvg("<text id=\"t\"><tspan>a<tspan>c</tspan></tspan>z</text>")));
  EXPECT_THAT(Find(view.document(), "#t"), IsElement(text));
  EXPECT_THAT(Find(view.document(), "#t > tspan > tspan"), IsElement(kept));
  EXPECT_THAT(text.firstChild(), Eq(text.lastChild()));
  EXPECT_THAT(text.entityHandle().get<components::TextComponent>().textChunks,
              ElementsAre(Eq(""), Eq("z")));
  EXPECT_THAT(DifferencesAfterSourceEdits(view, 0), IsEmpty());
  SourceView parsed = OpenView(view.sourceText());
  EXPECT_THAT(BytesOfParsedValues(view.document()), Eq(BytesOfParsedValues(parsed.document())));
}

/// Edits of a document with stylesheets and `<rect/>`.
struct StyleCase {
  std::string name;
  std::string content;
  std::vector<TextEdit> edits;
  double opacity = 1;  ///< Opacity of the `<rect>` afterwards.

  friend std::ostream& operator<<(std::ostream& os, const StyleCase& param) {
    return os << param.name;
  }
};

class StylesheetEditTest : public testing::TestWithParam<StyleCase> {};

TEST_P(StylesheetEditTest, RestylesTheDocument) {
  SourceView view = OpenView(InSvg(GetParam().content));
  const SVGElement rect = Find(view.document(), "rect");
  (void)rect.getComputedStyle();
  for (const TextEdit& edit : GetParam().edits) {
    EXPECT_THAT(ApplyToPane(view, edit), IsAccepted());
  }
  EXPECT_THAT(rect.getComputedStyle().opacity.get(), Optional(GetParam().opacity));
  EXPECT_THAT(DifferencesAfterSourceEdits(view, 0), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    Edits, StylesheetEditTest,
    testing::Values(
        StyleCase{
            "Value", "<style>rect{opacity:.2} a{fill:red}</style><rect/>", {{".2", ".5"}}, .5},
        StyleCase{"RuleAtTheStart",
                  "<rect/><style>circle{opacity:.2}</style>",
                  {{"circle", "rect{opacity:.5} circle"}},
                  .5},
        StyleCase{
            "Deleted", "<rect/><style>rect{opacity:.2}</style>", {{"rect{opacity:.2}", ""}}, 1},
        StyleCase{"DeletedAndTyped",
                  "<rect/><style>rect{opacity:.2}</style>",
                  {{"rect{opacity:.2}", ""}, {"</style>", "rect{opacity:.5}</style>"}},
                  .5},
        StyleCase{"ElementDeleted",
                  "<rect/><style>rect{opacity:.2}</style>",
                  {{"<style>rect{opacity:.2}</style>", ""}},
                  1},
        StyleCase{"OtherType",
                  "<style type=\"text/plain\">rect{opacity:.2}</style><rect/>",
                  {{".2", ".5"}},
                  1},
        StyleCase{"TypeChangedToCss",
                  "<style type=\"text/plain\">rect{opacity:.2}</style><rect/>",
                  {{"text/plain", "text/css"}},
                  .2},
        StyleCase{"TypeChangedFromCss",
                  "<style type=\"text/css\">rect{opacity:.2}</style><rect/>",
                  {{"text/css", "text/plain"}},
                  1},
        StyleCase{"NewStylesheetInFront",
                  "<title/><style>rect{opacity:.2}</style><rect/>",
                  {{"<title/>", "<style>rect{opacity:.6;stroke-width:3}</style>"}},
                  .2},
        StyleCase{"NewStylesheetBehind",
                  "<style>rect{opacity:.2}</style><title/><rect/>",
                  {{"<title/>", "<style>rect{opacity:.6}</style>"}},
                  .6},
        StyleCase{"Swapped",
                  "<style>rect{opacity:.2}</style><style>rect{opacity:.6}</style><rect/>",
                  {{"<style>rect{opacity:.2}</style><style>rect{opacity:.6}</style>",
                    "<style>rect{opacity:.6}</style><style>rect{opacity:.2}</style>"}},
                  .2}),
    [](const testing::TestParamInfo<StyleCase>& info) { return info.param.name; });

TEST(SourceContents, TypeChangedOnCanvasStaysAfterANamespaceEdit) {
  SourceView view = OpenView(
      InSvg("<g id=\"g\"><style id=\"e\" type=\"text/plain\">rect{opacity:.2}</style></g><rect/>"));
  EXPECT_THAT(Find(view.document(), "#e").setAttribute("type", "text/css"), Succeeds());
  EXPECT_THAT(Find(view.document(), "rect").getComputedStyle().opacity.get(), Optional(.2));
  EXPECT_THAT(ApplyToPane(view, {"<g id", "<g xmlns:x=\"urn:x\" id"}), IsAccepted());
  EXPECT_THAT(Find(view.document(), "rect").getComputedStyle().opacity.get(), Optional(.2));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

TEST(SourceContents, StylesheetOfOtherTypeDoesNotWriteItsOldRules) {
  SourceView view = OpenView(InSvg("<style id=\"e\">a{}</style><g id=\"to\"/>"));
  SVGElement style = Find(view.document(), "#e");
  EXPECT_THAT(style.setAttribute("type", "text/plain"), Succeeds());
  EXPECT_THAT(ApplyToPane(view, {"a{}", "b{}"}), IsAccepted());
  style.remove();
  EXPECT_THAT(Find(view.document(), "#to").appendChild(style), Succeeds());
  EXPECT_THAT(view.sourceText(), Not(HasSubstr("a{}")));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

TEST(SourceContents, DisabledStylesheetStaysDisabledWhenItsParentMoves) {
  SourceView view = OpenView(
      InSvg("<g id=\"from\">\n<style>rect{opacity:.2}</style>\n</g><g id=\"to\"/><rect/>"));
  Find(view.document(), "style").cast<SVGStyleElement>().setDisabled(true);
  EXPECT_THAT(Find(view.document(), "#to").appendChild(Find(view.document(), "#from")), Succeeds());
  EXPECT_TRUE(Find(view.document(), "style").cast<SVGStyleElement>().disabled());
  EXPECT_THAT(Find(view.document(), "rect").getComputedStyle().opacity.get(), Optional(1.0));
}

/// How an element gets into a stylesheet.
struct InsertIntoStyleCase {
  std::string name;
  Expected<void, DomError> (*insert)(SVGDocument& document);

  friend std::ostream& operator<<(std::ostream& os, const InsertIntoStyleCase& param) {
    return os << param.name;
  }
};

class InsertIntoStyleTest : public testing::TestWithParam<InsertIntoStyleCase> {};

/// The parser skips elements in a stylesheet with a warning, so an insertion keeps the rules.
TEST_P(InsertIntoStyleTest, KeepsTheRules) {
  SourceView view = OpenView(InSvg("<style>rect{opacity:.2}</style><rect/>"));
  const std::uint64_t before = StateOf(view).revision;

  EXPECT_THAT(GetParam().insert(view.document()), Succeeds());

  EXPECT_THAT(view.sourceText(), testing::HasSubstr("<style>rect{opacity:.2}<"));
  EXPECT_THAT(DifferencesFromFreshParse(view, before), IsEmpty());

  EXPECT_THAT(ApplyToPane(view, {".2", ".5"}), IsAccepted());
  EXPECT_THAT(DifferencesFromFreshParse(view, before), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    Calls, InsertIntoStyleTest,
    testing::Values(
        InsertIntoStyleCase{"NewElement",
                            [](SVGDocument& document) {
                              return Find(document, "style")
                                  .appendChild(SVGElement::CreateElement(document, "line").value());
                            }},
        InsertIntoStyleCase{"NewElementInFront",
                            [](SVGDocument& document) {
                              return Find(document, "style")
                                  .insertBefore(SVGElement::CreateElement(document, "line").value(),
                                                std::nullopt);
                            }},
        InsertIntoStyleCase{"ElementOfTheDocument",
                            [](SVGDocument& document) {
                              return Find(document, "style").appendChild(Find(document, "rect"));
                            }}),
    [](const testing::TestParamInfo<InsertIntoStyleCase>& info) { return info.param.name; });

TEST(SourceContents, StylesheetTakesAnElementThroughItsNode) {
  SourceView view = OpenView(InSvg("<style>rect{opacity:.2}</style><rect/>"));
  xml::XMLDocument tree = view.document().xmlDocument();
  EXPECT_THAT(xml::XMLNode::TryCast(Find(view.document(), "style").entityHandle())
                  ->appendChild(xml::XMLNode::CreateElementNode(tree, "line")),
              Succeeds());
  EXPECT_THAT(view.sourceText(), testing::HasSubstr("<style>rect{opacity:.2}<line"));
  EXPECT_THAT(DifferencesInContent(view), IsEmpty());
}

/// The same element typed into the source.
TEST(SourceContents, StylesheetTakesATypedElement) {
  SourceView view = OpenView(InSvg("<style>rect{opacity:.2}</style><rect/>"));
  EXPECT_THAT(ApplyToPane(view, {"</style>", "<line/></style>"}), IsAccepted());
  EXPECT_THAT(DifferencesInContent(view), IsEmpty());
  EXPECT_THAT(ApplyToPane(view, {"<line/></style>", "</style>"}), IsAccepted());
  EXPECT_THAT(DifferencesInContent(view), IsEmpty());
}

/// The names of the classes in the rules of the first stylesheet, one per rule.
std::vector<RcString> ClassNames(SVGDocument& document) {
  const auto& sheet =
      Find(document, "style").entityHandle().get<components::StylesheetComponent>().stylesheet;
  std::vector<RcString> names;
  for (const css::SelectorRule& rule : sheet.rules()) {
    const css::ComplexSelector& selector = rule.selector.entries.front();
    names.push_back(
        std::get<css::ClassSelector>(selector.entries.front().compoundSelector.entries.front())
            .name);
  }
  return names;
}

/// A small edit in a stylesheet with many rules.
struct RuleReuseCase {
  std::string name;
  std::size_t rule;         ///< Index of the edited rule.
  std::string replacement;  ///< New value of its opacity.

  friend std::ostream& operator<<(std::ostream& os, const RuleReuseCase& param) {
    return os << param.name;
  }
};

class RuleReuseTest : public testing::TestWithParam<RuleReuseCase> {};

/// Rules that were not edited are not parsed again: they keep the memory of their class names,
/// which are too long to be stored in place.
TEST_P(RuleReuseTest, ReadsOnlyTheEditedRules) {
  constexpr std::size_t kRules = 500;
  const auto className = [](std::size_t rule) {
    return "a-class-name-that-is-too-long-to-be-stored-in-place-" + std::to_string(rule);
  };
  std::string css;
  for (std::size_t i = 0; i < kRules; ++i) {
    css += "." + className(i) + "{opacity:.2}\n";
  }
  SourceView view = OpenView(InSvg("<style>" + css + "</style><rect/>"));
  const std::vector<RcString> before = ClassNames(view.document());

  const std::string rule = "." + className(GetParam().rule) + "{opacity:";
  EXPECT_THAT(ApplyToPane(view, {rule + ".2}", rule + GetParam().replacement + "}"}), IsAccepted());

  const std::vector<RcString> after = ClassNames(view.document());
  EXPECT_THAT(after, Eq(before));
  std::size_t parsedAgain = 0;
  for (std::size_t i = 0; i < std::min(before.size(), after.size()); ++i) {
    parsedAgain += before[i].data() == after[i].data() ? 0 : 1;
  }
  EXPECT_THAT(parsedAgain, Le(3u));
  EXPECT_THAT(DifferencesAfterSourceEdits(view, 0), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(Rules, RuleReuseTest,
                         testing::Values(RuleReuseCase{"First", 0, ".5"},
                                         RuleReuseCase{"FirstWithLongerValue", 0, ".55"},
                                         RuleReuseCase{"Middle", 250, ".5"},
                                         RuleReuseCase{"MiddleWithLongerValue", 250, ".55"},
                                         RuleReuseCase{"Last", 499, ".5"}),
                         [](const testing::TestParamInfo<RuleReuseCase>& info) {
                           return info.param.name;
                         });

constexpr std::string_view kStyleRule = "rect{fill:red}";

/// A change of a document with a `<style>` element whose text stays the same.
struct KeptRuleCase {
  std::string name;
  std::string content;
  void (*change)(SourceView& view);

  friend std::ostream& operator<<(std::ostream& os, const KeptRuleCase& param) {
    return os << param.name;
  }
};

class KeptRuleTest : public testing::TestWithParam<KeptRuleCase> {};

TEST_P(KeptRuleTest, IsFoundAtItsNewPosition) {
  SourceView view = OpenView(InSvg(GetParam().content));
  GetParam().change(view);

  const std::size_t start = view.sourceText().find(kStyleRule);
  ASSERT_THAT(start, Ne(std::string_view::npos)) << view.sourceText();
  const std::optional<SVGStyleRuleAtSourceOffset> rule =
      FindStyleRuleAtSourceOffset(view.document(), start + kStyleRule.find("fill"));
  ASSERT_THAT(rule, Ne(std::nullopt)) << view.sourceText();
  EXPECT_THAT(rule->ruleSourceRange.start.offset, Optional(Eq(start)));
  EXPECT_THAT(rule->ruleSourceRange.end.offset, Optional(Eq(start + kStyleRule.size())));
  EXPECT_THAT(DifferencesInContent(view), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    Changes, KeptRuleTest,
    testing::Values(
        KeptRuleCase{"AttributeOfTheParent", "<defs id=\"a\"><style>rect{fill:red}</style></defs>",
                     [](SourceView& view) {
                       EXPECT_THAT(ApplyToPane(view, {"\"a\"", "\"long\""}), IsAccepted());
                     }},
        KeptRuleCase{"AttributeOfTheStyle", "<style id=\"a\">rect{fill:red}</style>",
                     [](SourceView& view) {
                       EXPECT_THAT(ApplyToPane(view, {"\"a\"", "\"long\""}), IsAccepted());
                     }},
        KeptRuleCase{"InCData", "<style id=\"a\"><![CDATA[rect{fill:red}]]></style>",
                     [](SourceView& view) {
                       EXPECT_THAT(ApplyToPane(view, {"\"a\"", "\"long\""}), IsAccepted());
                     }},
        KeptRuleCase{"InCDataBehindText", "<style id=\"a\">a{}<![CDATA[rect{fill:red}]]></style>",
                     [](SourceView& view) {
                       EXPECT_THAT(ApplyToPane(view, {"\"a\"", "\"long\""}), IsAccepted());
                     }},
        KeptRuleCase{"BehindAComment", "<style>a{}<!--c-->rect{fill:red}</style>",
                     [](SourceView& view) {
                       EXPECT_THAT(ApplyToPane(view, {"--c--", "--long--"}), IsAccepted());
                     }},
        KeptRuleCase{"BehindTextWithAReference",
                     "<style>a{x:\"&lt;\"}<!--c-->rect{fill:red}</style>",
                     [](SourceView& view) {
                       EXPECT_THAT(ApplyToPane(view, {"x:", "long:"}), IsAccepted());
                     }},
        KeptRuleCase{"BehindLineEnds", "<style>a{}\r\n<!--c-->rect{fill:red}</style>",
                     [](SourceView& view) {
                       EXPECT_THAT(ApplyToPane(view, {"a{}\r\n", "a{}\r\nb{}\r\n"}), IsAccepted());
                     }},
        KeptRuleCase{"AttributeOfTheRoot", "<style>rect{fill:red}</style>",
                     [](SourceView& view) {
                       EXPECT_THAT(ApplyToPane(view, {"<svg ", "<svg id=\"r\" "}), IsAccepted());
                     }},
        KeptRuleCase{"NewElementInFront", "<defs><a/><style>rect{fill:red}</style></defs>",
                     [](SourceView& view) {
                       EXPECT_THAT(ApplyToPane(view, {"<a/>", "<a/>text<g/>"}), IsAccepted());
                     }},
        KeptRuleCase{"PastedWithTheParent", "<g><a/><style>rect{fill:red}</style></g>",
                     [](SourceView& view) {
                       EXPECT_THAT(
                           ApplyToPane(view, {"<g><a/><style>rect{fill:red}</style></g>",
                                              "<g x=\"1\"><a/><style>rect{fill:red}</style></g>"}),
                           IsAccepted());
                     }},
        KeptRuleCase{"BetweenDraftsThatBecomeValid", "<a/><style>rect{fill:red}</style><b/>",
                     [](SourceView& view) {
                       EXPECT_THAT(ApplyToPane(view, {"<a/>", "<g><a/>"}), Not(IsAccepted()));
                       EXPECT_THAT(ApplyToPane(view, {"<b/>", "<b/></g>"}), IsAccepted());
                     }},
        KeptRuleCase{
            "CanvasAttributeOfTheParent", "<defs id=\"a\"><style>rect{fill:red}</style></defs>",
            [](SourceView& view) {
              EXPECT_THAT(Find(view.document(), "#a").setAttribute("id", "long"), Succeeds());
            }},
        KeptRuleCase{
            "CanvasMove", "<g><style>rect{fill:red}</style></g><defs/>",
            [](SourceView& view) {
              EXPECT_THAT(Find(view.document(), "defs").appendChild(Find(view.document(), "style")),
                          Succeeds());
            }},
        KeptRuleCase{"CanvasText", "<g/><style>a{}</style>",
                     [](SourceView& view) {
                       EXPECT_THAT(Find(view.document(), "style").setTextContent(kStyleRule),
                                   Succeeds());
                     }},
        KeptRuleCase{"CanvasNewStyle", "<g/><rect/>",
                     [](SourceView& view) {
                       SVGElement style =
                           SVGElement::CreateElement(view.document(), "style").value();
                       EXPECT_THAT(style.setTextContent(kStyleRule), Succeeds());
                       EXPECT_THAT(Find(view.document(), "g").appendChild(style), Succeeds());
                     }}),
    [](const testing::TestParamInfo<KeptRuleCase>& info) { return info.param.name; });

std::string Repeated(std::string_view text, std::size_t count) {
  std::string result;
  for (std::size_t i = 0; i < count; ++i) {
    result += text;
  }
  return result;
}

/// Edits that remove many texts from one parent.
struct ManyTextsCase {
  std::string name;
  std::string tag;       ///< Tag name of the element `#t`.
  std::string before;    ///< Source that is repeated in front of \ref repeated.
  std::string repeated;  ///< Source that is repeated in the element `#t`.
  void (*edit)(SVGDocument& document);

  friend std::ostream& operator<<(std::ostream& os, const ManyTextsCase& param) {
    return os << param.name;
  }
};

class ManyTextsTest : public testing::TestWithParam<ManyTextsCase> {};

TEST_P(ManyTextsTest, ReadsEachSiblingAFewTimes) {
  for (const std::size_t count : {std::size_t(100), std::size_t(400)}) {
    SCOPED_TRACE(testing::Message() << count << " repetitions");
    SourceView view =
        OpenView(InSvg("<" + GetParam().tag + " id=\"t\">" + Repeated(GetParam().before, count) +
                       Repeated(GetParam().repeated, count) + "</" + GetParam().tag + ">"));
    const auto& mutations =
        view.document().registry().ctx().get<donner::components::TreeMutationContext>();
    const std::uint64_t readBefore = mutations.textSiblingsRead;

    GetParam().edit(view.document());

    EXPECT_THAT(mutations.textSiblingsRead - readBefore, Le(10 * count));
    EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
  }
}

INSTANTIATE_TEST_SUITE_P(
    Edits, ManyTextsTest,
    testing::Values(
        ManyTextsCase{"NewContent", "text", "", "word<tspan/>",
                      [](SVGDocument& document) {
                        EXPECT_THAT(Find(document, "#t").setTextContent("new"), Succeeds());
                        EXPECT_THAT(Find(document, "#t").textContent(), Eq("new"));
                      }},
        ManyTextsCase{"NoContent", "text", "", "word<tspan/>",
                      [](SVGDocument& document) {
                        EXPECT_THAT(Find(document, "#t").setTextContent(""), Succeeds());
                        EXPECT_THAT(Find(document, "#t").textContent(), Eq(""));
                      }},
        ManyTextsCase{"RemovedLinesBehindOtherElements", "g", "<a/>", "\n<tspan/>",
                      [](SVGDocument& document) {
                        EXPECT_TRUE(
                            document.removeElements(document.querySelectorAll("tspan")).applied);
                      }}),
    [](const testing::TestParamInfo<ManyTextsCase>& info) { return info.param.name; });

SVGElement NewSpan(SVGDocument& document) {
  SVGElement span = SVGElement::CreateElement(document, "tspan").value();
  EXPECT_THAT(span.setTextContent("b"), Succeeds());
  return span;
}

/// Insertions and removals of one child element at a time in a `<text>` with \p count of them.
struct ManyChildrenCase {
  std::string name;
  void (*edit)(SVGDocument& document, std::size_t count);

  friend std::ostream& operator<<(std::ostream& os, const ManyChildrenCase& param) {
    return os << param.name;
  }
};

class ManyChildrenTest : public testing::TestWithParam<ManyChildrenCase> {};

/// Issue #3412: an edit of one child does not read the other ones.
TEST_P(ManyChildrenTest, ReadsEachSiblingAFewTimes) {
  for (const std::size_t count : {std::size_t(100), std::size_t(400)}) {
    SCOPED_TRACE(testing::Message() << count << " children");
    SourceView view =
        OpenView(InSvg("<text id=\"t\">word" + Repeated("<tspan>a</tspan>", count) + "end</text>"));
    const auto& mutations =
        view.document().registry().ctx().get<donner::components::TreeMutationContext>();
    const std::uint64_t readBefore = mutations.textSiblingsRead;

    GetParam().edit(view.document(), count);

    EXPECT_THAT(mutations.textSiblingsRead - readBefore, Le(10 * count));
    EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
    SVGDocument& document = view.document();
    SourceView parsed = OpenView(view.sourceText());
    EXPECT_THAT(BytesOfParsedValues(document), Eq(BytesOfParsedValues(parsed.document())));
  }
}

/// Issue #3412: this is also so while the text has too many parts, and when it gets them or loses
/// them.
TEST_P(ManyChildrenTest, ReadsEachSiblingAFewTimesNearTheLimit) {
  for (const std::size_t count : {std::size_t(100), std::size_t(400)}) {
    for (const std::size_t limit : {count / 2, count, count + count / 2}) {
      SCOPED_TRACE(testing::Message() << count << " children, limit " << limit);
      SourceView::Options options;
      options.parseOptions.maximumContentProjectionChunks = limit;
      SourceView view = OpenView(
          InSvg("<text id=\"t\">word" + Repeated("<tspan>a</tspan>", count) + "end</text>"),
          options);
      const auto& mutations =
          view.document().registry().ctx().get<donner::components::TreeMutationContext>();
      const std::uint64_t readBefore = mutations.textSiblingsRead;

      GetParam().edit(view.document(), count);

      EXPECT_THAT(mutations.textSiblingsRead - readBefore, Le(20 * count));
      EXPECT_THAT(DifferencesFromFreshParse(view, 0, options), IsEmpty());
      SourceView parsed = OpenView(view.sourceText(), options);
      EXPECT_THAT(BytesOfParsedValues(view.document()), Eq(BytesOfParsedValues(parsed.document())));
    }
  }
}

INSTANTIATE_TEST_SUITE_P(
    Edits, ManyChildrenTest,
    testing::Values(ManyChildrenCase{"RemoveFromTheStart",
                                     [](SVGDocument& document, std::size_t count) {
                                       const SVGElement text = Find(document, "#t");
                                       for (std::size_t i = 0; i + 1 < count; ++i) {
                                         text.firstChild()->remove();
                                       }
                                     }},
                    ManyChildrenCase{"RemoveFromTheEnd",
                                     [](SVGDocument& document, std::size_t count) {
                                       const SVGElement text = Find(document, "#t");
                                       for (std::size_t i = 0; i + 1 < count; ++i) {
                                         text.lastChild()->remove();
                                       }
                                     }},
                    ManyChildrenCase{"InsertInTheMiddle",
                                     [](SVGDocument& document, std::size_t count) {
                                       SVGElement text = Find(document, "#t");
                                       const SVGElement middle =
                                           document.querySelectorAll("tspan")[count / 2];
                                       for (std::size_t i = 0; i < count; ++i) {
                                         EXPECT_THAT(text.insertBefore(NewSpan(document), middle),
                                                     Succeeds());
                                       }
                                     }}),
    [](const testing::TestParamInfo<ManyChildrenCase>& info) { return info.param.name; });

/// The texts in a pasted element are read a few times, no matter how deep they are nested.
TEST(SourceContents, PastedContentReadsEachTextAFewTimes) {
  for (const std::size_t count : {std::size_t(50), std::size_t(200)}) {
    SCOPED_TRACE(testing::Message() << count << " levels");
    SourceView view = OpenView(InSvg("<g/>"));
    const auto& mutations =
        view.document().registry().ctx().get<donner::components::TreeMutationContext>();
    const std::uint64_t readBefore = mutations.textSiblingsRead;

    EXPECT_THAT(ApplyToPane(view, {"<g/>", "<g/><text>" + Repeated("<tspan>a", count) +
                                               Repeated("</tspan>", count) + "</text>"}),
                IsAccepted());

    EXPECT_THAT(mutations.textSiblingsRead - readBefore, Le(10 * count));
    EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
  }
}

/// The child elements of a pasted text have their values, also if the text has too many parts.
TEST(SourceContents, PastedTextOverTheLimitHasItsChildren) {
  SourceView::Options options;
  options.parseOptions.maximumContentProjectionChunks = 2;
  SourceView view = OpenView(InSvg("<g/>"), options);
  EXPECT_THAT(
      ApplyToPane(view, {"<g/>", "<g><text>a<tspan x=\"5\">b</tspan>c<tspan/>d</text></g>"}),
      IsAccepted());
  EXPECT_THAT(Find(view.document(), "tspan").cast<SVGTSpanElement>().x(), Optional(Eq(Lengthd(5))));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0, options), IsEmpty());
}

/// A text with too many parts has no text of its own, and gets it back with fewer parts.
TEST(SourceContents, ChildrenOfATextCountAgainstTheLimit) {
  SourceView::Options options;
  options.parseOptions.maximumContentProjectionChunks = 4;
  SourceView view = OpenView(InSvg("<text id=\"t\">word<tspan>a</tspan>end</text>"), options);
  SVGElement text = Find(view.document(), "#t");
  const auto expectSameAsParsed = [&] {
    SourceView parsed = OpenView(view.sourceText(), options);
    EXPECT_THAT(BytesOfParsedValues(view.document()), Eq(BytesOfParsedValues(parsed.document())));
    EXPECT_THAT(DifferencesFromFreshParse(view, 0, options), IsEmpty());
  };
  for (int i = 0; i < 4; ++i) {
    SCOPED_TRACE(testing::Message() << "insertion " << i);
    EXPECT_THAT(text.insertBefore(NewSpan(view.document()), text.firstChild()), Succeeds());
    expectSameAsParsed();
  }
  for (int i = 0; i < 4; ++i) {
    SCOPED_TRACE(testing::Message() << "removal " << i);
    text.firstChild()->remove();
    expectSameAsParsed();
  }
}

/// Texts, moved children and replaced children also count.
TEST(SourceContents, EveryKindOfChangeCountsAgainstTheLimit) {
  SourceView::Options options;
  options.parseOptions.maximumContentProjectionChunks = 4;
  SourceView view = OpenView(
      InSvg(R"(<text id="t" xmlns:x="urn:x"><tspan id="a">a</tspan><tspan id="b">b</tspan>)"
            R"(<tspan id="c">c</tspan><tspan id="d">d</tspan><tspan id="e">e</tspan></text>)"
            R"(<text id="o"/>)"),
      options);
  SVGDocument& document = view.document();
  const auto expectSameAsParsed = [&](std::string_view step) {
    SCOPED_TRACE(step);
    SourceView parsed = OpenView(view.sourceText(), options);
    EXPECT_THAT(BytesOfParsedValues(document), Eq(BytesOfParsedValues(parsed.document())));
    EXPECT_THAT(DifferencesFromFreshParse(view, 0, options), IsEmpty());
  };
  const auto textInUse = [&] {
    return Find(document, "#t").entityHandle().get<components::TextComponent>().text;
  };

  EXPECT_THAT(Find(document, "#t").replaceChild(NewSpan(document), Find(document, "#a")),
              Succeeds());
  expectSameAsParsed("replaced by a new element");
  xml::XMLDocument tree = document.xmlDocument();
  EXPECT_THAT(xml::XMLNode::TryCast(Find(document, "#t").entityHandle())
                  ->insertBefore(xml::XMLNode::CreateDataNode(tree, "x"),
                                 xml::XMLNode::TryCast(Find(document, "#c").entityHandle())),
              Succeeds());
  expectSameAsParsed("text inserted");
  Find(document, "#d").remove();
  expectSameAsParsed("element removed");
  EXPECT_THAT(textInUse(), Eq(""));

  EXPECT_THAT(Find(document, "#t").replaceChild(Find(document, "#e"), Find(document, "#c")),
              Succeeds());
  expectSameAsParsed("replaced by a sibling");
  EXPECT_THAT(textInUse(), Eq("x"));
  EXPECT_THAT(Find(document, "#o").appendChild(Find(document, "#b")), Succeeds());
  expectSameAsParsed("moved away");
  EXPECT_THAT(textInUse(), Eq("x"));

  const auto append = [&](const xml::XMLNode& node) {
    EXPECT_THAT(xml::XMLNode::TryCast(Find(document, "#t").entityHandle())->appendChild(node),
                Succeeds());
  };
  EXPECT_THAT(Find(document, "#t").appendChild(NewSpan(document)), Succeeds());
  append(xml::XMLNode::CreateCommentNode(tree, "c"));
  expectSameAsParsed("comment added at the limit");
  append(xml::XMLNode::CreateProcessingInstructionNode(tree, "p", "d"));
  expectSameAsParsed("processing instruction added at the limit");
  EXPECT_THAT(textInUse(), Eq("x"));
  append(xml::XMLNode::CreateElementNode(tree, xml::XMLQualifiedNameRef("x", "foreign")));
  expectSameAsParsed("foreign element added at the limit");
  EXPECT_THAT(textInUse(), Eq(""));
}

}  // namespace
}  // namespace donner::svg::source
