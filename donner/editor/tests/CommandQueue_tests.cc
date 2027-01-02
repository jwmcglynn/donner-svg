#include "donner/editor/CommandQueue.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <ostream>
#include <string>

#include "donner/svg/SVGDocument.h"
#include "donner/svg/parser/SVGParser.h"

namespace donner::editor {

void PrintTo(EditorCommand::Kind kind, std::ostream* os) {
  switch (kind) {
    case EditorCommand::Kind::SetTransform: *os << "SetTransform"; return;
    case EditorCommand::Kind::ReplaceDocument: *os << "ReplaceDocument"; return;
    case EditorCommand::Kind::SetAttribute: *os << "SetAttribute"; return;
    case EditorCommand::Kind::RemoveAttribute: *os << "RemoveAttribute"; return;
    case EditorCommand::Kind::InsertElement: *os << "InsertElement"; return;
    case EditorCommand::Kind::ReplaceElements: *os << "ReplaceElements"; return;
    case EditorCommand::Kind::DeleteElement: *os << "DeleteElement"; return;
    case EditorCommand::Kind::PasteShapes: *os << "PasteShapes"; return;
    case EditorCommand::Kind::InsertText: *os << "InsertText"; return;
    case EditorCommand::Kind::SetTextContent: *os << "SetTextContent"; return;
  }

  *os << "EditorCommand::Kind(" << static_cast<int>(kind) << ")";
}

namespace {

using ::testing::AllOf;
using ::testing::DoubleEq;
using ::testing::ElementsAre;
using ::testing::Field;
using ::testing::IsEmpty;

// CommandQueue carries `svg::SVGElement` payloads in SetTransform /
// DeleteElement commands. Elements can only be produced via public donner
// APIs (`querySelector`, tree traversal) so each test parses a trivial
// SVG and references its `<rect>` children by id. This reflects the way
// real callers build commands in the editor - via hit-test results and
// source-pane queries, never via raw entity ids.

constexpr std::string_view kThreeRectsSvg =
    R"(<svg xmlns="http://www.w3.org/2000/svg" width="300" height="100">
         <rect id="a" x="0"   y="0" width="50" height="50"/>
         <rect id="b" x="100" y="0" width="50" height="50"/>
         <rect id="c" x="200" y="0" width="50" height="50"/>
       </svg>)";

MATCHER_P(OptionalElementIdIs, expectedId, "has element id " + testing::PrintToString(expectedId)) {
  if (!arg.has_value()) {
    *result_listener << "is nullopt";
    return false;
  }

  const std::string actualId(arg->id());
  if (actualId == expectedId) {
    return true;
  }

  *result_listener << "id is " << testing::PrintToString(actualId);
  return false;
}

auto CommandKindIs(EditorCommand::Kind kind) {
  return Field("kind", &EditorCommand::kind, kind);
}

auto CommandElementIdIs(std::string_view id) {
  return Field("element", &EditorCommand::element, OptionalElementIdIs(std::string(id)));
}

auto CommandParentElementIdIs(std::string_view id) {
  return Field("parentElement", &EditorCommand::parentElement,
               OptionalElementIdIs(std::string(id)));
}

MATCHER_P(TranslateXIs, matcher, "has translate x " + testing::DescribeMatcher<double>(matcher)) {
  return testing::ExplainMatchResult(matcher, arg.data[4], result_listener);
}

auto CommandTransformXIs(auto matcher) {
  return Field("transform", &EditorCommand::transform, TranslateXIs(matcher));
}

auto CommandBytesIs(std::string_view bytes) {
  return Field("bytes", &EditorCommand::bytes, std::string(bytes));
}

class CommandQueueTest : public ::testing::Test {
protected:
  void SetUp() override {
    ParseWarningSink sink = ParseWarningSink::Disabled();
    auto result = svg::parser::SVGParser::ParseSVG(kThreeRectsSvg, sink);
    ASSERT_FALSE(result.hasError());
    doc.emplace(std::move(result.result()));
    a = doc->querySelector("#a");
    b = doc->querySelector("#b");
    c = doc->querySelector("#c");
    ASSERT_TRUE(a.has_value());
    ASSERT_TRUE(b.has_value());
    ASSERT_TRUE(c.has_value());
  }

  static Transform2d MakeTranslation(double dx, double dy) {
    return Transform2d::Translate(Vector2d(dx, dy));
  }

  std::optional<svg::SVGDocument> doc;
  std::optional<svg::SVGElement> a;
  std::optional<svg::SVGElement> b;
  std::optional<svg::SVGElement> c;
};

TEST_F(CommandQueueTest, PendingStyleIsScopedToElementAndCurrentDocumentBatch) {
  CommandQueue queue;
  EXPECT_THAT(queue.pendingStyleAttribute(*a), testing::Eq(std::nullopt));
  queue.push(EditorCommand::SetAttributeCommand(*a, "style", "fill: red"));
  queue.push(EditorCommand::SetAttributeCommand(*b, "style", "fill: blue"));
  EXPECT_THAT(queue.pendingStyleAttribute(*a), testing::Optional(testing::Eq("fill: red")));
  EXPECT_THAT(queue.pendingStyleAttribute(*b), testing::Optional(testing::Eq("fill: blue")));
  queue.push(EditorCommand::RemoveAttributeCommand(*a, "style"));
  EXPECT_THAT(queue.pendingStyleAttribute(*a), testing::Optional(testing::Eq("")));
  queue.push(EditorCommand::ReplaceDocumentCommand(std::string(kThreeRectsSvg)));
  EXPECT_THAT(queue.pendingStyleAttribute(*b), testing::Eq(std::nullopt));
  queue.push(EditorCommand::SetAttributeCommand(*b, "style", "stroke: gold"));
  EXPECT_THAT(queue.pendingStyleAttribute(*b), testing::Optional(testing::Eq("stroke: gold")));
  queue.clear();
  EXPECT_THAT(queue.pendingStyleAttribute(*b), testing::Eq(std::nullopt));
}

TEST_F(CommandQueueTest, SetAttributeCoalescesByQualifiedName) {
  CommandQueue queue;
  queue.push(EditorCommand::SetAttributeCommand(*a, "href", "#one"));
  queue.push(EditorCommand::SetPrefixedAttributeCommand(*a, "xlink", "href", "#two"));
  queue.push(EditorCommand::SetPrefixedAttributeCommand(*a, "xlink", "href", "#three"));
  queue.push(EditorCommand::SetPrefixedAttributeCommand(*a, "xlink", "style", "fill: red"));
  EXPECT_THAT(queue.pendingStyleAttribute(*a), testing::Eq(std::nullopt));

  const auto attributeIs = [](std::string_view prefix, std::string_view name,
                              std::string_view value) {
    return AllOf(CommandKindIs(EditorCommand::Kind::SetAttribute),
                 Field("attributeNamespacePrefix", &EditorCommand::attributeNamespacePrefix,
                       std::string(prefix)),
                 Field("attributeName", &EditorCommand::attributeName, std::string(name)),
                 Field("attributeValue", &EditorCommand::attributeValue, std::string(value)));
  };
  const auto flushResult = queue.flush();
  EXPECT_THAT(flushResult.effectiveCommands,
              ElementsAre(attributeIs("", "href", "#one"), attributeIs("xlink", "href", "#three"),
                          attributeIs("xlink", "style", "fill: red")));
}

TEST_F(CommandQueueTest, QueuesOneValueForEachAttribute) {
  CommandQueue queue;
  for (const std::string_view value : {"1", "2", "3"}) {
    for (const std::optional<svg::SVGElement>& element : {a, b}) {
      queue.push(EditorCommand::SetAttributeCommand(*element, "width", std::string(value)));
      queue.push(EditorCommand::SetAttributeCommand(*element, "height", std::string(value)));
    }
  }

  EXPECT_THAT(queue, testing::SizeIs(4));
  EXPECT_THAT(queue.flush().effectiveCommands,
              testing::AllOf(testing::SizeIs(4),
                             testing::Each(Field("attributeValue", &EditorCommand::attributeValue,
                                                 testing::Eq("3")))));
}

TEST_F(CommandQueueTest, KeepsAnAttributeOnBothSidesOfAnotherKindOfChange) {
  const auto set = [&](std::string_view value) {
    return EditorCommand::SetAttributeCommand(*a, "width", std::string(value));
  };
  const auto isSet = [](std::string_view value) {
    return AllOf(CommandKindIs(EditorCommand::Kind::SetAttribute),
                 Field("attributeValue", &EditorCommand::attributeValue, std::string(value)));
  };
  CommandQueue queue;
  queue.push(set("1"));
  queue.push(EditorCommand::RemoveAttributeCommand(*a, "width"));
  queue.push(set("2"));
  const std::uint64_t position = queue.split();
  queue.push(set("3"));
  queue.dropFrom(position);
  queue.push(set("4"));
  queue.push(set("5"));
  EXPECT_THAT(queue.flush().effectiveCommands,
              ElementsAre(isSet("1"), CommandKindIs(EditorCommand::Kind::RemoveAttribute),
                          isSet("2"), isSet("5")));

  queue.push(set("6"));
  EXPECT_THAT(queue.flush().effectiveCommands, ElementsAre(isSet("6")))
      << "a flushed command takes no later value";

  queue.push(set("7"));
  queue.push(EditorCommand::ReplaceDocumentCommand(std::string(kThreeRectsSvg)));
  queue.push(set("8"));
  EXPECT_THAT(queue.flush().effectiveCommands,
              ElementsAre(CommandKindIs(EditorCommand::Kind::ReplaceDocument), isSet("8")));
}

TEST_F(CommandQueueTest, RemovingUnprefixedAttributeKeepsPrefixedSlot) {
  CommandQueue queue;
  queue.push(EditorCommand::SetPrefixedAttributeCommand(*a, "xlink", "href", "#one"));
  queue.push(EditorCommand::RemoveAttributeCommand(*a, "href"));
  queue.push(EditorCommand::SetPrefixedAttributeCommand(*a, "xlink", "href", "#two"));

  const auto flushResult = queue.flush();
  EXPECT_THAT(
      flushResult.effectiveCommands,
      ElementsAre(
          AllOf(CommandKindIs(EditorCommand::Kind::SetAttribute),
                Field("attributeNamespacePrefix", &EditorCommand::attributeNamespacePrefix,
                      std::string("xlink")),
                Field("attributeValue", &EditorCommand::attributeValue, std::string("#two"))),
          AllOf(CommandKindIs(EditorCommand::Kind::RemoveAttribute),
                Field("attributeNamespacePrefix", &EditorCommand::attributeNamespacePrefix,
                      std::string()),
                Field("attributeName", &EditorCommand::attributeName, std::string("href")))));
}

TEST_F(CommandQueueTest, EmptyFlushReturnsNothing) {
  CommandQueue queue;
  EXPECT_TRUE(queue.empty());
  EXPECT_EQ(queue.size(), 0u);

  const auto flushResult = queue.flush();
  const auto& effective = flushResult.effectiveCommands;
  EXPECT_THAT(effective, IsEmpty());
  EXPECT_FALSE(flushResult.hadReplaceDocument);
  EXPECT_TRUE(queue.empty());
}

TEST_F(CommandQueueTest, SetTransformsForDifferentEntitiesPreserveOrder) {
  CommandQueue queue;
  queue.push(EditorCommand::SetTransformCommand(*a, MakeTranslation(1.0, 0.0)));
  queue.push(EditorCommand::SetTransformCommand(*b, MakeTranslation(0.0, 2.0)));
  queue.push(EditorCommand::SetTransformCommand(*c, MakeTranslation(3.0, 4.0)));

  const auto flushResult = queue.flush();
  const auto& effective = flushResult.effectiveCommands;
  EXPECT_THAT(effective, ElementsAre(CommandElementIdIs("a"), CommandElementIdIs("b"),
                                     CommandElementIdIs("c")));
  EXPECT_TRUE(queue.empty());
}

TEST_F(CommandQueueTest, MultipleSetTransformsForSameEntityCollapse) {
  CommandQueue queue;
  queue.push(EditorCommand::SetTransformCommand(*a, MakeTranslation(1.0, 0.0)));
  queue.push(EditorCommand::SetTransformCommand(*a, MakeTranslation(2.0, 0.0)));
  queue.push(EditorCommand::SetTransformCommand(*a, MakeTranslation(3.0, 0.0)));

  const auto flushResult = queue.flush();
  const auto& effective = flushResult.effectiveCommands;
  // The most recent transform (translation by 3.0) wins.
  EXPECT_THAT(effective,
              ElementsAre(AllOf(CommandElementIdIs("a"), CommandTransformXIs(DoubleEq(3.0)))));
}

TEST_F(CommandQueueTest, CoalescingPreservesPerEntityOrderForDistinctEntities) {
  CommandQueue queue;
  // A, B, A, B - should collapse to two effective entries, A then B in
  // their first-seen order.
  queue.push(EditorCommand::SetTransformCommand(*a, MakeTranslation(1.0, 0.0)));
  queue.push(EditorCommand::SetTransformCommand(*b, MakeTranslation(2.0, 0.0)));
  queue.push(EditorCommand::SetTransformCommand(*a, MakeTranslation(3.0, 0.0)));
  queue.push(EditorCommand::SetTransformCommand(*b, MakeTranslation(4.0, 0.0)));

  const auto flushResult = queue.flush();
  const auto& effective = flushResult.effectiveCommands;
  EXPECT_THAT(effective,
              ElementsAre(AllOf(CommandElementIdIs("a"), CommandTransformXIs(DoubleEq(3.0))),
                          AllOf(CommandElementIdIs("b"), CommandTransformXIs(DoubleEq(4.0)))));
}

TEST_F(CommandQueueTest, ReplaceDocumentDropsAllPriorCommands) {
  CommandQueue queue;
  queue.push(EditorCommand::SetTransformCommand(*a, MakeTranslation(1.0, 0.0)));
  queue.push(EditorCommand::SetTransformCommand(*b, MakeTranslation(2.0, 0.0)));
  queue.push(EditorCommand::ReplaceDocumentCommand("<svg/>"));

  const auto flushResult = queue.flush();
  const auto& effective = flushResult.effectiveCommands;
  EXPECT_THAT(effective, ElementsAre(AllOf(CommandKindIs(EditorCommand::Kind::ReplaceDocument),
                                           CommandBytesIs("<svg/>"))));
  EXPECT_TRUE(flushResult.hadReplaceDocument);
}

TEST_F(CommandQueueTest, CommandsAfterReplaceDocumentSurvive) {
  CommandQueue queue;
  queue.push(EditorCommand::SetTransformCommand(*a, MakeTranslation(1.0, 0.0)));
  queue.push(EditorCommand::ReplaceDocumentCommand("<svg/>"));
  queue.push(EditorCommand::SetTransformCommand(*b, MakeTranslation(5.0, 0.0)));

  const auto flushResult = queue.flush();
  const auto& effective = flushResult.effectiveCommands;
  EXPECT_THAT(effective, ElementsAre(CommandKindIs(EditorCommand::Kind::ReplaceDocument),
                                     AllOf(CommandKindIs(EditorCommand::Kind::SetTransform),
                                           CommandElementIdIs("b"))));
}

TEST_F(CommandQueueTest, MultipleReplaceDocumentKeepsOnlyLatestAndCommandsAfter) {
  CommandQueue queue;
  queue.push(EditorCommand::SetTransformCommand(*a, MakeTranslation(1.0, 0.0)));
  queue.push(EditorCommand::ReplaceDocumentCommand("first"));
  queue.push(EditorCommand::SetTransformCommand(*b, MakeTranslation(2.0, 0.0)));
  queue.push(EditorCommand::ReplaceDocumentCommand("second"));
  queue.push(EditorCommand::SetTransformCommand(*c, MakeTranslation(3.0, 0.0)));

  const auto flushResult = queue.flush();
  const auto& effective = flushResult.effectiveCommands;
  EXPECT_THAT(
      effective,
      ElementsAre(
          AllOf(CommandKindIs(EditorCommand::Kind::ReplaceDocument), CommandBytesIs("second")),
          AllOf(CommandKindIs(EditorCommand::Kind::SetTransform), CommandElementIdIs("c"))));
  EXPECT_TRUE(flushResult.hadReplaceDocument);
}

TEST_F(CommandQueueTest, ClearDropsPendingWithoutFlushing) {
  CommandQueue queue;
  queue.push(EditorCommand::SetTransformCommand(*a, MakeTranslation(1.0, 0.0)));
  queue.push(EditorCommand::SetTransformCommand(*b, MakeTranslation(2.0, 0.0)));
  EXPECT_EQ(queue.size(), 2u);

  queue.clear();
  EXPECT_TRUE(queue.empty());

  const auto flushResult = queue.flush();
  const auto& effective = flushResult.effectiveCommands;
  EXPECT_THAT(effective, IsEmpty());
}

TEST_F(CommandQueueTest, DeleteElementCommandNotCoalesced) {
  CommandQueue queue;
  queue.push(EditorCommand::SetTransformCommand(*a, MakeTranslation(1.0, 0.0)));
  queue.push(EditorCommand::DeleteElementCommand(*b));
  queue.push(EditorCommand::DeleteElementCommand(*c));

  const auto flushResult = queue.flush();
  const auto& effective = flushResult.effectiveCommands;
  EXPECT_THAT(effective, ElementsAre(CommandKindIs(EditorCommand::Kind::SetTransform),
                                     CommandKindIs(EditorCommand::Kind::DeleteElement),
                                     CommandKindIs(EditorCommand::Kind::DeleteElement)));
}

TEST_F(CommandQueueTest, InsertElementCommandNotCoalesced) {
  CommandQueue queue;
  queue.push(EditorCommand::InsertElementCommand(*a, *b));
  queue.push(EditorCommand::InsertElementCommand(*a, *c));

  const auto flushResult = queue.flush();
  const auto& effective = flushResult.effectiveCommands;
  EXPECT_THAT(effective,
              ElementsAre(AllOf(CommandKindIs(EditorCommand::Kind::InsertElement),
                                CommandParentElementIdIs("a"), CommandElementIdIs("b")),
                          AllOf(CommandKindIs(EditorCommand::Kind::InsertElement),
                                CommandParentElementIdIs("a"), CommandElementIdIs("c"))));
}

MATCHER_P2(IsSplit, position, commandIndex, "") {
  *result_listener << "is at position " << arg.position << ", command " << arg.commandIndex;
  return arg.position == position && arg.commandIndex == static_cast<std::size_t>(commandIndex);
}

TEST_F(CommandQueueTest, CommandsOnBothSidesOfASplitAreNotCoalesced) {
  CommandQueue queue;
  queue.push(EditorCommand::SetTransformCommand(*a, MakeTranslation(1.0, 0.0)));
  queue.push(EditorCommand::SetTransformCommand(*a, MakeTranslation(2.0, 0.0)));
  const std::uint64_t position = queue.split();
  EXPECT_EQ(queue.split(), position);
  queue.push(EditorCommand::SetTransformCommand(*a, MakeTranslation(3.0, 0.0)));
  queue.push(EditorCommand::SetAttributeCommand(*b, "fill", "red"));
  const std::uint64_t last = queue.split();

  const auto flushResult = queue.flush();
  EXPECT_THAT(flushResult.effectiveCommands,
              ElementsAre(CommandKindIs(EditorCommand::Kind::SetTransform),
                          CommandKindIs(EditorCommand::Kind::SetTransform),
                          CommandKindIs(EditorCommand::Kind::SetAttribute)));
  EXPECT_THAT(flushResult.splits, ElementsAre(IsSplit(position, 1), IsSplit(last, 3)));

  queue.push(EditorCommand::SetAttributeCommand(*b, "fill", "blue"));
  EXPECT_GT(queue.split(), last) << "positions go on behind a flush";
}

TEST_F(CommandQueueTest, DropFromKeepsTheCommandsInFrontOfThePosition) {
  CommandQueue queue;
  queue.push(EditorCommand::SetAttributeCommand(*a, "fill", "red"));
  ASSERT_THAT(queue.flush().effectiveCommands, testing::SizeIs(1));

  queue.push(EditorCommand::SetAttributeCommand(*a, "fill", "blue"));
  const std::uint64_t position = queue.split();
  queue.push(EditorCommand::DeleteElementCommand(*b));
  (void)queue.split();
  queue.dropFrom(position);

  const auto flushResult = queue.flush();
  EXPECT_THAT(flushResult.effectiveCommands,
              ElementsAre(CommandKindIs(EditorCommand::Kind::SetAttribute)));
  EXPECT_THAT(flushResult.splits, ElementsAre(IsSplit(position, 1)));
}

}  // namespace
}  // namespace donner::editor
