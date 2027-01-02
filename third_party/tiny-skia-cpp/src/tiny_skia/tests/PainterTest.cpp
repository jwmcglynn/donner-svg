#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <optional>
#include <string_view>
#include <vector>

#include "tiny_skia/Color.h"
#include "tiny_skia/Geom.h"
#include "tiny_skia/LinearPathBudget.h"
#include "tiny_skia/Mask.h"
#include "tiny_skia/Painter.h"
#include "tiny_skia/Path.h"
#include "tiny_skia/PathBuilder.h"
#include "tiny_skia/Pixmap.h"
#include "tiny_skia/Stroker.h"
#include "tiny_skia/pipeline/Pipeline.h"
#include "tiny_skia/shaders/Pattern.h"
#include "tiny_skia/shaders/Shaders.h"

namespace {

using tiny_skia::BlendMode;
using tiny_skia::Color;
using tiny_skia::ColorSpace;
using tiny_skia::FillRule;
using tiny_skia::FilterQuality;
using tiny_skia::LineCap;
using tiny_skia::LineJoin;
using tiny_skia::Mask;
using tiny_skia::MutablePixmapView;
using tiny_skia::Paint;
using tiny_skia::Path;
using tiny_skia::PathBuilder;
using tiny_skia::PathVerb;
using tiny_skia::Pixmap;
using tiny_skia::PixmapPaint;
using tiny_skia::PixmapView;
using tiny_skia::Point;
using tiny_skia::PremultipliedColorU8;
using tiny_skia::Rect;
using tiny_skia::ScreenIntRect;
using tiny_skia::SpreadMode;
using tiny_skia::Stroke;
using tiny_skia::StrokeDash;
using tiny_skia::Transform;
using tiny_skia::detail::DrawTiler;

// ---- Paint tests ----

TEST(PaintTest, DefaultPaint) {
  Paint paint;
  EXPECT_TRUE(paint.isSolidColor());
  EXPECT_EQ(paint.blendMode, BlendMode::SourceOver);
  EXPECT_TRUE(paint.antiAlias);
  EXPECT_EQ(paint.colorspace, ColorSpace::Linear);
  EXPECT_FALSE(paint.forceHqPipeline);
}

TEST(PaintTest, SetColor) {
  Paint paint;
  paint.setColor(Color::white);
  EXPECT_TRUE(paint.isSolidColor());
  const auto& c = std::get<Color>(paint.shader);
  EXPECT_FLOAT_EQ(c.red(), 1.0f);
  EXPECT_FLOAT_EQ(c.green(), 1.0f);
  EXPECT_FLOAT_EQ(c.blue(), 1.0f);
  EXPECT_FLOAT_EQ(c.alpha(), 1.0f);
}

TEST(PaintTest, SetColorRgba8) {
  Paint paint;
  paint.setColorRgba8(128, 64, 32, 255);
  EXPECT_TRUE(paint.isSolidColor());
}

TEST(PaintTest, IsSolidColorFalseForGradient) {
  auto stops = std::vector<tiny_skia::GradientStop>{
      tiny_skia::GradientStop::create(0.0f, Color::black),
      tiny_skia::GradientStop::create(1.0f, Color::white),
  };
  auto result = tiny_skia::LinearGradient::create(Point::fromXY(0, 0), Point::fromXY(100, 0),
                                                  std::move(stops), tiny_skia::SpreadMode::Pad,
                                                  Transform::identity());
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(std::holds_alternative<tiny_skia::LinearGradient>(*result));

  Paint paint;
  paint.shader = std::get<tiny_skia::LinearGradient>(std::move(*result));
  EXPECT_FALSE(paint.isSolidColor());
}

// ---- DrawTiler tests ----

TEST(DrawTilerTest, SmallPixmapDoesNotRequireTiling) {
  EXPECT_FALSE(DrawTiler::required(100, 500));
  EXPECT_FALSE(DrawTiler::create(100, 500).has_value());
}

TEST(DrawTilerTest, LargePixmapRequiresTiling) {
  EXPECT_TRUE(DrawTiler::required(10000, 500));
  EXPECT_TRUE(DrawTiler::create(10000, 500).has_value());
}

TEST(DrawTilerTest, HorizontalTiling) {
  constexpr auto kMax = DrawTiler::kMaxDimensions;
  auto tiler = DrawTiler::create(10000, 500);
  ASSERT_TRUE(tiler.has_value());

  auto t1 = tiler->next();
  ASSERT_TRUE(t1.has_value());
  EXPECT_EQ(t1->x(), 0u);
  EXPECT_EQ(t1->y(), 0u);
  EXPECT_EQ(t1->width(), kMax);
  EXPECT_EQ(t1->height(), 500u);

  auto t2 = tiler->next();
  ASSERT_TRUE(t2.has_value());
  EXPECT_EQ(t2->x(), kMax);
  EXPECT_EQ(t2->y(), 0u);
  EXPECT_EQ(t2->width(), 10000 - kMax);
  EXPECT_EQ(t2->height(), 500u);

  EXPECT_FALSE(tiler->next().has_value());
}

TEST(DrawTilerTest, VerticalTiling) {
  constexpr auto kMax = DrawTiler::kMaxDimensions;
  auto tiler = DrawTiler::create(500, 10000);
  ASSERT_TRUE(tiler.has_value());

  auto t1 = tiler->next();
  ASSERT_TRUE(t1.has_value());
  EXPECT_EQ(t1->x(), 0u);
  EXPECT_EQ(t1->y(), 0u);
  EXPECT_EQ(t1->width(), 500u);
  EXPECT_EQ(t1->height(), kMax);

  auto t2 = tiler->next();
  ASSERT_TRUE(t2.has_value());
  EXPECT_EQ(t2->x(), 0u);
  EXPECT_EQ(t2->y(), kMax);
  EXPECT_EQ(t2->width(), 500u);
  EXPECT_EQ(t2->height(), 10000 - kMax);

  EXPECT_FALSE(tiler->next().has_value());
}

TEST(DrawTilerTest, RectTiling) {
  constexpr auto kMax = DrawTiler::kMaxDimensions;
  auto tiler = DrawTiler::create(10000, 10000);
  ASSERT_TRUE(tiler.has_value());

  // Row 1.
  auto t1 = tiler->next();
  ASSERT_TRUE(t1.has_value());
  EXPECT_EQ(t1->x(), 0u);
  EXPECT_EQ(t1->y(), 0u);
  EXPECT_EQ(t1->width(), kMax);
  EXPECT_EQ(t1->height(), kMax);

  auto t2 = tiler->next();
  ASSERT_TRUE(t2.has_value());
  EXPECT_EQ(t2->x(), kMax);
  EXPECT_EQ(t2->y(), 0u);
  EXPECT_EQ(t2->width(), 10000 - kMax);
  EXPECT_EQ(t2->height(), kMax);

  // Row 2.
  auto t3 = tiler->next();
  ASSERT_TRUE(t3.has_value());
  EXPECT_EQ(t3->x(), 0u);
  EXPECT_EQ(t3->y(), kMax);
  EXPECT_EQ(t3->width(), kMax);
  EXPECT_EQ(t3->height(), 10000 - kMax);

  auto t4 = tiler->next();
  ASSERT_TRUE(t4.has_value());
  EXPECT_EQ(t4->x(), kMax);
  EXPECT_EQ(t4->y(), kMax);
  EXPECT_EQ(t4->width(), 10000 - kMax);
  EXPECT_EQ(t4->height(), 10000 - kMax);

  EXPECT_FALSE(tiler->next().has_value());
}

// ---- isTooBigForMath tests ----

TEST(PainterHelpersTest, IsTooBigForMathSmallPath) {
  auto path = tiny_skia::Path::fromRect(*Rect::fromLTRB(0.0f, 0.0f, 100.0f, 100.0f));
  EXPECT_FALSE(tiny_skia::detail::isTooBigForMath(path));
}

TEST(PainterHelpersTest, IsTooBigForMathHugePath) {
  const float big = std::numeric_limits<float>::max() * 0.5f;
  auto path = tiny_skia::Path::fromRect(*Rect::fromLTRB(-big, -big, big, big));
  EXPECT_TRUE(tiny_skia::detail::isTooBigForMath(path));
}

// ---- treatAsHairline tests ----

TEST(PainterHelpersTest, TreatAsHairlineZeroWidth) {
  Paint paint;
  auto result = tiny_skia::detail::treatAsHairline(paint, 0.0f, Transform::identity());
  ASSERT_TRUE(result.has_value());
  EXPECT_FLOAT_EQ(*result, 1.0f);
}

TEST(PainterHelpersTest, TreatAsHairlineNotAntiAliased) {
  Paint paint;
  paint.antiAlias = false;
  auto result = tiny_skia::detail::treatAsHairline(paint, 0.5f, Transform::identity());
  EXPECT_FALSE(result.has_value());
}

TEST(PainterHelpersTest, TreatAsHairlineThinStroke) {
  Paint paint;
  paint.antiAlias = true;
  auto result = tiny_skia::detail::treatAsHairline(paint, 0.5f, Transform::identity());
  ASSERT_TRUE(result.has_value());
  // fastLen(0.5, 0) = 0.5, fastLen(0, 0.5) = 0.5, ave = 0.5
  EXPECT_FLOAT_EQ(*result, 0.5f);
}

TEST(PainterHelpersTest, TreatAsHairlineThickStroke) {
  Paint paint;
  paint.antiAlias = true;
  auto result = tiny_skia::detail::treatAsHairline(paint, 5.0f, Transform::identity());
  EXPECT_FALSE(result.has_value());
}

// ---- Transform::mapPoints tests ----

TEST(TransformTest, MapPointsIdentity) {
  Point pts[2] = {Point::fromXY(10.0f, 20.0f), Point::fromXY(30.0f, 40.0f)};
  Transform::identity().mapPoints(pts);
  EXPECT_FLOAT_EQ(pts[0].x, 10.0f);
  EXPECT_FLOAT_EQ(pts[0].y, 20.0f);
  EXPECT_FLOAT_EQ(pts[1].x, 30.0f);
  EXPECT_FLOAT_EQ(pts[1].y, 40.0f);
}

TEST(TransformTest, MapPointsTranslate) {
  Point pts[2] = {Point::fromXY(0.0f, 0.0f), Point::fromXY(1.0f, 1.0f)};
  Transform::fromTranslate(10.0f, 20.0f).mapPoints(pts);
  EXPECT_FLOAT_EQ(pts[0].x, 10.0f);
  EXPECT_FLOAT_EQ(pts[0].y, 20.0f);
  EXPECT_FLOAT_EQ(pts[1].x, 11.0f);
  EXPECT_FLOAT_EQ(pts[1].y, 21.0f);
}

TEST(TransformTest, MapPointsScale) {
  Point pts[1] = {Point::fromXY(3.0f, 4.0f)};
  Transform::fromScale(2.0f, 3.0f).mapPoints(pts);
  EXPECT_FLOAT_EQ(pts[0].x, 6.0f);
  EXPECT_FLOAT_EQ(pts[0].y, 12.0f);
}

// ---- Path::fromRect tests ----

TEST(PathHelperTest, PathFromRect) {
  auto rect = Rect::fromLTRB(10.0f, 20.0f, 30.0f, 40.0f);
  ASSERT_TRUE(rect.has_value());
  auto path = tiny_skia::Path::fromRect(*rect);
  EXPECT_EQ(path.verbs().size(), 5u);
  EXPECT_EQ(path.points().size(), 4u);

  auto bounds = path.bounds();
  EXPECT_FLOAT_EQ(bounds.left(), 10.0f);
  EXPECT_FLOAT_EQ(bounds.top(), 20.0f);
  EXPECT_FLOAT_EQ(bounds.right(), 30.0f);
  EXPECT_FLOAT_EQ(bounds.bottom(), 40.0f);
}

// ---- Path::transform tests ----

TEST(PathTest, TransformIdentityNoChange) {
  auto path = tiny_skia::Path::fromRect(*Rect::fromLTRB(0.0f, 0.0f, 10.0f, 10.0f));
  auto result = path.transform(Transform::identity());
  ASSERT_TRUE(result.has_value());
  EXPECT_FLOAT_EQ(result->bounds().left(), 0.0f);
  EXPECT_FLOAT_EQ(result->bounds().right(), 10.0f);
}

TEST(PathTest, TransformTranslate) {
  auto path = tiny_skia::Path::fromRect(*Rect::fromLTRB(0.0f, 0.0f, 10.0f, 10.0f));
  auto result = path.transform(Transform::fromTranslate(5.0f, 10.0f));
  ASSERT_TRUE(result.has_value());
  EXPECT_FLOAT_EQ(result->bounds().left(), 5.0f);
  EXPECT_FLOAT_EQ(result->bounds().top(), 10.0f);
  EXPECT_FLOAT_EQ(result->bounds().right(), 15.0f);
  EXPECT_FLOAT_EQ(result->bounds().bottom(), 20.0f);
}

// ---- Rect::width/height tests ----

TEST(RectTest, WidthHeight) {
  auto r = Rect::fromLTRB(10.0f, 20.0f, 50.0f, 60.0f);
  ASSERT_TRUE(r.has_value());
  EXPECT_FLOAT_EQ(r->width(), 40.0f);
  EXPECT_FLOAT_EQ(r->height(), 40.0f);
}

// ---- IntSize::toIntRect/toRect tests ----

TEST(IntSizeTest, ToIntRect) {
  auto s = tiny_skia::IntSize::fromWH(100, 200);
  ASSERT_TRUE(s.has_value());
  auto r = s->toIntRect(5, 10);
  ASSERT_TRUE(r.has_value());
  EXPECT_EQ(r->x(), 5);
  EXPECT_EQ(r->y(), 10);
  EXPECT_EQ(r->width(), 100u);
  EXPECT_EQ(r->height(), 200u);
}

TEST(IntSizeTest, ToRect) {
  auto s = tiny_skia::IntSize::fromWH(100, 200);
  ASSERT_TRUE(s.has_value());
  auto r = s->toRect();
  EXPECT_FLOAT_EQ(r.left(), 0.0f);
  EXPECT_FLOAT_EQ(r.top(), 0.0f);
  EXPECT_FLOAT_EQ(r.right(), 100.0f);
  EXPECT_FLOAT_EQ(r.bottom(), 200.0f);
}

// ---- fillRect integration tests ----

TEST(FillRectTest, SolidColorFill) {
  auto pixmap = Pixmap::fromSize(10, 10);
  ASSERT_TRUE(pixmap.has_value());
  pixmap->fill(Color::fromRgba8(0, 0, 0, 255));

  auto mut = pixmap->mutableView();
  auto rect = Rect::fromLTRB(2.0f, 2.0f, 8.0f, 8.0f);
  ASSERT_TRUE(rect.has_value());

  Paint paint;
  paint.setColor(Color::fromRgba8(255, 0, 0, 255));
  paint.antiAlias = false;

  tiny_skia::Painter::fillRect(mut, *rect, paint, Transform::identity());

  // Check center pixel is red.
  auto pixel = pixmap->pixel(5, 5);
  ASSERT_TRUE(pixel.has_value());
  EXPECT_EQ(pixel->red(), 255u);
  EXPECT_EQ(pixel->green(), 0u);
  EXPECT_EQ(pixel->blue(), 0u);
  EXPECT_EQ(pixel->alpha(), 255u);

  // Check corner pixel (outside rect) is black.
  auto corner = pixmap->pixel(0, 0);
  ASSERT_TRUE(corner.has_value());
  EXPECT_EQ(corner->red(), 0u);
  EXPECT_EQ(corner->green(), 0u);
  EXPECT_EQ(corner->blue(), 0u);
}

TEST(FillRectTest, WithTransformDelegatesToFillPath) {
  auto pixmap = Pixmap::fromSize(10, 10);
  ASSERT_TRUE(pixmap.has_value());
  pixmap->fill(Color::fromRgba8(0, 0, 0, 255));

  auto mut = pixmap->mutableView();
  auto rect = Rect::fromLTRB(0.0f, 0.0f, 5.0f, 5.0f);
  ASSERT_TRUE(rect.has_value());

  Paint paint;
  paint.setColor(Color::fromRgba8(0, 255, 0, 255));
  paint.antiAlias = false;

  // Translate by (3, 3) - should put the rectangle at (3,3)-(8,8).
  tiny_skia::Painter::fillRect(mut, *rect, paint, Transform::fromTranslate(3.0f, 3.0f));

  // Pixel at (5,5) should be green.
  auto pixel = pixmap->pixel(5, 5);
  ASSERT_TRUE(pixel.has_value());
  EXPECT_EQ(pixel->red(), 0u);
  EXPECT_EQ(pixel->green(), 255u);

  // Pixel at (1,1) should still be black.
  auto corner = pixmap->pixel(1, 1);
  ASSERT_TRUE(corner.has_value());
  EXPECT_EQ(corner->green(), 0u);
}

// ---- fillPath integration tests ----

TEST(FillPathTest, SimpleRectanglePath) {
  auto pixmap = Pixmap::fromSize(10, 10);
  ASSERT_TRUE(pixmap.has_value());
  pixmap->fill(Color::fromRgba8(0, 0, 0, 255));

  auto mut = pixmap->mutableView();
  auto path = tiny_skia::Path::fromRect(*Rect::fromLTRB(1.0f, 1.0f, 9.0f, 9.0f));

  Paint paint;
  paint.setColor(Color::fromRgba8(0, 0, 255, 255));
  paint.antiAlias = false;

  tiny_skia::Painter::fillPath(mut, path, paint, FillRule::Winding, Transform::identity());

  // Center should be blue.
  auto pixel = pixmap->pixel(5, 5);
  ASSERT_TRUE(pixel.has_value());
  EXPECT_EQ(pixel->blue(), 255u);
  EXPECT_EQ(pixel->red(), 0u);
}

TEST(FillPathTest, EmptyPathIsNoOp) {
  auto pixmap = Pixmap::fromSize(10, 10);
  ASSERT_TRUE(pixmap.has_value());
  pixmap->fill(Color::fromRgba8(128, 128, 128, 255));

  auto mut = pixmap->mutableView();
  // Empty line (zero height).
  auto path = tiny_skia::Path::fromRect(*Rect::fromLTRB(0.0f, 5.0f, 10.0f, 5.0f));

  Paint paint;
  paint.setColor(Color::fromRgba8(255, 0, 0, 255));
  paint.antiAlias = false;

  tiny_skia::Painter::fillPath(mut, path, paint, FillRule::Winding, Transform::identity());

  // Should still be gray.
  auto pixel = pixmap->pixel(5, 5);
  ASSERT_TRUE(pixel.has_value());
  EXPECT_EQ(pixel->red(), 128u);
}

TEST(FillPathTest, WithTransform) {
  auto pixmap = Pixmap::fromSize(20, 20);
  ASSERT_TRUE(pixmap.has_value());
  pixmap->fill(Color::fromRgba8(0, 0, 0, 255));

  auto mut = pixmap->mutableView();
  auto path = tiny_skia::Path::fromRect(*Rect::fromLTRB(0.0f, 0.0f, 5.0f, 5.0f));

  Paint paint;
  paint.setColor(Color::fromRgba8(255, 255, 0, 255));
  paint.antiAlias = false;

  // Scale 2x.
  tiny_skia::Painter::fillPath(mut, path, paint, FillRule::Winding, Transform::fromScale(2.0f, 2.0f));

  // Pixel at (5,5) should be yellow (inside 2x-scaled rect: 0-10).
  auto pixel = pixmap->pixel(5, 5);
  ASSERT_TRUE(pixel.has_value());
  EXPECT_EQ(pixel->red(), 255u);
  EXPECT_EQ(pixel->green(), 255u);

  // Pixel at (15,15) should still be black (outside).
  auto outer = pixmap->pixel(15, 15);
  ASSERT_TRUE(outer.has_value());
  EXPECT_EQ(outer->red(), 0u);
}

// ---- drawPixmap integration test ----

TEST(DrawPixmapTest, DrawOntoPixmapDoesNotCrash) {
  // Smoke test: drawPixmap should run without crashing.
  // Note: Correct pixel values require the Gather pipeline stage to be
  // implemented (currently a stub in Highp.cpp/Lowp.cpp). This test verifies
  // the orchestration code is wired correctly.
  auto src = Pixmap::fromSize(4, 4);
  ASSERT_TRUE(src.has_value());
  src->fill(Color::fromRgba8(255, 0, 0, 255));

  auto dst = Pixmap::fromSize(10, 10);
  ASSERT_TRUE(dst.has_value());
  dst->fill(Color::fromRgba8(0, 0, 0, 255));

  auto mut = dst->mutableView();
  PixmapPaint ppaint;
  ppaint.opacity = 1.0f;
  ppaint.blendMode = BlendMode::Source;

  // Should not crash.
  tiny_skia::Painter::drawPixmap(mut, 3, 3, src->view(), ppaint, Transform::identity());

  // Pixel outside the drawn area should be unchanged.
  auto corner = dst->pixel(0, 0);
  ASSERT_TRUE(corner.has_value());
  EXPECT_EQ(corner->red(), 0u);
  EXPECT_EQ(corner->alpha(), 255u);
}

// ---- applyMask test ----

TEST(ApplyMaskTest, MaskMasksOutContent) {
  auto pixmap = Pixmap::fromSize(4, 4);
  ASSERT_TRUE(pixmap.has_value());
  pixmap->fill(Color::fromRgba8(255, 0, 0, 255));

  // Create a mask that is all-zero (transparent).
  auto mask = Mask::fromSize(4, 4);
  ASSERT_TRUE(mask.has_value());

  auto mut = pixmap->mutableView();
  tiny_skia::Painter::applyMask(mut, *mask);

  // All pixels should be transparent (masked out).
  auto pixel = pixmap->pixel(2, 2);
  ASSERT_TRUE(pixel.has_value());
  EXPECT_EQ(pixel->alpha(), 0u);
}

TEST(ApplyMaskTest, MismatchedSizeIsNoOp) {
  auto pixmap = Pixmap::fromSize(4, 4);
  ASSERT_TRUE(pixmap.has_value());
  pixmap->fill(Color::fromRgba8(255, 0, 0, 255));

  auto mask = Mask::fromSize(8, 8);
  ASSERT_TRUE(mask.has_value());

  auto mut = pixmap->mutableView();
  tiny_skia::Painter::applyMask(mut, *mask);

  // Should be unchanged - still red.
  auto pixel = pixmap->pixel(2, 2);
  ASSERT_TRUE(pixel.has_value());
  EXPECT_EQ(pixel->red(), 255u);
  EXPECT_EQ(pixel->alpha(), 255u);
}

TEST(StrokePathTest, AxisAlignedMiterRectangleUsesExactRingCoverage) {
  auto pixmap = Pixmap::fromSize(32, 32);
  ASSERT_TRUE(pixmap);
  auto dst = pixmap->mutableView();
  const auto rect = Rect::fromXYWH(1.0f, 1.0f, 18.0f, 10.0f);
  ASSERT_TRUE(rect);
  const auto path = Path::fromRect(*rect);
  Paint paint;
  paint.setColorRgba8(255, 0, 0, 255);

  // In device space the outer top and left edges are at 0.625. The inner top is at 1.875.
  tiny_skia::Painter::strokePath(dst, path, paint, Stroke{}, Transform::fromScale(1.25f, 1.25f));
  EXPECT_NEAR(pixmap->pixel(8, 0)->alpha(), 96, 1);
  EXPECT_NEAR(pixmap->pixel(8, 1)->alpha(), 223, 1);
  EXPECT_NEAR(pixmap->pixel(0, 0)->alpha(), 36, 1);
  EXPECT_EQ(pixmap->pixel(8, 3)->alpha(), 0u);
}

TEST(StrokePathTest, AxisAlignedRectangleAppliesClipAndBlendOnce) {
  auto pixmap = Pixmap::fromSize(32, 32);
  auto mask = Mask::fromSize(32, 32);
  ASSERT_TRUE(pixmap);
  ASSERT_TRUE(mask);
  auto dst = pixmap->mutableView();
  std::fill(mask->data().begin(), mask->data().end(), 128u);
  mask->data()[32 + 8] = 0;
  const auto rect = Rect::fromXYWH(1.0f, 1.0f, 18.0f, 10.0f);
  ASSERT_TRUE(rect);
  const auto path = Path::fromRect(*rect);
  Paint paint;
  paint.setColorRgba8(255, 0, 0, 128);
  paint.blendMode = BlendMode::Source;

  tiny_skia::Painter::strokePath(dst, path, paint, Stroke{}, Transform::fromScale(1.25f, 1.25f),
                                 &*mask);
  EXPECT_NEAR(pixmap->pixel(8, 0)->alpha(), 24, 1);
  EXPECT_NEAR(pixmap->pixel(0, 0)->alpha(), 9, 1);
  EXPECT_EQ(pixmap->pixel(8, 1)->alpha(), 0u);
  EXPECT_EQ(pixmap->pixel(8, 3)->alpha(), 0u);
}

TEST(StrokePathTest, AxisAlignedRectangleRecognizesReverseTraversalAndClipsOffscreen) {
  auto pixmap = Pixmap::fromSize(32, 32);
  ASSERT_TRUE(pixmap);
  PathBuilder builder;
  builder.moveTo(19.0f, 11.0f);
  builder.lineTo(19.0f, 1.0f);
  builder.lineTo(1.0f, 1.0f);
  builder.lineTo(1.0f, 11.0f);
  builder.close();
  const auto rect = builder.finish();
  ASSERT_TRUE(rect);

  Paint paint;
  paint.setColorRgba8(255, 0, 0, 255);
  const auto transform = Transform::fromRow(1.25f, 0.0f, 0.0f, 1.25f, -1.0f, -1.0f);
  auto dst = pixmap->mutableView();
  tiny_skia::Painter::strokePath(dst, *rect, paint, Stroke{}, transform);
  // The clipped pixel at the corner contains the full outer rectangle and 1/64 of its hole.
  EXPECT_NEAR(pixmap->pixel(0, 0)->alpha(), 251, 1);
  EXPECT_NEAR(pixmap->pixel(8, 0)->alpha(), 223, 1);
  EXPECT_EQ(pixmap->pixel(8, 2)->alpha(), 0u);
}

TEST(StrokePathTest, AxisAlignedRectangleCompositesOverAnExistingDestination) {
  auto pixmap = Pixmap::fromSize(32, 32);
  ASSERT_TRUE(pixmap);
  pixmap->fill(Color::fromRgba8(0, 0, 255, 255));
  const auto rect = Rect::fromXYWH(1.0f, 1.0f, 18.0f, 10.0f);
  ASSERT_TRUE(rect);
  const auto path = Path::fromRect(*rect);
  const auto transform = Transform::fromScale(1.25f, 1.25f);
  auto dst = pixmap->mutableView();
  Paint paint;
  paint.setColorRgba8(255, 0, 0, 128);

  tiny_skia::Painter::strokePath(dst, path, paint, Stroke{}, transform);
  const auto blended = pixmap->pixel(8, 0);
  ASSERT_TRUE(blended);
  EXPECT_NEAR(blended->red(), 48, 1);
  EXPECT_NEAR(blended->blue(), 207, 1);
  EXPECT_EQ(blended->alpha(), 255u);

  paint.setColorRgba8(0, 0, 0, 0);
  paint.blendMode = BlendMode::Source;
  tiny_skia::Painter::strokePath(dst, path, paint, Stroke{}, transform);
  EXPECT_NEAR(pixmap->pixel(8, 0)->alpha(), 159, 1);
  EXPECT_EQ(pixmap->pixel(8, 3)->alpha(), 255u);
}

TEST(StrokePathTest, AxisAlignedRectangleSupportsSubpixelWidthOnOneAxis) {
  auto pixmap = Pixmap::fromSize(64, 24);
  ASSERT_TRUE(pixmap);
  const auto rect = Rect::fromXYWH(1.0f, 4.5f, 2.0f, 12.0f);
  ASSERT_TRUE(rect);
  Paint paint;
  paint.setColorRgba8(255, 0, 0, 255);
  Stroke stroke;
  stroke.width = 0.125f;
  auto dst = pixmap->mutableView();

  // The other axis has a two-pixel stroke, so the existing hairline rule does not apply.
  tiny_skia::Painter::strokePath(dst, Path::fromRect(*rect), paint, stroke,
                                 Transform::fromScale(16.0f, 1.0f));
  EXPECT_NEAR(pixmap->pixel(26, 4)->alpha(), 32, 1);
  EXPECT_EQ(pixmap->pixel(15, 8)->alpha(), 255u);
  EXPECT_EQ(pixmap->pixel(26, 8)->alpha(), 0u);
}

TEST(StrokePathTest, AxisAlignedRectanglePreservesHairlineAndReflectedFallbacks) {
  auto pixmap = Pixmap::fromSize(32, 32);
  ASSERT_TRUE(pixmap);
  const auto rect = Rect::fromXYWH(1.0f, 1.0f, 18.0f, 10.0f);
  ASSERT_TRUE(rect);
  Paint paint;
  paint.setColorRgba8(255, 0, 0, 255);
  const auto path = Path::fromRect(*rect);
  auto dst = pixmap->mutableView();
  const auto reflected = Transform::fromRow(-1.25f, 0.0f, 0.0f, 1.25f, 25.0f, 0.0f);
  tiny_skia::Painter::strokePath(dst, path, paint, Stroke{}, reflected);
  EXPECT_EQ(pixmap->pixel(8, 0)->alpha(), 64u);
  EXPECT_EQ(pixmap->pixel(8, 1)->alpha(), 255u);

  auto hairline = Pixmap::fromSize(32, 32);
  ASSERT_TRUE(hairline);
  auto hairlineDst = hairline->mutableView();
  Stroke stroke;
  stroke.width = 0.125f;
  tiny_skia::Painter::strokePath(hairlineDst, path, paint, stroke);
  EXPECT_EQ(hairline->pixel(8, 3)->alpha(), 0u);
  EXPECT_LT(hairline->pixel(8, 0)->alpha(), 32u);
  EXPECT_GT(hairline->pixel(8, 1)->alpha(), 0u);
}

TEST(StrokePathTest, AxisAlignedRectangleHonorsBudgetAndSkipsOffscreenRing) {
  auto pixmap = Pixmap::fromSize(32, 32);
  ASSERT_TRUE(pixmap);
  const auto huge = Rect::fromXYWH(-1000000.0f, -1000000.0f, 2000000.0f, 2000000.0f);
  const auto visible = Rect::fromXYWH(1.0f, 1.0f, 18.0f, 10.0f);
  ASSERT_TRUE(huge);
  ASSERT_TRUE(visible);
  Paint paint;
  paint.setColorRgba8(255, 0, 0, 255);
  Stroke stroke;
  stroke.width = 2.0f;
  auto dst = pixmap->mutableView();
  tiny_skia::Painter::strokePath(dst, Path::fromRect(*huge), paint, stroke);
  tiny_skia::StrokeLimits limit{.maxOutlinePoints = 1};
  tiny_skia::Painter::strokePath(dst, Path::fromRect(*visible), paint, stroke,
                                 Transform::identity(), nullptr, nullptr, &limit);
  EXPECT_TRUE(limit.exceeded);
  EXPECT_THAT(pixmap->data(), testing::Each(0u));
}

// ---- strokeHairline test ----

TEST(StrokeHairlineTest, BasicStroke) {
  auto pixmap = Pixmap::fromSize(10, 10);
  ASSERT_TRUE(pixmap.has_value());
  pixmap->fill(Color::fromRgba8(0, 0, 0, 255));

  // A simple horizontal line path.
  PathBuilder builder;
  builder.moveTo(1.0f, 5.0f);
  builder.lineTo(9.0f, 5.0f);
  auto path = builder.finish();
  ASSERT_TRUE(path.has_value());

  Paint paint;
  paint.setColor(Color::fromRgba8(255, 0, 0, 255));
  paint.antiAlias = false;

  Stroke stroke;
  stroke.width = 1.0f;
  stroke.lineCap = LineCap::Butt;

  auto mut = pixmap->mutableView();
  tiny_skia::Painter::strokePath(mut, *path, paint, stroke);

  // The hairline should have drawn on row 5.
  auto pixel = pixmap->pixel(5, 5);
  ASSERT_TRUE(pixel.has_value());
  EXPECT_EQ(pixel->red(), 255u);
}

// ---- Blend mode tests ----

TEST(FillRectTest, DestinationBlendModeIsNoOp) {
  auto pixmap = Pixmap::fromSize(4, 4);
  ASSERT_TRUE(pixmap.has_value());
  pixmap->fill(Color::fromRgba8(100, 100, 100, 255));

  auto mut = pixmap->mutableView();
  auto rect = Rect::fromLTRB(0.0f, 0.0f, 4.0f, 4.0f);
  ASSERT_TRUE(rect.has_value());

  Paint paint;
  paint.setColor(Color::fromRgba8(255, 0, 0, 255));
  paint.blendMode = BlendMode::Destination;
  paint.antiAlias = false;

  tiny_skia::Painter::fillRect(mut, *rect, paint, Transform::identity());

  // Should be unchanged (Destination blend is a no-op).
  auto pixel = pixmap->pixel(2, 2);
  ASSERT_TRUE(pixel.has_value());
  EXPECT_EQ(pixel->red(), 100u);
}

TEST(FillRectTest, ClearBlendMode) {
  auto pixmap = Pixmap::fromSize(4, 4);
  ASSERT_TRUE(pixmap.has_value());
  pixmap->fill(Color::fromRgba8(255, 0, 0, 255));

  auto mut = pixmap->mutableView();
  auto rect = Rect::fromLTRB(0.0f, 0.0f, 4.0f, 4.0f);
  ASSERT_TRUE(rect.has_value());

  Paint paint;
  paint.setColor(Color::fromRgba8(0, 0, 0, 0));
  paint.blendMode = BlendMode::Clear;
  paint.antiAlias = false;

  tiny_skia::Painter::fillRect(mut, *rect, paint, Transform::identity());

  // Should be transparent.
  auto pixel = pixmap->pixel(2, 2);
  ASSERT_TRUE(pixel.has_value());
  EXPECT_EQ(pixel->alpha(), 0u);
}

}  // namespace

// ---- Empty destination tests (Donner addition) ----

// A surface that could not be allocated is an empty pixmap. Rectangle, path, stroke and hairline
// fills and pixmap draws into it must do nothing: its size has no valid clip rectangle to build.
TEST(PainterEmptyDestinationTest, DrawsIntoAnEmptyPixmapDoNothing) {
  Pixmap empty;
  ASSERT_TRUE(empty.size().isEmpty());
  auto dst = empty.mutableView();
  Paint paint;
  paint.setColor(Color::fromRgba8(255, 0, 0, 255));
  const auto rect = Rect::fromLTRB(0.0f, 0.0f, 8.0f, 8.0f);
  ASSERT_TRUE(rect.has_value());
  const auto path = tiny_skia::Path::fromRect(*rect);

  for (const bool antiAlias : {false, true}) {
    paint.antiAlias = antiAlias;
    tiny_skia::Painter::fillRect(dst, *rect, paint, Transform::identity());
    tiny_skia::Painter::fillPath(dst, path, paint, FillRule::Winding, Transform::identity());
    tiny_skia::Painter::strokePath(dst, path, paint, Stroke{}, Transform::identity());
    Stroke wide;
    wide.width = 3.0f;
    tiny_skia::Painter::strokePath(dst, path, paint, wide, Transform::identity());
  }

  auto src = Pixmap::fromSize(4, 4);
  ASSERT_TRUE(src.has_value());
  src->fill(Color::fromRgba8(0, 0, 255, 255));
  PixmapPaint ppaint;
  tiny_skia::Painter::drawPixmap(dst, 0, 0, src->view(), ppaint, Transform::identity());
  tiny_skia::Painter::drawPixmap(dst, 1, 1, src->view(), ppaint,
                                 Transform::fromScale(2.0f, 2.0f));
  EXPECT_TRUE(empty.size().isEmpty());
}

TEST(PainterTest, SmallAntialiasedPathCoverageIsIndependentOfSurfaceSize) {
  // Draw the same small antialiased stroked diagonal line at the same position on a surface
  // within AdditiveBlitter's small-path threshold (24x16) and on a larger surface (48x32).
  PathBuilder pb;
  pb.moveTo(4.5f, 9.0f);
  pb.lineTo(15.75f, 14.0f);
  auto path = pb.finish();
  ASSERT_THAT(path, ::testing::Optional(::testing::_));

  Paint paint;
  paint.setColorRgba8(255, 0, 0, 255);
  paint.antiAlias = true;

  Stroke stroke;
  stroke.width = 1.25f;

  auto smallPixmap = Pixmap::fromSize(24, 16);
  auto largePixmap = Pixmap::fromSize(48, 32);
  ASSERT_THAT(smallPixmap, ::testing::Optional(::testing::_));
  ASSERT_THAT(largePixmap, ::testing::Optional(::testing::_));

  auto smallView = smallPixmap->mutableView();
  auto largeView = largePixmap->mutableView();
  tiny_skia::Painter::strokePath(smallView, *path, paint, stroke, Transform::identity());
  tiny_skia::Painter::strokePath(largeView, *path, paint, stroke, Transform::identity());

  for (std::uint32_t y = 0; y < 16; ++y) {
    for (std::uint32_t x = 0; x < 24; ++x) {
      const auto smallPixel = smallPixmap->pixel(x, y);
      const auto largePixel = largePixmap->pixel(x, y);
      ASSERT_THAT(smallPixel, ::testing::Optional(::testing::_));
      ASSERT_THAT(largePixel, ::testing::Optional(::testing::_));
      EXPECT_EQ(*smallPixel, *largePixel) << "mismatch at (" << x << ", " << y << ")";
    }
  }
}

TEST(PainterTest, TightEndBendCubicPreservesRoundOuterBend) {
  const Point tightBend[4] = {
      Point::fromXY(175.0f, 15.0f),
      Point::fromXY(175.0f, 30.0f),
      Point::fromXY(175.1f, 175.0f),
      Point::fromXY(175.0f, 175.0f),
  };
  EXPECT_FALSE(tiny_skia::cubicInLine(tightBend));

  // Near-linear resvg line-as-curve cases and collinear hairpins stay on the linear path.
  const Point lineAsCurve1[4] = {
      Point::fromXY(20.0f, 160.0f),
      Point::fromXY(20.0001f, 160.0f),
      Point::fromXY(160.0f, 20.0f),
      Point::fromXY(160.0001f, 20.0f),
  };
  const Point lineAsCurve2[4] = {
      Point::fromXY(20.0f, 160.0f),
      Point::fromXY(20.1f, 160.0f),
      Point::fromXY(160.0f, 20.0f),
      Point::fromXY(160.1f, 20.0f),
  };
  const Point collinearHairpin[4] = {
      Point::fromXY(0.0f, 0.0f),
      Point::fromXY(100.0f, 0.0f),
      Point::fromXY(100.0f, 0.0f),
      Point::fromXY(50.0f, 0.0f),
  };
  EXPECT_TRUE(tiny_skia::cubicInLine(lineAsCurve1));
  EXPECT_TRUE(tiny_skia::cubicInLine(lineAsCurve2));
  EXPECT_TRUE(tiny_skia::cubicInLine(collinearHairpin));

  PathBuilder pb;
  pb.moveTo(175.0f, 15.0f);
  pb.cubicTo(175.0f, 30.0f, 175.1f, 175.0f, 175.0f, 175.0f);
  pb.lineTo(15.0f, 175.0f);
  auto path = pb.finish();
  ASSERT_THAT(path, ::testing::Optional(::testing::_));

  Paint paint;
  paint.setColorRgba8(0, 128, 0, 255);
  paint.antiAlias = true;

  Stroke stroke;
  stroke.width = 20.0f;
  stroke.lineJoin = LineJoin::Bevel;

  auto pixmap = Pixmap::fromSize(200, 200);
  ASSERT_THAT(pixmap, ::testing::Optional(::testing::_));
  auto view = pixmap->mutableView();
  tiny_skia::Painter::strokePath(view, *path, paint, stroke, Transform::identity());

  // At 45 degrees outside (175, 175), distance sqrt(36 + 36) ~= 8.49 is inside the radius-10
  // round bend and outside the radius-7.07 bevel cut.
  const auto cornerPixel = pixmap->pixel(181, 181);
  ASSERT_THAT(cornerPixel, ::testing::Optional(::testing::_));
  EXPECT_GT(cornerPixel->alpha(), 200u);
}

TEST(PainterTest, SquareCapDoesNotBendFirstCurveWhenPathEndsWithLine) {
  PathBuilder pb;
  pb.moveTo(22.0f, 70.0f);
  pb.quadTo(22.0f, 30.0f, 50.0f, 30.0f);
  pb.lineTo(72.0f, 45.0f);
  auto path = pb.finish();
  ASSERT_THAT(path, ::testing::Optional(::testing::_));

  Paint paint;
  paint.setColorRgba8(0, 0, 0, 255);
  paint.antiAlias = true;

  Stroke buttStroke;
  buttStroke.width = 10.0f;
  buttStroke.lineCap = LineCap::Butt;
  buttStroke.lineJoin = LineJoin::Round;

  Stroke squareStroke = buttStroke;
  squareStroke.lineCap = LineCap::Square;

  auto buttPixmap = Pixmap::fromSize(96, 96);
  auto squarePixmap = Pixmap::fromSize(96, 96);
  ASSERT_THAT(buttPixmap, ::testing::Optional(::testing::_));
  ASSERT_THAT(squarePixmap, ::testing::Optional(::testing::_));

  auto buttView = buttPixmap->mutableView();
  auto squareView = squarePixmap->mutableView();
  tiny_skia::Painter::strokePath(buttView, *path, paint, buttStroke, Transform::identity());
  tiny_skia::Painter::strokePath(squareView, *path, paint, squareStroke, Transform::identity());

  // Along the curve away from both end caps, square and butt caps must produce matching edges
  // (allowing tiny AAA sub-row rounding <= 8/255 from the different vertical bounds; before the
  // fix, 38 pixels differed by > 64/255 and 15 pixels by > 128/255).
  int maxAlphaDiff = 0;
  std::uint32_t worstX = 0;
  std::uint32_t worstY = 0;
  for (std::uint32_t y = 20; y <= 62; ++y) {
    for (std::uint32_t x = 15; x <= 50; ++x) {
      const auto buttPixel = buttPixmap->pixel(x, y);
      const auto squarePixel = squarePixmap->pixel(x, y);
      ASSERT_THAT(buttPixel, ::testing::Optional(::testing::_));
      ASSERT_THAT(squarePixel, ::testing::Optional(::testing::_));
      const int diff = std::abs(static_cast<int>(squarePixel->alpha()) -
                                static_cast<int>(buttPixel->alpha()));
      if (diff > maxAlphaDiff) {
        maxAlphaDiff = diff;
        worstX = x;
        worstY = y;
      }
    }
  }
  EXPECT_LE(maxAlphaDiff, 8) << "worst alpha mismatch at (" << worstX << ", " << worstY << ")";
  for (const auto [px, py] : std::array<std::pair<std::uint32_t, std::uint32_t>, 3>{
           {{25, 42}, {33, 35}, {42, 30}}}) {
    const auto buttPixel = buttPixmap->pixel(px, py);
    const auto squarePixel = squarePixmap->pixel(px, py);
    ASSERT_THAT(buttPixel, ::testing::Optional(::testing::_));
    ASSERT_THAT(squarePixel, ::testing::Optional(::testing::_));
    EXPECT_NEAR(squarePixel->alpha(), buttPixel->alpha(), 8)
        << "curve probe at (" << px << ", " << py << ")";
  }
}

TEST(PainterTest, SquareCapDoesNotBendLastCurveFollowedByZeroLengthLine) {
  PathBuilder withoutZero;
  withoutZero.moveTo(72.0f, 45.0f);
  withoutZero.lineTo(50.0f, 30.0f);
  withoutZero.quadTo(22.0f, 30.0f, 22.0f, 70.0f);
  auto pathWithoutZero = withoutZero.finish();
  ASSERT_THAT(pathWithoutZero, ::testing::Optional(::testing::_));

  PathBuilder withZero;
  withZero.moveTo(72.0f, 45.0f);
  withZero.lineTo(50.0f, 30.0f);
  withZero.quadTo(22.0f, 30.0f, 22.0f, 70.0f);
  withZero.lineTo(22.0f, 70.0f);
  auto pathWithZero = withZero.finish();
  ASSERT_THAT(pathWithZero, ::testing::Optional(::testing::_));

  Paint paint;
  paint.setColorRgba8(0, 0, 0, 255);
  paint.antiAlias = true;

  Stroke stroke;
  stroke.width = 10.0f;
  stroke.lineCap = LineCap::Square;
  stroke.lineJoin = LineJoin::Round;

  auto expectedPixmap = Pixmap::fromSize(96, 96);
  auto actualPixmap = Pixmap::fromSize(96, 96);
  ASSERT_THAT(expectedPixmap, ::testing::Optional(::testing::_));
  ASSERT_THAT(actualPixmap, ::testing::Optional(::testing::_));

  auto expectedView = expectedPixmap->mutableView();
  auto actualView = actualPixmap->mutableView();
  tiny_skia::Painter::strokePath(expectedView, *pathWithoutZero, paint, stroke,
                                 Transform::identity());
  tiny_skia::Painter::strokePath(actualView, *pathWithZero, paint, stroke, Transform::identity());

  EXPECT_THAT(actualPixmap->data(), ::testing::ElementsAreArray(expectedPixmap->data()));
}

TEST(PainterTest, DashedZeroLengthSubpathDrawsCapsWhenCoveredByDash) {
  const auto renderDot = [](bool closed, std::optional<StrokeDash> dash, LineCap cap) {
    PathBuilder pb;
    pb.moveTo(100.0f, 100.0f);
    if (closed) {
      pb.close();
    } else {
      pb.lineTo(100.0f, 100.0f);
    }
    auto path = pb.finish();
    EXPECT_THAT(path, ::testing::Optional(::testing::_));

    Paint paint;
    paint.setColorRgba8(0, 0, 0, 255);
    paint.antiAlias = true;

    Stroke stroke;
    stroke.width = 20.0f;
    stroke.lineCap = cap;
    stroke.dash = std::move(dash);

    auto pixmap = Pixmap::fromSize(200, 200);
    auto view = pixmap->mutableView();
    if (path.has_value()) {
      tiny_skia::Painter::strokePath(view, *path, paint, stroke, Transform::identity());
    }
    return pixmap->pixel(100, 100)->alpha();
  };

  const auto dashCovered = StrokeDash::create({1.0f, 1.0f}, 0.0f);
  const auto dashGap = StrokeDash::create({1.0f, 1.0f}, 1.5f);
  const auto dashZeroOn = StrokeDash::create({0.0f, 5.0f}, 0.0f);
  ASSERT_THAT(dashCovered, ::testing::Optional(::testing::_));
  ASSERT_THAT(dashGap, ::testing::Optional(::testing::_));
  ASSERT_THAT(dashZeroOn, ::testing::Optional(::testing::_));

  EXPECT_EQ(renderDot(/*closed=*/false, *dashCovered, LineCap::Round), 255u);
  EXPECT_EQ(renderDot(/*closed=*/false, *dashGap, LineCap::Round), 0u);
  EXPECT_EQ(renderDot(/*closed=*/false, *dashZeroOn, LineCap::Round), 255u);
  EXPECT_EQ(renderDot(/*closed=*/true, *dashCovered, LineCap::Round), 255u);
  EXPECT_EQ(renderDot(/*closed=*/true, *dashGap, LineCap::Round), 0u);
  EXPECT_EQ(renderDot(/*closed=*/false, *dashCovered, LineCap::Butt), 0u);
}

// SVG 2 section 13.5.7: for a point, the end of a dash belongs to the dash, and the end of a gap to
// the gap.
TEST(PainterTest, DashedPointHasTheEntryThatEndsAtItsOffset) {
  struct TestCase {
    std::vector<float> dashes;
    float offset;
    bool hasDot;
  };
  const std::vector<TestCase> testCases = {
      {{1.0f, 1.0f}, 1.0f, true},
      {{1.0f, 1.0f}, 2.0f, true},
      {{1.0f, 1.0f}, 1.001f, false},
      {{1.0f, 1.0f}, -1.0f, true},
      {{1.0f, 2.0f, 3.0f, 4.0f}, 1.0f, true},
      {{1.0f, 2.0f, 3.0f, 4.0f}, 3.0f, false},
      {{1.0f, 2.0f, 3.0f, 4.0f}, 3.001f, true},
      {{1.0f, 2.0f, 3.0f, 4.0f}, 6.0f, true},
      {{1.0f, 2.0f, 3.0f, 4.0f}, 10.0f, true},
      {{5.0f, 5.0f, 0.0f, 5.0f}, 10.0f, false},
      {{0.0f, 5.0f}, 5.0f, true},
      // The ends are not exact in floats.
      {{0.1f, 0.1f}, 0.7f, true},
      {{0.1f, 0.1f}, 0.6f, true},
      // A long entry does not blur the ends of short ones, or places near its own end.
      {{1.0f, 1e9f}, 100.0f, false},
      {{1.0f, 1e9f}, -100.0f, false},
  };
  for (const TestCase& testCase : testCases) {
    SCOPED_TRACE(::testing::Message() << "dashes " << ::testing::PrintToString(testCase.dashes)
                                      << ", offset " << testCase.offset);
    PathBuilder builder;
    builder.moveTo(16.0f, 16.0f);
    builder.close();
    const auto path = builder.finish();
    ASSERT_THAT(path, ::testing::Optional(::testing::_));

    Paint paint;
    paint.setColorRgba8(0, 0, 0, 255);
    Stroke stroke;
    stroke.width = 10.0f;
    stroke.lineCap = LineCap::Square;
    stroke.dash = StrokeDash::create(testCase.dashes, testCase.offset);
    ASSERT_THAT(stroke.dash, ::testing::Optional(::testing::_));

    auto pixmap = Pixmap::fromSize(32, 32);
    auto view = pixmap->mutableView();
    tiny_skia::Painter::strokePath(view, *path, paint, stroke, Transform::identity());
    EXPECT_EQ(pixmap->pixel(16, 16)->alpha(), testCase.hasDot ? 255u : 0u);
  }
}

TEST(PainterTest, ZeroLengthSubpathSquareCapFollowsPathDirectionality) {
  const auto render = [](const Path& path) {
    Paint paint;
    paint.setColorRgba8(0, 0, 0, 255);
    paint.antiAlias = true;

    Stroke stroke;
    stroke.width = 20.0f;
    stroke.lineCap = LineCap::Square;

    auto pixmap = Pixmap::fromSize(200, 200);
    auto view = pixmap->mutableView();
    tiny_skia::Painter::strokePath(view, path, paint, stroke, Transform::identity());
    return std::move(*pixmap);
  };

  // Preceding diagonal subpath orients the following closed zero-length subpath by 45 degrees.
  {
    PathBuilder pb;
    pb.moveTo(20.0f, 20.0f);
    pb.lineTo(40.0f, 40.0f);
    pb.moveTo(100.0f, 100.0f);
    pb.close();
    auto path = pb.finish();
    ASSERT_THAT(path, ::testing::Optional(::testing::_));
    const Pixmap pixmap = render(*path);
    EXPECT_EQ(pixmap.pixel(112, 100)->alpha(), 255u);
    EXPECT_EQ(pixmap.pixel(109, 109)->alpha(), 0u);
  }

  // Following diagonal subpath orients a leading zero-length subpath by 45 degrees.
  {
    PathBuilder pb;
    pb.moveTo(100.0f, 100.0f);
    pb.close();
    pb.moveTo(20.0f, 20.0f);
    pb.lineTo(40.0f, 40.0f);
    auto path = pb.finish();
    ASSERT_THAT(path, ::testing::Optional(::testing::_));
    const Pixmap pixmap = render(*path);
    EXPECT_EQ(pixmap.pixel(112, 100)->alpha(), 255u);
    EXPECT_EQ(pixmap.pixel(109, 109)->alpha(), 0u);
  }

  // Path with only zero-length subpaths falls back to the positive x-axis (axis-aligned square).
  {
    PathBuilder pb;
    pb.moveTo(100.0f, 100.0f);
    pb.close();
    auto path = pb.finish();
    ASSERT_THAT(path, ::testing::Optional(::testing::_));
    const Pixmap pixmap = render(*path);
    EXPECT_EQ(pixmap.pixel(109, 109)->alpha(), 255u);
    EXPECT_EQ(pixmap.pixel(112, 100)->alpha(), 0u);
  }
}

// A dash without a length has square caps that are turned with the path, on lines and on curves.
TEST(PainterTest, SquareDotsAreTurnedWithTheirPath) {
  const auto render = [](PathBuilder& builder) {
    Paint paint;
    paint.setColorRgba8(0, 0, 0, 255);
    paint.antiAlias = true;
    Stroke stroke;
    stroke.width = 20.0f;
    stroke.lineCap = LineCap::Square;
    stroke.dash = StrokeDash::create({0.0f, 1000.0f}, 0.0f);

    const auto path = builder.finish();
    EXPECT_THAT(path, ::testing::Optional(::testing::_));
    auto pixmap = Pixmap::fromSize(200, 200);
    auto view = pixmap->mutableView();
    if (path.has_value()) {
      tiny_skia::Painter::strokePath(view, *path, paint, stroke, Transform::identity());
    }
    return std::move(*pixmap);
  };
  // Each path starts at (100, 100) in the direction (1, 1).
  PathBuilder line;
  line.moveTo(100.0f, 100.0f);
  line.lineTo(140.0f, 140.0f);
  PathBuilder quad;
  quad.moveTo(100.0f, 100.0f);
  quad.quadTo(140.0f, 140.0f, 180.0f, 100.0f);
  PathBuilder cubic;
  cubic.moveTo(100.0f, 100.0f);
  cubic.cubicTo(140.0f, 140.0f, 180.0f, 140.0f, 180.0f, 100.0f);
  // The line before has another direction.
  PathBuilder afterAnotherLine;
  afterAnotherLine.moveTo(20.0f, 20.0f);
  afterAnotherLine.lineTo(60.0f, 20.0f);
  afterAnotherLine.moveTo(100.0f, 100.0f);
  afterAnotherLine.lineTo(140.0f, 140.0f);

  for (auto& [label, builder] : std::initializer_list<std::pair<const char*, PathBuilder&>>{
           {"line", line}, {"quad", quad}, {"cubic", cubic}, {"two lines", afterAnotherLine}}) {
    SCOPED_TRACE(label);
    const Pixmap pixmap = render(builder);
    EXPECT_EQ(pixmap.pixel(100, 100)->alpha(), 255u);
    EXPECT_EQ(pixmap.pixel(112, 100)->alpha(), 255u) << "a corner of the turned square";
    EXPECT_EQ(pixmap.pixel(108, 108)->alpha(), 0u) << "outside of the turned square";
  }
}

TEST(PainterTest, WideStrokeOfSmallCircleAndEllipseHasNoHole) {
  const auto render = [](const Path& path, float strokeWidth) {
    Paint paint;
    paint.setColorRgba8(0, 0, 0, 255);
    paint.antiAlias = true;

    Stroke stroke;
    stroke.width = strokeWidth;
    stroke.lineJoin = LineJoin::Round;

    auto pixmap = Pixmap::fromSize(64, 64);
    EXPECT_THAT(pixmap, ::testing::Optional(::testing::_));
    auto view = pixmap->mutableView();
    tiny_skia::Painter::strokePath(view, path, paint, stroke, Transform::identity());
    return std::move(*pixmap);
  };

  const auto appendCubicEllipse = [](PathBuilder& pb, float cx, float cy, float rx, float ry,
                                     bool ccw) {
    constexpr float kKappa = 0.5522847498307936f;
    if (!ccw) {
      pb.moveTo(cx + rx, cy);
      pb.cubicTo(cx + rx, cy + kKappa * ry, cx + kKappa * rx, cy + ry, cx, cy + ry);
      pb.cubicTo(cx - kKappa * rx, cy + ry, cx - rx, cy + kKappa * ry, cx - rx, cy);
      pb.cubicTo(cx - rx, cy - kKappa * ry, cx - kKappa * rx, cy - ry, cx, cy - ry);
      pb.cubicTo(cx + kKappa * rx, cy - ry, cx + rx, cy - kKappa * ry, cx + rx, cy);
    } else {
      pb.moveTo(cx + rx, cy);
      pb.cubicTo(cx + rx, cy - kKappa * ry, cx + kKappa * rx, cy - ry, cx, cy - ry);
      pb.cubicTo(cx - kKappa * rx, cy - ry, cx - rx, cy - kKappa * ry, cx - rx, cy);
      pb.cubicTo(cx - rx, cy + kKappa * ry, cx - kKappa * rx, cy + ry, cx, cy + ry);
      pb.cubicTo(cx + kKappa * rx, cy + ry, cx + rx, cy + kKappa * ry, cx + rx, cy);
    }
    pb.close();
  };

  const auto expectSolidDisc = [](const Pixmap& pixmap) {
    for (const auto [px, py] : std::array<std::pair<std::uint32_t, std::uint32_t>, 5>{
             {{32, 32}, {20, 32}, {44, 32}, {32, 20}, {32, 44}}}) {
      const auto pixel = pixmap.pixel(px, py);
      ASSERT_THAT(pixel, ::testing::Optional(::testing::_));
      EXPECT_EQ(pixel->alpha(), 255u) << "expected solid fill at (" << px << ", " << py << ")";
    }
    for (const auto [px, py] : std::array<std::pair<std::uint32_t, std::uint32_t>, 5>{
             {{54, 32}, {15, 15}, {48, 15}, {48, 48}, {15, 48}}}) {
      const auto pixel = pixmap.pixel(px, py);
      ASSERT_THAT(pixel, ::testing::Optional(::testing::_));
      EXPECT_EQ(pixel->alpha(), 0u) << "expected empty pixel at (" << px << ", " << py << ")";
    }
  };

  // Conic-based circle from Path::fromCircle (r = 1, stroke-width = 40).
  {
    SCOPED_TRACE("conic circle (32, 32) r=1");
    const auto conicCircle = Path::fromCircle(32.0f, 32.0f, 1.0f);
    ASSERT_THAT(conicCircle, ::testing::Optional(::testing::_));
    expectSolidDisc(render(*conicCircle, 40.0f));
  }

  // Cubic-approximated CW and CCW circles (r = 1, stroke-width = 40).
  for (const bool ccw : {false, true}) {
    SCOPED_TRACE(ccw ? "CCW cubic circle" : "CW cubic circle");
    PathBuilder pb;
    appendCubicEllipse(pb, 32.0f, 32.0f, 1.0f, 1.0f, ccw);
    const auto path = pb.finish();
    ASSERT_THAT(path, ::testing::Optional(::testing::_));
    expectSolidDisc(render(*path, 40.0f));
  }

  // Cubic-approximated small ellipse (rx = 1, ry = 0.5, stroke-width = 40).
  {
    SCOPED_TRACE("small ellipse (32, 32) rx=1 ry=0.5");
    PathBuilder pb;
    appendCubicEllipse(pb, 32.0f, 32.0f, 1.0f, 0.5f, false);
    const auto path = pb.finish();
    ASSERT_THAT(path, ::testing::Optional(::testing::_));
    expectSolidDisc(render(*path, 40.0f));
  }

  // Skinny ellipse whose minor extent is smaller than stroke width.
  {
    PathBuilder pb;
    appendCubicEllipse(pb, 32.0f, 32.0f, 10.0f, 1.0f, false);
    const auto path = pb.finish();
    ASSERT_THAT(path, ::testing::Optional(::testing::_));
    const Pixmap pixmap = render(*path, 40.0f);
    for (const auto [px, py] : std::array<std::pair<std::uint32_t, std::uint32_t>, 3>{
             {{32, 32}, {32, 20}, {32, 44}}}) {
      const auto pixel = pixmap.pixel(px, py);
      ASSERT_THAT(pixel, ::testing::Optional(::testing::_));
      EXPECT_EQ(pixel->alpha(), 255u);
    }
  }

  // Overlapping CW and CCW small circles must keep positive winding so they do not cancel.
  {
    PathBuilder pb;
    appendCubicEllipse(pb, 28.0f, 32.0f, 1.0f, 1.0f, false);
    appendCubicEllipse(pb, 36.0f, 32.0f, 1.0f, 1.0f, true);
    const auto path = pb.finish();
    ASSERT_THAT(path, ::testing::Optional(::testing::_));
    const Pixmap pixmap = render(*path, 40.0f);
    const auto center = pixmap.pixel(32, 32);
    ASSERT_THAT(center, ::testing::Optional(::testing::_));
    EXPECT_EQ(center->alpha(), 255u);
  }

  // When stroke-width / 2 < r, the interior hole must be preserved.
  {
    const auto largeCircle = Path::fromCircle(32.0f, 32.0f, 21.0f);
    ASSERT_THAT(largeCircle, ::testing::Optional(::testing::_));
    const Pixmap pixmap = render(*largeCircle, 30.0f);
    const auto center = pixmap.pixel(32, 32);
    const auto ring = pixmap.pixel(12, 32);
    ASSERT_THAT(center, ::testing::Optional(::testing::_));
    ASSERT_THAT(ring, ::testing::Optional(::testing::_));
    EXPECT_EQ(center->alpha(), 0u);
    EXPECT_EQ(ring->alpha(), 255u);
  }
}

TEST(PainterTest, LargeCoordinateReflexPolygonKeepsStrokeBoundary) {
  constexpr float kOffset = 10000000.0f;
  PathBuilder pb;
  pb.moveTo(44.0f + kOffset, 56.0f + kOffset);
  pb.lineTo(44.0f + kOffset, 49.0f + kOffset);
  pb.lineTo(82.0f + kOffset, 45.0f + kOffset);
  pb.lineTo(82.0f + kOffset, 42.0f + kOffset);
  pb.lineTo(76.0f + kOffset, 41.0f + kOffset);
  pb.close();
  const auto path = pb.finish();
  ASSERT_THAT(path, ::testing::Optional(::testing::_));

  Paint paint;
  paint.setColorRgba8(0, 0, 0, 255);
  paint.antiAlias = true;

  Stroke stroke;
  stroke.width = 20.0f;
  stroke.lineJoin = LineJoin::Round;

  auto pixmap = Pixmap::fromSize(100, 100);
  ASSERT_THAT(pixmap, ::testing::Optional(::testing::_));
  auto view = pixmap->mutableView();
  tiny_skia::Painter::strokePath(view, *path, paint, stroke,
                                 Transform::fromTranslate(-kOffset, -kOffset));

  const auto pixel = pixmap->pixel(73, 34);
  ASSERT_THAT(pixel, ::testing::Optional(::testing::_));
  EXPECT_EQ(pixel->alpha(), 255u);
}

// ---- Lost paths (Donner addition) ----

namespace {

constexpr float kInfinity = std::numeric_limits<float>::infinity();
constexpr float kNaN = std::numeric_limits<float>::quiet_NaN();

Path boxPath(float left, float top, float right, float bottom) {
  PathBuilder pb;
  pb.moveTo(left, top);
  pb.lineTo(right, top);
  pb.lineTo(right, bottom);
  pb.lineTo(left, bottom);
  pb.close();
  return pb.finish().value();
}

Path linePath(Point start, Point end) {
  PathBuilder pb;
  pb.moveTo(start.x, start.y);
  pb.lineTo(end.x, end.y);
  return pb.finish().value();
}

}  // namespace

TEST(LostPathTest, FillCountsOnlyPathsThatCoverTheDestinationAndCannotBeDrawn) {
  struct Case {
    std::string_view label;
    Path path;
    Transform transform = Transform::identity();
    bool lost = false;
  };
  const Case cases[] = {
      {.label = "ordinary", .path = boxPath(2.0f, 2.0f, 8.0f, 8.0f)},
      {.label = "large", .path = boxPath(-1e8f, -1e8f, 1e8f, 1e8f)},
      {.label = "past integers", .path = boxPath(-1e12f, -1e12f, 1e12f, 1e12f), .lost = true},
      {.label = "past the curve math", .path = boxPath(-1.0f, -1.0f, 3e38f, 3e38f), .lost = true},
      {.label = "infinite",
       .path = boxPath(-kInfinity, -kInfinity, kInfinity, kInfinity),
       .lost = true},
      {.label = "not a number", .path = boxPath(0.0f, 0.0f, 8.0f, kNaN), .lost = true},
      {.label = "past float after the transform",
       .path = boxPath(-1e30f, -1e30f, 1e30f, 1e30f),
       .transform = Transform::fromScale(1e30f, 1e30f),
       .lost = true},
      {.label = "past integers after the transform",
       .path = boxPath(-1.0f, -1.0f, 1.0f, 1.0f),
       .transform = Transform::fromScale(1e12f, 1e12f),
       .lost = true},
      {.label = "outside", .path = boxPath(1e12f, 1e12f, 2e12f, 2e12f)},
      {.label = "infinite outside", .path = boxPath(-kInfinity, -8.0f, -1e12f, 8.0f)},
      {.label = "no area", .path = boxPath(-1e12f, 4.0f, 1e12f, 4.0f)},
  };
  for (const Case& c : cases) {
    SCOPED_TRACE(c.label);
    std::uint64_t lost = 0;
    tiny_skia::LinearPathBudget budget;
    budget.countLostPathsIn(&lost);
    auto pixmap = Pixmap::fromSize(10, 10);
    ASSERT_THAT(pixmap, ::testing::Optional(::testing::_));
    auto view = pixmap->mutableView(&budget);
    Paint paint;
    paint.setColorRgba8(255, 0, 0, 255);

    tiny_skia::Painter::fillPath(view, c.path, paint, FillRule::Winding, c.transform);
    EXPECT_EQ(lost, c.lost ? 1u : 0u);

    auto mask = Mask::fromSize(10, 10);
    ASSERT_THAT(mask, ::testing::Optional(::testing::_));
    mask->fillPath(c.path, FillRule::Winding, /*antiAlias=*/true, c.transform, &budget);
    EXPECT_EQ(lost, c.lost ? 2u : 0u);
  }
}

TEST(LostPathTest, RectangleWithoutAntialiasingIsCounted) {
  std::uint64_t lost = 0;
  tiny_skia::LinearPathBudget budget;
  budget.countLostPathsIn(&lost);
  auto pixmap = Pixmap::fromSize(10, 10);
  ASSERT_THAT(pixmap, ::testing::Optional(::testing::_));
  auto view = pixmap->mutableView(&budget);
  const auto rect = Rect::fromLTRB(-1e12f, -1e12f, 1e12f, 1e12f);
  ASSERT_THAT(rect, ::testing::Optional(::testing::_));
  Paint paint;
  paint.setColorRgba8(255, 0, 0, 255);

  tiny_skia::Painter::fillRect(view, *rect, paint);
  EXPECT_EQ(lost, 0u) << "antialiased rectangles are cut to the destination";
  EXPECT_EQ(pixmap->pixel(5, 5)->alpha(), 255u);

  paint.antiAlias = false;
  tiny_skia::Painter::fillRect(view, *rect, paint);
  EXPECT_EQ(lost, 1u);
}

TEST(LostPathTest, StrokeCountsOutlinesAndHairlinesThatCannotBeDrawn) {
  struct Case {
    std::string_view label;
    Path path;
    float width;
    bool lost;
  };
  const Case cases[] = {
      {"ordinary", linePath({0.0f, 5.0f}, {10.0f, 5.0f}), 4.0f, false},
      {"wide", linePath({0.0f, 5.0f}, {10.0f, 5.0f}), 1e12f, true},
      {"long hairline", linePath({-1e12f, 5.0f}, {1e12f, 5.0f}), 1.0f, true},
      {"long hairline outside", linePath({-1e12f, 50.0f}, {1e12f, 50.0f}), 1.0f, false},
  };
  for (const Case& c : cases) {
    SCOPED_TRACE(c.label);
    std::uint64_t lost = 0;
    tiny_skia::LinearPathBudget budget;
    budget.countLostPathsIn(&lost);
    auto pixmap = Pixmap::fromSize(10, 10);
    ASSERT_THAT(pixmap, ::testing::Optional(::testing::_));
    auto view = pixmap->mutableView(&budget);
    Paint paint;
    paint.setColorRgba8(255, 0, 0, 255);
    Stroke stroke;
    stroke.width = c.width;

    tiny_skia::Painter::strokePath(view, c.path, paint, stroke);
    EXPECT_EQ(lost, c.lost ? 1u : 0u);
  }
}

TEST(LostPathTest, StrokeOfAPathPastFloatIsCounted) {
  const auto lines = [](Point from, Point to, bool afterShortLine) {
    PathBuilder pb;
    if (afterShortLine) {
      pb.moveTo(0.0f, -50.0f);
      pb.lineTo(5.0f, -50.0f);
    }
    pb.moveTo(from.x, from.y);
    pb.lineTo(to.x, to.y);
    return pb.finish().value();
  };
  struct Case {
    std::string_view label;
    Path path;
    float width = 4.0f;
    bool lost = false;
  };
  const Case cases[] = {
      {.label = "infinite",
       .path = lines({-kInfinity, 5.0f}, {kInfinity, 5.0f}, false),
       .lost = true},
      {.label = "after a short line",
       .path = lines({-kInfinity, 5.0f}, {kInfinity, 5.0f}, true),
       .lost = true},
      {.label = "length past float",
       .path = lines({-3e38f, 5.0f}, {3e38f, 5.0f}, false),
       .lost = true},
      {.label = "reaches by its width",
       .path = lines({-kInfinity, -20.0f}, {kInfinity, -20.0f}, false),
       .width = 60.0f,
       .lost = true},
      {.label = "above", .path = lines({-kInfinity, -20.0f}, {kInfinity, -20.0f}, false)},
      {.label = "to the right", .path = lines({1e30f, 5.0f}, {kInfinity, 5.0f}, false)},
      {.label = "short", .path = lines({0.0f, 5.0f}, {9.0f, 5.0f}, true)},
  };
  for (const Case& c : cases) {
    SCOPED_TRACE(c.label);
    std::uint64_t lost = 0;
    tiny_skia::LinearPathBudget budget;
    budget.countLostPathsIn(&lost);
    auto pixmap = Pixmap::fromSize(10, 10);
    ASSERT_THAT(pixmap, ::testing::Optional(::testing::_));
    auto view = pixmap->mutableView(&budget);
    Paint paint;
    paint.setColorRgba8(255, 0, 0, 255);
    Stroke stroke;
    stroke.width = c.width;

    tiny_skia::Painter::strokePath(view, c.path, paint, stroke);
    if (c.lost) {
      EXPECT_THAT(lost, ::testing::Ge(1u));
    } else {
      EXPECT_THAT(lost, ::testing::Eq(0u));
    }
  }
}

// A small scale has an inverse, but a transform with a rotation has none when its determinant is
// close to zero. A gradient or a pattern cannot be sampled under it.
Transform rotatedScale(float x, float y) {
  constexpr float kCos30 = 0.8660254f;
  constexpr float kSin30 = 0.5f;
  return Transform::fromRow(kCos30, kSin30, -kSin30, kCos30, 0.0f, 0.0f).preScale(x, y);
}

// Has no inverse either, but keeps a horizontal line horizontal.
constexpr Transform kSkewedScale = Transform::fromRow(1e-7f, 0.0f, 5e-8f, 1e-7f, 0.0f, 0.0f);

TEST(LostPathTest, ShaderWithATransformThatCannotBeInvertedIsCounted) {
  const auto gradient = tiny_skia::LinearGradient::create(
      Point{0.0f, 0.0f}, Point{1e8f, 0.0f},
      {tiny_skia::GradientStop::create(0.0f, tiny_skia::Color::black),
       tiny_skia::GradientStop::create(1.0f, tiny_skia::Color::white)},
      tiny_skia::SpreadMode::Pad, Transform::identity());
  ASSERT_THAT(gradient,
              ::testing::Optional(::testing::VariantWith<tiny_skia::LinearGradient>(::testing::_)));
  const tiny_skia::Shader gradientShader = std::get<tiny_skia::LinearGradient>(*gradient);
  const auto tile = Pixmap::fromSize(2, 2);
  ASSERT_THAT(tile, ::testing::Optional(::testing::_));
  const tiny_skia::Shader patternShader =
      tiny_skia::Pattern(tile->view(), tiny_skia::SpreadMode::Repeat,
                         tiny_skia::FilterQuality::Bilinear, 1.0f, Transform::identity());

  struct Case {
    std::string_view label;
    tiny_skia::Shader shader;
    Transform transform = rotatedScale(1e-7f, 1e-7f);
    Rect rect = Rect::fromLTRB(0.0f, 0.0f, 1e8f, 1e8f).value();
    float hairlineWidth = 5e6f;
    tiny_skia::BlendMode blendMode = tiny_skia::BlendMode::SourceOver;
    bool lost = false;
  };
  const Rect small = Rect::fromLTRB(0.0f, 0.0f, 100.0f, 100.0f).value();
  const Case cases[] = {
      {.label = "gradient", .shader = gradientShader, .lost = true},
      {.label = "pattern", .shader = patternShader, .lost = true},
      {.label = "color", .shader = tiny_skia::Color::black},
      {.label = "gradient without a rotation",
       .shader = gradientShader,
       .transform = Transform::fromScale(1e-7f, 1e-7f)},
      {.label = "gradient at an ordinary scale",
       .shader = gradientShader,
       .transform = rotatedScale(1.0f, 1.0f),
       .rect = small,
       .hairlineWidth = 0.5f},
      {.label = "gradient scaled to a point",
       .shader = gradientShader,
       .transform = Transform::fromScale(0.0f, 0.0f),
       .rect = small,
       .hairlineWidth = 1.0f},
      {.label = "gradient scaled to a line",
       .shader = gradientShader,
       .transform = Transform::fromScale(1.0f, 0.0f),
       .rect = small,
       .hairlineWidth = 1.0f},
      {.label = "gradient scaled to a slanted line",
       .shader = gradientShader,
       .transform = rotatedScale(1.0f, 0.0f),
       .rect = small,
       .hairlineWidth = 0.5f},
      {.label = "gradient that is not used",
       .shader = gradientShader,
       .blendMode = tiny_skia::BlendMode::Destination},
      {.label = "gradient outside",
       .shader = gradientShader,
       .rect = Rect::fromLTRB(2e8f, 0.0f, 3e8f, 1e8f).value()},
      {.label = "gradient on a path too small to see",
       .shader = gradientShader,
       .rect = Rect::fromLTRB(0.0f, 0.0f, 1e5f, 1e5f).value(),
       .hairlineWidth = 1e5f},
      {.label = "gradient on a line too thin to see",
       .shader = gradientShader,
       .transform = kSkewedScale,
       .rect = Rect::fromLTRB(0.0f, 0.0f, 1e8f, 1e4f).value(),
       .hairlineWidth = 1e3f},
  };
  ASSERT_THAT(kSkewedScale.invert(), ::testing::Eq(std::nullopt));
  for (const Case& c : cases) {
    SCOPED_TRACE(c.label);
    std::uint64_t lost = 0;
    tiny_skia::LinearPathBudget budget;
    budget.countLostPathsIn(&lost);
    auto pixmap = Pixmap::fromSize(10, 10);
    ASSERT_THAT(pixmap, ::testing::Optional(::testing::_));
    auto view = pixmap->mutableView(&budget);
    Paint paint;
    paint.shader = c.shader;
    paint.blendMode = c.blendMode;

    tiny_skia::Painter::fillRect(view, c.rect, paint, c.transform);
    EXPECT_EQ(lost, c.lost ? 1u : 0u);

    lost = 0;
    const float middle = (c.rect.top() + c.rect.bottom()) * 0.5f;
    const Path line = linePath({c.rect.left(), middle}, {c.rect.right(), middle});
    Stroke stroke;
    stroke.width = c.rect.height();
    tiny_skia::Painter::strokePath(view, line, paint, stroke, c.transform);
    EXPECT_EQ(lost, c.lost ? 1u : 0u) << "stroke outline";

    lost = 0;
    stroke.width = c.hairlineWidth;
    tiny_skia::Painter::strokePath(view, line, paint, stroke, c.transform);
    EXPECT_EQ(lost, c.lost ? 1u : 0u) << "hairline";
  }
}

// The width of a hairline becomes its opacity, which does not depend on its direction. Blend modes
// that cannot use an opacity draw it one pixel wide.
TEST(LostPathTest, HairlineWithALostShaderIsCountedByItsCoverage) {
  const auto gradient = tiny_skia::LinearGradient::create(
      Point{0.0f, 0.0f}, Point{1e8f, 0.0f},
      {tiny_skia::GradientStop::create(0.0f, tiny_skia::Color::black),
       tiny_skia::GradientStop::create(1.0f, tiny_skia::Color::white)},
      tiny_skia::SpreadMode::Pad, Transform::identity());
  ASSERT_THAT(gradient,
              ::testing::Optional(::testing::VariantWith<tiny_skia::LinearGradient>(::testing::_)));
  struct Case {
    std::string_view label;
    float width = 0.0f;
    tiny_skia::BlendMode blendMode = tiny_skia::BlendMode::SourceOver;
    std::uint64_t lost = 0;
  };
  const Case cases[] = {
      {.label = "half a pixel", .width = 4e6f, .lost = 1},
      {.label = "too thin to see", .width = 1e3f},
      {.label = "too thin for a float", .width = 1e-40f},
      {.label = "drawn one pixel wide",
       .width = 1e3f,
       .blendMode = tiny_skia::BlendMode::Source,
       .lost = 1},
  };
  const std::pair<std::string_view, Transform> transforms[] = {
      {"slanted", rotatedScale(1e-7f, 1e-7f)}, {"horizontal", kSkewedScale}};
  for (const auto& [direction, transform] : transforms) {
    for (const Case& c : cases) {
      SCOPED_TRACE(::testing::Message() << direction << ", " << c.label);
      std::uint64_t lost = 0;
      tiny_skia::LinearPathBudget budget;
      budget.countLostPathsIn(&lost);
      auto pixmap = Pixmap::fromSize(10, 10);
      ASSERT_THAT(pixmap, ::testing::Optional(::testing::_));
      auto view = pixmap->mutableView(&budget);
      Paint paint;
      paint.shader = std::get<tiny_skia::LinearGradient>(*gradient);
      paint.blendMode = c.blendMode;
      Stroke stroke;
      stroke.width = c.width;

      tiny_skia::Painter::strokePath(view, linePath({0.0f, 1e7f}, {1e8f, 1e7f}), paint, stroke,
                                     transform);
      EXPECT_EQ(lost, c.lost);
    }
  }
}

// A tiled destination makes one blitter for each tile, but a path is lost once.
TEST(LostPathTest, ShaderOfATiledDestinationIsCountedOnce) {
  const auto gradient = tiny_skia::LinearGradient::create(
      Point{0.0f, 0.0f}, Point{1e8f, 0.0f},
      {tiny_skia::GradientStop::create(0.0f, tiny_skia::Color::black),
       tiny_skia::GradientStop::create(1.0f, tiny_skia::Color::white)},
      tiny_skia::SpreadMode::Pad, Transform::identity());
  ASSERT_THAT(gradient,
              ::testing::Optional(::testing::VariantWith<tiny_skia::LinearGradient>(::testing::_)));
  std::uint64_t lost = 0;
  tiny_skia::LinearPathBudget budget;
  budget.countLostPathsIn(&lost);
  auto pixmap = Pixmap::fromSize(9000, 1);
  ASSERT_THAT(pixmap, ::testing::Optional(::testing::_));
  auto view = pixmap->mutableView(&budget);
  Paint paint;
  paint.shader = std::get<tiny_skia::LinearGradient>(*gradient);

  tiny_skia::Painter::fillPath(view, boxPath(-1e12f, -1e12f, 1e12f, 1e12f), paint,
                               FillRule::Winding, rotatedScale(1e-7f, 1e-7f));
  EXPECT_EQ(lost, 1u);
}

// The bounds of a path do not show a coordinate that is not a number after its first point.
TEST(LostPathTest, CoordinateThatIsNotANumberIsCountedWhereverItIs) {
  for (const int position : {0, 1, 2, 3}) {
    SCOPED_TRACE(position);
    PathBuilder pb;
    pb.moveTo(position == 0 ? kNaN : 0.0f, 0.0f);
    pb.lineTo(8.0f, position == 1 ? kNaN : 0.0f);
    pb.lineTo(position == 2 ? kNaN : 8.0f, 8.0f);
    pb.lineTo(0.0f, position == 3 ? kNaN : 8.0f);
    pb.close();
    const auto path = pb.finish();
    ASSERT_THAT(path, ::testing::Optional(::testing::_));
    for (const Transform& transform : {Transform::identity(), Transform::fromScale(2.0f, 2.0f)}) {
      std::uint64_t lost = 0;
      tiny_skia::LinearPathBudget budget;
      budget.countLostPathsIn(&lost);
      auto pixmap = Pixmap::fromSize(10, 10);
      ASSERT_THAT(pixmap, ::testing::Optional(::testing::_));
      auto view = pixmap->mutableView(&budget);
      Paint paint;
      paint.setColorRgba8(255, 0, 0, 255);
      tiny_skia::Painter::fillPath(view, *path, paint, FillRule::Winding, transform);
      EXPECT_EQ(lost, 1u);
    }
  }
}

TEST(LostPathTest, ResetKeepsTheCounter) {
  std::uint64_t lost = 0;
  tiny_skia::LinearPathBudget budget;
  budget.recordLostPath();
  budget.countLostPathsIn(&lost);
  budget.recordLostPath();
  budget.reset();
  budget.recordLostPath();
  EXPECT_EQ(lost, 2u);
}

TEST(LostPathTest, StrokeLimitsReportStrokesThatProduceNoPath) {
  struct Case {
    std::string_view label;
    Path path;
    float width = 4.0f;
    std::optional<StrokeDash> dash;
    bool lost = false;
  };
  const Path line = linePath({0.0f, 5.0f}, {10.0f, 5.0f});
  const Path longLine = linePath({0.0f, 5.0f}, {3e6f, 5.0f});
  const Path endlessLine = linePath({-3e38f, 5.0f}, {3e38f, 5.0f});
  const Case cases[] = {
      {.label = "ordinary", .path = line},
      {.label = "zero width", .path = line, .width = 0.0f},
      {.label = "infinite width", .path = line, .width = kInfinity, .lost = true},
      {.label = "in a gap", .path = line, .dash = StrokeDash::create({10.0f, 1000.0f}, 500.0f)},
      {.label = "too many dashes",
       .path = longLine,
       .dash = StrokeDash::create({1.0f, 1e-9f}, 0.0f),
       .lost = true},
      {.label = "length past float",
       .path = endlessLine,
       .dash = StrokeDash::create({1.0f, 1.0f}, 0.0f),
       .lost = true},
      {.label = "pattern length past float",
       .path = line,
       .dash = StrokeDash{.array = {3e38f, 3e38f}},
       .lost = true},
  };
  for (const Case& c : cases) {
    SCOPED_TRACE(c.label);
    auto pixmap = Pixmap::fromSize(10, 10);
    ASSERT_THAT(pixmap, ::testing::Optional(::testing::_));
    auto view = pixmap->mutableView();
    Paint paint;
    paint.setColorRgba8(255, 0, 0, 255);
    Stroke stroke;
    stroke.width = c.width;
    stroke.dash = c.dash;
    tiny_skia::StrokeLimits limits;

    tiny_skia::Painter::strokePath(view, c.path, paint, stroke, Transform::identity(), nullptr,
                                   nullptr, &limits);
    EXPECT_EQ(limits.lost, c.lost);
    EXPECT_FALSE(limits.exceeded);
  }
}

// ---- Repeated tiles of every width around a batch of 16 pixels ----

class RepeatedTileTest : public ::testing::TestWithParam<std::uint32_t> {
 protected:
  static constexpr std::uint32_t kTileHeight = 3;
  static constexpr std::uint32_t kWidth = 53;
  static constexpr std::uint32_t kHeight = 2 * kTileHeight;

  // Every pixel of the tile has its own color.
  static PremultipliedColorU8 tileColor(std::uint32_t x, std::uint32_t y) {
    return PremultipliedColorU8::fromRgbaUnchecked(static_cast<std::uint8_t>(10 * x + 1),
                                                   static_cast<std::uint8_t>(80 * y + 1), 7, 255);
  }

  // Draws the tile over a whole picture whose first pixel is column `offset` of the tile.
  static Pixmap draw(std::uint32_t tileWidth, std::uint32_t offset, BlendMode blendMode,
                     const Mask* mask) {
    auto tile = Pixmap::fromSize(tileWidth, kTileHeight).value();
    for (std::uint32_t y = 0; y < kTileHeight; ++y) {
      for (std::uint32_t x = 0; x < tileWidth; ++x) {
        tile.pixels()[y * tileWidth + x] = tileColor(x, y);
      }
    }

    Paint paint;
    paint.blendMode = blendMode;
    paint.shader = tiny_skia::Pattern(tile.view(), SpreadMode::Repeat, FilterQuality::Nearest, 1.0f,
                                      Transform::fromTranslate(-static_cast<float>(offset), 0.0f));
    auto pixmap = Pixmap::fromSize(kWidth, kHeight).value();
    auto view = pixmap.mutableView();
    tiny_skia::Painter::fillRect(view, Rect::fromXYWH(0.0f, 0.0f, kWidth, kHeight).value(), paint,
                                 Transform::identity(), mask);
    return pixmap;
  }

  static void expectRepeats(const Pixmap& pixmap, std::uint32_t tileWidth, std::uint32_t offset) {
    std::vector<PremultipliedColorU8> expected;
    for (std::uint32_t y = 0; y < kHeight; ++y) {
      for (std::uint32_t x = 0; x < kWidth; ++x) {
        expected.push_back(tileColor((x + offset) % tileWidth, y % kTileHeight));
      }
    }
    EXPECT_THAT(pixmap.pixels(), ::testing::ElementsAreArray(expected))
        << "The first pixel is column " << offset << " of the tile.";
  }
};

TEST_P(RepeatedTileTest, IsSampledWithinItsRowThroughAMask) {
  auto mask = Mask::fromSize(kWidth, kHeight).value();
  std::ranges::fill(mask.data(), std::uint8_t{255});
  for (std::uint32_t offset = 0; offset < GetParam(); ++offset) {
    expectRepeats(draw(GetParam(), offset, BlendMode::SourceOver, &mask), GetParam(), offset);
  }
}

TEST_P(RepeatedTileTest, IsSampledWithinItsRowWithoutAMask) {
  for (std::uint32_t offset = 0; offset < GetParam(); ++offset) {
    expectRepeats(draw(GetParam(), offset, BlendMode::Source, nullptr), GetParam(), offset);
  }
}

INSTANTIATE_TEST_SUITE_P(TileWidths, RepeatedTileTest,
                         ::testing::Values(1u, 2u, 3u, 5u, 8u, 13u, 14u, 15u, 16u, 17u, 24u));
