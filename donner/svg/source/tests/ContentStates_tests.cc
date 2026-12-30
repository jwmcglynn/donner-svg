/// @file
/// The text of an element after changes through the source, the SVG element and the XML node in
/// different orders. Moving the element afterwards writes the last text.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <ostream>
#include <string>
#include <string_view>
#include <tuple>

#include "donner/base/tests/DomErrorTestUtils.h"
#include "donner/base/xml/XMLDocument.h"
#include "donner/base/xml/XMLNode.h"
#include "donner/base/xml/XMLNodeTypeComponent.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/SVGStyleElement.h"
#include "donner/svg/SVGTextElement.h"
#include "donner/svg/source/SourceView.h"
#include "donner/svg/source/tests/SourceViewTestUtils.h"

namespace donner::svg::source {
namespace {

using testing::Eq;
using testing::HasSubstr;
using testing::IsEmpty;
using testing::Not;
using testing::Optional;

SVGElement Find(SVGDocument& document, std::string_view selector) {
  return document.querySelector(selector).value();
}

/// The XML node of `#e`.
xml::XMLNode Node(SourceView& view) {
  return xml::XMLNode::TryCast(Find(view.document(), "#e").entityHandle()).value();
}

void SetText(SourceView& view, std::string_view text) {
  EXPECT_THAT(Find(view.document(), "#e").setTextContent(text), Succeeds());
}

void AddTextNode(SourceView& view, std::string_view text) {
  xml::XMLDocument document = view.document().xmlDocument();
  Node(view).appendChild(xml::XMLNode::CreateDataNode(document, text));
}

void EditSource(SourceView& view, const TextEdit& edit) {
  EXPECT_THAT(ApplyToPane(view, edit), IsAccepted());
}

/// Remove `#e` and insert it at the end of `#to`.
void RemoveAndInsert(SourceView& view) {
  SVGElement element = Find(view.document(), "#e");
  element.remove();
  EXPECT_THAT(Find(view.document(), "#to").appendChild(element), Succeeds());
}

/// A change of the element `#e`, which has the text "old" first.
struct TextCase {
  std::string name;
  void (*change)(SourceView& view);
  std::string expected;  ///< Text afterwards.

  friend std::ostream& operator<<(std::ostream& os, const TextCase& param) {
    return os << param.name;
  }
};

/// What happened to the element before the change.
enum class History {
  Opened,          ///< Nothing.
  Inserted,        ///< It was removed and inserted.
  EditedInSource,  ///< Its parent was read again.
};

using TextParam = std::tuple<TextCase, std::string, History>;

class TextStateTest : public testing::TestWithParam<TextParam> {};

TEST_P(TextStateTest, LastChangeIsWritten) {
  const auto& [param, tag, history] = GetParam();
  const std::string start = "<" + tag + " id=\"e\">";
  const std::string end = "</" + tag + ">";
  SourceView view = OpenView(InSvg("<g id=\"from\">" + start + "old" + end + "</g><g id=\"to\"/>"));
  if (history == History::Inserted) {
    RemoveAndInsert(view);
  } else if (history == History::EditedInSource) {
    EditSource(view, {end, end + "<g/>"});
  }

  param.change(view);

  EXPECT_THAT(Find(view.document(), "#e").textContent(), Eq(param.expected));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());

  // The second round starts from what the first one wrote.
  for (const std::string_view round : {"first", "second"}) {
    SCOPED_TRACE(round);
    RemoveAndInsert(view);
    EXPECT_THAT(Find(view.document(), "#to > #e").textContent(), Eq(param.expected));
    if (!param.expected.empty()) {
      EXPECT_THAT(view.sourceText(), HasSubstr(start + param.expected + end));
    }
    EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
  }
}

std::string TextStateName(const testing::TestParamInfo<TextParam>& info) {
  const auto& [param, tag, history] = info.param;
  const std::string name = param.name + "_" + tag;
  switch (history) {
    case History::Opened: return name + "_Opened";
    case History::Inserted: return name + "_Inserted";
    case History::EditedInSource: return name + "_EditedInSource";
  }
  return name;
}

INSTANTIATE_TEST_SUITE_P(
    Changes, TextStateTest,
    testing::Combine(
        testing::Values(
            TextCase{"Unchanged", [](SourceView&) {}, "old"},
            TextCase{"Element", [](SourceView& view) { SetText(view, "dom"); }, "dom"},
            TextCase{"ElementEmptied", [](SourceView& view) { SetText(view, ""); }, ""},
            TextCase{"Source", [](SourceView& view) { EditSource(view, {"old", "new"}); }, "new"},
            TextCase{"SourceEmptied", [](SourceView& view) { EditSource(view, {"old", ""}); }, ""},
            TextCase{"ElementThenSource",
                     [](SourceView& view) {
                       SetText(view, "dom");
                       EditSource(view, {"dom", "new"});
                     },
                     "new"},
            TextCase{"ElementThenSourceEmptied",
                     [](SourceView& view) {
                       SetText(view, "dom");
                       EditSource(view, {"dom", ""});
                     },
                     ""},
            TextCase{"SourceThenElement",
                     [](SourceView& view) {
                       EditSource(view, {"old", "new"});
                       SetText(view, "dom");
                     },
                     "dom"},
            TextCase{"ElementThenNode",
                     [](SourceView& view) {
                       SetText(view, "dom");
                       AddTextNode(view, "tree");
                     },
                     "domtree"},
            TextCase{"NodeThenElement",
                     [](SourceView& view) {
                       AddTextNode(view, "tree");
                       SetText(view, "dom");
                     },
                     "dom"},
            TextCase{"NodeThenOldTextInElement",
                     [](SourceView& view) {
                       AddTextNode(view, "tree");
                       SetText(view, "old");
                     },
                     "old"},
            TextCase{"NodeThenSource",
                     [](SourceView& view) {
                       AddTextNode(view, "tree");
                       EditSource(view, {"oldtree", "new"});
                     },
                     "new"},
            TextCase{"NodeValue",
                     [](SourceView& view) { Node(view).firstChild()->setValue("tree"); }, "tree"},
            TextCase{"NodeRemoved", [](SourceView& view) { Node(view).firstChild()->remove(); },
                     ""},
            TextCase{"NodeRemovedThenOldTextInElement",
                     [](SourceView& view) {
                       Node(view).firstChild()->remove();
                       SetText(view, "old");
                     },
                     "old"},
            TextCase{"ElementThenTextAddedWithTagEnd",
                     [](SourceView& view) {
                       SetText(view, "dom");
                       EditSource(view, {"\"e\">", "\"e\">new "});
                     },
                     "new dom"},
            TextCase{"RefusedSourceThenElement",
                     [](SourceView& view) {
                       EXPECT_THAT(ApplyToPane(view, {"old", "old&#"}), IsSyntaxDraft());
                       EXPECT_THAT(ApplyToPane(view, {"old&#", "old"}), IsAccepted());
                       SetText(view, "dom");
                     },
                     "dom"}),
        testing::Values("text", "title", "desc", "metadata", "style"),
        testing::Values(History::Opened, History::Inserted, History::EditedInSource)),
    TextStateName);

/// A change of the contents of `#e` through XML nodes or the source.
struct ContentCase {
  std::string name;
  std::string content;
  void (*change)(SourceView& view);
  std::string expected;  ///< Contents that are written afterwards.

  friend std::ostream& operator<<(std::ostream& os, const ContentCase& param) {
    return os << param.name;
  }
};

class ChangedContentTest : public testing::TestWithParam<ContentCase> {};

TEST_P(ChangedContentTest, IsWritten) {
  SourceView view =
      OpenView(InSvg("<text id=\"e\">" + GetParam().content + "</text><g id=\"to\"/>"));

  GetParam().change(view);

  const std::string expected = "<text id=\"e\">" + GetParam().expected + "</text>";
  EXPECT_THAT(view.sourceText(), HasSubstr(expected));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());

  RemoveAndInsert(view);
  EXPECT_THAT(view.sourceText(), HasSubstr("<g id=\"to\">" + expected + "</g>"));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

void SetFirstValue(SourceView& view) {
  Node(view).firstChild()->setValue("new");
}

void RemoveFirstChild(SourceView& view) {
  Node(view).firstChild()->remove();
}

INSTANTIATE_TEST_SUITE_P(
    Changes, ChangedContentTest,
    testing::Values(
        ContentCase{"SetText", "old<tspan/>", SetFirstValue, "new<tspan/>"},
        ContentCase{"SetCData", "<![CDATA[old]]>", SetFirstValue, "<![CDATA[new]]>"},
        ContentCase{"SetComment", "<!--old-->", SetFirstValue, "<!--new-->"},
        ContentCase{"SetInstruction", "<?p old?>", SetFirstValue, "<?p new?>"},
        ContentCase{"SetWhitespace", " <tspan/>", SetFirstValue, "new<tspan/>"},
        ContentCase{"EmptyText", "old<tspan/>",
                    [](SourceView& view) { Node(view).firstChild()->setValue(""); }, "<tspan/>"},
        ContentCase{"RemoveText", "old<tspan/>", RemoveFirstChild, "<tspan/>"},
        ContentCase{"RemoveComment", "<!--old--><tspan/>", RemoveFirstChild, "<tspan/>"},
        ContentCase{"AddText", "<tspan/>", [](SourceView& view) { AddTextNode(view, "new"); },
                    "<tspan/>new"},
        ContentCase{"MoveText", "old<tspan/>",
                    [](SourceView& view) {
                      const xml::XMLNode text = Node(view).firstChild().value();
                      Node(view).appendChild(text);
                    },
                    "<tspan/>old"},
        ContentCase{"MarkupInTextOfElement", "old",
                    [](SourceView& view) {
                      SetText(view, "dom");
                      EditSource(view, {"dom", "a<tspan/>b"});
                    },
                    "a<tspan/>b"},
        ContentCase{"TextOfNewSpan", "a",
                    [](SourceView& view) {
                      const SVGElement span =
                          SVGElement::CreateElement(view.document(), "tspan").value();
                      EXPECT_THAT(Find(view.document(), "#e").appendChild(span), Succeeds());
                      EXPECT_THAT(SVGElement(span).setTextContent("x"), Succeeds());
                    },
                    "a<tspan>x</tspan>"}),
    [](const testing::TestParamInfo<ContentCase>& info) { return info.param.name; });

/// A text that is set to nothing stays a node without length, and can get a value again.
TEST(ContentStates, EmptyTextNodeStays) {
  SourceView view = OpenView(InSvg("<text id=\"e\">old<tspan/></text>"));
  xml::XMLNode text = Node(view).firstChild().value();
  text.setValue("");
  EXPECT_THAT(view.sourceText(), Eq(InSvg("<text id=\"e\"><tspan/></text>")));
  EXPECT_THAT(Node(view).firstChild(), Optional(Eq(text)));
  EXPECT_THAT(text.value(), Optional(Eq("")));
  const std::size_t offset = view.sourceText().find("<tspan");
  EXPECT_THAT(text.getNodeLocation(),
              Optional(Eq(SourceRange{FileOffset::Offset(offset), FileOffset::Offset(offset)})));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());

  text.setValue("new");
  EXPECT_THAT(view.sourceText(), Eq(InSvg("<text id=\"e\">new<tspan/></text>")));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

/// The broken text stays in the source pane, and the element keeps the last accepted text.
TEST(ContentStates, ElementKeepsItsTextWhenTheSourceIsBroken) {
  SourceView view = OpenView(InSvg("<g id=\"to\"/><text id=\"e\">old</text>"));
  EXPECT_THAT(ApplyToPane(view, {"old", "one<tspan"}), IsSyntaxDraft());
  EXPECT_THAT(Find(view.document(), "#e").textContent(), Eq("old"));
  EXPECT_THAT(view.sourceText(), Not(HasSubstr("one")));
  EXPECT_THAT(ApplyToPane(view, {"one<tspan", "one<tspan/>"}), IsAccepted());
  RemoveAndInsert(view);
  EXPECT_THAT(view.sourceText(), HasSubstr("<g id=\"to\"><text id=\"e\">one<tspan/></text></g>"));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

/// All nodes that the memory of the document has, also those outside of the tree.
std::size_t CountNodes(SVGDocument& document) {
  return document.registry().view<xml::components::XMLNodeTypeComponent>().size();
}

/// A change of `#e` that replaces nodes that nothing else uses.
struct ReplacedNodesCase {
  std::string name;
  std::string content;
  void (*change)(SourceView& view);

  friend std::ostream& operator<<(std::ostream& os, const ReplacedNodesCase& param) {
    return os << param.name;
  }
};

class ReplacedNodesTest : public testing::TestWithParam<ReplacedNodesCase> {};

/// The document has as many nodes as one that opens with the same text.
TEST_P(ReplacedNodesTest, AreFreedByTheChange) {
  SourceView view = OpenView(InSvg(GetParam().content));
  GetParam().change(view);
  EXPECT_THAT(view.sourceText(), testing::Ne(InSvg(GetParam().content)));
  SourceView opened = OpenView(view.sourceText());
  EXPECT_THAT(CountNodes(view.document()), Eq(CountNodes(opened.document())));
}

INSTANTIATE_TEST_SUITE_P(
    Changes, ReplacedNodesTest,
    testing::Values(ReplacedNodesCase{"Text", "<text id=\"e\">old</text>",
                                      [](SourceView& view) {
                                        SetText(view, "one");
                                        SetText(view, "two");
                                      }},
                    ReplacedNodesCase{
                        "Style", "<style id=\"e\">a{x:0}</style>",
                        [](SourceView& view) {
                          Find(view.document(), "#e").cast<SVGStyleElement>().setContents("a{x:1}");
                        }},
                    ReplacedNodesCase{"Indentation",
                                      "\n  <rect id=\"e\"/>\n  <g id=\"to\">\n    <a/>\n  </g>\n",
                                      [](SourceView& view) { RemoveAndInsert(view); }}),
    [](const testing::TestParamInfo<ReplacedNodesCase>& info) { return info.param.name; });

/// A change that adds more text than the source may have.
class RefusedNodesTest : public testing::TestWithParam<ReplacedNodesCase> {};

TEST_P(RefusedNodesTest, LeavesNoNewNodes) {
  const std::string source = InSvg(GetParam().content);
  SourceView::Options options;
  options.maximumSourceSize = source.size() + 4;
  SourceView view = OpenView(source, options);
  const std::size_t nodes = CountNodes(view.document());
  GetParam().change(view);
  EXPECT_THAT(view.sourceText(), Eq(source));
  EXPECT_THAT(CountNodes(view.document()), Eq(nodes));
}

INSTANTIATE_TEST_SUITE_P(
    Changes, RefusedNodesTest,
    testing::Values(
        ReplacedNodesCase{"SetText", "<text id=\"e\">old</text>",
                          [](SourceView& view) {
                            EXPECT_THAT(Find(view.document(), "#e").setTextContent("much longer"),
                                        Not(Succeeds()));
                          }},
        ReplacedNodesCase{
            "AppendText", "<text id=\"e\">old</text>",
            [](SourceView& view) {
              Find(view.document(), "#e").cast<SVGTextElement>().appendText("much longer");
            }},
        ReplacedNodesCase{
            "Style", "<style id=\"e\">a{x:0}</style>",
            [](SourceView& view) {
              Find(view.document(), "#e").cast<SVGStyleElement>().setContents("a{x:0; y:1; z:2}");
            }},
        ReplacedNodesCase{"Indentation", "\n  <g id=\"e\">\n    <rect/>\n  </g>\n",
                          [](SourceView& view) {
                            const SVGElement added =
                                SVGElement::CreateElement(view.document(), "rect").value();
                            EXPECT_THAT(Find(view.document(), "#e").appendChild(added),
                                        Not(Succeeds()));
                          }}),
    [](const testing::TestParamInfo<ReplacedNodesCase>& info) { return info.param.name; });

}  // namespace
}  // namespace donner::svg::source
