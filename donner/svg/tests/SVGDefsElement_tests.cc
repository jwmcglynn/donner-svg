#include "donner/svg/SVGDefsElement.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "donner/svg/renderer/tests/RendererTestUtils.h"
#include "donner/svg/tests/ParserTestUtils.h"

using testing::Eq;
using testing::HasSubstr;
using testing::Ne;

namespace donner::svg {

/**
 * Test that a `<defs>` element can be created and safely cast to its base type.
 */
TEST(SVGDefsElementTests, CreateAndCast) {
  auto defs = instantiateSubtreeElementAs<SVGDefsElement>("<defs></defs>");

  // Verify that the defs element can be cast to SVGGraphicsElement (its base class)
  EXPECT_THAT(defs->tryCast<SVGGraphicsElement>(), Ne(std::nullopt));
  // And that casting to itself works.
  EXPECT_THAT(defs->tryCast<SVGDefsElement>(), Ne(std::nullopt));
}

/**
 * Verify that a `<defs>` element is not rendered directly.
 *
 * Even if a `<defs>` element contains graphics (such as a circle), nothing should be visible in the
 * final output.
 */
TEST(SVGDefsElementTests, NotRenderedDirectly) {
  // The <svg> contains only a <defs> (with a child circle); the defs should not appear.
  const AsciiImage generatedAscii = RendererTestUtils::renderToAsciiImage(R"(
    <svg width="16" height="16">
      <defs>
        <circle cx="8" cy="8" r="4" fill="black"/>
      </defs>
    </svg>
  )");

  // Expect a blank (empty) 16x16 output.
  EXPECT_TRUE(generatedAscii.matches(R"(
    ................
    ................
    ................
    ................
    ................
    ................
    ................
    ................
    ................
    ................
    ................
    ................
    ................
    ................
    ................
    ................
  )"));
}

/// A `<use>` element draws a shape in `<defs>` like the shape itself.
TEST(SVGDefsElementTests, UseElementRendersDefinition) {
  const AsciiImage used = RendererTestUtils::renderToAsciiImage(R"(
    <defs>
      <circle id="c1" cx="8" cy="8" r="4" fill="black"/>
    </defs>
    <use href="#c1" />
  )");
  const AsciiImage direct =
      RendererTestUtils::renderToAsciiImage(R"(<circle cx="8" cy="8" r="4" fill="black"/>)");

  EXPECT_THAT(direct.generated, HasSubstr("@"));
  EXPECT_THAT(used.generated, Eq(direct.generated));
}

/// One `<defs>` can have several shapes that are used separately.
TEST(SVGDefsElementTests, MultipleDefinitionsUsage) {
  const AsciiImage used = RendererTestUtils::renderToAsciiImage(R"(
    <defs>
      <rect id="r1" x="1" y="10" width="5" height="3" fill="black"/>
      <rect id="r2" x="9" y="2" width="4" height="4" fill="black"/>
    </defs>
    <use href="#r1" />
    <use href="#r2" />
  )");

  EXPECT_TRUE(used.matches(R"(
      ................
      ................
      .........@@@@...
      .........@@@@...
      .........@@@@...
      .........@@@@...
      ................
      ................
      ................
      ................
      .@@@@@..........
      .@@@@@..........
      .@@@@@..........
      ................
      ................
      ................
      )"));
}

}  // namespace donner::svg
