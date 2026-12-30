#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <optional>

#include "tiny_skia/Color.h"
#include "tiny_skia/Pixmap.h"

namespace donner::svg {
namespace {

using testing::IsEmpty;
using testing::Ne;

/// Filling an empty pixmap does nothing. The sanitizers check that no null pointer is passed to a
/// function that does not allow it.
TEST(TinySkiaPixmapTests, FillOfEmptyPixmapDoesNothing) {
  // This color is not transparent, but it becomes transparent if it is rounded to 8 bits.
  const std::optional<tiny_skia::Color> nearlyTransparent =
      tiny_skia::Color::fromRgba(1.0f, 1.0f, 1.0f, 0.001f);
  ASSERT_THAT(nearlyTransparent, Ne(std::nullopt));

  tiny_skia::Pixmap pixmap;
  pixmap.fill(tiny_skia::Color::transparent);
  pixmap.fill(*nearlyTransparent);
  pixmap.fill(tiny_skia::Color::fromRgba8(255, 255, 255, 255));

  EXPECT_THAT(pixmap.data(), IsEmpty());
}

}  // namespace
}  // namespace donner::svg
