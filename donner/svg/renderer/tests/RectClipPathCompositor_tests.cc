/// @file
/// Content under a rectangular clip path with edges between pixels looks the same in the
/// compositor's cached layers and during a held drag as in a full render.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <optional>
#include <string>
#include <string_view>

#include "donner/editor/tests/BitmapGoldenCompare.h"
#include "donner/svg/SVG.h"
#include "donner/svg/SVGGraphicsElement.h"
#include "donner/svg/compositor/CompositorController.h"
#include "donner/svg/renderer/Renderer.h"
#include "donner/svg/renderer/RendererDriver.h"
#include "donner/svg/renderer/tests/RgbaTestMatchers.h"
#include "donner/svg/tests/ParserTestUtils.h"

namespace donner::svg {
namespace {

using compositor::CompositorController;
using PromoteResult = CompositorController::PromoteResult;

/// A clipped group and a plain shape, which a case promotes or moves.
constexpr std::string_view kScene = R"svg(
    <clipPath id="c"><rect x="10.25" y="9.5" width="20.5" height="20.25"/></clipPath>
    <rect width="64" height="64" fill="white"/>
    <g id="clipped" clip-path="url(#c)">
      <rect x="10.25" y="9.5" width="20.5" height="20.25" fill="blue"/>
      <circle cx="30" cy="28" r="9" fill="orange"/>
    </g>
    <rect id="plain" x="44" y="40" width="9" height="9" fill="green"/>)svg";

/// Promotes the element \p id for a drag, moves it in steps, and compares each composited frame
/// with a full render of the same document. @param id Element to drag.
void ExpectDragMatchesFullRender(std::string_view id) {
  SVGDocument document = instantiateSubtree(kScene, {}, Vector2i(64, 64));
  std::optional<SVGElement> element = document.querySelector("#" + std::string(id));
  ASSERT_THAT(element, testing::Optional(testing::_)) << "Missing #" << id;
  SVGGraphicsElement dragged = element->cast<SVGGraphicsElement>();
  const RenderViewport viewport{.size = Vector2d(64, 64)};

  Renderer renderer;
  CompositorController compositor(document, renderer);
  compositor.renderFrame(viewport);
  ASSERT_EQ(compositor.promoteEntity(dragged.entityHandle().entity()),
            PromoteResult::PromotedLayer);
  compositor.renderFrame(viewport);

  RendererDriver reference(renderer);
  for (const Vector2d& offset : {Vector2d(0, 0), Vector2d(5, 3), Vector2d(9, -4)}) {
    SCOPED_TRACE(testing::Message() << "moved by " << offset);
    dragged.setTransform(Transform2d::Translate(offset));
    compositor.renderFrame(viewport);
    const RendererBitmap composited = renderer.takeSnapshot();
    reference.draw(document);
    const RendererBitmap expected = renderer.takeSnapshot();
    EXPECT_THAT(test::CountPixelsWhere(expected, testing::Matches(test::RgbaEq(0, 0, 255, 255))),
                testing::Gt(0u))
        << "The clipped group is missing";
    EXPECT_THAT(
        test::CountPixelsWhere(expected, testing::Matches(test::RgbaEq(255, 255, 255, 255))),
        testing::Gt(0u))
        << "The background is missing";
    editor::tests::CompareBitmapToBitmap(composited, expected,
                                         "rect_clip_path_drag_" + std::string(id),
                                         editor::tests::PixelmatchIdentityParams());
  }
}

TEST(RectClipPathCompositorTests, DraggingTheClippedGroupMovesItsClip) {
  ExpectDragMatchesFullRender("clipped");
}

TEST(RectClipPathCompositorTests, DraggingAnotherShapeKeepsTheClippedGroup) {
  ExpectDragMatchesFullRender("plain");
}

}  // namespace
}  // namespace donner::svg
