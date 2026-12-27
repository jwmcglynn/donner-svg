#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <latch>
#include <optional>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "donner/base/FileOffset.h"
#include "donner/base/ParseWarningSink.h"
#include "donner/base/Utils.h"
#include "donner/base/xml/XMLDocument.h"
#include "donner/base/xml/XMLNode.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/parser/SVGParser.h"
#include "donner/svg/source/SourceView.h"

using testing::Eq;
using testing::IsEmpty;

namespace donner::svg {
namespace {

source::SourceView OpenConcurrent() {
  constexpr std::string_view kSource = R"svg(
    <svg xmlns="http://www.w3.org/2000/svg">
      <text id="t">Text</text>
    </svg>)svg";
  ParseWarningSink sink = ParseWarningSink::Disabled();
  auto parsed = source::SourceView::Open(kSource, sink);
  EXPECT_FALSE(parsed.hasError()) << parsed.error().reason;
  source::SourceView view = std::move(parsed).result();
  view.document().setThreadingMode(ThreadingMode::ConcurrentDom);
  return view;
}

xml::XMLNode TextElement(SVGDocument& document) {
  return *xml::XMLNode::TryCast(document.querySelector("#t")->unsafeEntityHandle());
}

/// The text node inside `#t`. A source edit keeps the text and CDATA nodes.
xml::XMLNode TextNodeFromSourceEdit(source::SourceView& view) {
  constexpr std::string_view kBefore = R"(<text id="t">Text</text>)";
  const std::size_t start = view.sourceText().find(kBefore);
  const source::SourceEditResult edit = view.applyEdit(source::SourceEdit{
      .start = start,
      .end = start + kBefore.size(),
      .replacement = R"(<text id="t">Text<![CDATA[more]]></text>)",
      .expectedVersion = view.sourceVersion(),
  });
  EXPECT_TRUE(edit.accepted);

  const std::optional<xml::XMLNode> node = TextElement(view.document()).firstChild();
  UTILS_RELEASE_ASSERT_MSG(node.has_value(), "The source edit kept no text node");
  EXPECT_THAT(node->type(), Eq(xml::XMLNode::Type::Data));
  return *node;
}

/// Call \p callback once on each of four threads, after all of them hold read access.
template <typename Callback>
void OnFourReaders(const SVGDocument& document, const Callback& callback) {
  std::latch allReading(4);
  std::vector<std::thread> threads;
  for (int i = 0; i < 4; ++i) {
    threads.emplace_back([&] {
      document.withReadAccess([&](auto&) {
        allReading.arrive_and_wait();
        callback();
      });
    });
  }
  for (std::thread& thread : threads) {
    thread.join();
  }
}

/// @test Several readers ask a node without attributes whether it has one.
TEST(XMLReadAccessConcurrencyTests, HasAttributeOnTextNode) {
  source::SourceView view = OpenConcurrent();
  const xml::XMLNode text = TextNodeFromSourceEdit(view);

  OnFourReaders(view.document(), [&] { EXPECT_FALSE(text.hasAttribute("id")); });
}

/// @test Several readers get an attribute of a node without attributes.
TEST(XMLReadAccessConcurrencyTests, GetAttributeOnTextNode) {
  source::SourceView view = OpenConcurrent();
  const xml::XMLNode text = TextNodeFromSourceEdit(view);

  OnFourReaders(view.document(), [&] { EXPECT_THAT(text.getAttribute("id"), Eq(std::nullopt)); });
}

/// @test Several readers list the attributes of a node without attributes.
TEST(XMLReadAccessConcurrencyTests, AttributesOfTextNode) {
  source::SourceView view = OpenConcurrent();
  const xml::XMLNode text = TextNodeFromSourceEdit(view);

  OnFourReaders(view.document(), [&] { EXPECT_THAT(text.attributes(), IsEmpty()); });
}

}  // namespace
}  // namespace donner::svg
