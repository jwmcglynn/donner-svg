/// @file
/// Paste and duplicate apply each attribute of the new elements once (#3429).

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <string>
#include <string_view>

#include "donner/editor/EditorApp.h"
#include "donner/editor/ShapeClipboardCommands.h"
#include "donner/editor/ShapeClipboardPayload.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/source/SourceView.h"
#include "donner/svg/source/tests/SourceViewTestUtils.h"

namespace donner::editor {
namespace {

using svg::source::BytesOfParsedValues;
using svg::source::CountAttributeChanges;
using svg::source::OpenView;
using testing::Each;
using testing::Eq;
using testing::Le;
using testing::Pair;

constexpr std::string_view kSource =
    "<svg xmlns=\"http://www.w3.org/2000/svg\">\n"
    "  <rect id=\"r\" class=\"a\" width=\"5\" height=\"6\" style=\"fill:red\"/>\n"
    "</svg>\n";

/// Charged bytes for the values in a file with \p text.
std::size_t BytesOfParsedValuesInFile(std::string_view text) {
  svg::source::SourceView view = OpenView(text);
  return BytesOfParsedValues(view.document());
}

TEST(InsertedElementAttributes, PasteAppliesEachOnce) {
  svg::source::SourceView view = OpenView(kSource);
  svg::SVGDocument& document = view.document();
  const auto counts = CountAttributeChanges(document);
  ShapeClipboardPayload payload;
  payload.svgFragment = "<rect id=\"p\" class=\"b\" width=\"7\" height=\"8\" style=\"fill:blue\"/>";
  payload.sourceElementIds = {"p"};

  const PasteShapesResult result = pasteShapes(document, payload, PastePlacement::InFrontNoOffset);

  ASSERT_THAT(result.error, testing::IsEmpty());
  EXPECT_THAT(*counts, Each(Pair(testing::_, Le(1))));
  EXPECT_THAT(BytesOfParsedValues(document), Eq(BytesOfParsedValuesInFile(view.sourceText())));
}

TEST(InsertedElementAttributes, DuplicateAppliesEachOnce) {
  EditorApp app;
  ASSERT_TRUE(app.loadFromString(kSource));
  svg::SVGDocument& document = app.document().document();
  const auto counts = CountAttributeChanges(document);
  app.setSelection(document.querySelector("#r"));

  ASSERT_TRUE(app.duplicateSelection());
  ASSERT_TRUE(app.flushFrame());

  ASSERT_THAT(document.querySelector("#r_copy"), testing::Ne(std::nullopt));
  EXPECT_THAT(*counts, Each(Pair(testing::_, Le(1))));
  EXPECT_THAT(BytesOfParsedValues(document),
              Eq(BytesOfParsedValuesInFile(app.document().sourceText())));
}

}  // namespace
}  // namespace donner::editor
