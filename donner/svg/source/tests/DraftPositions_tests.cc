/// @file
/// The bytes of the source and of the source pane while parts of the pane are not accepted. A draft
/// at a wrong place would overwrite other text.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <optional>
#include <ostream>
#include <random>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "donner/base/tests/DomErrorTestUtils.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/source/SourceView.h"
#include "donner/svg/source/tests/SourceViewTestUtils.h"

namespace donner::svg::source {
namespace {

using testing::AnyOf;
using testing::Eq;
using testing::IsEmpty;

std::string Source() {
  return InSvg(
      "<g id=\"p\" k=\"value\" m=\"7\"><rect id=\"a\" x=\"1\"/>ab<g id=\"q\"><circle r=\"3\"/>cd"
      "</g>ef<path d=\"M0 0\"/></g><text>hi</text>");
}

/// Texts that do not parse, typed one after another.
struct DraftsCase {
  std::string name;
  std::vector<TextEdit> typed;

  friend std::ostream& operator<<(std::ostream& os, const DraftsCase& param) {
    return os << param.name;
  }
};

/// An edit of an opening tag in front of the drafts.
struct TagEdit {
  std::string name;
  TextEdit change;  ///< Change of the bytes.
  /// Makes the change on the canvas, or null to type it.
  void (*applyToCanvas)(SVGDocument& document) = nullptr;

  friend std::ostream& operator<<(std::ostream& os, const TagEdit& param) {
    return os << param.name;
  }
};

using DraftsParam = std::tuple<DraftsCase, TagEdit, bool>;

/// The last parameter tells whether the drafts are repaired from the last to the first.
class TagEditInFrontOfDraftsTest : public testing::TestWithParam<DraftsParam> {
protected:
  static const TagEdit& tagEdit() { return std::get<1>(GetParam()); }

  static std::vector<TextEdit> repairs() {
    std::vector<TextEdit> result;
    for (const TextEdit& typed : std::get<0>(GetParam()).typed) {
      result.push_back({typed.replacement, typed.needle});
    }
    if (std::get<2>(GetParam())) {
      std::ranges::reverse(result);
    }
    return result;
  }
};

TEST_P(TagEditInFrontOfDraftsTest, KeepsAllBytes) {
  const std::string changed = ApplyToText(Source(), tagEdit().change);
  SourceView view = OpenView(Source());
  std::string pane = Source();
  for (const TextEdit& typed : std::get<0>(GetParam()).typed) {
    EXPECT_THAT(ApplyToPane(view, typed), IsSyntaxDraft());
    pane = ApplyToText(pane, typed);
    EXPECT_THAT(view.paneText(), Eq(pane));
    EXPECT_THAT(view.sourceText(), Eq(Source()));
  }

  pane = ApplyToText(pane, tagEdit().change);
  if (tagEdit().applyToCanvas != nullptr) {
    tagEdit().applyToCanvas(view.document());
    EXPECT_THAT(view.sourceText(), Eq(changed));
  } else {
    (void)ApplyToPane(view, tagEdit().change);
  }
  EXPECT_THAT(view.paneText(), Eq(pane));
  EXPECT_THAT(view.sourceText(), AnyOf(Eq(Source()), Eq(changed)));
  EXPECT_THAT(DifferencesInNodes(view), IsEmpty());

  for (const TextEdit& repair : repairs()) {
    SCOPED_TRACE(repair.needle);
    (void)ApplyToPane(view, repair);
    pane = ApplyToText(pane, repair);
    EXPECT_THAT(view.paneText(), Eq(pane));
    EXPECT_THAT(view.sourceText(), AnyOf(Eq(Source()), Eq(changed)));
    EXPECT_THAT(DifferencesInNodes(view), IsEmpty());
  }
  EXPECT_THAT(view.sourceText(), Eq(changed));
  EXPECT_THAT(DifferencesAfterSourceEdits(view, 0), IsEmpty());
}

SVGElement Find(SVGDocument& document, std::string_view selector) {
  return document.querySelector(selector).value();
}

const TextEdit kChild{"x=\"1\"", "x=\"1"};
const TextEdit kText{"ab", "a<b"};
const TextEdit kLaterText{"ef", "e&#;f"};
const TextEdit kGrandchild{"r=\"3\"", "r=3"};
const TextEdit kBehindTheParent{"hi", "h<i"};

INSTANTIATE_TEST_SUITE_P(
    All, TagEditInFrontOfDraftsTest,
    testing::Combine(
        testing::Values(DraftsCase{"Child", {kChild}}, DraftsCase{"Grandchild", {kGrandchild}},
                        DraftsCase{"SeveralInOneParent", {kChild, kText, kLaterText}},
                        DraftsCase{"SeveralTypedFromTheEnd", {kLaterText, kText, kChild}},
                        DraftsCase{"AroundAGrandchild", {kText, kLaterText, kGrandchild}},
                        DraftsCase{"InsideAndBehindTheParent", {kGrandchild, kBehindTheParent}}),
        testing::Values(
            TagEdit{"LongerValue", {"k=\"value\"", "k=\"a longer value\""}},
            TagEdit{"ShorterValue", {"k=\"value\"", "k=\"v\""}},
            TagEdit{"RemovedAttribute", {" k=\"value\"", ""}},
            TagEdit{"NewAttribute", {"m=\"7\"", "m=\"7\" n=\"1\""}},
            TagEdit{"RootAttribute", {"<svg ", "<svg width=\"5\" "}},
            TagEdit{"LongerValueOnCanvas",
                    {"k=\"value\"", "k=\"a longer value\""},
                    [](SVGDocument& document) {
                      EXPECT_THAT(Find(document, "#p").setAttribute("k", "a longer value"),
                                  Succeeds());
                    }},
            TagEdit{"ShorterValueOnCanvas",
                    {"k=\"value\"", "k=\"v\""},
                    [](SVGDocument& document) {
                      EXPECT_THAT(Find(document, "#p").setAttribute("k", "v"), Succeeds());
                    }},
            TagEdit{"RemovedAttributeOnCanvas",
                    {" k=\"value\"", ""},
                    [](SVGDocument& document) { Find(document, "#p").removeAttribute("k"); }},
            TagEdit{"NewAttributeOnCanvas",
                    {"m=\"7\"", "m=\"7\" n=\"1\""},
                    [](SVGDocument& document) {
                      EXPECT_THAT(Find(document, "#p").setAttribute("n", "1"), Succeeds());
                    }}),
        testing::Bool()),
    [](const testing::TestParamInfo<DraftsParam>& info) {
      return std::get<0>(info.param).name + "_" + std::get<1>(info.param).name +
             (std::get<2>(info.param) ? "_RepairedFromTheEnd" : "");
    });

/// A part of the source text that random edits replace as a whole.
struct Slot {
  std::vector<std::string> texts;  ///< Possible texts. The first one is there at the start.
  std::string selector = {};       ///< Element with the attribute. Empty for the root element.
  std::string attribute = {};      ///< Name of the attribute, if the slot is one.
};

/// Text of a slot that is an attribute: ` name="value"`, or nothing without the attribute.
std::string AttributeText(std::string_view name, std::string_view value) {
  return " " + std::string(name) + "=\"" + std::string(value) + "\"";
}

/// The attributes are at the end of their tags, where a new one is added on the canvas.
std::vector<Slot> Slots() {
  return {
      {{"<svg xmlns=\"http://www.w3.org/2000/svg\""}},
      {{AttributeText("k", "1"), AttributeText("k", "a longer value"), "", " k=\"1"}, "", "k"},
      {{">"}},
      {{"", "\n  ", "<?p"}},
      {{"<g id=\"p\""}},
      {{AttributeText("k", "1"), AttributeText("k", "22222"), "", " k"}, "#p", "k"},
      {{">"}},
      {{"ab", "", "abcdef", "a<"}},
      {{"<rect id=\"a\""}},
      {{AttributeText("x", "1"), AttributeText("x", "1234"), "", " x=\"1"}, "#a", "x"},
      {{"/>", ">", "/"}},
      {{"mid", "", "<!--", "<b>"}},
      {{"<g id=\"q\""}},
      {{AttributeText("k", "1"), AttributeText("k", "333"), "", " k=1"}, "#q", "k"},
      {{">"}},
      {{"<circle r=\"3\"/>", "", "<circle/><circle/>", "<circle r=/>"}},
      {{"cd", "c", "c&#;d"}},
      {{"</g>", "</h>"}},
      {{"</g>", "</g><g></g>", "</"}},
      {{"<text id=\"t\""}},
      {{AttributeText("k", "1"), AttributeText("k", "4444444"), "", " k=\"<\""}, "#t", "k"},
      {{">"}},
      // Without the second text, the drafts of the first and the third one touch.
      {{"", "<"}},
      {{"o", "", "yy"}},
      {{"", "<"}},
      {{"hi", "", "one<tspan", "<tspan>x</tspan>"}},
      {{"</text></svg>"}},
  };
}

/// The text that the pane must show, edited as a plain string.
class SlotText {
public:
  const std::vector<Slot>& slots() const { return slots_; }

  const std::string& current(std::size_t slot) const { return slots_[slot].texts[chosen_[slot]]; }

  void choose(std::size_t slot, std::size_t text) { chosen_[slot] = text; }

  /// Offset of \p slot.
  std::size_t offset(std::size_t slot) const { return prefix(slot).size(); }

  /// The whole text.
  std::string text() const { return prefix(slots_.size()); }

  /// Whether \p source has one of the possible texts for each slot and nothing else.
  bool canBuild(std::string_view source) const {
    std::set<std::size_t> ends{0};
    for (const Slot& slot : slots_) {
      std::set<std::size_t> next;
      for (const std::size_t end : ends) {
        for (const std::string& text : slot.texts) {
          if (source.substr(end).starts_with(text)) {
            next.insert(end + text.size());
          }
        }
      }
      ends = std::move(next);
    }
    return ends.contains(source.size());
  }

private:
  std::string prefix(std::size_t slotCount) const {
    std::string result;
    for (std::size_t i = 0; i < slotCount; ++i) {
      result += current(i);
    }
    return result;
  }

  std::vector<Slot> slots_ = Slots();
  std::vector<std::size_t> chosen_ = std::vector<std::size_t>(slots_.size(), 0);
};

/// The parameter is the seed.
class RandomEditsNextToDraftsTest : public testing::TestWithParam<int> {
protected:
  /// A random number below \p end. The distributions of the standard library are not the same
  /// everywhere.
  std::size_t random(std::size_t end) { return generator_() % end; }

  /// A slot that has more than one text.
  std::size_t randomSlot() {
    std::size_t slot = random(expected_.slots().size());
    while (expected_.slots()[slot].texts.size() == 1) {
      slot = random(expected_.slots().size());
    }
    return slot;
  }

  /// Type \p text into \p slot.
  void type(std::size_t slot, std::size_t text) {
    const std::size_t start = expected_.offset(slot);
    const std::size_t end = start + expected_.current(slot).size();
    expected_.choose(slot, text);
    (void)view_.applyEdit(
        SourceEdit{.start = start, .end = end, .replacement = expected_.current(slot)});
  }

  /// Give the attribute of \p slot the value of \p text on the canvas. The change may be refused if
  /// the opening tag is part of a draft.
  void changeOnCanvas(std::size_t slot, std::size_t text) {
    const Slot& changed = expected_.slots()[slot];
    std::optional<SVGElement> element = view_.document().svgElement();
    if (!changed.selector.empty()) {
      element = view_.document().querySelector(changed.selector);
    }
    ASSERT_THAT(element, testing::Ne(std::nullopt)) << changed.selector;
    const std::string before = view_.paneText();
    const std::string& bytes = changed.texts[text];
    const std::string_view name = changed.attribute;
    if (bytes.empty()) {
      element->removeAttribute(name);
    } else {
      const std::size_t start = AttributeText(name, "").size() - 1;
      (void)element->setAttribute(name, bytes.substr(start, bytes.size() - start - 1));
    }
    if (view_.paneText() != before) {
      expected_.choose(slot, text);
    }
  }

  void randomStep() {
    const std::size_t slot = randomSlot();
    const Slot& edited = expected_.slots()[slot];
    // The first two texts of an attribute and the empty one can be set on the canvas too.
    if (!edited.attribute.empty() && random(2) == 0) {
      changeOnCanvas(slot, random(3));
    } else {
      // Every second edit restores the first text, so that some drafts are repaired.
      type(slot, random(2) == 0 ? 0 : random(edited.texts.size()));
    }
  }

  std::vector<std::string> problems() {
    const std::string text = expected_.text();
    if (view_.paneText() != text) {
      return {"the pane has another text: " + view_.paneText()};
    }
    if (!expected_.canBuild(view_.sourceText())) {
      return {"nobody typed this source: " + std::string(view_.sourceText())};
    }
    std::vector<std::string> result = DifferencesInNodes(view_);
    const std::vector<SourceDraft>& drafts = view_.drafts().entries();
    if (std::ranges::adjacent_find(drafts, [](const SourceDraft& left, const SourceDraft& right) {
          return left.end >= right.start;
        }) != drafts.end()) {
      result.emplace_back("drafts that touch are not one draft");
    }
    if (!OpenError(text)) {
      std::ranges::move(DifferencesInContent(view_), std::back_inserter(result));
    } else if (!view_.hasDrafts()) {
      result.emplace_back("no draft, but the text does not open");
    }
    return result;
  }

  std::mt19937 generator_{static_cast<std::mt19937::result_type>(GetParam())};
  SlotText expected_;
  SourceView view_ = OpenView(expected_.text());
};

TEST_P(RandomEditsNextToDraftsTest, AreTheSameAsEditsOfAString) {
  const std::string source = expected_.text();
  for (int step = 0; step < 40; ++step) {
    const std::string before = expected_.text();
    randomStep();
    ASSERT_THAT(problems(), IsEmpty())
        << "step " << step << "\nbefore:   " << before << "\nexpected: " << expected_.text();
  }

  // Restore the first text of each slot in a random order.
  std::vector<std::size_t> slots;
  for (std::size_t slot = 0; slot < expected_.slots().size(); ++slot) {
    slots.insert(slots.begin() + static_cast<std::ptrdiff_t>(random(slots.size() + 1)), slot);
  }
  for (const std::size_t slot : slots) {
    const std::string before = expected_.text();
    if (expected_.current(slot) == expected_.slots()[slot].texts.front()) {
      continue;
    }
    type(slot, 0);
    ASSERT_THAT(problems(), IsEmpty()) << "restored slot " << slot << "\nbefore:   " << before
                                       << "\nexpected: " << expected_.text();
  }
  EXPECT_THAT(view_.drafts().entries(), IsEmpty());
  EXPECT_THAT(view_.sourceText(), Eq(source));
}

INSTANTIATE_TEST_SUITE_P(Seeds, RandomEditsNextToDraftsTest, testing::Range(0, 10));

/// Replace the bytes of the pane from \p start to \p end, and expect the same change in its text.
void ReplaceInPane(SourceView& view, std::size_t start, std::size_t end, std::string_view text) {
  std::string expected = view.paneText();
  const SourceEditResult result =
      view.applyEdit(SourceEdit{.start = start, .end = end, .replacement = std::string(text)});
  expected.replace(start, end - start, text);
  EXPECT_FALSE(result.refused);
  EXPECT_THAT(view.paneText(), Eq(expected));
  EXPECT_THAT(DifferencesInNodes(view), IsEmpty());
  EXPECT_TRUE(view.verifyLengthSumsForTesting());
}

/// The edit takes the second draft and text behind it, while the first draft keeps its tag from
/// being valid.
TEST(DraftPositions, ReplacedDraftDoesNotStayNextToAnotherOne) {
  const std::string source = InSvg("<g id=\"a\"></g>");
  SourceView view = OpenView(source);
  const std::size_t name = source.find("id=\"a\"");
  ReplaceInPane(view, name, name, "/>");
  ReplaceInPane(view, name + 5, name + 5, "<");
  ASSERT_THAT(view.drafts().entries(), testing::SizeIs(2));

  ReplaceInPane(view, name + 5, name + 8, "\"");
  EXPECT_THAT(view.paneText(), Eq(InSvg("<g />id=\"\"></g>")));

  ReplaceInPane(view, name, name + 2, "");
  EXPECT_THAT(view.drafts().entries(), IsEmpty());
  EXPECT_THAT(view.sourceText(), Eq(InSvg("<g id=\"\"></g>")));
}

/// Edits of any bytes, also across the ends of drafts.
class RandomRangesTest : public testing::TestWithParam<unsigned> {};

TEST_P(RandomRangesTest, ChangeThePaneLikeAString) {
  constexpr std::string_view kTexts[] = {"<", ">",   "/>", "\"",   " x='1'", "<b", "<d/>", "</g>",
                                         "&", "abc", "\n", "<!--", "-->",    "",   "="};
  constexpr unsigned kSequences = 20;
  const std::string source = InSvg("<g id=\"a\"><b x=\"1\"/></g><c y=\"2\"/>");
  for (unsigned sequence = 0; sequence < kSequences && !HasFailure(); ++sequence) {
    std::mt19937 generator(GetParam() * kSequences + sequence);
    const auto random = [&](std::size_t count) { return generator() % count; };
    SourceView view = OpenView(source);
    for (int step = 0; step < 10 && !HasFailure(); ++step) {
      const std::string before = view.paneText();
      const std::size_t start = random(before.size() + 1);
      const std::size_t end = std::min(start + random(5), before.size());
      const std::string_view text = kTexts[random(std::size(kTexts))];
      SCOPED_TRACE(testing::Message() << "sequence " << sequence << ", step " << step << ": ["
                                      << start << ", " << end << ") to '" << text << "' in\n"
                                      << before);
      ReplaceInPane(view, start, end, text);
    }
  }
}

INSTANTIATE_TEST_SUITE_P(Seeds, RandomRangesTest, testing::Range(0u, 10u));

const TextEdit kNextText{"cd", "c<d"};

using UndoPositionParam = std::tuple<DraftsCase, TagEdit>;

/// An edit of the circle between two drafts.
class UndoPositionTest : public testing::TestWithParam<UndoPositionParam> {};

/// Undo uses the reported position in the pane, which is the one before the edit.
TEST_P(UndoPositionTest, CountsTheDraftsInFront) {
  const auto& [drafts, edit] = GetParam();
  SourceView view = OpenView(Source());
  for (const TextEdit& typed : drafts.typed) {
    EXPECT_THAT(ApplyToPane(view, typed), IsSyntaxDraft());
  }
  const std::string pane = view.paneText();
  const SourceDraftList draftsBefore = view.drafts();
  (void)view.takePendingByteDeltas();

  if (edit.applyToCanvas != nullptr) {
    edit.applyToCanvas(view.document());
  } else {
    EXPECT_THAT(ApplyToPane(view, edit.change), IsAccepted());
  }

  EXPECT_THAT(view.paneText(), Eq(ApplyToText(pane, edit.change)));
  const std::vector<SourceByteDelta> deltas = view.takePendingByteDeltas();
  ASSERT_THAT(deltas, testing::SizeIs(1));
  EXPECT_THAT(deltas.front().paneStart,
              Eq(draftsBefore.documentToPaneOffset(deltas.front().start)));
  if (edit.applyToCanvas == nullptr) {
    return;  // The text of the pane itself undoes a typed edit.
  }

  const SourceByteDelta& delta = deltas.front();
  EXPECT_THAT(view.applyEdit(SourceEdit{.start = delta.paneStart,
                                        .end = delta.paneStart + delta.newText.size(),
                                        .replacement = delta.oldText}),
              IsAccepted());
  EXPECT_THAT(view.paneText(), Eq(pane));
  EXPECT_THAT(view.sourceText(), Eq(Source()));
}

INSTANTIATE_TEST_SUITE_P(
    All, UndoPositionTest,
    testing::Combine(
        testing::Values(DraftsCase{"InOtherElements", {kText, kBehindTheParent}},
                        DraftsCase{"NextToTheElement", {kText, kNextText}},
                        DraftsCase{"OnlyInFront", {kText}}, DraftsCase{"OnlyBehind", {kNextText}}),
        testing::Values(TagEdit{"Typed", {"r=\"3\"", "r=\"40\""}},
                        TagEdit{"SetOnCanvas",
                                {"r=\"3\"", "r=\"40\""},
                                [](SVGDocument& document) {
                                  EXPECT_THAT(Find(document, "circle").setAttribute("r", "40"),
                                              Succeeds());
                                }},
                        TagEdit{"RemovedOnCanvas",
                                {"<circle r=\"3\"/>", ""},
                                [](SVGDocument& document) { Find(document, "circle").remove(); }})),
    [](const testing::TestParamInfo<UndoPositionParam>& info) {
      return std::get<0>(info.param).name + "_" + std::get<1>(info.param).name;
    });

}  // namespace
}  // namespace donner::svg::source
