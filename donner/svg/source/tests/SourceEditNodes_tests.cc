/// @file
/// Which nodes stay the same when the source changes, and how long removed nodes live.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <future>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "donner/base/ThreadingConfig.h"
#include "donner/base/tests/DomErrorTestUtils.h"
#include "donner/base/xml/XMLDocument.h"
#include "donner/base/xml/XMLNode.h"
#include "donner/svg/DocumentState.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/components/NodeLifetimeCollector.h"
#include "donner/svg/properties/PropertyRegistry.h"
#include "donner/svg/source/SourceView.h"
#include "donner/svg/source/tests/SourceViewTestUtils.h"

namespace donner::svg::source {
namespace {

using testing::Eq;
using testing::IsEmpty;
using testing::Not;
using testing::Optional;

std::string CaseName(const auto& info) {
  return info.param.name;
}

SVGElement Find(SVGDocument& document, std::string_view selector) {
  return document.querySelector(selector).value();
}

/// The element whose attribute `n` is \p name.
std::optional<SVGElement> Named(SVGDocument& document, const std::string& name) {
  return document.querySelector("[n=\"" + name + "\"]");
}

xml::XMLNode XmlNode(const SVGElement& element) {
  return xml::XMLNode::TryCast(element.entityHandle()).value();
}

struct KeptCase {
  std::string name;
  std::string content;
  std::vector<TextEdit> edits;
  std::vector<std::string> kept;     ///< Attribute `n` of the elements that stay the same.
  std::vector<std::string> created;  ///< Attribute `n` of the elements that are new.

  friend std::ostream& operator<<(std::ostream& os, const KeptCase& param) {
    return os << param.name;
  }
};

class SourceEditKeepsNodesTest : public testing::TestWithParam<KeptCase> {};

TEST_P(SourceEditKeepsNodesTest, ThatItDoesNotChange) {
  SourceView view = OpenView(InSvg(GetParam().content));
  const std::uint64_t revision = view.document().handle()->revision();
  std::vector<SVGElement> kept;
  for (const std::string& name : GetParam().kept) {
    kept.push_back(Named(view.document(), name).value());
  }

  for (const TextEdit& edit : GetParam().edits) {
    (void)ApplyToPane(view, edit);
  }

  for (std::size_t i = 0; i < kept.size(); ++i) {
    EXPECT_THAT(Named(view.document(), GetParam().kept[i]), Optional(IsElement(kept[i])))
        << GetParam().kept[i];
  }
  for (const std::string& name : GetParam().created) {
    for (const SVGElement& old : kept) {
      EXPECT_THAT(Named(view.document(), name), Optional(Not(IsElement(old)))) << name;
    }
  }
  EXPECT_THAT(DifferencesAfterSourceEdits(view, revision), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    Edits, SourceEditKeepsNodesTest,
    testing::Values(KeptCase{"RemovedSibling",
                             "<rect n=\"a\"/><rect n=\"b\"/><rect n=\"c\"/>",
                             {{"<rect n=\"b\"/>", ""}},
                             {"a", "c"},
                             {}},
                    KeptCase{"SiblingWithSameTagAndLength",
                             "<rect n=\"a\"/><rect n=\"b\"/>",
                             {{"<rect n=\"a\"/>", "<rect n=\"x\"/>"}},
                             {"b"},
                             {}},
                    KeptCase{"SwappedSiblings",
                             "<rect n=\"a\"/><rect n=\"b\"/><rect n=\"c\"/>",
                             {{"<rect n=\"a\"/><rect n=\"b\"/>", "<rect n=\"b\"/><rect n=\"a\"/>"}},
                             {"c"},
                             {}},
                    KeptCase{"OneLineReplacedByTwo",
                             "\n  <rect n=\"a\"/>\n  <rect n=\"b\"/>\n  <rect n=\"c\"/>\n",
                             {{"<rect n=\"b\"/>", "<path n=\"x\"/>\n  <path n=\"y\"/>"}},
                             {"a", "c"},
                             {"x", "y"}},
                    KeptCase{"NewElementBeforeAGroup",
                             "<rect/><g n=\"g\"><g n=\"h\"><rect n=\"a\"/></g></g>",
                             {{"<rect/>", "<rect n=\"new\"/><rect/>"}},
                             {"g", "h", "a"},
                             {"new"}},
                    KeptCase{"RemovedInsideAGroup",
                             "<g n=\"g\"><rect n=\"a\"/><path/><rect n=\"b\"/></g>",
                             {{"<path/>", ""}},
                             {"g", "a", "b"},
                             {}},
                    KeptCase{"RemovedWithTheTagEndOfAParentWithId",
                             "<g id=\"g\" n=\"g\"><path/><rect n=\"a\"/></g><rect n=\"b\"/>",
                             {{"n=\"g\"><path/>", "n=\"g\">"}},
                             {"g", "a", "b"},
                             {}},
                    KeptCase{"RemovedWithAnAttributeOfAParent",
                             "<g class=\"1\" n=\"g\"><path/><rect n=\"a\"/></g><rect n=\"b\"/>",
                             {{"class=\"1\" n=\"g\"><path/>", "class=\"2\" n=\"g\">"}},
                             {"b"},
                             {}},
                    KeptCase{"NewElementWithTheSameIdInFront",
                             "<rect id=\"d\" n=\"old\"/>",
                             {{"<rect", "<rect id=\"d\" n=\"new\"/><rect"}},
                             {"old"},
                             {"new"}},
                    KeptCase{"SameIdTwice",
                             "<g><rect id=\"k\" n=\"a\"/><circle id=\"c\"/></g>",
                             {{"<circle id=\"c\"/>", "<rect id=\"k\" n=\"b\"/>"}},
                             {"a"},
                             {"b"}},
                    KeptCase{"RemovedAttribute",
                             "<g><rect id=\"k\" n=\"a\" fill=\"red\"/></g>",
                             {{" fill=\"red\"", ""}},
                             {"a"},
                             {}},
                    KeptCase{"AttributeAndNextElement",
                             "<g><rect id=\"k\" n=\"a\" fill=\"red\"/><circle/></g>",
                             {{"fill=\"red\"/><circle/>", "fill=\"blue\"/><path n=\"b\"/>"}},
                             {"a"},
                             {"b"}},
                    KeptCase{"RemovedTextAndClosingTag",
                             "<g><text id=\"k\" n=\"a\">old</text></g>",
                             {{">old</text>", "/>"}},
                             {"a"},
                             {}},
                    KeptCase{"RemovedWhileTheParentIsBroken",
                             "<g class=\"c\"><rect n=\"a\"/><rect n=\"b\"/></g>",
                             {{"class=\"c\"", "class=\"c"},
                              {"<rect n=\"a\"/>", ""},
                              {"class=\"c", "class=\"c\""}},
                             {"b"},
                             {}}),
    CaseName<testing::TestParamInfo<KeptCase>>);

TEST(SourceEditNodes, ElementTypedInFrontKeepsItsSiblings) {
  SourceView view = OpenView(InSvg("<rect n=\"a\"/><rect n=\"b\"/>"));
  const std::uint64_t revision = view.document().handle()->revision();
  const SVGElement a = Named(view.document(), "a").value();
  const SVGElement b = Named(view.document(), "b").value();
  std::size_t offset = view.paneText().find("<rect");
  for (const char character : std::string_view("<rect n=\"new\"/>")) {
    (void)view.applyEdit(
        SourceEdit{.start = offset, .end = offset, .replacement = std::string(1, character)});
    ++offset;
  }
  EXPECT_THAT(Named(view.document(), "a"), Optional(IsElement(a)));
  EXPECT_THAT(Named(view.document(), "b"), Optional(IsElement(b)));
  EXPECT_THAT(DifferencesAfterSourceEdits(view, revision), IsEmpty());
}

/// An edit between nodes of every kind.
struct BetweenCase {
  std::string name;
  TextEdit edit;
  std::vector<std::size_t> kept;  ///< Indices of the children that stay the same.

  friend std::ostream& operator<<(std::ostream& os, const BetweenCase& param) {
    return os << param.name;
  }
};

class SourceEditBetweenNodesTest : public testing::TestWithParam<BetweenCase> {};

std::vector<xml::XMLNode> Children(const xml::XMLNode& parent) {
  std::vector<xml::XMLNode> children;
  for (auto child = parent.firstChild(); child; child = child->nextSibling()) {
    children.push_back(*child);
  }
  return children;
}

TEST_P(SourceEditBetweenNodesTest, KeepsTheOthers) {
  SourceView view = OpenView(InSvg("<g id=\"p\"><rect/>text<!--c--><circle/><path/></g>"));
  const std::uint64_t revision = view.document().handle()->revision();
  const xml::XMLNode parent = XmlNode(Find(view.document(), "#p"));
  const std::vector<xml::XMLNode> before = Children(parent);
  EXPECT_THAT(before, testing::SizeIs(5));

  EXPECT_THAT(ApplyToPane(view, GetParam().edit), IsAccepted());

  const std::vector<xml::XMLNode> after = Children(XmlNode(Find(view.document(), "#p")));
  for (const std::size_t index : GetParam().kept) {
    EXPECT_THAT(after, testing::Contains(before[index])) << "child " << index;
  }
  EXPECT_THAT(DifferencesAfterSourceEdits(view, revision), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    Places, SourceEditBetweenNodesTest,
    testing::Values(BetweenCase{"BeforeTheFirst", {"<rect/>", "<line/><rect/>"}, {0, 1, 2, 3, 4}},
                    BetweenCase{"BeforeTheText", {"text", "<line/>text"}, {0, 2, 3, 4}},
                    BetweenCase{"BeforeTheComment", {"<!--", "<line/><!--"}, {0, 1, 2, 3, 4}},
                    BetweenCase{
                        "BeforeAnElement", {"<circle/>", "<line/><circle/>"}, {0, 1, 2, 3, 4}},
                    BetweenCase{"AtTheEnd", {"</g>", "<line/></g>"}, {0, 1, 2, 3, 4}},
                    BetweenCase{"InsideTheText", {"text", "te<line/>xt"}, {0, 2, 3, 4}}),
    CaseName<testing::TestParamInfo<BetweenCase>>);

TEST(SourceEditNodes, NewSiblingRestylesTheOthers) {
  SourceView view =
      OpenView(InSvg("<style>rect:first-child { opacity: .2 } circle + rect { opacity: .6 }</style>"
                     "<g><rect/><ellipse/></g>"));
  const SVGElement rect = Find(view.document(), "rect");
  EXPECT_THAT(rect.getComputedStyle().opacity.get(), Optional(.2));
  EXPECT_THAT(ApplyToPane(view, {"<rect", "<circle/><rect"}), IsAccepted());
  EXPECT_THAT(rect.getComputedStyle().opacity.get(), Optional(.6));
  EXPECT_THAT(ApplyToPane(view, {"<circle/>", ""}), IsAccepted());
  EXPECT_THAT(rect.getComputedStyle().opacity.get(), Optional(.2));
}

struct RemovalCase {
  std::string name;
  TextEdit edit;

  friend std::ostream& operator<<(std::ostream& os, const RemovalCase& param) {
    return os << param.name;
  }
};

/// Edits that remove `#a`, which has a child.
class SourceEditRemovesTest : public testing::TestWithParam<RemovalCase> {
protected:
  SourceView view_ =
      OpenView(InSvg("<g id=\"p\"><g class=\"c\" id=\"a\"><rect id=\"child\"/></g><circle/></g>"
                     "<g id=\"to\"/><path/><line/>"));
};

/// The edit itself frees the elements, also if no other edit follows.
TEST_P(SourceEditRemovesTest, AndFreesTheElement) {
  Registry& registry = view_.document().registry();
  const Entity removed = Find(view_.document(), "#a").entityHandle().entity();
  const Entity child = Find(view_.document(), "#child").entityHandle().entity();
  EXPECT_THAT(ApplyToPane(view_, GetParam().edit), IsAccepted());
  EXPECT_FALSE(registry.valid(removed));
  EXPECT_FALSE(registry.valid(child));
}

TEST_P(SourceEditRemovesTest, ButTheElementLivesAsLongAsAHandle) {
  Registry& registry = view_.document().registry();
  std::optional<SVGElement> held = Find(view_.document(), "#a");
  const Entity removed = held->entityHandle().entity();
  EXPECT_THAT(ApplyToPane(view_, GetParam().edit), IsAccepted());
  EXPECT_THAT(ApplyToPane(view_, {"<line/>", ""}), IsAccepted());

  EXPECT_THAT(held->getAttribute("class"), Optional(Eq("c")));
  EXPECT_THAT(held->firstChild(), testing::Ne(std::nullopt));
  EXPECT_THAT(XmlNode(*held).getNodeLocation(), Eq(std::nullopt));
  EXPECT_THAT(view_.document().querySelector("#a"), Eq(std::nullopt));

  held.reset();
  EXPECT_THAT(ApplyToPane(view_, {"<path/></svg>", "</svg>"}), IsAccepted());
  EXPECT_FALSE(registry.valid(removed));
}

TEST_P(SourceEditRemovesTest, AndTheElementCanBeInsertedAgain) {
  const std::uint64_t revision = view_.document().handle()->revision();
  const SVGElement removed = Find(view_.document(), "#a");
  const SVGElement child = Find(view_.document(), "#child");
  EXPECT_THAT(ApplyToPane(view_, GetParam().edit), IsAccepted());

  EXPECT_THAT(Find(view_.document(), "#to").appendChild(removed), Succeeds());

  EXPECT_THAT(view_.document().querySelector("#to > #a"), Optional(IsElement(removed)));
  EXPECT_THAT(view_.document().querySelector("#a > #child"), Optional(IsElement(child)));
  EXPECT_THAT(
      view_.sourceText(),
      testing::HasSubstr("<g id=\"to\"><g class=\"c\" id=\"a\"><rect id=\"child\"/></g></g>"));
  EXPECT_THAT(DifferencesFromFreshParse(view_, revision), IsEmpty());
}

/// The same with the XML node, which needs the handle of the element to stay alive.
TEST_P(SourceEditRemovesTest, AndTheNodeCanBeInsertedAgain) {
  const std::uint64_t revision = view_.document().handle()->revision();
  const SVGElement held = Find(view_.document(), "#a");
  const xml::XMLNode removed = XmlNode(held);
  EXPECT_THAT(ApplyToPane(view_, GetParam().edit), IsAccepted());

  EXPECT_THAT(XmlNode(Find(view_.document(), "#to")).appendChild(removed), Succeeds());

  EXPECT_THAT(view_.document().querySelector("#to > #a"), Optional(IsElement(held)));
  EXPECT_THAT(view_.document().querySelector("#to > #a > #child"), testing::Ne(std::nullopt));
  EXPECT_THAT(DifferencesFromFreshParse(view_, revision), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    Edits, SourceEditRemovesTest,
    testing::Values(
        RemovalCase{"Element",
                    {"<g class=\"c\" id=\"a\"><rect id=\"child\"/></g><circle/>", "<circle/>"}},
        RemovalCase{"ElementAndSibling",
                    {"<g class=\"c\" id=\"a\"><rect id=\"child\"/></g><circle/>", ""}},
        RemovalCase{"ElementReplacedByAnother",
                    {"<g class=\"c\" id=\"a\"><rect id=\"child\"/></g>", "<path/>"}},
        RemovalCase{
            "Parent",
            {"<g id=\"p\"><g class=\"c\" id=\"a\"><rect id=\"child\"/></g><circle/></g>", ""}}),
    CaseName<testing::TestParamInfo<RemovalCase>>);

/// The only reader can edit the source, and removed nodes do not wait for the end of the access.
TEST(SourceEditNodes, EditsInsideAReadAccessFreeRemovedNodes) {
  if (!kThreadingEnabled) {
    GTEST_SKIP() << "Documents have no locks without threading";
  }
  SourceView view = OpenView(InSvg("<rect id=\"a\"/><rect id=\"b\"/><path/>"));
  const Entity removed = Find(view.document(), "#a").entityHandle().entity();
  view.document().setThreadingMode(ThreadingMode::ConcurrentDom);
  view.document().withReadAccess([&](DocumentReadAccess& access) {
    EXPECT_THAT(ApplyToPane(view, {"<rect id=\"a\"/>", ""}), IsAccepted());
    EXPECT_THAT(ApplyToPane(view, {"<rect id=\"b\"/>", ""}), IsAccepted());
    EXPECT_FALSE(access.registry().valid(removed));
    EXPECT_TRUE(view.document().handle()->currentThreadHasAccess());
    EXPECT_FALSE(view.document().handle()->currentThreadHasWriteAccess());
  });
  EXPECT_THAT(view.sourceText(), Eq(InSvg("<path/>")));
}

/// An edit after which the whole text is read keeps the document that the caller reads.
TEST(SourceEditNodes, EditInsideAReadAccessKeepsTheDocument) {
  if (!kThreadingEnabled) {
    GTEST_SKIP() << "Documents have no locks without threading";
  }
  SourceView view = OpenView(InSvg("<rect/>"));
  const SVGElement root = view.document().svgElement();
  const TextEdit addDoctype{"<svg", "<!DOCTYPE svg [<!ENTITY a \"b\">]><svg"};
  const std::string edited = ApplyToText(view.paneText(), addDoctype);
  view.document().setThreadingMode(ThreadingMode::ConcurrentDom);
  const DocumentState* const read = view.document().handle().get();
  view.document().withReadAccess([&](DocumentReadAccess& access) {
    EXPECT_THAT(ApplyToPane(view, addDoctype), IsAccepted());
    EXPECT_THAT(view.document().handle().get(), Eq(read));
    EXPECT_THAT(&access.documentState(), Eq(read));
  });
  view.document().setThreadingMode(ThreadingMode::SingleThreaded);
  EXPECT_THAT(view.sourceText(), Eq(edited));
  EXPECT_THAT(view.document().svgElement(), IsElement(root));
  EXPECT_THAT(DifferencesAfterSourceEdits(view, 0), IsEmpty());
}

/// As above, for a node that a change of the tree replaces.
TEST(SourceEditNodes, ReplacementInsideAReadAccessFreesTheNode) {
  if (!kThreadingEnabled) {
    GTEST_SKIP() << "Documents have no locks without threading";
  }
  SourceView view = OpenView(InSvg("<g><rect/></g>"));
  view.document().setThreadingMode(ThreadingMode::ConcurrentDom);
  view.document().withReadAccess([&](DocumentReadAccess& access) {
    const Entity replaced = Find(view.document(), "rect").entityHandle().entity();
    xml::XMLDocument tree = view.document().xmlDocument();
    XmlNode(Find(view.document(), "g"))
        .replaceChild(xml::XMLNode::CreateElementNode(tree, "line"),
                      XmlNode(Find(view.document(), "rect")));
    EXPECT_FALSE(access.registry().valid(replaced));
    EXPECT_THAT(view.document().handle()->detachedNodeState().detachedRoots.entities(), IsEmpty());
    EXPECT_FALSE(view.document().handle()->currentThreadHasWriteAccess());
  });
  view.document().setThreadingMode(ThreadingMode::SingleThreaded);
  EXPECT_THAT(view.sourceText(), Eq(InSvg("<g><line/></g>")));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

/// Run \p change inside a read access of this thread, while another thread also reads.
void ChangeBesideAnotherReader(SourceView& view, const std::function<void()>& change) {
  view.document().setThreadingMode(ThreadingMode::ConcurrentDom);
  std::promise<void> otherReads;
  std::promise<void> done;
  std::thread otherReader([&] {
    view.document().withReadAccess([&](DocumentReadAccess&) {
      otherReads.set_value();
      done.get_future().wait();
    });
  });
  otherReads.get_future().wait();
  view.document().withReadAccess([&](DocumentReadAccess&) { change(); });
  done.set_value();
  otherReader.join();
  view.document().setThreadingMode(ThreadingMode::SingleThreaded);
}

/// Exit with 0 if a source edit beside another reader is refused with a diagnostic, changes
/// nothing, and is accepted later.
[[noreturn]] void ExitAfterSourceEditBesideAnotherReader() {
  const TextEdit edit{"\"b\"", "\"c\""};
  SourceView view = OpenView(InSvg("<rect id=\"a\"/><rect id=\"b\"/>"));
  const ViewState before = StateOf(view);
  SourceEditResult result;
  ChangeBesideAnotherReader(view, [&] { result = ApplyToPane(view, edit); });

  EXPECT_TRUE(result.refused);
  EXPECT_FALSE(result.accepted);
  EXPECT_FALSE(result.keptAsDraft);
  EXPECT_THAT(result.diagnostic, Not(Eq(std::nullopt)));
  EXPECT_THAT(StateOf(view), Eq(before));
  EXPECT_THAT(ApplyToPane(view, edit), IsAccepted());
  EXPECT_THAT(DifferencesInContent(view), IsEmpty());
  std::_Exit(testing::Test::HasFailure() ? 1 : 0);
}

/// The edit cannot get the exclusive access that it needs. This is no reason to stop the program.
TEST(ChangeBesideAnotherReaderDeathTest, SourceEditIsRefused) {
  if (!kThreadingEnabled) {
    GTEST_SKIP() << "Reading from two threads needs a build with threading";
  }
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  EXPECT_EXIT(ExitAfterSourceEditBesideAnotherReader(), testing::ExitedWithCode(0), "");
}

struct NodeChangeCase {
  std::string name;
  void (*change)(xml::XMLNode node);

  friend std::ostream& operator<<(std::ostream& os, const NodeChangeCase& param) {
    return os << param.name;
  }
};

class NodeChangeBesideAnotherReaderDeathTest : public testing::TestWithParam<NodeChangeCase> {};

/// These functions return nothing, so they cannot report that they need exclusive access.
TEST_P(NodeChangeBesideAnotherReaderDeathTest, StopsWithAMessage) {
  if (!kThreadingEnabled) {
    GTEST_SKIP() << "Reading from two threads needs a build with threading";
  }
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  SourceView view = OpenView(InSvg("<rect id=\"a\"/>"));
  const xml::XMLNode node = XmlNode(Find(view.document(), "#a"));
  EXPECT_DEATH(ChangeBesideAnotherReader(view, [&] { GetParam().change(node); }),
               "Cannot implicitly upgrade document read access");
}

INSTANTIATE_TEST_SUITE_P(
    Changes, NodeChangeBesideAnotherReaderDeathTest,
    testing::Values(
        NodeChangeCase{"SetAttribute", [](xml::XMLNode node) { node.setAttribute("id", "c"); }},
        NodeChangeCase{"RemoveAttribute", [](xml::XMLNode node) { node.removeAttribute("id"); }}),
    CaseName<testing::TestParamInfo<NodeChangeCase>>);

/// A caller can put off freeing nodes. Moves in between must not free them, nor lose anything.
TEST(SourceEditNodes, MoveLeavesFreeingToTheCaller) {
  SourceView view =
      OpenView(InSvg("<g id=\"to\"/><g id=\"moved\"> <rect/> <circle id=\"kept\"/> </g>"));
  const std::uint64_t revision = view.document().handle()->revision();
  const Entity rect = Find(view.document(), "rect").entityHandle().entity();
  {
    DetachedNodeCollectionDeferral outer = view.document().handle()->deferDetachedNodeCollection();
    Find(view.document(), "rect").remove();
    EXPECT_THAT(Find(view.document(), "#to").appendChild(Find(view.document(), "#moved")),
                Succeeds());
    EXPECT_TRUE(view.document().registry().valid(rect));
  }
  components::NodeLifetimeCollector::Collect(view.document().registry());
  EXPECT_FALSE(view.document().registry().valid(rect));
  EXPECT_THAT(view.document().querySelector("#to > #moved > #kept"), testing::Ne(std::nullopt));
  EXPECT_THAT(DifferencesFromFreshParse(view, revision), IsEmpty());
}

struct RootRemovalCase {
  std::string name;
  void (*remove)(SVGDocument& document);

  friend std::ostream& operator<<(std::ostream& os, const RootRemovalCase& param) {
    return os << param.name;
  }
};

class RootRemovalTest : public testing::TestWithParam<RootRemovalCase> {};

/// A text without a root element cannot be opened, so the root element stays.
TEST_P(RootRemovalTest, ChangesNothing) {
  SourceView view = OpenView(InSvg("<rect/>"));
  const SVGElement root = view.document().svgElement();
  const ViewState before = StateOf(view);
  GetParam().remove(view.document());
  components::NodeLifetimeCollector::Collect(view.document().registry());
  EXPECT_TRUE(view.document().registry().valid(root.entityHandle().entity()));
  EXPECT_THAT(StateOf(view), Eq(before));
  EXPECT_THAT(view.document().svgElement(), IsElement(root));
}

INSTANTIATE_TEST_SUITE_P(
    Calls, RootRemovalTest,
    testing::Values(
        RootRemovalCase{"Element", [](SVGDocument& document) { document.svgElement().remove(); }},
        RootRemovalCase{"Node",
                        [](SVGDocument& document) { XmlNode(document.svgElement()).remove(); }},
        RootRemovalCase{"ChildOfTheDocumentNode",
                        [](SVGDocument& document) {
                          document.xmlDocument().root().removeChild(XmlNode(document.svgElement()));
                        }}),
    CaseName<testing::TestParamInfo<RootRemovalCase>>);

}  // namespace
}  // namespace donner::svg::source
