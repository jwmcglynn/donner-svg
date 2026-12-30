/**
 * Tests for \ref donner::svg::CursorType enum and its ostream output operator.
 */

#include "donner/svg/core/CursorType.h"

#include <gtest/gtest.h>

#include "donner/base/tests/BaseTestUtils.h"
#include "donner/svg/core/Cursor.h"
#include "donner/svg/core/PlatformCursor.h"

namespace donner::svg {

/// @test Ostream output \c operator<< for all \ref CursorType values.
TEST(CursorTypeTest, OstreamOutput) {
  EXPECT_THAT(CursorType::Auto, ToStringIs("auto"));
  EXPECT_THAT(CursorType::Default, ToStringIs("default"));
  EXPECT_THAT(CursorType::None, ToStringIs("none"));
  EXPECT_THAT(CursorType::Pointer, ToStringIs("pointer"));
  EXPECT_THAT(CursorType::Crosshair, ToStringIs("crosshair"));
  EXPECT_THAT(CursorType::Move, ToStringIs("move"));
  EXPECT_THAT(CursorType::Text, ToStringIs("text"));
  EXPECT_THAT(CursorType::Wait, ToStringIs("wait"));
  EXPECT_THAT(CursorType::Help, ToStringIs("help"));
  EXPECT_THAT(CursorType::NotAllowed, ToStringIs("not-allowed"));
  EXPECT_THAT(CursorType::Grab, ToStringIs("grab"));
  EXPECT_THAT(CursorType::Grabbing, ToStringIs("grabbing"));
  EXPECT_THAT(CursorType::NResize, ToStringIs("n-resize"));
  EXPECT_THAT(CursorType::EResize, ToStringIs("e-resize"));
  EXPECT_THAT(CursorType::SResize, ToStringIs("s-resize"));
  EXPECT_THAT(CursorType::WResize, ToStringIs("w-resize"));
  EXPECT_THAT(CursorType::NEResize, ToStringIs("ne-resize"));
  EXPECT_THAT(CursorType::NWResize, ToStringIs("nw-resize"));
  EXPECT_THAT(CursorType::SEResize, ToStringIs("se-resize"));
  EXPECT_THAT(CursorType::SWResize, ToStringIs("sw-resize"));
  EXPECT_THAT(CursorType::ColResize, ToStringIs("col-resize"));
  EXPECT_THAT(CursorType::RowResize, ToStringIs("row-resize"));
  EXPECT_THAT(CursorType::ZoomIn, ToStringIs("zoom-in"));
  EXPECT_THAT(CursorType::ZoomOut, ToStringIs("zoom-out"));
  EXPECT_THAT(CursorType::ContextMenu, ToStringIs("context-menu"));
  EXPECT_THAT(CursorType::Progress, ToStringIs("progress"));
  EXPECT_THAT(CursorType::Cell, ToStringIs("cell"));
  EXPECT_THAT(CursorType::VerticalText, ToStringIs("vertical-text"));
  EXPECT_THAT(CursorType::Alias, ToStringIs("alias"));
  EXPECT_THAT(CursorType::Copy, ToStringIs("copy"));
  EXPECT_THAT(CursorType::NoDrop, ToStringIs("no-drop"));
  EXPECT_THAT(CursorType::AllScroll, ToStringIs("all-scroll"));
  EXPECT_THAT(CursorType::EWResize, ToStringIs("ew-resize"));
  EXPECT_THAT(CursorType::NSResize, ToStringIs("ns-resize"));
  EXPECT_THAT(CursorType::NESWResize, ToStringIs("nesw-resize"));
  EXPECT_THAT(CursorType::NWSEResize, ToStringIs("nwse-resize"));
}

TEST(CursorTest, OstreamOutput) {
  Cursor cursor;
  cursor.images.push_back(CursorImage{RcString("first.cur"), Vector2d(3.0, 4.0)});
  cursor.images.push_back(CursorImage{RcString("second.cur"), std::nullopt});
  cursor.fallback = CursorType::Pointer;

  EXPECT_THAT(cursor, ToStringIs("url(first.cur) 3 4, url(second.cur), pointer"));
}

TEST(CursorTest, OstreamOutputForImageSet) {
  Cursor cursor;
  cursor.images.push_back(CursorImage{
      .hotspot = Vector2d(1.5, 2.0),
      .imageSet = {{.url = RcString("a.png")},
                   {.url = RcString("b.png"), .resolution = 2.5, .type = RcString("image/png")}}});

  EXPECT_THAT(
      cursor,
      ToStringIs("image-set(url(a.png), url(b.png) 2.5dppx type(\"image/png\")) 1.5 2, auto"));
}

TEST(PlatformCursorTest, OstreamOutput) {
  EXPECT_THAT(PlatformCursor::Arrow, ToStringIs("arrow"));
  EXPECT_THAT(PlatformCursor::Hidden, ToStringIs("hidden"));
  EXPECT_THAT(PlatformCursor::PointingHand, ToStringIs("pointing-hand"));
  EXPECT_THAT(PlatformCursor::Crosshair, ToStringIs("crosshair"));
  EXPECT_THAT(PlatformCursor::IBeam, ToStringIs("i-beam"));
  EXPECT_THAT(PlatformCursor::VerticalIBeam, ToStringIs("vertical-i-beam"));
  EXPECT_THAT(PlatformCursor::OpenHand, ToStringIs("open-hand"));
  EXPECT_THAT(PlatformCursor::ClosedHand, ToStringIs("closed-hand"));
  EXPECT_THAT(PlatformCursor::NotAllowed, ToStringIs("not-allowed"));
  EXPECT_THAT(PlatformCursor::ResizeAll, ToStringIs("resize-all"));
  EXPECT_THAT(PlatformCursor::ResizeEW, ToStringIs("resize-ew"));
  EXPECT_THAT(PlatformCursor::ResizeNS, ToStringIs("resize-ns"));
  EXPECT_THAT(PlatformCursor::ResizeNESW, ToStringIs("resize-nesw"));
  EXPECT_THAT(PlatformCursor::ResizeNWSE, ToStringIs("resize-nwse"));
  EXPECT_THAT(PlatformCursor::Help, ToStringIs("help"));
  EXPECT_THAT(PlatformCursor::Wait, ToStringIs("wait"));
  EXPECT_THAT(PlatformCursor::Progress, ToStringIs("progress"));
  EXPECT_THAT(PlatformCursor::ContextMenu, ToStringIs("context-menu"));
  EXPECT_THAT(PlatformCursor::Alias, ToStringIs("alias"));
  EXPECT_THAT(PlatformCursor::Copy, ToStringIs("copy"));
  EXPECT_THAT(PlatformCursor::ZoomIn, ToStringIs("zoom-in"));
  EXPECT_THAT(PlatformCursor::ZoomOut, ToStringIs("zoom-out"));
}

TEST(PlatformCursorTest, MapsEveryCursorType) {
  EXPECT_EQ(MapCursorTypeToPlatform(CursorType::Auto, /*overSelectableText=*/false),
            PlatformCursor::Arrow);
  EXPECT_EQ(MapCursorTypeToPlatform(CursorType::Auto, /*overSelectableText=*/true),
            PlatformCursor::IBeam);
  EXPECT_EQ(MapCursorTypeToPlatform(CursorType::Default), PlatformCursor::Arrow);
  EXPECT_EQ(MapCursorTypeToPlatform(CursorType::None), PlatformCursor::Hidden);
  EXPECT_EQ(MapCursorTypeToPlatform(CursorType::Pointer), PlatformCursor::PointingHand);
  EXPECT_EQ(MapCursorTypeToPlatform(CursorType::Crosshair), PlatformCursor::Crosshair);
  EXPECT_EQ(MapCursorTypeToPlatform(CursorType::Cell), PlatformCursor::Crosshair);
  EXPECT_EQ(MapCursorTypeToPlatform(CursorType::Move), PlatformCursor::ResizeAll);
  EXPECT_EQ(MapCursorTypeToPlatform(CursorType::AllScroll), PlatformCursor::ResizeAll);
  EXPECT_EQ(MapCursorTypeToPlatform(CursorType::Text), PlatformCursor::IBeam);
  EXPECT_EQ(MapCursorTypeToPlatform(CursorType::VerticalText), PlatformCursor::VerticalIBeam);
  EXPECT_EQ(MapCursorTypeToPlatform(CursorType::Wait), PlatformCursor::Wait);
  EXPECT_EQ(MapCursorTypeToPlatform(CursorType::Progress), PlatformCursor::Progress);
  EXPECT_EQ(MapCursorTypeToPlatform(CursorType::Help), PlatformCursor::Help);
  EXPECT_EQ(MapCursorTypeToPlatform(CursorType::NotAllowed), PlatformCursor::NotAllowed);
  EXPECT_EQ(MapCursorTypeToPlatform(CursorType::NoDrop), PlatformCursor::NotAllowed);
  EXPECT_EQ(MapCursorTypeToPlatform(CursorType::Grab), PlatformCursor::OpenHand);
  EXPECT_EQ(MapCursorTypeToPlatform(CursorType::Grabbing), PlatformCursor::ClosedHand);
  EXPECT_EQ(MapCursorTypeToPlatform(CursorType::EResize), PlatformCursor::ResizeEW);
  EXPECT_EQ(MapCursorTypeToPlatform(CursorType::WResize), PlatformCursor::ResizeEW);
  EXPECT_EQ(MapCursorTypeToPlatform(CursorType::EWResize), PlatformCursor::ResizeEW);
  EXPECT_EQ(MapCursorTypeToPlatform(CursorType::ColResize), PlatformCursor::ResizeEW);
  EXPECT_EQ(MapCursorTypeToPlatform(CursorType::NResize), PlatformCursor::ResizeNS);
  EXPECT_EQ(MapCursorTypeToPlatform(CursorType::SResize), PlatformCursor::ResizeNS);
  EXPECT_EQ(MapCursorTypeToPlatform(CursorType::NSResize), PlatformCursor::ResizeNS);
  EXPECT_EQ(MapCursorTypeToPlatform(CursorType::RowResize), PlatformCursor::ResizeNS);
  EXPECT_EQ(MapCursorTypeToPlatform(CursorType::NEResize), PlatformCursor::ResizeNESW);
  EXPECT_EQ(MapCursorTypeToPlatform(CursorType::SWResize), PlatformCursor::ResizeNESW);
  EXPECT_EQ(MapCursorTypeToPlatform(CursorType::NESWResize), PlatformCursor::ResizeNESW);
  EXPECT_EQ(MapCursorTypeToPlatform(CursorType::NWResize), PlatformCursor::ResizeNWSE);
  EXPECT_EQ(MapCursorTypeToPlatform(CursorType::SEResize), PlatformCursor::ResizeNWSE);
  EXPECT_EQ(MapCursorTypeToPlatform(CursorType::NWSEResize), PlatformCursor::ResizeNWSE);
  EXPECT_EQ(MapCursorTypeToPlatform(CursorType::ZoomIn), PlatformCursor::ZoomIn);
  EXPECT_EQ(MapCursorTypeToPlatform(CursorType::ZoomOut), PlatformCursor::ZoomOut);
  EXPECT_EQ(MapCursorTypeToPlatform(CursorType::ContextMenu), PlatformCursor::ContextMenu);
  EXPECT_EQ(MapCursorTypeToPlatform(CursorType::Alias), PlatformCursor::Alias);
  EXPECT_EQ(MapCursorTypeToPlatform(CursorType::Copy), PlatformCursor::Copy);
}

}  // namespace donner::svg
