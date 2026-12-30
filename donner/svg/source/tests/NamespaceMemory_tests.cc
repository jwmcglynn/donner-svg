/// @file
/// Memory that edits on the canvas use for namespace declarations. A declaration can be long, so
/// there must not be a copy of it for each element.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "donner/base/DomError.h"
#include "donner/base/Expected.h"
#include "donner/base/tests/DomErrorTestUtils.h"
#include "donner/benchmarks/SvgParseAllocationTracker.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/source/SourceView.h"
#include "donner/svg/source/tests/SourceViewTestUtils.h"

namespace donner::svg::source {
namespace {

using testing::Eq;
using testing::IsEmpty;
using testing::Le;

constexpr std::size_t kElements = 200;
constexpr std::size_t kNameBytes = 20'000;

/// Space for a few copies, much less than one for each element.
constexpr std::size_t kMaximumBytes = 50 * kNameBytes;

std::string Repeated(std::string_view text) {
  std::string result;
  for (std::size_t i = 0; i < kElements; ++i) {
    result += text;
  }
  return result;
}

/// A document whose root element has the long namespace name \p attribute.
std::string WithLongName(std::string_view attribute, std::string_view content) {
  return "<s:svg xmlns:s=\"http://www.w3.org/2000/svg\" " + std::string(attribute) + "=\"" +
         std::string(kNameBytes, 'n') + "\">" + std::string(content) + "</s:svg>";
}

SVGElement Find(SVGDocument& document, std::string_view selector) {
  return document.querySelector(selector).value();
}

TEST(NamespaceMemory, AMoveDoesNotCopyTheDefaultNamespaceForEachChild) {
  const std::string children = Repeated("<s:rect/>");
  SourceView view = OpenView(
      WithLongName("xmlns", "<s:g id=\"g\">" + children + "</s:g><s:defs id=\"to\"></s:defs>"));
  SVGElement target = Find(view.document(), "#to");
  const SVGElement group = Find(view.document(), "#g");

  benchmarks::parse_allocations::Scope allocations;
  const Expected<void, DomError> result = target.appendChild(group);
  const benchmarks::parse_allocations::Snapshot bytes = allocations.stop();

  EXPECT_THAT(result, Succeeds());
  EXPECT_THAT(bytes.peakLiveBytes, Le(kMaximumBytes));
  EXPECT_THAT(view.sourceText(), Eq(WithLongName("xmlns", "<s:defs id=\"to\"><s:g id=\"g\">" +
                                                              children + "</s:g></s:defs>")));
}

TEST(NamespaceMemory, RemovedElementsShareTheNamespacesAroundThem) {
  SourceView view = OpenView(WithLongName("xmlns:n", Repeated("<s:rect n:a=\"1\"/>")));
  SVGElement root = view.document().svgElement();
  std::vector<SVGElement> removed;
  removed.reserve(kElements);

  benchmarks::parse_allocations::Scope allocations;
  while (const std::optional<SVGElement> child = root.firstChild()) {
    removed.push_back(*child);
    removed.back().remove();
  }
  const benchmarks::parse_allocations::Snapshot bytes = allocations.stop();

  EXPECT_THAT(removed.size(), Eq(kElements));
  EXPECT_THAT(bytes.liveBytes, Le(kMaximumBytes));
  EXPECT_THAT(view.sourceText(), Eq(WithLongName("xmlns:n", "")));

  // The text of an element comes back as it was.
  for (const SVGElement& element : removed) {
    EXPECT_THAT(root.appendChild(element), Succeeds());
  }
  EXPECT_THAT(view.sourceText(), Eq(WithLongName("xmlns:n", Repeated("<s:rect n:a=\"1\"/>"))));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

}  // namespace
}  // namespace donner::svg::source
