/// @file
/// Edits of documents that are about as large as the limits of the parser allow.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

#include "donner/base/DomError.h"
#include "donner/base/Expected.h"
#include "donner/base/tests/DomErrorTestUtils.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/source/SourceView.h"
#include "donner/svg/source/tests/SourceViewTestUtils.h"

namespace donner::svg::source {
namespace {

using testing::Eq;
using testing::IsEmpty;
using testing::Not;
using testing::Optional;

SVGElement Find(SVGDocument& document, std::string_view selector) {
  return document.querySelector(selector).value();
}

/// The first place where two texts differ. The texts are too long to print them.
std::optional<std::size_t> FirstDifference(std::string_view a, std::string_view b) {
  const auto [first, second] = std::mismatch(a.begin(), a.end(), b.begin(), b.end());
  if (first == a.end() && second == b.end()) {
    return std::nullopt;
  }
  return static_cast<std::size_t>(first - a.begin());
}

/// A new `<g>` with \p depth elements in each other below it.
SVGElement NewNestedGroup(SVGDocument& document, int depth) {
  SVGElement group = SVGElement::CreateElement(document, "g").value();
  SVGElement parent = group;
  for (int i = 0; i < depth; ++i) {
    const SVGElement child = SVGElement::CreateElement(document, "g").value();
    EXPECT_THAT(parent.appendChild(child), Succeeds());
    parent = child;
  }
  return group;
}

/// `<e a0="" a1="" ...>` with \p count attributes.
std::string ElementWithAttributes(std::size_t count) {
  std::string element = "<e";
  for (std::size_t i = 0; i < count; ++i) {
    element += " a" + std::to_string(i) + "=\"\"";
  }
  return element + "/>";
}

/// The parser accepts at most this many attributes on an element.
constexpr std::size_t kMaximumElementAttributes = 1000;

/// The parser accepts at most this many attributes in a document.
constexpr std::size_t kMaximumTotalAttributes = 100'000;

/// A source with `<r id="r"/>` and one attribute less than one of the limits allows.
struct AttributeCase {
  std::string name;
  std::string (*source)();

  friend std::ostream& operator<<(std::ostream& os, const AttributeCase& param) {
    return os << param.name;
  }
};

std::string OneLessOnTheElement() {
  // The ID is an attribute as well.
  std::string element = ElementWithAttributes(kMaximumElementAttributes - 2);
  return InSvg("<r id=\"r\"" + element.substr(2));
}

/// A source with elements between \p before and \p after that leave room for \p free attributes in
/// the document. \p used is the number of attributes in \p before and \p after.
std::string SourceWithRoomFor(std::size_t free, std::string_view before, std::size_t used,
                              std::string_view after = "") {
  std::string content(before);
  // The namespace of the root element is an attribute as well.
  std::size_t remaining = kMaximumTotalAttributes - 1 - used - free;
  while (remaining > 0) {
    const std::size_t count = std::min(remaining, kMaximumElementAttributes);
    content += ElementWithAttributes(count);
    remaining -= count;
  }
  return InSvg(content + std::string(after));
}

std::string OneLessInTheDocument() {
  return SourceWithRoomFor(1, "<r id=\"r\"/>", 1);
}

class AttributeLimitTest : public testing::TestWithParam<AttributeCase> {
protected:
  static constexpr std::string_view kOne = "id=\"r\" b=\"1\"";
  static constexpr std::string_view kTwo = "id=\"r\" b=\"1\" c=\"1\"";
};

TEST_P(AttributeLimitTest, OpensAtTheLimitOnly) {
  const std::string source = GetParam().source();
  EXPECT_THAT(OpenError(ApplyToText(source, {"id=\"r\"", std::string(kOne)})), Eq(std::nullopt));
  EXPECT_THAT(OpenError(ApplyToText(source, {"id=\"r\"", std::string(kTwo)})),
              Not(Eq(std::nullopt)));
}

TEST_P(AttributeLimitTest, AcceptsASourceEditAtTheLimit) {
  SourceView view = OpenView(GetParam().source());
  EXPECT_THAT(ApplyToPane(view, {"id=\"r\"", std::string(kOne)}), IsAccepted());
}

TEST_P(AttributeLimitTest, KeepsASourceEditOverTheLimitAsADraft) {
  const std::string source = GetParam().source();
  SourceView view = OpenView(source);
  EXPECT_THAT(ApplyToPane(view, {"id=\"r\"", std::string(kTwo)}), IsLimitDraft());
  EXPECT_THAT(FirstDifference(view.sourceText(), source), Eq(std::nullopt));
}

TEST_P(AttributeLimitTest, AcceptsEditsOneAfterAnother) {
  SourceView view = OpenView(GetParam().source());
  EXPECT_THAT(ApplyToPane(view, {"id=\"r\"", std::string(kOne)}), IsAccepted());
  EXPECT_THAT(ApplyToPane(view, {std::string(kOne), "id=\"r\" c=\"1\""}), IsAccepted());
  EXPECT_THAT(ApplyToPane(view, {"id=\"r\" c=\"1\"", "id=\"r\" c=\"1\" d=\"1\""}), IsLimitDraft());
}

TEST_P(AttributeLimitTest, AppliesACanvasEditAtTheLimitOnly) {
  SourceView view = OpenView(GetParam().source());
  SVGElement element = Find(view.document(), "#r");
  EXPECT_THAT(element.setAttribute("b", "1"), Succeeds());
  const std::string source(view.sourceText());
  EXPECT_THAT(element.setAttribute("c", "1"), Not(Succeeds()));
  EXPECT_THAT(element.getAttribute("c"), Eq(std::nullopt));
  EXPECT_THAT(FirstDifference(view.sourceText(), source), Eq(std::nullopt));
  EXPECT_THAT(element.setAttribute("b", "2"), Succeeds()) << "no new attribute";
}

INSTANTIATE_TEST_SUITE_P(Limits, AttributeLimitTest,
                         testing::Values(AttributeCase{"Element", &OneLessOnTheElement},
                                         AttributeCase{"Document", &OneLessInTheDocument}),
                         [](const testing::TestParamInfo<AttributeCase>& info) {
                           return info.param.name;
                         });

/// An edit that adds attributes together with other text.
struct TotalAttributesCase {
  std::string name;
  std::string content;   ///< Content in front of the elements that fill the document.
  std::size_t used = 0;  ///< Attributes in \ref content.
  TextEdit edit;
  std::size_t added = 0;  ///< Attributes that \ref edit adds.

  friend std::ostream& operator<<(std::ostream& os, const TotalAttributesCase& param) {
    return os << param.name;
  }
};

class TotalAttributeLimitTest : public testing::TestWithParam<TotalAttributesCase> {
protected:
  static std::string source(std::size_t free) {
    return SourceWithRoomFor(free, GetParam().content, GetParam().used);
  }
};

TEST_P(TotalAttributeLimitTest, AcceptsAsManyAsAFileCanHave) {
  const std::string before = source(GetParam().added);
  const std::string expected = ApplyToText(before, GetParam().edit);
  ASSERT_THAT(OpenError(expected), Eq(std::nullopt));
  SourceView view = OpenView(before);

  EXPECT_THAT(ApplyToPane(view, GetParam().edit), IsAccepted());

  EXPECT_THAT(FirstDifference(view.sourceText(), expected), Eq(std::nullopt));
  EXPECT_TRUE(view.verifyLengthSumsForTesting());
}

TEST_P(TotalAttributeLimitTest, KeepsOneMoreAsADraft) {
  const std::string before = source(GetParam().added - 1);
  ASSERT_THAT(OpenError(ApplyToText(before, GetParam().edit)), Not(Eq(std::nullopt)));
  SourceView view = OpenView(before);
  const std::uint64_t revision = view.document().handle()->revision();

  EXPECT_THAT(ApplyToPane(view, GetParam().edit), IsLimitDraft());

  EXPECT_THAT(FirstDifference(view.sourceText(), before), Eq(std::nullopt));
  EXPECT_THAT(view.document().handle()->revision(), Eq(revision));
}

INSTANTIATE_TEST_SUITE_P(
    Edits, TotalAttributeLimitTest,
    testing::Values(
        TotalAttributesCase{
            "NewElement", "<g id=\"g\"><c/></g>", 1, {"<c/>", "<c/><e a=\"1\" b=\"2\"/>"}, 2},
        // The elements that fill the document stay, so their attributes count only once.
        TotalAttributesCase{"NewElementAtTheEnd", "", 0, {"</svg>", "<e a=\"1\"/></svg>"}, 1},
        TotalAttributesCase{"ContentWithTheTagEnd",
                            "<g id=\"g\"/>",
                            1,
                            {"id=\"g\"/>", "id=\"g\" c=\"1\"><e a=\"1\" b=\"2\"/></g>"},
                            3},
        TotalAttributesCase{"TextThatBecomesAttributes",
                            "<g id=\"g\"> b=\"2\" c=\"3\"></g>",
                            1,
                            {"id=\"g\">", "id=\"g\""},
                            2}),
    [](const testing::TestParamInfo<TotalAttributesCase>& info) { return info.param.name; });

TEST(TotalAttributeLimit, RemovedAttributesMakeRoomForNewContent) {
  const std::string source = SourceWithRoomFor(0, "<g id=\"g\" b=\"2\"/>", 2);
  const TextEdit edit{" b=\"2\"/>", "><e a=\"1\"/></g>"};
  SourceView view = OpenView(source);

  EXPECT_THAT(ApplyToPane(view, edit), IsAccepted());

  EXPECT_THAT(FirstDifference(view.sourceText(), ApplyToText(source, edit)), Eq(std::nullopt));
}

/// The attributes of an element with a new name and of its children do not count twice.
TEST(TotalAttributeLimit, FullGroupCanBeRenamed) {
  const std::string source = SourceWithRoomFor(0, "<g id=\"g\"><c id=\"c\"/>", 2, "</g>");
  const TextEdit closingTag{"</g>", "</a>"};
  const TextEdit openingTag{"<g ", "<a "};
  SourceView view = OpenView(source);
  const SVGElement child = Find(view.document(), "#c");

  EXPECT_THAT(ApplyToPane(view, closingTag), IsSyntaxDraft());
  EXPECT_THAT(ApplyToPane(view, openingTag), IsAccepted());

  EXPECT_THAT(
      FirstDifference(view.sourceText(), ApplyToText(ApplyToText(source, closingTag), openingTag)),
      Eq(std::nullopt));
  EXPECT_THAT(view.document().querySelector("a > #c"), Optional(IsElement(child)));
}

TEST(TotalAttributeLimit, MoveIsPossibleInAFullDocument) {
  const std::string group = "<g id=\"g\"><!--c--><e b=\"1\"/></g>";
  const std::string source = SourceWithRoomFor(0, group + "<g id=\"to\"></g>", 3);
  SourceView view = OpenView(source);

  EXPECT_THAT(Find(view.document(), "#to").appendChild(Find(view.document(), "#g")), Succeeds());

  const std::string expected =
      ApplyToText(source, {group + "<g id=\"to\"></g>", "<g id=\"to\">" + group + "</g>"});
  EXPECT_THAT(FirstDifference(view.sourceText(), expected), Eq(std::nullopt));
}

TEST(RaisedLimits, AllowMoreDepthThanTheDefault) {
  SourceView::Options options;
  options.parseOptions.maximumTreeDepth = 300;
  SourceView view = OpenView(InSvg("<g id=\"g\"/>"), options);
  std::string opening;
  std::string closing;
  for (int i = 0; i < 270; ++i) {
    opening += "<g>";
    closing += "</g>";
  }
  EXPECT_THAT(ApplyToPane(view, {"<g id=\"g\"/>", opening + "<g id=\"g\"/>" + closing}),
              IsAccepted());
  EXPECT_THAT(Find(view.document(), "#g").appendChild(NewNestedGroup(view.document(), 2)),
              Succeeds());
}

/// The nested elements are copied, compared one by one, and changed at both ends.
///
/// This does not prove that nothing uses the call stack for each level, because so few levels fit
/// on it in any case. Enough levels to fill it would take too long: the elements inside of each new
/// element are visited again to set their values, so the time grows with the square of the depth.
TEST(RaisedLimits, EditsOfDeepContentKeepItsElements) {
  constexpr int kLevels = 600;
  SourceView::Options options;
  options.parseOptions.maximumTreeDepth = 2 * kLevels;
  SourceView view = OpenView(InSvg("<g id=\"top\"/>"), options);
  std::string opening;
  std::string closing;
  for (int i = 0; i < kLevels; ++i) {
    opening += "<g>";
    closing += "</g>";
  }
  const std::string deep = "<g id=\"top\">" + opening + "<g id=\"leaf\"/>" + closing + "</g>";
  EXPECT_THAT(ApplyToPane(view, {"<g id=\"top\"/>", deep}), IsAccepted());
  const SVGElement leaf = Find(view.document(), "#leaf");

  // A new declaration can change every value, so the whole document is compared.
  const std::string doctype = "<!DOCTYPE svg [<!ENTITY e \"c\">]>";
  EXPECT_THAT(ApplyToPane(view, {"<svg", doctype + "<svg"}), IsAccepted());
  EXPECT_THAT(ApplyToPane(view, {"id=\"leaf\"", "id=\"leaf\" class=\"&e;\""}), IsAccepted());

  EXPECT_THAT(view.document().querySelector(".c"), Optional(IsElement(leaf)));
  EXPECT_THAT(FirstDifference(
                  view.sourceText(),
                  doctype + InSvg(ApplyToText(deep, {"id=\"leaf\"", "id=\"leaf\" class=\"&e;\""}))),
              Eq(std::nullopt));
  EXPECT_TRUE(view.verifyLengthSumsForTesting());
}

/// A way to put \p tree into the root element, which has the only child `#old`.
struct InsertionCase {
  std::string name;
  Expected<void, DomError> (*insert)(SourceView& view, const SVGElement& tree);
  std::string before;  ///< Content in front of the tree afterwards.
  std::string after;   ///< Content behind it.

  friend std::ostream& operator<<(std::ostream& os, const InsertionCase& param) {
    return os << param.name;
  }
};

const std::vector<InsertionCase>& Insertions() {
  static const std::vector<InsertionCase> kInsertions = {
      InsertionCase{"AppendChild",
                    [](SourceView& view, const SVGElement& tree) {
                      return view.document().svgElement().appendChild(tree);
                    },
                    "<g id=\"old\"/>", ""},
      InsertionCase{"InsertBefore",
                    [](SourceView& view, const SVGElement& tree) {
                      return view.document().svgElement().insertBefore(
                          tree, Find(view.document(), "#old"));
                    },
                    "", "<g id=\"old\"/>"},
      InsertionCase{"ReplaceChild",
                    [](SourceView& view, const SVGElement& tree) {
                      return view.document().svgElement().replaceChild(
                          tree, Find(view.document(), "#old"));
                    },
                    "", ""},
      InsertionCase{"ReplaceElements",
                    [](SourceView& view, const SVGElement& tree) {
                      const std::vector<SourceView::ElementReplacement> replacements{
                          {.parent = view.document().svgElement(),
                           .original = Find(view.document(), "#old"),
                           .replacement = tree}};
                      return view.replaceElements(replacements);
                    },
                    "", ""}};
  return kInsertions;
}

std::string InsertionName(const testing::TestParamInfo<InsertionCase>& info) {
  return info.param.name;
}

class DeepTreeTest : public testing::TestWithParam<InsertionCase> {
protected:
  /// The root element and the elements in each other below it are as deep as a file may be.
  const int groups_ = static_cast<int>(SourceView::Options().parseOptions.maximumTreeDepth) - 1;

  static std::string NestedGroups(int count) {
    std::string opening;
    std::string closing;
    for (int i = 1; i < count; ++i) {
      opening += "<g>";
      closing += "</g>";
    }
    return opening + "<g/>" + closing;
  }
};

/// A new tree that a file could contain can be inserted, and the written text can be opened.
TEST_P(DeepTreeTest, IsInsertedLikeAFileContainsIt) {
  ASSERT_THAT(OpenError(InSvg(NestedGroups(groups_))), Eq(std::nullopt));
  SourceView view = OpenView(InSvg("<g id=\"old\"/>"));
  const SVGElement tree = NewNestedGroup(view.document(), groups_ - 1);

  EXPECT_THAT(GetParam().insert(view, tree), Succeeds());

  EXPECT_THAT(view.sourceText(),
              Eq(InSvg(GetParam().before + NestedGroups(groups_) + GetParam().after)));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(Insertions, DeepTreeTest, testing::ValuesIn(Insertions()), InsertionName);

/// A new element that gets its attributes before it is inserted.
class NewElementAttributesTest : public testing::TestWithParam<InsertionCase> {
protected:
  static SVGElement NewElement(SVGDocument& document, std::size_t attributes) {
    SVGElement element = SVGElement::CreateElement(document, "g").value();
    for (std::size_t i = 0; i < attributes; ++i) {
      const std::string name = "a" + std::to_string(i);
      EXPECT_THAT(element.setAttribute(std::string_view(name), ""), Succeeds());
    }
    return element;
  }
};

TEST_P(NewElementAttributesTest, AsManyAsAFileCanHaveAreInserted) {
  SourceView view = OpenView(InSvg("<g id=\"old\"/>"));
  const SVGElement element = NewElement(view.document(), kMaximumElementAttributes);

  EXPECT_THAT(GetParam().insert(view, element), Succeeds());

  EXPECT_THAT(OpenError(view.sourceText()), Eq(std::nullopt));
}

/// With one attribute more, the written text could not be opened again.
TEST_P(NewElementAttributesTest, OneMoreIsRefused) {
  const std::string source = InSvg("<g id=\"old\"/>");
  SourceView view = OpenView(source);
  const SVGElement element = NewElement(view.document(), kMaximumElementAttributes + 1);

  EXPECT_THAT(GetParam().insert(view, element), Not(Succeeds()));

  EXPECT_THAT(FirstDifference(view.sourceText(), source), Eq(std::nullopt));
  EXPECT_THAT(element.parentElement(), Eq(std::nullopt));
  EXPECT_THAT(OpenError(view.sourceText()), Eq(std::nullopt));
}

TEST_P(NewElementAttributesTest, OneMoreOnAChildIsRefused) {
  const std::string source = InSvg("<g id=\"old\"/>");
  SourceView view = OpenView(source);
  SVGElement tree = SVGElement::CreateElement(view.document(), "g").value();
  EXPECT_THAT(tree.appendChild(NewElement(view.document(), kMaximumElementAttributes + 1)),
              Succeeds());

  EXPECT_THAT(GetParam().insert(view, tree), Not(Succeeds()));

  EXPECT_THAT(FirstDifference(view.sourceText(), source), Eq(std::nullopt));
  EXPECT_THAT(tree.parentElement(), Eq(std::nullopt));
}

INSTANTIATE_TEST_SUITE_P(Insertions, NewElementAttributesTest, testing::ValuesIn(Insertions()),
                         InsertionName);

}  // namespace
}  // namespace donner::svg::source
