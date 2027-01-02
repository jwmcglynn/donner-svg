#include "donner/svg/resources/ImageLoader.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "donner/base/encoding/Base64.h"
#include "donner/base/tests/Runfiles.h"
#include "donner/editor/tests/BitmapGoldenCompare.h"
#include "donner/svg/renderer/GifEncoder.h"
#include "donner/svg/renderer/RendererInterface.h"
#include "donner/svg/resources/GifAnimation.h"
#include "donner/svg/resources/NullResourceLoader.h"
#include "donner/svg/resources/RasterImageDecoder.h"
#include "donner/svg/resources/ResourceLoaderInterface.h"

namespace donner::svg {
namespace {

class StaticResourceLoader : public ResourceLoaderInterface {
public:
  explicit StaticResourceLoader(std::vector<uint8_t> data) : data_(std::move(data)) {}

  std::variant<std::vector<uint8_t>, ResourceLoaderError> fetchExternalResource(
      std::string_view url) override {
    requests_.emplace_back(url);
    return data_;
  }

  /// Returns the exact identifiers supplied to the application callback.
  std::vector<std::string> requests() const { return requests_; }

private:
  std::vector<uint8_t> data_;
  std::vector<std::string> requests_;
};

std::vector<uint8_t> PngHeaderWithDimensions(int width, int height) {
  const auto appendUint32 = [](std::vector<uint8_t>& data, uint32_t value) {
    data.push_back(static_cast<uint8_t>((value >> 24u) & 0xFFu));
    data.push_back(static_cast<uint8_t>((value >> 16u) & 0xFFu));
    data.push_back(static_cast<uint8_t>((value >> 8u) & 0xFFu));
    data.push_back(static_cast<uint8_t>(value & 0xFFu));
  };

  std::vector<uint8_t> data{
      0x89u, 0x50u, 0x4Eu, 0x47u, 0x0Du, 0x0Au, 0x1Au, 0x0Au,
  };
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

void ExpectImageLoaderError(const ImageLoader::Result& result, UrlLoaderError error) {
  const auto* actual = std::get_if<UrlLoaderError>(&result);
  ASSERT_NE(actual, nullptr) << "Result alternative index: " << result.index();
  EXPECT_EQ(*actual, error);
}

std::vector<uint8_t> ReadRunfileBytes(const std::string& relativePath) {
  const std::string path = Runfiles::instance().Rlocation(relativePath);
  std::ifstream input(path, std::ios::binary);
  EXPECT_TRUE(input.is_open()) << path;
  return std::vector<uint8_t>(std::istreambuf_iterator<char>{input}, {});
}

RendererBitmap BitmapOf(const ImageResource& image) {
  return RendererBitmap{
      .dimensions = Vector2i(image.width, image.height),
      .pixels = image.data,
      .rowBytes = static_cast<std::size_t>(image.width) * 4u,
      .alphaType = AlphaType::Unpremultiplied,
  };
}

std::vector<uint8_t> Concatenate(std::initializer_list<std::vector<uint8_t>> parts) {
  std::vector<uint8_t> result;
  for (const std::vector<uint8_t>& part : parts) {
    result.insert(result.end(), part.begin(), part.end());
  }
  return result;
}

constexpr uint8_t kSequentialJpeg = 0xC0;
constexpr uint8_t kProgressiveJpeg = 0xC2;

/// A JPEG file up to its frame header, whose marker is \p frameMarker.
std::vector<uint8_t> JpegHeader(uint8_t frameMarker, int width, int height, int componentCount) {
  std::vector<uint8_t> data = {0xFF,
                               0xD8,
                               0xFF,
                               frameMarker,
                               0,
                               static_cast<uint8_t>(8 + 3 * componentCount),
                               8,
                               static_cast<uint8_t>(height >> 8),
                               static_cast<uint8_t>(height & 0xFF),
                               static_cast<uint8_t>(width >> 8),
                               static_cast<uint8_t>(width & 0xFF),
                               static_cast<uint8_t>(componentCount)};
  for (int id = 1; id <= componentCount; ++id) {
    data.insert(data.end(), {static_cast<uint8_t>(id), 0x11, 0});
  }
  return data;
}

/// A quantization table of ones, and Huffman tables with one code each: the bit 0. It means "no
/// difference" in the first table, and "no more coefficients in this block" in the second.
const std::vector<uint8_t> kJpegTables = Concatenate({
    {0xFF, 0xDB, 0, 67, 0},
    std::vector<uint8_t>(64, 1),
    {0xFF, 0xC4, 0, 38},
    {0x00, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {0x10, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
});

/// A scan of two blocks without coefficients, which are gray (128).
const std::vector<uint8_t> kGrayJpegScan =
    Concatenate({kJpegTables, {0xFF, 0xDA, 0, 8, 1, 1, 0, 0, 63, 0, 0x0F}});

/// Like \ref kGrayJpegScan, for the first scan of a progressive image.
const std::vector<uint8_t> kFirstProgressiveJpegScan =
    Concatenate({kJpegTables, {0xFF, 0xDA, 0, 8, 1, 1, 0, 0, 0, 0, 0x3F}});

/// The pixels of the two scans above.
RendererBitmap GrayBitmap16x8() {
  std::vector<uint8_t> pixels;
  for (int i = 0; i < 16 * 8; ++i) {
    pixels.insert(pixels.end(), {128, 128, 128, 255});
  }
  return RendererBitmap{.dimensions = Vector2i(16, 8),
                        .pixels = std::move(pixels),
                        .rowBytes = 16 * 4,
                        .alphaType = AlphaType::Unpremultiplied};
}

/// Cases that need a WebP decoder; the build without one covers its refusal below.
class ImageLoaderWebp : public testing::Test {
protected:
  void SetUp() override {
    if (!ImageLoader::IsWebpBuiltIn()) {
      GTEST_SKIP() << "This build has no WebP decoder";
    }
  }
};

TEST(ImageLoader, CorruptRasterDataUrlReturnsDataCorrupt) {
  NullResourceLoader resourceLoader;
  ImageLoader imageLoader(resourceLoader);

  ImageLoader::Result result = imageLoader.fromUri("data:image/png;base64,AAAA");

  ExpectImageLoaderError(result, UrlLoaderError::DataCorrupt);
}

TEST(ImageLoader, RejectsMagiclessTgaDecodeBomb) {
  // Regression: an 18-byte TGA header declaring 8000x8000. TGA has no magic
  // bytes, so a decoder that detects it from its header fields iterates the full
  // declared pixel grid regardless of input size (CPU-exhaustion decode-bomb). Only
  // PNG/JPEG/GIF/WebP are supported, so this must be rejected before any decode.
  StaticResourceLoader resourceLoader(std::vector<uint8_t>{0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00,
                                                           0x00, 0x00, 0x00, 0x00, 0x00, 0x40, 0x1F,
                                                           0x40, 0x1F, 0x08, 0x00});
  ImageLoader imageLoader(resourceLoader);

  ImageLoader::Result result = imageLoader.fromUri("bomb");

  ExpectImageLoaderError(result, UrlLoaderError::DataCorrupt);
}

TEST(ImageLoader, OversizedPngHeaderReturnsDataCorruptBeforeDecode) {
  StaticResourceLoader resourceLoader(PngHeaderWithDimensions(20000, 1));
  ImageLoader imageLoader(resourceLoader);

  ImageLoader::Result result = imageLoader.fromUri("oversized.png");

  ExpectImageLoaderError(result, UrlLoaderError::DataCorrupt);
}

TEST(ImageLoader, RejectsUnsupportedRasterMimeType) {
  NullResourceLoader resourceLoader;
  ImageLoader imageLoader(resourceLoader);

  ImageLoader::Result result = imageLoader.fromUri("data:image/bmp;base64,AAAA");

  ExpectImageLoaderError(result, UrlLoaderError::UnsupportedFormat);
}

TEST(ImageLoader, AllowsSupportedRasterMimeTypesBeforeDecode) {
  NullResourceLoader resourceLoader;
  ImageLoader imageLoader(resourceLoader);

  ExpectImageLoaderError(imageLoader.fromUri("data:image/jpeg;base64,AAAA"),
                         UrlLoaderError::DataCorrupt);
  ExpectImageLoaderError(imageLoader.fromUri("data:image/jpg;base64,AAAA"),
                         UrlLoaderError::DataCorrupt);
  ExpectImageLoaderError(imageLoader.fromUri("data:image/gif;base64,AAAA"),
                         UrlLoaderError::DataCorrupt);
  ExpectImageLoaderError(imageLoader.fromUri("data:image/webp;base64,AAAA"),
                         UrlLoaderError::DataCorrupt);
}

TEST_F(ImageLoaderWebp, LoadsExternalDataAndUntypedWebpWithExactPixels) {
  const std::vector<uint8_t> webp =
      ReadRunfileBytes("third_party/resvg-test-suite/resources/image.webp");
  const std::vector<uint8_t> png =
      ReadRunfileBytes("third_party/resvg-test-suite/resources/image.png");
  StaticResourceLoader pngResource(png);
  ImageLoader pngLoader(pngResource);
  const ImageLoader::Result pngResult = pngLoader.fromUri("image.png");
  const auto* expectedImage = std::get_if<ImageResource>(&pngResult);
  ASSERT_THAT(expectedImage, testing::NotNull());
  const RendererBitmap expected = BitmapOf(*expectedImage);

  StaticResourceLoader externalResource(webp);
  ImageLoader externalLoader(externalResource);
  const ImageLoader::Result externalResult = externalLoader.fromUri("image.webp");
  const auto* externalImage = std::get_if<ImageResource>(&externalResult);
  ASSERT_THAT(externalImage, testing::NotNull());
  editor::tests::CompareBitmapToBitmap(BitmapOf(*externalImage), expected, "external_webp_decode",
                                       editor::tests::PixelmatchIdentityParams());

  NullResourceLoader nullResource;
  ImageLoader dataLoader(nullResource);
  const ImageLoader::Result dataResult =
      dataLoader.fromUri("data:image/webp;base64," + EncodeBase64Data(webp));
  const auto* dataImage = std::get_if<ImageResource>(&dataResult);
  ASSERT_THAT(dataImage, testing::NotNull());
  editor::tests::CompareBitmapToBitmap(BitmapOf(*dataImage), expected, "data_webp_decode",
                                       editor::tests::PixelmatchIdentityParams());

  StaticResourceLoader untypedResource(webp);
  ImageLoader untypedLoader(untypedResource);
  const ImageLoader::Result untypedResult = untypedLoader.fromUri("image.bin");
  const auto* untypedImage = std::get_if<ImageResource>(&untypedResult);
  ASSERT_THAT(untypedImage, testing::NotNull());
  editor::tests::CompareBitmapToBitmap(BitmapOf(*untypedImage), expected, "untyped_webp_decode",
                                       editor::tests::PixelmatchIdentityParams());
}

TEST_F(ImageLoaderWebp, RejectsWebpBeforeDecodeWhenBudgetsRefuseItsRgbaSize) {
  const std::vector<uint8_t> webp =
      ReadRunfileBytes("third_party/resvg-test-suite/resources/image.webp");
  constexpr std::size_t kDecodedBytes = 64u * 64u * 4u;
  StaticResourceLoader limitedResource(webp);
  ImageLoader limitedLoader(limitedResource, UrlLoader::kDefaultMaximumResourceSize, nullptr,
                            kDecodedBytes - 1u);
  ExpectImageLoaderError(limitedLoader.fromUri("image.webp"), UrlLoaderError::ResourceTooLarge);

  StaticResourceLoader refusedResource(webp);
  std::size_t requestedBytes = 0;
  ImageLoader refusedLoader(refusedResource, UrlLoader::kDefaultMaximumResourceSize, nullptr,
                            ImageLoader::kDefaultMaximumDecodedImageSize, [&](std::size_t bytes) {
                              requestedBytes = bytes;
                              return false;
                            });
  ExpectImageLoaderError(refusedLoader.fromUri("image.webp"), UrlLoaderError::ResourceTooLarge);
  EXPECT_EQ(requestedBytes, kDecodedBytes);
  EXPECT_TRUE(refusedLoader.decodedImageAdmissionRefused());
}

/// Reads one of the small WebP files the image fuzzer also starts from.
std::vector<uint8_t> ReadWebpCorpusBytes(std::string_view name) {
  return ReadRunfileBytes("donner/svg/resources/tests/image_loader_corpus/" + std::string(name));
}

/// Loads \p bytes as an external `.webp`, as a typed data URL and as an untyped resource, with an
/// admission callback that records every reservation request.
struct WebpLoadAttempts {
  std::vector<ImageLoader::Result> results;
  std::vector<std::size_t> admissionRequests;
};

WebpLoadAttempts LoadWebpThroughEveryPath(const std::vector<uint8_t>& bytes) {
  WebpLoadAttempts attempts;
  const auto admission = [&attempts](std::size_t requested) {
    attempts.admissionRequests.push_back(requested);
    return true;
  };
  for (const std::string_view url : {"image.webp", "image.bin"}) {
    StaticResourceLoader resource(bytes);
    ImageLoader loader(resource, UrlLoader::kDefaultMaximumResourceSize, nullptr,
                       ImageLoader::kDefaultMaximumDecodedImageSize, admission);
    attempts.results.push_back(loader.fromUri(url));
  }
  NullResourceLoader nullResource;
  ImageLoader dataLoader(nullResource, UrlLoader::kDefaultMaximumResourceSize, nullptr,
                         ImageLoader::kDefaultMaximumDecodedImageSize, admission);
  attempts.results.push_back(
      dataLoader.fromUri("data:image/webp;base64," + EncodeBase64Data(bytes)));
  return attempts;
}

TEST_F(ImageLoaderWebp, DecodesLosslessWebpAlphaAsUnpremultipliedRgba) {
  const WebpLoadAttempts attempts =
      LoadWebpThroughEveryPath(ReadWebpCorpusBytes("valid-1x1-lossless-alpha.webp"));
  for (const ImageLoader::Result& result : attempts.results) {
    EXPECT_THAT(
        result,
        testing::VariantWith<ImageResource>(testing::AllOf(
            testing::Field("width", &ImageResource::width, 1),
            testing::Field("height", &ImageResource::height, 1),
            testing::Field("data", &ImageResource::data, testing::ElementsAre(255, 0, 0, 128)))));
  }
  EXPECT_THAT(attempts.admissionRequests, testing::ElementsAre(4u, 4u, 4u));
}

TEST_F(ImageLoaderWebp, WebpDecodedLimitAdmitsExactRgbaSizeAndRefusesOneByteLess) {
  const std::vector<uint8_t> webp = ReadWebpCorpusBytes("valid-4x4-lossy.webp");
  constexpr std::size_t kDecodedBytes = 4u * 4u * 4u;

  StaticResourceLoader exactResource(webp);
  ImageLoader exactLoader(exactResource, UrlLoader::kDefaultMaximumResourceSize, nullptr,
                          kDecodedBytes);
  EXPECT_THAT(exactLoader.fromUri("image.webp"),
              testing::VariantWith<ImageResource>(testing::AllOf(
                  testing::Field("width", &ImageResource::width, 4),
                  testing::Field("height", &ImageResource::height, 4),
                  testing::Field("data", &ImageResource::data, testing::SizeIs(kDecodedBytes)))));

  StaticResourceLoader limitedResource(webp);
  ImageLoader limitedLoader(limitedResource, UrlLoader::kDefaultMaximumResourceSize, nullptr,
                            kDecodedBytes - 1u);
  ExpectImageLoaderError(limitedLoader.fromUri("image.webp"), UrlLoaderError::ResourceTooLarge);
}

TEST_F(ImageLoaderWebp, AnimatedWebpGivesItsFirstFrameAndTheAnimation) {
  const WebpLoadAttempts attempts =
      LoadWebpThroughEveryPath(ReadWebpCorpusBytes("valid-animated-two-frames.webp"));
  const RendererBitmap expected{
      .dimensions = Vector2i(2, 2),
      .pixels = {255, 0, 0, 255, 255, 0, 0, 255, 255, 0, 0, 255, 255, 0, 0, 255},
      .rowBytes = 8,
      .alphaType = AlphaType::Unpremultiplied,
  };
  ASSERT_THAT(attempts.results, testing::SizeIs(3));
  for (std::size_t i = 0; i < attempts.results.size(); ++i) {
    const auto* image = std::get_if<ImageResource>(&attempts.results[i]);
    ASSERT_THAT(image, testing::NotNull()) << "path " << i;
    EXPECT_THAT(image->width, testing::Eq(2));
    EXPECT_THAT(image->height, testing::Eq(2));
    EXPECT_THAT(image->animation,
                testing::Pointee(testing::Property("frameCount", &ImageAnimation::frameCount, 2u)));
    editor::tests::CompareBitmapToBitmap(BitmapOf(*image), expected,
                                         "animated_webp_first_frame_" + std::to_string(i),
                                         editor::tests::PixelmatchIdentityParams());
  }
  EXPECT_THAT(attempts.admissionRequests, testing::ElementsAre(16u, 16u, 16u));
}

TEST_F(ImageLoaderWebp, RefusedAnimationLeavesTheFirstFrameOfAWebp) {
  StaticResourceLoader resource(ReadWebpCorpusBytes("valid-animated-two-frames.webp"));
  std::vector<std::size_t> requests;
  ImageLoader loader(resource, UrlLoader::kDefaultMaximumResourceSize, nullptr,
                     ImageLoader::kDefaultMaximumDecodedImageSize, {}, [&](std::size_t bytes) {
                       requests.push_back(bytes);
                       return false;
                     });
  EXPECT_THAT(loader.fromUri("image.webp"),
              testing::VariantWith<ImageResource>(testing::AllOf(
                  testing::Field("data", &ImageResource::data, testing::SizeIs(16)),
                  testing::Field("animation", &ImageResource::animation, testing::IsNull()))));
  EXPECT_THAT(requests, testing::ElementsAre(testing::Gt(0u)));
  EXPECT_THAT(loader.decodedImageAdmissionRefused(), testing::IsFalse());
}

TEST_F(ImageLoaderWebp, AnimatedWebpWithoutAUsableFirstFrameFailsLikeAStillOne) {
  const auto load = [](std::string_view name) {
    return LoadWebpThroughEveryPath(ReadWebpCorpusBytes(name)).results;
  };
  EXPECT_THAT(load("malformed-animated-truncated.webp"),
              testing::Each(testing::VariantWith<UrlLoaderError>(UrlLoaderError::DataCorrupt)));
  EXPECT_THAT(
      load("exceeds-working-memory-animated-first-frame.webp"),
      testing::Each(testing::VariantWith<UrlLoaderError>(UrlLoaderError::ResourceTooLarge)));
}

TEST_F(ImageLoaderWebp, RefusesAnimatedWebpHeaderWithoutFramesBeforeReservingPixels) {
  // An animation header declaring the largest 16777216x16777216 canvas with no frame data.
  const WebpLoadAttempts attempts = LoadWebpThroughEveryPath(
      ReadWebpCorpusBytes("malformed-animated-header-only-max-canvas.webp"));
  EXPECT_THAT(attempts.results,
              testing::Each(testing::VariantWith<UrlLoaderError>(UrlLoaderError::DataCorrupt)));
  EXPECT_THAT(attempts.admissionRequests, testing::IsEmpty());
}

TEST_F(ImageLoaderWebp, RefusesWebpDeclaringMaximumDimensionsBeforeReservingPixels) {
  // 16384x16384 RGBA is 1 GiB, declared by a 26-byte file with no pixel data.
  const WebpLoadAttempts attempts =
      LoadWebpThroughEveryPath(ReadWebpCorpusBytes("huge-dimensions-lossless.webp"));
  EXPECT_THAT(
      attempts.results,
      testing::Each(testing::VariantWith<UrlLoaderError>(UrlLoaderError::ResourceTooLarge)));
  EXPECT_THAT(attempts.admissionRequests, testing::IsEmpty());
}

TEST_F(ImageLoaderWebp, TruncatedWebpIsCorruptOnEveryPath) {
  const WebpLoadAttempts attempts =
      LoadWebpThroughEveryPath(ReadWebpCorpusBytes("malformed-truncated-lossless.webp"));
  EXPECT_THAT(attempts.results,
              testing::Each(testing::VariantWith<UrlLoaderError>(UrlLoaderError::DataCorrupt)));
}

TEST_F(ImageLoaderWebp, RefusesCanvasThatDisagreesWithItsFrameBeforeReservingPixels) {
  // An extended header declares an 8x8 canvas around a 4x4 lossy frame.
  const WebpLoadAttempts attempts =
      LoadWebpThroughEveryPath(ReadWebpCorpusBytes("malformed-canvas-frame-mismatch.webp"));
  EXPECT_THAT(attempts.results,
              testing::Each(testing::VariantWith<UrlLoaderError>(UrlLoaderError::DataCorrupt)));
  EXPECT_THAT(attempts.admissionRequests, testing::IsEmpty());
}

TEST_F(ImageLoaderWebp, ExtendedHeaderWithoutAFrameIsCorrupt) {
  // A still file that ends after its canvas size: only the decode finds that the frame is missing.
  const WebpLoadAttempts attempts =
      LoadWebpThroughEveryPath(ReadWebpCorpusBytes("malformed-canvas-header-only.webp"));
  EXPECT_THAT(attempts.results,
              testing::Each(testing::VariantWith<UrlLoaderError>(UrlLoaderError::DataCorrupt)));
  EXPECT_THAT(attempts.admissionRequests, testing::Each(16u * 16u * 4u));
}

TEST_F(ImageLoaderWebp, RefusesAFileThatNeedsTooMuchWorkingMemory) {
  const WebpLoadAttempts attempts =
      LoadWebpThroughEveryPath(ReadWebpCorpusBytes("exceeds-working-memory-32x32.webp"));
  EXPECT_THAT(
      attempts.results,
      testing::Each(testing::VariantWith<UrlLoaderError>(UrlLoaderError::ResourceTooLarge)));
}

TEST_F(ImageLoaderWebp, DecodesLosslessAtTheLargestAdmittedSize) {
  // 4096x4096 pixels of one color, 64 MiB decoded, as for the other formats. The padding after the
  // image keeps the file within the limit on decoded bytes per input byte.
  std::vector<uint8_t> webp = {'R',  'I',  'F',  'F',  26,   0,    0,    0,    'W',
                               'E',  'B',  'P',  'V',  'P',  '8',  'L',  13,   0,
                               0,    0,    0x2f, 0xff, 0xcf, 0xff, 0x13, 0x28, 0x48,
                               0x21, 0x0a, 0x53, 0xc0, 0x02, 0x00, 0x00};
  webp.resize(16384);
  StaticResourceLoader resource(webp);
  ImageLoader loader(resource);
  const ImageLoader::Result result = loader.fromUri("image.webp");
  ASSERT_THAT(result, testing::VariantWith<ImageResource>(testing::_));
  const ImageResource& image = std::get<ImageResource>(result);
  EXPECT_THAT(image, testing::AllOf(testing::Field("width", &ImageResource::width, 4096),
                                    testing::Field("height", &ImageResource::height, 4096)));
  ASSERT_EQ(image.data.size(), ImageLoader::kDefaultMaximumDecodedImageSize);
  EXPECT_THAT(std::vector<uint8_t>(image.data.end() - 4, image.data.end()),
              testing::ElementsAre(16, 32, 48, 128));
}

TEST_F(ImageLoaderWebp, DecodesLossyWebpAlphaAsUnpremultipliedRgba) {
  // One color, with alpha rising by 17 per pixel from fully transparent to opaque.
  std::vector<uint8_t> expected;
  for (int alpha = 0; alpha <= 255; alpha += 17) {
    expected.insert(expected.end(), {199, 40, 39, static_cast<uint8_t>(alpha)});
  }
  const WebpLoadAttempts attempts =
      LoadWebpThroughEveryPath(ReadWebpCorpusBytes("valid-4x4-lossy-alpha.webp"));
  EXPECT_THAT(attempts.results, testing::Each(testing::VariantWith<ImageResource>(
                                    testing::Field("data", &ImageResource::data, expected))));
}

// PNG and JPEG color profiles and orientation are ignored too.
TEST_F(ImageLoaderWebp, IgnoresColorProfileAndOrientation) {
  const auto decode = [](std::string_view name) {
    StaticResourceLoader resource(ReadWebpCorpusBytes(name));
    ImageLoader loader(resource);
    const ImageLoader::Result result = loader.fromUri("image.webp");
    const auto* image = std::get_if<ImageResource>(&result);
    return image != nullptr ? image->data : std::vector<uint8_t>();
  };

  const std::vector<uint8_t> plain = decode("valid-4x4-lossy.webp");
  EXPECT_THAT(plain, testing::SizeIs(4u * 4u * 4u));
  EXPECT_THAT(decode("valid-4x4-lossy-icc-exif.webp"), testing::ElementsAreArray(plain));
}

TEST_F(ImageLoaderWebp, ContentsSelectTheDecoderWhicheverRasterTypeIsDeclared) {
  const std::string webp =
      EncodeBase64Data(ReadRunfileBytes("third_party/resvg-test-suite/resources/image.webp"));
  const std::string png =
      EncodeBase64Data(ReadRunfileBytes("third_party/resvg-test-suite/resources/image.png"));
  NullResourceLoader nullResource;
  ImageLoader loader(nullResource);
  for (const std::string& url : {"data:image/png;base64," + webp, "data:image/gif;base64," + webp,
                                 "data:image/webp;base64," + png, "data:;base64," + webp}) {
    EXPECT_THAT(loader.fromUri(url), testing::VariantWith<ImageResource>(testing::AllOf(
                                         testing::Field("width", &ImageResource::width, 64),
                                         testing::Field("height", &ImageResource::height, 64))))
        << url.substr(0, 24);
  }
  ExpectImageLoaderError(loader.fromUri("data:image/bmp;base64," + webp),
                         UrlLoaderError::UnsupportedFormat);
}

TEST(ImageLoader, WebpIsBuiltInWhenTheBuildSettingSaysSo) {
  const char* expected = std::getenv("DONNER_EXPECT_WEBP_BUILT_IN");
  if (expected == nullptr) {
    GTEST_SKIP() << "Only the Bazel build states which configuration it expects";
  }
  EXPECT_EQ(ImageLoader::IsWebpBuiltIn(), std::string_view(expected) == "1");
}

TEST(ImageLoader, BuildWithoutWebpRefusesItAndStillLoadsOtherFormats) {
  if (ImageLoader::IsWebpBuiltIn()) {
    GTEST_SKIP() << "This build decodes WebP";
  }
  for (const std::string_view name :
       {"valid-1x1-lossless-alpha.webp", "valid-4x4-lossy.webp", "valid-animated-two-frames.webp",
        "huge-dimensions-lossless.webp"}) {
    const WebpLoadAttempts attempts = LoadWebpThroughEveryPath(ReadWebpCorpusBytes(name));
    EXPECT_THAT(attempts.results,
                testing::Each(testing::VariantWith<UrlLoaderError>(UrlLoaderError::WebpNotBuiltIn)))
        << name;
    EXPECT_THAT(attempts.admissionRequests, testing::IsEmpty()) << name;
  }

  StaticResourceLoader pngResource(
      ReadRunfileBytes("third_party/resvg-test-suite/resources/image.png"));
  ImageLoader pngLoader(pngResource);
  EXPECT_THAT(pngLoader.fromUri("image.png"), testing::VariantWith<ImageResource>(testing::_));
}

TEST(ImageLoader, LoadsPngDataUrl) {
  NullResourceLoader resourceLoader;
  ImageLoader imageLoader(resourceLoader);

  ImageLoader::Result result = imageLoader.fromUri(
      "data:image/png;base64,"
      "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mP8/x8AAwMCAO+"
      "/p9sAAAAASUVORK5CYII=");

  ASSERT_TRUE(std::holds_alternative<ImageResource>(result));
  const ImageResource& image = std::get<ImageResource>(result);
  EXPECT_EQ(image.width, 1);
  EXPECT_EQ(image.height, 1);
  EXPECT_EQ(image.data.size(), 4u);
}

TEST(ImageLoader, PngDataUrlFragmentIsNotData) {
  NullResourceLoader resourceLoader;
  ImageLoader imageLoader(resourceLoader);

  EXPECT_THAT(
      imageLoader.fromUri("data:image/png;base64,"
                          "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mP8/x8AAwMCAO+"
                          "/p9sAAAAASUVORK5CYII=#fragment"),
      testing::VariantWith<ImageResource>(testing::Field(&ImageResource::width, 1)));
}

TEST(ImageLoader, RoutesExplicitSvgMimeTypeToSvgContent) {
  NullResourceLoader resourceLoader;
  ImageLoader imageLoader(resourceLoader);

  ImageLoader::Result result = imageLoader.fromUri("data:image/svg+xml,%3Csvg/%3E");

  ASSERT_TRUE(std::holds_alternative<SvgImageContent>(result));
  const SvgImageContent& svg = std::get<SvgImageContent>(result);
  EXPECT_EQ(std::string(svg.data.begin(), svg.data.end()), "<svg/>");
}

TEST(ImageLoader, SniffsSvgContentWhenMimeTypeIsEmpty) {
  NullResourceLoader resourceLoader;
  ImageLoader imageLoader(resourceLoader);

  ImageLoader::Result result = imageLoader.fromUri("data:,%20%09%0D%0A%3Csvg/%3E");

  ASSERT_TRUE(std::holds_alternative<SvgImageContent>(result));
  const SvgImageContent& svg = std::get<SvgImageContent>(result);
  EXPECT_EQ(std::string(svg.data.begin(), svg.data.end()), " \t\r\n<svg/>");
}

TEST(ImageLoader, SniffsSvgzMagicWhenMimeTypeIsEmpty) {
  StaticResourceLoader resourceLoader({0x1F, 0x8B, 0x08});
  ImageLoader imageLoader(resourceLoader);

  ImageLoader::Result result = imageLoader.fromUri("image.bin");

  ASSERT_TRUE(std::holds_alternative<SvgImageContent>(result));
  const SvgImageContent& svg = std::get<SvgImageContent>(result);
  EXPECT_EQ(svg.data, (std::vector<uint8_t>{0x1F, 0x8B, 0x08}));
}

TEST(ImageLoader, RejectsPartialSvgzMagicAsRasterData) {
  StaticResourceLoader resourceLoader({0x1F, 0x00});
  ImageLoader imageLoader(resourceLoader);

  ExpectImageLoaderError(imageLoader.fromUri("image.bin"), UrlLoaderError::DataCorrupt);
}

TEST(ImageLoader, EmptyMimeTypeNonSvgContentFallsThroughToRasterDecode) {
  NullResourceLoader resourceLoader;
  ImageLoader imageLoader(resourceLoader);

  ExpectImageLoaderError(imageLoader.fromUri("data:,%20%09%0D%0A"), UrlLoaderError::DataCorrupt);
  ExpectImageLoaderError(imageLoader.fromUri("data:,A"), UrlLoaderError::DataCorrupt);
  ExpectImageLoaderError(imageLoader.fromUri("data:,AB"), UrlLoaderError::DataCorrupt);
}

TEST(ImageLoader, RejectsPngHeadersWithInvalidDimensions) {
  {
    StaticResourceLoader resourceLoader(PngHeaderWithDimensions(1, 20000));
    ImageLoader imageLoader(resourceLoader);
    ExpectImageLoaderError(imageLoader.fromUri("too-tall.png"), UrlLoaderError::DataCorrupt);
  }
  {
    StaticResourceLoader resourceLoader(PngHeaderWithDimensions(16384, 16384));
    ImageLoader imageLoader(resourceLoader);
    ExpectImageLoaderError(imageLoader.fromUri("too-large.png"), UrlLoaderError::ResourceTooLarge);
  }
  {
    StaticResourceLoader resourceLoader(PngHeaderWithDimensions(0, 1));
    ImageLoader imageLoader(resourceLoader);
    ExpectImageLoaderError(imageLoader.fromUri("zero-width.png"), UrlLoaderError::DataCorrupt);
  }
  {
    StaticResourceLoader resourceLoader(PngHeaderWithDimensions(1, 0));
    ImageLoader imageLoader(resourceLoader);
    ExpectImageLoaderError(imageLoader.fromUri("zero-height.png"), UrlLoaderError::DataCorrupt);
  }
}

TEST(ImageLoader, EmptyIdatBeforePixelData) {
  NullResourceLoader resourceLoader;
  ImageLoader imageLoader(resourceLoader);
  const auto result = imageLoader.fromUri(
      "data:image/"
      "png;base64,"
      "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAAAElEQVQ1rwYeAAAADUlEQVR4nGMQ0bD5DwACRAF4aig0"
      "hQAAAABJRU5ErkJggg==");
  const auto* image = std::get_if<ImageResource>(&result);
  ASSERT_THAT(image, testing::NotNull());
  EXPECT_EQ(image->width, 1);
  EXPECT_EQ(image->height, 1);
  EXPECT_THAT(image->data, testing::ElementsAre(20, 40, 60, 255));
}

TEST(ImageLoader, RejectsDecodedImageBeforeAllocationWhenOverConfiguredLimit) {
  const std::vector<uint8_t> png = {
      0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x48,
      0x44, 0x52, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x08, 0x04, 0x00, 0x00,
      0x00, 0xB5, 0x1C, 0x0C, 0x02, 0x00, 0x00, 0x00, 0x0B, 0x49, 0x44, 0x41, 0x54, 0x78,
      0xDA, 0x63, 0xFC, 0xFF, 0x1F, 0x00, 0x03, 0x03, 0x02, 0x00, 0xEF, 0xBF, 0xA7, 0xDB,
      0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82,
  };
  StaticResourceLoader resourceLoader(png);
  ImageLoader imageLoader(resourceLoader, UrlLoader::kDefaultMaximumResourceSize, nullptr, 3);

  ExpectImageLoaderError(imageLoader.fromUri("one-pixel.png"), UrlLoaderError::ResourceTooLarge);
}

TEST(ImageLoader, RejectsTinyGifWithProductionDecodeAmplification) {
  const std::string path = Runfiles::instance().Rlocation(
      "donner/svg/resources/tests/image_loader_corpus/regression-gif-declared-canvas.gif");
  std::ifstream input(path, std::ios::binary);
  ASSERT_TRUE(input.is_open()) << path;
  const std::vector<uint8_t> gif(std::istreambuf_iterator<char>{input}, {});
  ASSERT_EQ(gif.size(), 77u);

  StaticResourceLoader resourceLoader(gif);
  ImageLoader imageLoader(resourceLoader);
  ExpectImageLoaderError(imageLoader.fromUri("declared-canvas.gif"),
                         UrlLoaderError::ResourceTooLarge);
}

TEST(ImageLoader, AmplificationBudgetDoesNotRoundUpToConfiguredLimit) {
  std::vector<uint8_t> png = PngHeaderWithDimensions(513, 512);
  png.resize(256, 0);
  StaticResourceLoader resourceLoader(png);
  ImageLoader imageLoader(resourceLoader, UrlLoader::kDefaultMaximumResourceSize, nullptr,
                          513u * 512u * 4u);

  ExpectImageLoaderError(imageLoader.fromUri("declared-canvas.png"),
                         UrlLoaderError::ResourceTooLarge);
}

TEST(ImageLoader, ProductionBudgetDecodesLargeValidPng) {
  const std::string path = Runfiles::instance().Rlocation(
      "donner/svg/resources/tests/image_loader_production_corpus/valid-2048x2048-uniform.png");
  std::ifstream input(path, std::ios::binary);
  ASSERT_TRUE(input.is_open()) << path;
  const std::vector<uint8_t> png(std::istreambuf_iterator<char>{input}, {});
  ASSERT_EQ(png.size(), 16375u);

  StaticResourceLoader resourceLoader(png);
  ImageLoader productionLoader(resourceLoader);
  const auto result = productionLoader.fromUri("large-valid.png");
  const auto* image = std::get_if<ImageResource>(&result);
  ASSERT_NE(image, nullptr) << "Result alternative index: " << result.index();
  EXPECT_EQ(image->data.size(), 16u * 1024u * 1024u);

  ImageLoader fastFuzzBudgetLoader(resourceLoader, UrlLoader::kDefaultMaximumResourceSize, nullptr,
                                   1u * 1024u * 1024u);
  ExpectImageLoaderError(fastFuzzBudgetLoader.fromUri("large-valid.png"),
                         UrlLoaderError::ResourceTooLarge);
}

TEST(ImageLoader, ChargesRawAndDecodedBytesToSharedBudget) {
  const std::vector<uint8_t> png = {
      0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x48,
      0x44, 0x52, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x08, 0x04, 0x00, 0x00,
      0x00, 0xB5, 0x1C, 0x0C, 0x02, 0x00, 0x00, 0x00, 0x0B, 0x49, 0x44, 0x41, 0x54, 0x78,
      0xDA, 0x63, 0xFC, 0xFF, 0x1F, 0x00, 0x03, 0x03, 0x02, 0x00, 0xEF, 0xBF, 0xA7, 0xDB,
      0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82,
  };

  {
    StaticResourceLoader resourceLoader(png);
    size_t remainingBytes = png.size() + 3;
    ImageLoader imageLoader(resourceLoader, UrlLoader::kDefaultMaximumResourceSize,
                            &remainingBytes);
    ExpectImageLoaderError(imageLoader.fromUri("one-pixel.png"), UrlLoaderError::ResourceTooLarge);
    EXPECT_EQ(remainingBytes, 0u);
  }

  {
    StaticResourceLoader resourceLoader(png);
    size_t remainingBytes = png.size() + 4;
    ImageLoader imageLoader(resourceLoader, UrlLoader::kDefaultMaximumResourceSize,
                            &remainingBytes);
    ASSERT_TRUE(std::holds_alternative<ImageResource>(imageLoader.fromUri("one-pixel.png")));
    EXPECT_EQ(remainingBytes, 0u);
  }
}

TEST(ImageLoader, ReturnsDataCorruptWhenInfoSucceedsButDecodeFails) {
  StaticResourceLoader resourceLoader(PngHeaderWithDimensions(1, 1));
  ImageLoader imageLoader(resourceLoader);

  ExpectImageLoaderError(imageLoader.fromUri("missing-idat.png"), UrlLoaderError::DataCorrupt);
}

TEST(ImageLoader, PngAdmissionRunsAfterTheHeaderAndBeforeThePixels) {
  std::size_t requestedBytes = 0;
  const auto load = [&requestedBytes](const std::vector<uint8_t>& png, bool admit) {
    requestedBytes = 0;
    StaticResourceLoader resourceLoader(png);
    ImageLoader imageLoader(resourceLoader, UrlLoader::kDefaultMaximumResourceSize, nullptr,
                            ImageLoader::kDefaultMaximumDecodedImageSize, [&](std::size_t bytes) {
                              requestedBytes = bytes;
                              return admit;
                            });
    ImageLoader::Result result = imageLoader.fromUri("image.png");
    EXPECT_THAT(imageLoader.decodedImageAdmissionRefused(),
                testing::Eq(!admit && requestedBytes != 0));
    return result;
  };

  // This file has a valid header, but no pixel data.
  const std::vector<uint8_t> withoutPixels = PngHeaderWithDimensions(3, 2);
  ExpectImageLoaderError(load(withoutPixels, /*admit=*/true), UrlLoaderError::DataCorrupt);
  EXPECT_THAT(requestedBytes, testing::Eq(3u * 2u * 4u));
  ExpectImageLoaderError(load(withoutPixels, /*admit=*/false), UrlLoaderError::ResourceTooLarge);
  EXPECT_THAT(requestedBytes, testing::Eq(3u * 2u * 4u));

  std::vector<uint8_t> truncated = withoutPixels;
  truncated.pop_back();
  ExpectImageLoaderError(load(truncated, /*admit=*/false), UrlLoaderError::DataCorrupt);
  EXPECT_THAT(requestedBytes, testing::Eq(0u));
}

TEST(ImageLoader, LoadsSequentialAndCutOffProgressiveJpeg) {
  const std::vector<uint8_t> sequential =
      Concatenate({JpegHeader(kSequentialJpeg, 16, 8, 1), kGrayJpegScan, {0xFF, 0xD9}});
  // This file has the first of its scans, and no end-of-image marker.
  const std::vector<uint8_t> cutOff =
      Concatenate({JpegHeader(kProgressiveJpeg, 16, 8, 1), kFirstProgressiveJpegScan});
  for (const std::vector<uint8_t>& jpeg : {sequential, cutOff}) {
    StaticResourceLoader resourceLoader(jpeg);
    ImageLoader imageLoader(resourceLoader);
    const ImageLoader::Result result = imageLoader.fromUri("image.jpg");
    const auto* image = std::get_if<ImageResource>(&result);
    ASSERT_THAT(image, testing::NotNull());
    editor::tests::CompareBitmapToBitmap(BitmapOf(*image), GrayBitmap16x8(), "jpeg_gray",
                                         editor::tests::PixelmatchIdentityParams());
  }
}

TEST(ImageLoader, JpegAdmissionRunsAfterTheHeaderAndBeforeThePixels) {
  std::size_t requestedBytes = 0;
  const auto load = [&requestedBytes](const std::vector<uint8_t>& jpeg, bool admit) {
    requestedBytes = 0;
    StaticResourceLoader resourceLoader(jpeg);
    ImageLoader imageLoader(resourceLoader, UrlLoader::kDefaultMaximumResourceSize, nullptr,
                            ImageLoader::kDefaultMaximumDecodedImageSize, [&](std::size_t bytes) {
                              requestedBytes = bytes;
                              return admit;
                            });
    ImageLoader::Result result = imageLoader.fromUri("image.jpg");
    EXPECT_THAT(imageLoader.decodedImageAdmissionRefused(),
                testing::Eq(!admit && requestedBytes != 0));
    return result;
  };

  // The header of this file is valid, but its scan is for a component that does not exist.
  const std::vector<uint8_t> invalidScan =
      Concatenate({JpegHeader(kSequentialJpeg, 3, 2, 1), {0xFF, 0xDA, 0, 8, 1, 9, 0, 0, 63, 0}});
  ExpectImageLoaderError(load(invalidScan, /*admit=*/true), UrlLoaderError::DataCorrupt);
  EXPECT_THAT(requestedBytes, testing::Eq(3u * 2u * 4u));
  ExpectImageLoaderError(load(invalidScan, /*admit=*/false), UrlLoaderError::ResourceTooLarge);
  EXPECT_THAT(requestedBytes, testing::Eq(3u * 2u * 4u));

  ExpectImageLoaderError(load({0xFF, 0xD8, 0xFF, 0xD9}, /*admit=*/false),
                         UrlLoaderError::DataCorrupt);
  EXPECT_THAT(requestedBytes, testing::Eq(0u));
}

TEST(ImageLoader, RejectsJpegWithTooLargeDimensions) {
  // The last one also needs more memory than a 32-bit build can address, which must not matter.
  for (const auto& [width, height] :
       {std::pair(16385, 1), std::pair(1, 16385), std::pair(65535, 65535)}) {
    SCOPED_TRACE(testing::Message() << width << "x" << height);
    StaticResourceLoader resourceLoader(JpegHeader(kProgressiveJpeg, width, height, 4));
    ImageLoader imageLoader(resourceLoader);
    ExpectImageLoaderError(imageLoader.fromUri("image.jpg"), UrlLoaderError::DataCorrupt);
  }
}

TEST(ImageLoader, WorkingMemoryDoesNotRefuseAJpegWithinTheDecodedLimit) {
  // Progressive images with four components need the most memory for their pixels. The small ones
  // need more than 25/8 of the size of the pixels.
  for (const auto& [width, height] : {std::pair(1, 1), std::pair(9, 9), std::pair(1, 16384),
                                      std::pair(16384, 1), std::pair(16384, 16)}) {
    for (const int components : {1, 3, 4}) {
      SCOPED_TRACE(testing::Message() << width << "x" << height << ", " << components);
      StaticResourceLoader resourceLoader(JpegHeader(kProgressiveJpeg, width, height, components));
      const std::size_t rgbaBytes =
          static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4u;
      ImageLoader imageLoader(resourceLoader, UrlLoader::kDefaultMaximumResourceSize, nullptr,
                              rgbaBytes);
      EXPECT_THAT(imageLoader.fromUri("image.jpg"),
                  testing::VariantWith<ImageResource>(
                      testing::AllOf(testing::Field("width", &ImageResource::width, width),
                                     testing::Field("height", &ImageResource::height, height))));

      ImageLoader smallerLoader(resourceLoader, UrlLoader::kDefaultMaximumResourceSize, nullptr,
                                rgbaBytes - 1u);
      ExpectImageLoaderError(smallerLoader.fromUri("image.jpg"), UrlLoaderError::ResourceTooLarge);
    }
  }
}

TEST(ImageLoader, RejectsPngWithTruncatedDeclaredIdat) {
  // Regression: a 69-byte truncated PNG whose second IDAT chunk declares a
  // 0x40000000-byte payload while only four payload bytes are present.
  // A decoder that sizes a buffer from the declared length before checking that
  // the data exists requests a 2 GiB allocation here and exceeds libFuzzer's
  // memory limit. The corpus seed `regression-png-truncated-idat.png` of
  // image_loader_fuzzer is the same file; this test pins the loader's rejection
  // contract.
  StaticResourceLoader resourceLoader(std::vector<uint8_t>{
      0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A,  // PNG signature
      0x00, 0x00, 0x00, 0x0D, 'I',  'H',  'D',  'R',   // IHDR, 13 bytes
      0x00, 0x00, 0x00, 0x0B,                          // width 11
      0x00, 0x00, 0x04, 0x05,                          // height 1029
      0x08, 0x02, 0x00, 0x00, 0x00,                    // bit depth 8, color type 2
      0x90, 0x77, 0x53, 0xDE,                          // IHDR CRC
      0x00, 0x00, 0x00, 0x0C, 'I',  'D',  'A',  'T',   // IDAT, 12 bytes
      0x78, 0x9C, 0x6B, 0xF8, 0xCF, 0xC0, 0x00, 0x01,
      0x03, 0x01, 0xE5, 0x00, 0xC9, 0xDE, 0x92, 0xEF,  // IDAT CRC
      0x40, 0x00, 0x00, 0x00, 'I',  'D',  'A',  'T',   // IDAT declaring 0x40000000
      0x78, 0x42, 0x60, 0x82,                          // only four payload bytes present
  });
  ImageLoader imageLoader(resourceLoader);

  ExpectImageLoaderError(imageLoader.fromUri("truncated-idat.png"), UrlLoaderError::DataCorrupt);
}

TEST(ImageLoader, LoadsPngWithAncillaryChunkAndSplitIdat) {
  // The declared-length walk must accept well-formed PNGs that carry ancillary
  // chunks and split the zlib stream across multiple IDAT chunks. Both IDAT
  // chunks carry zero CRCs, which the decoder does not verify.
  StaticResourceLoader resourceLoader(std::vector<uint8_t>{
      0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A,  // PNG signature
      0x00, 0x00, 0x00, 0x0D, 'I',  'H',  'D',  'R',   // IHDR, 13 bytes
      0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,  // 1x1
      0x08, 0x04, 0x00, 0x00, 0x00,                    // bit depth 8, grayscale+alpha
      0xB5, 0x1C, 0x0C, 0x02,                          // IHDR CRC
      0x00, 0x00, 0x00, 0x00, 't',  'E',  'X',  't',   // empty tEXt chunk
      0x00, 0x00, 0x00, 0x00,                          // CRC (not verified)
      0x00, 0x00, 0x00, 0x05, 'I',  'D',  'A',  'T',   // first IDAT, 5 bytes
      0x78, 0xDA, 0x63, 0xFC, 0xFF, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x00, 0x00, 0x06, 'I',  'D',  'A',  'T',  // second IDAT, 6 bytes
      0x1F, 0x00, 0x03, 0x03, 0x02, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x00, 'I',  'E',  'N',  'D',  // IEND
      0xAE, 0x42, 0x60, 0x82,                               // IEND CRC
  });
  ImageLoader imageLoader(resourceLoader);

  ImageLoader::Result result = imageLoader.fromUri("split-idat.png");

  ASSERT_TRUE(std::holds_alternative<ImageResource>(result));
  const ImageResource& image = std::get<ImageResource>(result);
  EXPECT_EQ(image.width, 1);
  EXPECT_EQ(image.height, 1);
  EXPECT_EQ(image.data.size(), 4u);
}

TEST(ImageLoader, HttpsRasterUsesCallerBytesAndHonorsResourcePolicy) {
  const std::vector<uint8_t> png = {
      0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x48,
      0x44, 0x52, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x08, 0x04, 0x00, 0x00,
      0x00, 0xB5, 0x1C, 0x0C, 0x02, 0x00, 0x00, 0x00, 0x0B, 0x49, 0x44, 0x41, 0x54, 0x78,
      0xDA, 0x63, 0xFC, 0xFF, 0x1F, 0x00, 0x03, 0x03, 0x02, 0x00, 0xEF, 0xBF, 0xA7, 0xDB,
      0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82,
  };
  constexpr std::string_view url = "https://example.invalid/pixel.png";
  StaticResourceLoader supplied(png);
  ImageLoader accepted(supplied);
  const auto result = accepted.fromUri(url);
  const auto* image = std::get_if<ImageResource>(&result);
  ASSERT_THAT(image, testing::NotNull());
  EXPECT_EQ(image->width, 1);
  EXPECT_EQ(image->height, 1);
  EXPECT_THAT(image->data, testing::SizeIs(4));
  EXPECT_THAT(supplied.requests(), testing::ElementsAre(url));

  ImageLoader bounded(supplied, png.size() - 1);
  ExpectImageLoaderError(bounded.fromUri(url), UrlLoaderError::ResourceTooLarge);
  NullResourceLoader denied;
  ImageLoader blocked(denied);
  ExpectImageLoaderError(blocked.fromUri(url), UrlLoaderError::NotFound);
}

TEST(ImageLoader, HttpsSvgUsesCallerBytesAndHonorsResourcePolicy) {
  constexpr std::string_view source =
      R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="8" height="8"><rect width="8" height="8"/></svg>)svg";
  const std::vector<uint8_t> bytes(source.begin(), source.end());
  constexpr std::string_view url = "https://example.invalid/image.svg";
  StaticResourceLoader supplied(bytes);
  ImageLoader accepted(supplied);
  const auto result = accepted.fromUri(url);
  EXPECT_THAT(result, testing::VariantWith<SvgImageContent>(testing::Field(
                          &SvgImageContent::data, testing::ElementsAreArray(bytes))));
  EXPECT_THAT(supplied.requests(), testing::ElementsAre(url));

  ImageLoader bounded(supplied, bytes.size() - 1);
  ExpectImageLoaderError(bounded.fromUri(url), UrlLoaderError::ResourceTooLarge);
  NullResourceLoader denied;
  ImageLoader blocked(denied);
  ExpectImageLoaderError(blocked.fromUri(url), UrlLoaderError::NotFound);
}

TEST(ImageLoader, ReturnsUrlLoaderErrors) {
  NullResourceLoader resourceLoader;
  ImageLoader imageLoader(resourceLoader);

  ExpectImageLoaderError(imageLoader.fromUri("missing.png"), UrlLoaderError::NotFound);
}

std::vector<uint8_t> BuildPartialFirstFrameGif(uint8_t backgroundIndex,
                                               uint16_t delayCentiseconds = 0) {
  // 8x8 logical screen with a 4-entry global color table:
  //   0: black, 1: pure red, 2: pure green, 3: pure blue.
  std::vector<uint8_t> gif = {
      'G',  'I',
      'F',  '8',
      '9',  'a',  // Signature
      8,    0,
      8,    0,  // Logical screen 8x8
      0x81, backgroundIndex,
      0,  // Global table (4 entries), bg index
      0,    0,
      0,  // Index 0: black
      255,  0,
      0,  // Index 1: red
      0,    255,
      0,  // Index 2: green
      0,    0,
      255,  // Index 3: blue
  };
  if (delayCentiseconds > 0) {
    gif.insert(gif.end(), {0x21, 0xF9, 4, 0, static_cast<uint8_t>(delayCentiseconds & 0xFFu),
                           static_cast<uint8_t>((delayCentiseconds >> 8u) & 0xFFu), 0, 0});
  }
  // 4x4 frame at (0, 0), non-interlaced, using the global color table.
  gif.insert(gif.end(), {0x2C, 0, 0, 0, 0, 4, 0, 4, 0, 0});

  // LZW stream (minimum code size 2): emit clear (4) + index 2 for each of the 16 pixels, then
  // end-of-information (5), so code width stays 3 bits throughout.
  std::vector<uint8_t> packed;
  uint32_t bits = 0;
  int bitCount = 0;
  const auto pushCode = [&](uint32_t code) {
    bits |= code << bitCount;
    bitCount += 3;
    while (bitCount >= 8) {
      packed.push_back(static_cast<uint8_t>(bits & 0xFFu));
      bits >>= 8;
      bitCount -= 8;
    }
  };
  for (int i = 0; i < 16; ++i) {
    pushCode(4);
    pushCode(2);
  }
  pushCode(5);
  if (bitCount > 0) {
    packed.push_back(static_cast<uint8_t>(bits & 0xFFu));
  }

  gif.push_back(2);  // LZW minimum code size.
  gif.push_back(static_cast<uint8_t>(packed.size()));
  gif.insert(gif.end(), packed.begin(), packed.end());
  gif.push_back(0);     // Block terminator.
  gif.push_back(0x3B);  // Trailer.
  return gif;
}

RendererBitmap ExpectedPartialFirstFrameBitmap() {
  RendererBitmap expected;
  expected.dimensions = Vector2i(8, 8);
  expected.rowBytes = 8u * 4u;
  expected.alphaType = AlphaType::Unpremultiplied;
  expected.pixels.assign(8u * 8u * 4u, 0);
  for (int y = 0; y < 4; ++y) {
    for (int x = 0; x < 4; ++x) {
      const size_t offset = (static_cast<size_t>(y) * 8u + static_cast<size_t>(x)) * 4u;
      expected.pixels[offset + 1] = 255;
      expected.pixels[offset + 3] = 255;
    }
  }
  return expected;
}

TEST(ImageLoader, GifUncoveredFirstFramePixelsAreTransparent) {
  StaticResourceLoader resourceLoader(BuildPartialFirstFrameGif(/*backgroundIndex=*/1));
  ImageLoader imageLoader(resourceLoader);

  const ImageLoader::Result result = imageLoader.fromUri("uncovered.gif");
  const auto* image = std::get_if<ImageResource>(&result);
  ASSERT_THAT(image, testing::NotNull());
  ASSERT_THAT(image->width, testing::Eq(8));
  ASSERT_THAT(image->height, testing::Eq(8));

  RendererBitmap actual;
  actual.dimensions = Vector2i(image->width, image->height);
  actual.rowBytes = static_cast<size_t>(image->width) * 4u;
  actual.alphaType = AlphaType::Unpremultiplied;
  actual.pixels = image->data;
  editor::tests::CompareBitmapToBitmap(actual, ExpectedPartialFirstFrameBitmap(),
                                       "gif_loader_uncovered_pixels_transparent",
                                       editor::tests::PixelmatchIdentityParams());
}

TEST(ImageLoader, GifFirstFrameWithMaximumDelayStillLoads) {
  StaticResourceLoader resourceLoader(
      BuildPartialFirstFrameGif(/*backgroundIndex=*/1, /*delayCentiseconds=*/0xFFFF));
  ImageLoader imageLoader(resourceLoader);

  const ImageLoader::Result result = imageLoader.fromUri("max-delay.gif");
  const auto* image = std::get_if<ImageResource>(&result);
  ASSERT_THAT(image, testing::NotNull());
  ASSERT_THAT(image->width, testing::Eq(8));
  ASSERT_THAT(image->height, testing::Eq(8));

  RendererBitmap actual;
  actual.dimensions = Vector2i(image->width, image->height);
  actual.rowBytes = static_cast<size_t>(image->width) * 4u;
  actual.alphaType = AlphaType::Unpremultiplied;
  actual.pixels = image->data;
  editor::tests::CompareBitmapToBitmap(actual, ExpectedPartialFirstFrameBitmap(),
                                       "gif_loader_max_delay_first_frame",
                                       editor::tests::PixelmatchIdentityParams());
}

TEST(ImageLoader, GifAdmissionRefusalSetsFlagAndSkipsCorruptInputs) {
  {
    StaticResourceLoader resourceLoader(BuildPartialFirstFrameGif(/*backgroundIndex=*/1));
    size_t admittedBytes = 0;
    ImageLoader imageLoader(resourceLoader, UrlLoader::kDefaultMaximumResourceSize, nullptr,
                            ImageLoader::kDefaultMaximumDecodedImageSize, [&](size_t bytes) {
                              admittedBytes = bytes;
                              return false;
                            });
    ExpectImageLoaderError(imageLoader.fromUri("refused.gif"), UrlLoaderError::ResourceTooLarge);
    EXPECT_THAT(admittedBytes, testing::Eq(8u * 8u * 4u));
    EXPECT_THAT(imageLoader.decodedImageAdmissionRefused(), testing::IsTrue());
  }
  {
    // Truncated after logical screen descriptor: must fail with DataCorrupt before admission runs.
    StaticResourceLoader resourceLoader(
        std::vector<uint8_t>{'G', 'I', 'F', '8', '9', 'a', 8, 0, 8, 0, 0x81, 1, 0});
    bool admissionCalled = false;
    ImageLoader imageLoader(resourceLoader, UrlLoader::kDefaultMaximumResourceSize, nullptr,
                            ImageLoader::kDefaultMaximumDecodedImageSize, [&](size_t) {
                              admissionCalled = true;
                              return true;
                            });
    ExpectImageLoaderError(imageLoader.fromUri("corrupt.gif"), UrlLoaderError::DataCorrupt);
    EXPECT_THAT(admissionCalled, testing::IsFalse());
    EXPECT_THAT(imageLoader.decodedImageAdmissionRefused(), testing::IsFalse());
  }
}

std::vector<uint8_t> MakeSolidTwoFrameGif() {
  GifEncoder encoder({.width = 4, .height = 4, .loopCount = 2});
  std::vector<uint8_t> red(4u * 4u * 4u, 0);
  std::vector<uint8_t> green(4u * 4u * 4u, 0);
  for (size_t i = 0; i < red.size(); i += 4) {
    red[i] = 255;
    red[i + 3] = 255;
    green[i + 1] = 255;
    green[i + 3] = 255;
  }
  EXPECT_TRUE(encoder.addFrame(red, 0, 10));
  EXPECT_TRUE(encoder.addFrame(green, 0, 15));
  return encoder.finish();
}

TEST(ImageLoader, MultiFrameGifAttachesAnimationAndSingleFrameLeavesNull) {
  {
    StaticResourceLoader resourceLoader(BuildPartialFirstFrameGif(/*backgroundIndex=*/1));
    bool animationAdmissionCalled = false;
    ImageLoader imageLoader(resourceLoader, UrlLoader::kDefaultMaximumResourceSize, nullptr,
                            ImageLoader::kDefaultMaximumDecodedImageSize, {}, [&](size_t) {
                              animationAdmissionCalled = true;
                              return true;
                            });
    const ImageLoader::Result result = imageLoader.fromUri("single.gif");
    const auto* image = std::get_if<ImageResource>(&result);
    ASSERT_THAT(image, testing::NotNull());
    EXPECT_THAT(image->animation, testing::IsNull());
    EXPECT_THAT(animationAdmissionCalled, testing::IsFalse());
  }
  {
    StaticResourceLoader resourceLoader(MakeSolidTwoFrameGif());
    size_t animationBytesAdmitted = 0;
    ImageLoader imageLoader(resourceLoader, UrlLoader::kDefaultMaximumResourceSize, nullptr,
                            ImageLoader::kDefaultMaximumDecodedImageSize, {}, [&](size_t bytes) {
                              animationBytesAdmitted = bytes;
                              return true;
                            });
    const ImageLoader::Result result = imageLoader.fromUri("anim.gif");
    const auto* image = std::get_if<ImageResource>(&result);
    ASSERT_THAT(image, testing::NotNull());
    ASSERT_THAT(image->animation, testing::NotNull());
    EXPECT_THAT(image->animation->frameCount(), testing::Eq(2u));
    EXPECT_THAT(animationBytesAdmitted, testing::Eq(image->animation->heldBytes()));
  }
  {
    // Refusing animationAdmission degrades gracefully to static frame 0 without latching refusal.
    StaticResourceLoader resourceLoader(MakeSolidTwoFrameGif());
    ImageLoader imageLoader(resourceLoader, UrlLoader::kDefaultMaximumResourceSize, nullptr,
                            ImageLoader::kDefaultMaximumDecodedImageSize, {},
                            [](size_t) { return false; });
    const ImageLoader::Result result = imageLoader.fromUri("anim-refused.gif");
    const auto* image = std::get_if<ImageResource>(&result);
    ASSERT_THAT(image, testing::NotNull());
    EXPECT_THAT(image->width, testing::Eq(4));
    EXPECT_THAT(image->height, testing::Eq(4));
    EXPECT_THAT(image->animation, testing::IsNull());
    EXPECT_THAT(imageLoader.decodedImageAdmissionRefused(), testing::IsFalse());
  }
}

/// Returns a valid 2x2 RGBA PNG (74 bytes encoded, 16 bytes decoded).
std::vector<uint8_t> GoodTinyPng() {
  return {
      0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44,
      0x52, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x02, 0x08, 0x06, 0x00, 0x00, 0x00, 0x72,
      0xB6, 0x0D, 0x24, 0x00, 0x00, 0x00, 0x11, 0x49, 0x44, 0x41, 0x54, 0x78, 0xDA, 0x63, 0xF8,
      0xCF, 0xC0, 0xF0, 0x1F, 0x84, 0x19, 0x60, 0x0C, 0x00, 0x47, 0xCA, 0x07, 0xF9, 0x1A, 0xB6,
      0xF1, 0xA9, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82,
  };
}

/// Checks that \p good decodes once and charges its encoded and decoded bytes, and that \p damaged
/// fails with `DataCorrupt` after admission while deducting both encoded bytes and
/// `expectedWidth * expectedHeight * 4` from the shared budget.
void VerifyDamagedAfterHeaderChargesDecodedBytes(std::string_view label,
                                                 const std::vector<uint8_t>& good,
                                                 const std::vector<uint8_t>& damaged,
                                                 int expectedWidth, int expectedHeight) {
  SCOPED_TRACE(testing::Message() << label);
  const size_t expectedDecodedBytes =
      static_cast<size_t>(expectedWidth) * static_cast<size_t>(expectedHeight) * 4u;
  constexpr size_t kHeadroom = 64u;

  {
    size_t remainingBytes = good.size() + expectedDecodedBytes + kHeadroom;
    StaticResourceLoader resourceLoader(good);
    ImageLoader loader(resourceLoader, UrlLoader::kDefaultMaximumResourceSize, &remainingBytes);
    EXPECT_THAT(
        loader.fromUri("good.bin"),
        testing::VariantWith<ImageResource>(testing::AllOf(
            testing::Field("width", &ImageResource::width, expectedWidth),
            testing::Field("height", &ImageResource::height, expectedHeight),
            testing::Field("data", &ImageResource::data, testing::SizeIs(expectedDecodedBytes)))))
        << "input=" << label << " good file failed to decode";
    EXPECT_THAT(remainingBytes, testing::Eq(kHeadroom))
        << "input=" << label << " good file encodedBytes=" << good.size()
        << " decodedBytes=" << expectedDecodedBytes;
  }

  {
    size_t remainingBytes = damaged.size() + expectedDecodedBytes + kHeadroom;
    size_t admittedBytes = 0;
    StaticResourceLoader resourceLoader(damaged);
    ImageLoader loader(resourceLoader, UrlLoader::kDefaultMaximumResourceSize, &remainingBytes,
                       ImageLoader::kDefaultMaximumDecodedImageSize, [&](size_t bytes) {
                         admittedBytes = bytes;
                         return true;
                       });
    EXPECT_THAT(loader.fromUri("damaged.bin"),
                testing::VariantWith<UrlLoaderError>(UrlLoaderError::DataCorrupt))
        << "input=" << label;
    EXPECT_THAT(admittedBytes, testing::Eq(expectedDecodedBytes)) << "input=" << label;
    EXPECT_THAT(remainingBytes, testing::Eq(kHeadroom))
        << "input=" << label << " encodedBytes=" << damaged.size()
        << " decodedBytes=" << expectedDecodedBytes;
  }
}

TEST(ImageLoader, DamagedRasterAfterHeaderChargesDecodedBytes) {
  {
    const std::vector<uint8_t> goodPng = GoodTinyPng();
    std::vector<uint8_t> damagedPng = goodPng;
    // Corrupt the zlib stream header inside IDAT while leaving IHDR and chunk lengths valid.
    ASSERT_GT(damagedPng.size(), 41u);
    damagedPng[41] ^= 0xFFu;
    VerifyDamagedAfterHeaderChargesDecodedBytes("png", goodPng, damagedPng, 2, 2);
  }
  {
    const std::vector<uint8_t> goodJpeg =
        Concatenate({JpegHeader(kSequentialJpeg, 16, 8, 1), kGrayJpegScan, {0xFF, 0xD9}});
    std::vector<uint8_t> damagedJpeg = goodJpeg;
    // Change the SOS component ID to one not declared in the frame header.
    ASSERT_EQ(damagedJpeg[damagedJpeg.size() - 8u], 1u);
    damagedJpeg[damagedJpeg.size() - 8u] = 9u;
    VerifyDamagedAfterHeaderChargesDecodedBytes("jpeg", goodJpeg, damagedJpeg, 16, 8);
  }
  {
    const std::vector<uint8_t> goodGif = BuildPartialFirstFrameGif(/*backgroundIndex=*/1);
    std::vector<uint8_t> damagedGif = goodGif;
    // Corrupt the LZW payload near the end while keeping the sub-block framing intact.
    ASSERT_GT(damagedGif.size(), 4u);
    damagedGif[damagedGif.size() - 4u] = 0xFFu;
    VerifyDamagedAfterHeaderChargesDecodedBytes("gif", goodGif, damagedGif, 8, 8);
  }
}

TEST_F(ImageLoaderWebp, DamagedWebpAfterHeaderChargesDecodedBytes) {
  const std::vector<uint8_t> goodWebp = ReadWebpCorpusBytes("valid-1x1-lossless-alpha.webp");
  ASSERT_GT(goodWebp.size(), 6u);
  std::vector<uint8_t> damagedWebp = goodWebp;
  // Cut off the end of the VP8L bitstream after the dimensions header.
  damagedWebp.resize(damagedWebp.size() - 6u);
  VerifyDamagedAfterHeaderChargesDecodedBytes("webp", goodWebp, damagedWebp, 1, 1);
}

TEST(ImageLoader, SecondDamagedImageOverSharedLimitIsRefusedBeforeDecode) {
  std::vector<uint8_t> damagedGif = BuildPartialFirstFrameGif(/*backgroundIndex=*/1);
  ASSERT_GT(damagedGif.size(), 4u);
  damagedGif[damagedGif.size() - 4u] = 0xFFu;

  constexpr size_t kDecodedBytes = 8u * 8u * 4u;
  // Budget fits encoded bytes for two images plus 1.5x one decoded image.
  size_t remainingBytes = 2u * damagedGif.size() + kDecodedBytes + kDecodedBytes / 2u;
  size_t admissionCalls = 0;
  StaticResourceLoader resourceLoader(damagedGif);
  ImageLoader imageLoader(resourceLoader, UrlLoader::kDefaultMaximumResourceSize, &remainingBytes,
                          ImageLoader::kDefaultMaximumDecodedImageSize, [&](size_t) {
                            ++admissionCalls;
                            return true;
                          });

  EXPECT_THAT(imageLoader.fromUri("first-damaged.gif"),
              testing::VariantWith<UrlLoaderError>(UrlLoaderError::DataCorrupt))
      << "input=first-damaged.gif";
  EXPECT_THAT(admissionCalls, testing::Eq(1u)) << "input=first-damaged.gif";
  EXPECT_THAT(remainingBytes, testing::Eq(damagedGif.size() + kDecodedBytes / 2u))
      << "input=first-damaged.gif";

  EXPECT_THAT(imageLoader.fromUri("second-damaged.gif"),
              testing::VariantWith<UrlLoaderError>(UrlLoaderError::ResourceTooLarge))
      << "input=second-damaged.gif";
  EXPECT_THAT(admissionCalls, testing::Eq(1u))
      << "input=second-damaged.gif must be refused before admission and decode";
  EXPECT_THAT(remainingBytes, testing::Eq(0u)) << "input=second-damaged.gif";
}

TEST(ImageLoader, DamagedHeaderAndRefusedAdmissionChargeNoDecodedBytes) {
  constexpr size_t kHeadroom = 256u;
  const std::vector<std::pair<std::string_view, std::vector<uint8_t>>> damagedHeaders = {
      {"png-truncated-header", {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00}},
      {"png-zero-width", PngHeaderWithDimensions(0, 1)},
      {"jpeg-missing-sof", {0xFF, 0xD8, 0xFF, 0xD9}},
      {"gif-truncated-after-screen", {'G', 'I', 'F', '8', '9', 'a', 8, 0, 8, 0, 0x81, 1, 0}},
  };
  for (const auto& [label, bytes] : damagedHeaders) {
    SCOPED_TRACE(testing::Message() << label);
    size_t remainingBytes = bytes.size() + kHeadroom;
    bool admissionCalled = false;
    StaticResourceLoader resourceLoader(bytes);
    ImageLoader loader(resourceLoader, UrlLoader::kDefaultMaximumResourceSize, &remainingBytes,
                       ImageLoader::kDefaultMaximumDecodedImageSize, [&](size_t) {
                         admissionCalled = true;
                         return true;
                       });
    EXPECT_THAT(loader.fromUri("bad-header.bin"),
                testing::VariantWith<UrlLoaderError>(UrlLoaderError::DataCorrupt))
        << "input=" << label;
    EXPECT_THAT(admissionCalled, testing::IsFalse()) << "input=" << label;
    EXPECT_THAT(remainingBytes, testing::Eq(kHeadroom))
        << "input=" << label << " encodedBytes=" << bytes.size();
  }

  // Admission callback refusal also leaves decoded bytes uncharged and does not zero the budget.
  const std::vector<uint8_t> goodPng = GoodTinyPng();
  size_t remainingBytes = goodPng.size() + kHeadroom;
  StaticResourceLoader resourceLoader(goodPng);
  ImageLoader refusingLoader(resourceLoader, UrlLoader::kDefaultMaximumResourceSize,
                             &remainingBytes, ImageLoader::kDefaultMaximumDecodedImageSize,
                             [](size_t) { return false; });
  EXPECT_THAT(refusingLoader.fromUri("refused.png"),
              testing::VariantWith<UrlLoaderError>(UrlLoaderError::ResourceTooLarge))
      << "input=refused.png";
  EXPECT_THAT(refusingLoader.decodedImageAdmissionRefused(), testing::IsTrue());
  EXPECT_THAT(remainingBytes, testing::Eq(kHeadroom))
      << "input=refused.png encodedBytes=" << goodPng.size();
}

TEST(RasterImageDecoder, DecodesAJpegOfTheAdmittedSize) {
  constexpr std::size_t kMaximumBytes = 16u * 8u * 4u;
  const std::vector<uint8_t> jpeg =
      Concatenate({JpegHeader(kSequentialJpeg, 16, 8, 1), kGrayJpegScan, {0xFF, 0xD9}});
  const std::optional<details::RasterImageInfo> info =
      details::InspectRasterImage(jpeg, kMaximumBytes);
  ASSERT_THAT(info, testing::Optional(details::RasterImageInfo{16, 8, kMaximumBytes}));
  EXPECT_THAT(details::InspectRasterImage(jpeg, kMaximumBytes - 1u), testing::Eq(std::nullopt));

  const std::optional<ImageResource> image = details::DecodeRasterImage(jpeg, *info, kMaximumBytes);
  ASSERT_TRUE(image.has_value());
  editor::tests::CompareBitmapToBitmap(BitmapOf(*image), GrayBitmap16x8(), "raster_decoder_jpeg",
                                       editor::tests::PixelmatchIdentityParams());

  const details::RasterImageInfo otherSize{8, 16, kMaximumBytes};
  EXPECT_FALSE(details::DecodeRasterImage(jpeg, otherSize, kMaximumBytes).has_value());
}

TEST(RasterImageDecoder, DecodesTheFirstGifFrameWithoutTheAnimation) {
  constexpr std::size_t kMaximumBytes = 4u * 4u * 4u;
  const std::vector<uint8_t> gif = MakeSolidTwoFrameGif();
  const std::optional<details::RasterImageInfo> info =
      details::InspectRasterImage(gif, kMaximumBytes);
  ASSERT_THAT(info, testing::Optional(details::RasterImageInfo{4, 4, kMaximumBytes}));
  EXPECT_THAT(details::InspectRasterImage(gif, kMaximumBytes - 1u), testing::Eq(std::nullopt));

  const std::optional<ImageResource> image = details::DecodeRasterImage(gif, *info, kMaximumBytes);
  ASSERT_TRUE(image.has_value());
  EXPECT_THAT(image->animation, testing::IsNull());
  std::vector<uint8_t> red;
  for (int i = 0; i < 16; ++i) {
    red.insert(red.end(), {255, 0, 0, 255});
  }
  editor::tests::CompareBitmapToBitmap(BitmapOf(*image),
                                       RendererBitmap{.dimensions = Vector2i(4, 4),
                                                      .pixels = std::move(red),
                                                      .rowBytes = 16,
                                                      .alphaType = AlphaType::Unpremultiplied},
                                       "raster_decoder_first_gif_frame",
                                       editor::tests::PixelmatchIdentityParams());

  const std::vector<uint8_t> headerOnly(gif.begin(), gif.begin() + 13);
  EXPECT_THAT(details::InspectRasterImage(headerOnly, kMaximumBytes), testing::Optional(*info));
  EXPECT_FALSE(details::DecodeRasterImage(headerOnly, *info, kMaximumBytes).has_value());
}

TEST(ImageLoaderTest, RecognizesLottieOnlyWhenBuiltIn) {
  const std::string json = R"({"v":"5.7.0","fr":30,"ip":0,"op":30,"w":64,"h":64,"layers":[]})";
  const std::vector<uint8_t> jsonBytes(json.begin(), json.end());
  const std::vector<uint8_t> zipBytes{'P', 'K', 0x03, 0x04, 0, 0, 0, 0};

  StaticResourceLoader jsonLoader(jsonBytes);
  ImageLoader jsonImageLoader(jsonLoader);
  const ImageLoader::Result jsonResult = jsonImageLoader.fromUri("anim.json?v=1#top");

  StaticResourceLoader zipLoader(zipBytes);
  ImageLoader zipImageLoader(zipLoader);
  const ImageLoader::Result zipResult = zipImageLoader.fromUri("anim.lottie");

  StaticResourceLoader dataLoader({});
  ImageLoader dataImageLoader(dataLoader);
  const ImageLoader::Result dataResult =
      dataImageLoader.fromUri("data:application/lottie+json;base64," + EncodeBase64Data(jsonBytes));
  const ImageLoader::Result upperMimeResult =
      dataImageLoader.fromUri("data:APPLICATION/LOTTIE+JSON;base64," + EncodeBase64Data(jsonBytes));

  if (ImageLoader::IsLottieBuiltIn()) {
    const auto* extJson = std::get_if<LottieImageContent>(&jsonResult);
    ASSERT_THAT(extJson, testing::NotNull());
    EXPECT_THAT(extJson->data, testing::ElementsAreArray(jsonBytes));

    const auto* extZip = std::get_if<LottieImageContent>(&zipResult);
    ASSERT_THAT(extZip, testing::NotNull());
    EXPECT_THAT(extZip->data, testing::ElementsAreArray(zipBytes));

    const auto* inlineJson = std::get_if<LottieImageContent>(&dataResult);
    ASSERT_THAT(inlineJson, testing::NotNull());
    EXPECT_THAT(inlineJson->data, testing::ElementsAreArray(jsonBytes));

    const auto* upperMimeJson = std::get_if<LottieImageContent>(&upperMimeResult);
    ASSERT_THAT(upperMimeJson, testing::NotNull());
    EXPECT_THAT(upperMimeJson->data, testing::ElementsAreArray(jsonBytes));
  } else {
    EXPECT_FALSE(std::holds_alternative<LottieImageContent>(jsonResult));
    EXPECT_FALSE(std::holds_alternative<LottieImageContent>(zipResult));
    EXPECT_FALSE(std::holds_alternative<LottieImageContent>(dataResult));
    EXPECT_FALSE(std::holds_alternative<LottieImageContent>(upperMimeResult));
  }
}

}  // namespace
}  // namespace donner::svg
