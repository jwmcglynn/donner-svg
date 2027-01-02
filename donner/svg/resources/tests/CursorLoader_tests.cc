#include "donner/svg/resources/CursorLoader.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "donner/base/encoding/Base64.h"
#include "donner/svg/renderer/GifEncoder.h"
#include "donner/svg/resources/NullResourceLoader.h"
#include "donner/svg/resources/ResourceLoaderInterface.h"

namespace donner::svg {
namespace {

using testing::AllOf;
using testing::DoubleEq;
using testing::ElementsAre;
using testing::Eq;
using testing::Field;
using testing::IsEmpty;
using testing::IsFalse;
using testing::IsNull;
using testing::IsTrue;
using testing::Matcher;
using testing::Optional;

Matcher<const ImageResource&> ImageResourceIs(int width, int height) {
  return AllOf(Field("width", &ImageResource::width, Eq(width)),
               Field("height", &ImageResource::height, Eq(height)),
               Field("animation", &ImageResource::animation, IsNull()));
}

Matcher<const ResolvedCursorImage&> CursorImageIs(int width, int height,
                                                  const Matcher<Vector2d>& hotspot = testing::_,
                                                  const Matcher<RcString>& resolvedUrl = testing::_,
                                                  const Matcher<double>& scale = testing::_) {
  return AllOf(Field("pixels", &ResolvedCursorImage::pixels, ImageResourceIs(width, height)),
               Field("hotspot", &ResolvedCursorImage::hotspot, hotspot),
               Field("resolvedUrl", &ResolvedCursorImage::resolvedUrl, resolvedUrl),
               Field("scale", &ResolvedCursorImage::scale, scale));
}

Matcher<const ResolvedCursor&> ResolvedCursorWithImage(
    const Matcher<const ResolvedCursorImage&>& image, CursorType fallback = CursorType::Auto,
    PlatformCursor platformCursor = PlatformCursor::Arrow) {
  return AllOf(Field("image", &ResolvedCursor::image, Optional(image)),
               Field("fallback", &ResolvedCursor::fallback, Eq(fallback)),
               Field("platformCursor", &ResolvedCursor::platformCursor, Eq(platformCursor)));
}

Matcher<const ResolvedCursor&> ResolvedCursorFallbackOnly(CursorType fallback,
                                                          PlatformCursor platformCursor) {
  return AllOf(Field("image", &ResolvedCursor::image, Eq(std::nullopt)),
               Field("fallback", &ResolvedCursor::fallback, Eq(fallback)),
               Field("platformCursor", &ResolvedCursor::platformCursor, Eq(platformCursor)));
}

class MapResourceLoader final : public ResourceLoaderInterface {
public:
  explicit MapResourceLoader(std::map<std::string, std::vector<uint8_t>, std::less<>> files = {})
      : files_(std::move(files)) {}

  std::variant<std::vector<uint8_t>, ResourceLoaderError> fetchExternalResource(
      std::string_view url) override {
    requests_.emplace_back(url);
    if (errorUrls_.contains(url)) {
      return ResourceLoaderError::TooLarge;
    }
    const auto it = files_.find(url);
    if (it == files_.end()) {
      return ResourceLoaderError::NotFound;
    }
    return it->second;
  }

  void setTooLargeError(std::string url) { errorUrls_.insert(std::move(url)); }
  const std::vector<std::string>& requests() const { return requests_; }

private:
  std::map<std::string, std::vector<uint8_t>, std::less<>> files_;
  std::set<std::string, std::less<>> errorUrls_;
  std::vector<std::string> requests_;
};

std::vector<uint8_t> MakeSolidGif(int width, int height, uint8_t r = 255, uint8_t g = 0,
                                  uint8_t b = 0, int frames = 1) {
  GifEncoder encoder(GifEncoder::Options{.width = width, .height = height, .loopCount = 0});
  std::vector<uint8_t> pixels(static_cast<size_t>(width) * static_cast<size_t>(height) * 4u, 0u);
  for (int frame = 0; frame < frames; ++frame) {
    const uint8_t red = frame == 0 ? r : static_cast<uint8_t>(0);
    const uint8_t blue = frame == 0 ? b : static_cast<uint8_t>(255);
    for (size_t i = 0; i < pixels.size(); i += 4u) {
      pixels[i] = red;
      pixels[i + 1u] = g;
      pixels[i + 2u] = blue;
      pixels[i + 3u] = 255u;
    }
    EXPECT_THAT(encoder.addFrame(pixels, 0, 5), IsTrue());
  }
  return encoder.finish();
}

std::vector<uint8_t> MakePngHeaderOnly(int width, int height) {
  const auto appendUint32 = [](std::vector<uint8_t>& out, uint32_t value) {
    out.push_back(static_cast<uint8_t>((value >> 24u) & 0xFFu));
    out.push_back(static_cast<uint8_t>((value >> 16u) & 0xFFu));
    out.push_back(static_cast<uint8_t>((value >> 8u) & 0xFFu));
    out.push_back(static_cast<uint8_t>(value & 0xFFu));
  };
  std::vector<uint8_t> data{0x89u, 0x50u, 0x4Eu, 0x47u, 0x0Du, 0x0Au, 0x1Au, 0x0Au};
  appendUint32(data, 13u);
  data.insert(data.end(), {'I', 'H', 'D', 'R'});
  appendUint32(data, static_cast<uint32_t>(width));
  appendUint32(data, static_cast<uint32_t>(height));
  data.insert(data.end(), {8u, 6u, 0u, 0u, 0u});
  appendUint32(data, 0u);
  appendUint32(data, 0u);
  data.insert(data.end(), {'I', 'E', 'N', 'D'});
  appendUint32(data, 0u);
  return data;
}

std::string MakeGifDataUrl(const std::vector<uint8_t>& bytes) {
  return "data:image/gif;base64," + EncodeBase64Data(bytes);
}

TEST(CursorLoaderTest, OrdersImageSetOptionsByMimeTypeDeduplicationAndScale) {
  const std::vector<CursorImageSetOption> options{
      {.url = RcString("unsupported.jxl"), .resolution = 2.0, .type = RcString("image/jxl")},
      {.url = RcString("first-1x.png")},
      {.url = RcString("dup-1x.png"), .resolution = 1.0},
      {.url = RcString("hi-3x.png"), .resolution = 3.0},
      {.url = RcString("mid-2x.png"), .resolution = 2.0, .type = RcString("image/png")},
  };

  const auto supports = [](std::string_view mime) {
    return CursorLoader::DefaultSupportsMimeType(mime, /*hasSvgRasterizer=*/false);
  };
  EXPECT_THAT(CursorLoader::OrderImageSetOptions(options, /*deviceScaleFactor=*/2.0, supports),
              ElementsAre(4u, 3u, 1u));
  EXPECT_THAT(CursorLoader::OrderImageSetOptions(options, /*deviceScaleFactor=*/4.0, supports),
              ElementsAre(3u, 4u, 1u));
  EXPECT_THAT(CursorLoader::OrderImageSetOptions(options, /*deviceScaleFactor=*/1.0, supports),
              ElementsAre(1u, 4u, 3u));
}

TEST(CursorLoaderTest, LoadsValidCandidateAndClampsHotspot) {
  MapResourceLoader external({{"https://example.com/cur.gif", MakeSolidGif(4, 3)}});
  CursorLoader loader(external);

  Cursor cursor;
  cursor.images.push_back(CursorImage{
      .url = RcString("https://example.com/cur.gif"),
      .hotspot = Vector2d(99.0, -5.0),
  });
  cursor.fallback = CursorType::Pointer;

  const ResolvedCursor resolved = loader.resolve(cursor);
  EXPECT_THAT(resolved,
              ResolvedCursorWithImage(
                  CursorImageIs(4, 3, Eq(Vector2d(3.0, 0.0)),
                                Eq(RcString("https://example.com/cur.gif")), DoubleEq(1.0)),
                  CursorType::Pointer, PlatformCursor::PointingHand));
}

TEST(CursorLoaderTest, NonFiniteHotspotDefaultsToOrigin) {
  MapResourceLoader external({{"a.gif", MakeSolidGif(4, 4)}});
  CursorLoader loader(external);

  Cursor cursor;
  cursor.images.push_back(CursorImage{
      .url = RcString("a.gif"),
      .hotspot = Vector2d(std::numeric_limits<double>::quiet_NaN(), 2.0),
  });
  const ResolvedCursor resolved = loader.resolve(cursor);
  EXPECT_THAT(resolved, ResolvedCursorWithImage(CursorImageIs(4, 4, Eq(Vector2d(0.0, 0.0)))));
}

TEST(CursorLoaderTest, FallsThroughOnMissingOversizedDimensionAndStrictByteCap) {
  MapResourceLoader external({
      {"too-wide.gif", MakeSolidGif(CursorLoader::kMaximumCursorImageDimension + 1, 1)},
      {"too-many-bytes.png", MakePngHeaderOnly(200, 200)},
      {"valid.gif", MakeSolidGif(2, 2)},
  });
  CursorLoaderOptions options;
  options.maximumDecodedBytes = CursorLoader::kMaximumCursorDecodedBytes * 10u;
  options.maximumDimension = 512;
  CursorLoader loader(external, options);

  Cursor cursor;
  cursor.images.push_back(CursorImage{.url = RcString("missing.gif")});
  cursor.images.push_back(CursorImage{.url = RcString("too-wide.gif")});
  cursor.images.push_back(CursorImage{.url = RcString("too-many-bytes.png")});
  cursor.images.push_back(CursorImage{.url = RcString("valid.gif")});
  cursor.fallback = CursorType::Grab;

  const ResolvedCursor resolved = loader.resolve(cursor);
  EXPECT_THAT(resolved,
              ResolvedCursorWithImage(CursorImageIs(2, 2, Eq(Vector2d(0.0, 0.0)),
                                                    Eq(RcString("valid.gif")), DoubleEq(1.0)),
                                      CursorType::Grab, PlatformCursor::OpenHand));
  EXPECT_THAT(external.requests(),
              ElementsAre("missing.gif", "too-wide.gif", "too-many-bytes.png", "valid.gif"));
}

TEST(CursorLoaderTest, RejectsOverCapImageWhenNoFallbackImageSucceeds) {
  MapResourceLoader external({{"big.gif", MakeSolidGif(129, 129)}});
  CursorLoader loader(external);

  Cursor cursor;
  cursor.images.push_back(CursorImage{.url = RcString("big.gif")});
  cursor.fallback = CursorType::Wait;

  const ResolvedCursor resolved = loader.resolve(cursor);
  EXPECT_THAT(resolved, ResolvedCursorFallbackOnly(CursorType::Wait, PlatformCursor::Wait));
}

TEST(CursorLoaderTest, CapsCandidateAttemptsAndFallsBackToKeyword) {
  MapResourceLoader external;
  CursorLoader loader(external);

  Cursor cursor;
  for (size_t i = 0; i < CursorLoader::kMaximumCursorCandidates + 5u; ++i) {
    cursor.images.push_back(CursorImage{.url = RcString("missing-" + std::to_string(i) + ".gif")});
  }
  cursor.fallback = CursorType::Crosshair;

  const ResolvedCursor resolved = loader.resolve(cursor);
  EXPECT_THAT(resolved,
              ResolvedCursorFallbackOnly(CursorType::Crosshair, PlatformCursor::Crosshair));
  EXPECT_THAT(external.requests(), testing::SizeIs(CursorLoader::kMaximumCursorCandidates));
}

TEST(CursorLoaderTest, AnimatedCursorKeepsStaticFirstFrameOnly) {
  MapResourceLoader external({{"anim.gif", MakeSolidGif(2, 2, 255, 0, 0, /*frames=*/2)}});
  CursorLoader loader(external);

  Cursor cursor;
  cursor.images.push_back(CursorImage{.url = RcString("anim.gif")});
  const ResolvedCursor resolved = loader.resolve(cursor);
  EXPECT_THAT(resolved, ResolvedCursorWithImage(CursorImageIs(2, 2)));
}

TEST(CursorLoaderTest, BlocksExternalUrlsWhenDisallowedButLoadsDataUrls) {
  MapResourceLoader external({{"external.gif", MakeSolidGif(2, 2)}});
  CursorLoaderOptions options;
  options.allowExternalResources = false;
  CursorLoader loader(external, options);

  const std::string dataUrl = MakeGifDataUrl(MakeSolidGif(3, 2));
  Cursor cursor;
  cursor.images.push_back(CursorImage{.url = RcString("external.gif")});
  cursor.images.push_back(CursorImage{.url = RcString(dataUrl)});
  cursor.fallback = CursorType::Copy;

  const ResolvedCursor resolved = loader.resolve(cursor);
  EXPECT_THAT(external.requests(), IsEmpty());
  EXPECT_THAT(resolved,
              ResolvedCursorWithImage(CursorImageIs(3, 2), CursorType::Copy, PlatformCursor::Copy));
}

TEST(CursorLoaderTest, UppercaseDataUrlNeverReachesExternalLoaderWhenDisallowed) {
  MapResourceLoader external({{"DATA:image/gif;base64,AAAA", MakeSolidGif(2, 2)}});
  CursorLoaderOptions options;
  options.allowExternalResources = false;
  CursorLoader loader(external, options);

  Cursor cursor;
  cursor.images.push_back(CursorImage{.url = RcString("DATA:image/gif;base64,AAAA")});
  cursor.fallback = CursorType::NotAllowed;

  const ResolvedCursor resolved = loader.resolve(cursor);
  EXPECT_THAT(external.requests(), IsEmpty());
  EXPECT_THAT(resolved,
              ResolvedCursorFallbackOnly(CursorType::NotAllowed, PlatformCursor::NotAllowed));
}

TEST(CursorLoaderTest, FallsThroughOnEncodedOversizeAndLoaderTooLargeError) {
  MapResourceLoader external({
      {"encoded-big.gif", std::vector<uint8_t>(CursorLoader::kMaximumCursorEncodedBytes + 1u, 0u)},
      {"valid.gif", MakeSolidGif(2, 2)},
  });
  external.setTooLargeError("loader-too-large.gif");
  CursorLoader loader(external);

  Cursor cursor;
  cursor.images.push_back(CursorImage{.url = RcString("loader-too-large.gif")});
  cursor.images.push_back(CursorImage{.url = RcString("encoded-big.gif")});
  cursor.images.push_back(CursorImage{.url = RcString("valid.gif")});
  cursor.fallback = CursorType::Default;

  const ResolvedCursor resolved = loader.resolve(cursor);
  EXPECT_THAT(resolved,
              ResolvedCursorWithImage(CursorImageIs(2, 2, Eq(Vector2d(0.0, 0.0)),
                                                    Eq(RcString("valid.gif")), DoubleEq(1.0)),
                                      CursorType::Default, PlatformCursor::Arrow));
  EXPECT_THAT(external.requests(),
              ElementsAre("loader-too-large.gif", "encoded-big.gif", "valid.gif"));
}

TEST(CursorLoaderTest, ImageSetSkipsWhitespaceUrlAndKeepsZeroResolutionDistinct) {
  const std::vector<CursorImageSetOption> options{
      {.url = RcString("   "), .resolution = 2.0},
      {.url = RcString("valid-2x.png"), .resolution = 2.0},
      {.url = RcString("zero.png"), .resolution = 0.0},
      {.url = RcString("one.png"), .resolution = 1.0},
  };
  const auto supports = [](std::string_view mime) {
    return CursorLoader::DefaultSupportsMimeType(mime, /*hasSvgRasterizer=*/false);
  };
  EXPECT_THAT(CursorLoader::OrderImageSetOptions(options, /*deviceScaleFactor=*/1.0, supports),
              ElementsAre(3u, 1u, 2u));
  EXPECT_THAT(CursorLoader::DefaultSupportsMimeType("image/jpg", /*hasSvgRasterizer=*/false),
              IsTrue());
  EXPECT_THAT(CursorLoader::DefaultSupportsMimeType("image/x-png", /*hasSvgRasterizer=*/false),
              IsFalse());
}

TEST(CursorLoaderTest, ImageSetFallsThroughToNextOptionAndCandidate) {
  MapResourceLoader external({
      {"bad-2x.gif", MakeSolidGif(200, 1)},
      {"good-1x.gif", MakeSolidGif(2, 2)},
  });
  CursorLoaderOptions options;
  options.deviceScaleFactor = 2.0;
  CursorLoader loader(external, options);

  Cursor cursor;
  cursor.images.push_back(CursorImage{
      .hotspot = Vector2d(1.0, 1.0),
      .imageSet = {
          {.url = RcString("bad-2x.gif"), .resolution = 2.0, .type = RcString("image/gif")},
          {.url = RcString("good-1x.gif"), .resolution = 1.0, .type = RcString("image/gif")},
      }});
  cursor.fallback = CursorType::Help;

  const ResolvedCursor resolved = loader.resolve(cursor);
  EXPECT_THAT(resolved,
              ResolvedCursorWithImage(CursorImageIs(2, 2, Eq(Vector2d(1.0, 1.0)),
                                                    Eq(RcString("good-1x.gif")), DoubleEq(1.0)),
                                      CursorType::Help, PlatformCursor::Help));
  EXPECT_THAT(external.requests(), ElementsAre("bad-2x.gif", "good-1x.gif"));
}

TEST(CursorLoaderTest, SvgCursorUsesOptionalRasterizerAndEnforcesCaps) {
  const std::string svgDataUrl =
      "data:image/svg+xml,<svg xmlns='http://www.w3.org/2000/svg' width='2' height='2'/>";
  NullResourceLoader none;

  Cursor cursor;
  cursor.images.push_back(CursorImage{.url = RcString(svgDataUrl)});
  cursor.fallback = CursorType::Alias;

  EXPECT_THAT(CursorLoader(none).resolve(cursor),
              ResolvedCursorFallbackOnly(CursorType::Alias, PlatformCursor::Alias));

  CursorLoaderOptions oversizedHook;
  oversizedHook.svgRasterizer = [](std::span<const uint8_t>, int, size_t) {
    return ImageResource{.data = std::vector<uint8_t>(256u * 4u, 0u), .width = 256, .height = 1};
  };
  EXPECT_THAT(CursorLoader(none, oversizedHook).resolve(cursor),
              ResolvedCursorFallbackOnly(CursorType::Alias, PlatformCursor::Alias));

  CursorLoaderOptions validHook;
  validHook.svgRasterizer = [](std::span<const uint8_t>, int, size_t) {
    return ImageResource{.data = std::vector<uint8_t>(16u, 255u), .width = 2, .height = 2};
  };
  EXPECT_THAT(
      CursorLoader(none, validHook).resolve(cursor),
      ResolvedCursorWithImage(CursorImageIs(2, 2), CursorType::Alias, PlatformCursor::Alias));

  CursorLoaderOptions tightBudgetHook = validHook;
  const size_t svgPayloadBytes = svgDataUrl.size() - std::string_view("data:image/svg+xml,").size();
  tightBudgetHook.maximumTotalBytes = svgPayloadBytes + 15u;
  EXPECT_THAT(CursorLoader(none, tightBudgetHook).resolve(cursor),
              ResolvedCursorFallbackOnly(CursorType::Alias, PlatformCursor::Alias));
}

TEST(CursorLoaderTest, OversizedEncodedResponsesExhaustAggregateTotalBudget) {
  const std::vector<uint8_t> oversized(1200u, 0u);
  MapResourceLoader external({
      {"big-1.gif", oversized},
      {"big-2.gif", oversized},
      {"big-3.gif", oversized},
      {"big-4.gif", oversized},
      {"valid.gif", MakeSolidGif(2, 2)},
  });
  CursorLoaderOptions options;
  options.maximumEncodedBytes = 1000u;
  options.maximumTotalBytes = 3000u;
  CursorLoader loader(external, options);

  Cursor cursor;
  cursor.images.push_back(CursorImage{.url = RcString("big-1.gif")});
  cursor.images.push_back(CursorImage{.url = RcString("big-2.gif")});
  cursor.images.push_back(CursorImage{.url = RcString("big-3.gif")});
  cursor.images.push_back(CursorImage{.url = RcString("big-4.gif")});
  cursor.images.push_back(CursorImage{.url = RcString("valid.gif")});
  cursor.fallback = CursorType::Wait;

  const ResolvedCursor resolved = loader.resolve(cursor);
  EXPECT_THAT(resolved, ResolvedCursorFallbackOnly(CursorType::Wait, PlatformCursor::Wait));
  EXPECT_THAT(external.requests(), ElementsAre("big-1.gif", "big-2.gif", "big-3.gif"));
}

TEST(CursorLoaderTest, DamagedCursorSpendingExactBudgetLeavesNoBudgetForFallback) {
  constexpr int kDamagedWidth = 16;
  constexpr int kDamagedHeight = 16;
  constexpr size_t kDamagedDecodedBytes =
      static_cast<size_t>(kDamagedWidth) * static_cast<size_t>(kDamagedHeight) * 4u;
  const std::vector<uint8_t> damaged = MakePngHeaderOnly(kDamagedWidth, kDamagedHeight);
  const std::vector<uint8_t> good = MakeSolidGif(2, 2);
  // Ensure the decoded charge alone would pay for the fallback if it were refunded.
  ASSERT_THAT(kDamagedDecodedBytes, testing::Gt(good.size() + 2u * 2u * 4u));

  Cursor cursor;
  cursor.images.push_back(CursorImage{.url = RcString("damaged.png")});
  cursor.images.push_back(CursorImage{.url = RcString("good.gif")});
  cursor.fallback = CursorType::Wait;

  {
    MapResourceLoader external({{"damaged.png", damaged}, {"good.gif", good}});
    CursorLoaderOptions options;
    options.maximumTotalBytes = damaged.size() + kDamagedDecodedBytes;
    CursorLoader loader(external, options);

    const ResolvedCursor resolved = loader.resolve(cursor);
    EXPECT_THAT(resolved, ResolvedCursorFallbackOnly(CursorType::Wait, PlatformCursor::Wait))
        << "input=damaged.png exactBudget=" << options.maximumTotalBytes
        << " (encoded=" << damaged.size() << ", decoded=" << kDamagedDecodedBytes << ")";
    EXPECT_THAT(external.requests(), ElementsAre("damaged.png"))
        << "input=damaged.png exactBudget=" << options.maximumTotalBytes
        << " must not fetch fallback good.gif";
  }

  {
    MapResourceLoader external({{"damaged.png", damaged}, {"good.gif", good}});
    CursorLoaderOptions options;
    options.maximumTotalBytes = damaged.size() + kDamagedDecodedBytes + 1u;
    CursorLoader loader(external, options);

    const ResolvedCursor resolved = loader.resolve(cursor);
    EXPECT_THAT(resolved, ResolvedCursorFallbackOnly(CursorType::Wait, PlatformCursor::Wait))
        << "input=damaged.png budgetPlusOne=" << options.maximumTotalBytes
        << " (encoded=" << damaged.size() << ", decoded=" << kDamagedDecodedBytes << ")";
    EXPECT_THAT(external.requests(), ElementsAre("damaged.png", "good.gif"))
        << "input=damaged.png budgetPlusOne=" << options.maximumTotalBytes
        << " leaves 1 byte so fallback good.gif is attempted and rejected";
  }
}

}  // namespace
}  // namespace donner::svg
