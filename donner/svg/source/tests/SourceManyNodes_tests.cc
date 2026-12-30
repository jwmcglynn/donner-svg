/// @file
/// Edits of a document with more nodes than the default limit allows.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <string>

#include "donner/base/tests/DomErrorTestUtils.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/source/SourceView.h"
#include "donner/svg/source/tests/SourceViewTestUtils.h"

namespace donner::svg::source {
namespace {

TEST(RaisedLimits, AllowMoreNodesThanTheDefault) {
  SourceView::Options options;
  options.parseOptions.maximumTreeNodes += 800;
  SourceView view = OpenView(InSvg("<g id=\"g\"/>"), options);
  std::string leaves;
  for (std::size_t i = 0; i < SourceView::Options().parseOptions.maximumTreeNodes; ++i) {
    leaves += "<a/>";
  }
  EXPECT_THAT(ApplyToPane(view, {"<g id=\"g\"/>", "<g id=\"g\">" + leaves + "</g>"}), IsAccepted());
  const SVGElement child = SVGElement::CreateElement(view.document(), "g").value();
  EXPECT_THAT(view.document().querySelector("#g")->appendChild(child), Succeeds());
}

}  // namespace
}  // namespace donner::svg::source
