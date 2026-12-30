/// @file
/// The cost of a group of changes must not grow with the square of the number of changes.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <ostream>
#include <string>
#include <vector>

#include "donner/base/tests/DomErrorTestUtils.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/source/SourceView.h"
#include "donner/svg/source/tests/SourceViewTestUtils.h"

namespace donner::svg::source {
namespace {

using testing::Gt;
using testing::IsEmpty;
using testing::Le;
using testing::SizeIs;

/// A number of elements with a comment of 1 KiB behind each, so that the text grows with them.
std::string ManyElements(std::size_t count) {
  std::string result = "<text>ab</text><g id=\"p\">";
  for (std::size_t i = 0; i < count; ++i) {
    result += "<rect/><!--" + std::string(1024, 'x') + "-->";
  }
  return InSvg(result + "</g>");
}

/// A number of elements next to each other.
std::string ManySiblings(std::size_t count) {
  std::string result = "<text>ab</text><g id=\"p\">";
  for (std::size_t i = 0; i < count; ++i) {
    result += "<rect/>";
  }
  return InSvg(result + "</g>");
}

struct GroupCase {
  std::string name;
  void (*apply)(SourceView& view, const std::vector<SVGElement>& rects);
  bool hasDraft = false;

  friend std::ostream& operator<<(std::ostream& os, const GroupCase& param) {
    return os << param.name;
  }
};

void ReplaceAll(SourceView& view, const std::vector<SVGElement>& rects) {
  std::vector<SourceView::ElementReplacement> replacements;
  for (const SVGElement& rect : rects) {
    replacements.push_back(
        {.parent = rect.parentElement().value(),
         .original = rect,
         .replacement = SVGElement::CreateElement(view.document(), "circle").value()});
  }
  EXPECT_THAT(view.replaceElements(replacements), Succeeds());
}

void RemoveAll(SourceView& view, const std::vector<SVGElement>& rects) {
  EXPECT_TRUE(view.document().removeElements(rects).applied);
}

void RemoveAllFromTheEnd(SourceView& view, const std::vector<SVGElement>& rects) {
  EXPECT_TRUE(view.document()
                  .removeElements(std::vector<SVGElement>(rects.rbegin(), rects.rend()))
                  .applied);
}

struct Costs {
  std::uint64_t siblings = 0;
  std::uint64_t textBytes = 0;
};

/// Apply the change of \p param to all of \p count elements in \p source.
Costs CostsOf(const GroupCase& param, const std::string& source, std::size_t count) {
  SourceView view = OpenView(source);
  if (param.hasDraft) {
    EXPECT_THAT(ApplyToPane(view, {"ab", "a<b"}), IsSyntaxDraft());
  }
  const std::vector<SVGElement> rects = view.document().querySelectorAll("rect");
  EXPECT_THAT(rects, SizeIs(count));
  const Costs before{view.siblingsVisitedForTesting(), view.textBytesVisitedForTesting()};

  param.apply(view, rects);

  EXPECT_THAT(view.document().querySelectorAll("rect"), IsEmpty());
  if (!param.hasDraft) {
    EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
  }
  EXPECT_TRUE(view.verifyLengthSumsForTesting());
  return {view.siblingsVisitedForTesting() - before.siblings,
          view.textBytesVisitedForTesting() - before.textBytes};
}

class GroupCostTest : public testing::TestWithParam<GroupCase> {
protected:
  /// Four times as many changes may cost this many times as much. The square would be 16 times.
  static constexpr std::uint64_t kMaximumGrowth = 6;
};

TEST_P(GroupCostTest, VisitsEachSiblingAFewTimes) {
  const Costs few = CostsOf(GetParam(), ManySiblings(100), 100);
  const Costs many = CostsOf(GetParam(), ManySiblings(400), 400);

  EXPECT_THAT(few.siblings, Gt(0u));
  EXPECT_THAT(many.siblings, Le(kMaximumGrowth * few.siblings));
}

TEST_P(GroupCostTest, VisitsEachPartOfTheTextAFewTimes) {
  const Costs few = CostsOf(GetParam(), ManyElements(100), 100);
  const Costs many = CostsOf(GetParam(), ManyElements(400), 400);

  EXPECT_THAT(few.textBytes, Gt(0u));
  EXPECT_THAT(many.textBytes, Le(kMaximumGrowth * few.textBytes));
}

INSTANTIATE_TEST_SUITE_P(All, GroupCostTest,
                         testing::Values(GroupCase{"ReplaceAll", &ReplaceAll},
                                         GroupCase{"RemoveAll", &RemoveAll},
                                         GroupCase{"RemoveAllFromTheEnd", &RemoveAllFromTheEnd},
                                         GroupCase{"ReplaceAllBehindADraft", &ReplaceAll, true},
                                         GroupCase{"RemoveAllBehindADraft", &RemoveAll, true}),
                         [](const auto& info) { return info.param.name; });

}  // namespace
}  // namespace donner::svg::source
