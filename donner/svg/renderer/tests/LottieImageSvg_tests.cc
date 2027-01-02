#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <zlib.h>

#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <variant>
#include <vector>

#include "donner/base/ParseWarningSink.h"
#include "donner/base/encoding/Base64.h"
#include "donner/editor/tests/BitmapGoldenCompare.h"
#include "donner/lottie/LottieLimits.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/components/DocumentResourceFamilyBudget.h"
#include "donner/svg/components/animation/AnimationSystem.h"
#include "donner/svg/components/resources/GifPlayback.h"
#include "donner/svg/components/resources/ImageComponent.h"
#include "donner/svg/components/resources/ResourceManagerContext.h"
#include "donner/svg/parser/SVGParser.h"
#include "donner/svg/renderer/RendererDriver.h"
#include "donner/svg/renderer/RendererInterface.h"
#include "donner/svg/renderer/tests/RendererTestBackend.h"
#include "donner/svg/resources/ResourceLoaderInterface.h"

namespace donner::svg {
namespace {

using ::testing::NotNull;

// Moving 16x32 red square from x=0 at t=0s to x=32 at t=1s inside a 64x32 Lottie comp.
constexpr std::string_view kSlidingSquareLottie = R"({
  "v":"5.7.0","fr":30,"ip":0,"op":30,"w":64,"h":32,
  "layers":[{
    "ind":1,"ty":1,"sw":16,"sh":32,"sc":"#ff0000","ip":0,"op":30,"st":0,
    "ks":{"a":{"a":0,"k":[0,0]},
          "p":{"a":1,"k":[{"t":0,"s":[0,0]},{"t":30,"s":[32,0]}]},
          "s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}
  }]
})";

// Full-frame 64x32 blue rectangle for aspect-ratio and clipping comparisons.
constexpr std::string_view kWideBlueLottie = R"({
  "v":"5.7.0","fr":30,"ip":0,"op":30,"w":64,"h":32,
  "layers":[{
    "ind":1,"ty":1,"sw":64,"sh":32,"sc":"#0000ff","ip":0,"op":30,"st":0,
    "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}
  }]
})";

class MemoryResourceLoader final : public ResourceLoaderInterface {
public:
  void add(std::string url, std::vector<uint8_t> bytes) {
    entries_.emplace(std::move(url), std::move(bytes));
  }

  std::variant<std::vector<uint8_t>, ResourceLoaderError> fetchExternalResource(
      std::string_view url) override {
    const auto it = entries_.find(std::string(url));
    if (it == entries_.end()) {
      return ResourceLoaderError::NotFound;
    }
    return it->second;
  }

private:
  std::unordered_map<std::string, std::vector<uint8_t>> entries_;
};

void AppendLe16(std::vector<uint8_t>& out, uint16_t value) {
  out.push_back(static_cast<uint8_t>(value & 0xFFu));
  out.push_back(static_cast<uint8_t>((value >> 8u) & 0xFFu));
}

void AppendLe32(std::vector<uint8_t>& out, uint32_t value) {
  out.push_back(static_cast<uint8_t>(value & 0xFFu));
  out.push_back(static_cast<uint8_t>((value >> 8u) & 0xFFu));
  out.push_back(static_cast<uint8_t>((value >> 16u) & 0xFFu));
  out.push_back(static_cast<uint8_t>((value >> 24u) & 0xFFu));
}

std::vector<uint8_t> BuildStoredDotLottieZip(
    std::string_view animationJson,
    std::string_view manifest = R"({"version":"1","animations":[{"id":"a"}]})") {
  struct Entry {
    std::string_view name;
    std::string_view data;
    uint32_t crc = 0;
    uint32_t offset = 0;
  };
  std::vector<Entry> entries = {
      {.name = "manifest.json", .data = manifest},
      {.name = "animations/a.json", .data = animationJson},
  };
  std::vector<uint8_t> zip;
  for (Entry& e : entries) {
    e.offset = static_cast<uint32_t>(zip.size());
    e.crc = static_cast<uint32_t>(
        crc32(0u, reinterpret_cast<const Bytef*>(e.data.data()), static_cast<uInt>(e.data.size())));
    AppendLe32(zip, 0x04034b50u);
    AppendLe16(zip, 20u);
    AppendLe16(zip, 0u);
    AppendLe16(zip, 0u);
    AppendLe16(zip, 0u);
    AppendLe16(zip, 0u);
    AppendLe32(zip, e.crc);
    AppendLe32(zip, static_cast<uint32_t>(e.data.size()));
    AppendLe32(zip, static_cast<uint32_t>(e.data.size()));
    AppendLe16(zip, static_cast<uint16_t>(e.name.size()));
    AppendLe16(zip, 0u);
    zip.insert(zip.end(), e.name.begin(), e.name.end());
    zip.insert(zip.end(), e.data.begin(), e.data.end());
  }
  const uint32_t cdOffset = static_cast<uint32_t>(zip.size());
  for (const Entry& e : entries) {
    AppendLe32(zip, 0x02014b50u);
    AppendLe16(zip, 20u);
    AppendLe16(zip, 20u);
    AppendLe16(zip, 0u);
    AppendLe16(zip, 0u);
    AppendLe16(zip, 0u);
    AppendLe16(zip, 0u);
    AppendLe32(zip, e.crc);
    AppendLe32(zip, static_cast<uint32_t>(e.data.size()));
    AppendLe32(zip, static_cast<uint32_t>(e.data.size()));
    AppendLe16(zip, static_cast<uint16_t>(e.name.size()));
    AppendLe16(zip, 0u);
    AppendLe16(zip, 0u);
    AppendLe16(zip, 0u);
    AppendLe16(zip, 0u);
    AppendLe32(zip, 0u);
    AppendLe32(zip, e.offset);
    zip.insert(zip.end(), e.name.begin(), e.name.end());
  }
  const uint32_t cdSize = static_cast<uint32_t>(zip.size()) - cdOffset;
  AppendLe32(zip, 0x06054b50u);
  AppendLe16(zip, 0u);
  AppendLe16(zip, 0u);
  AppendLe16(zip, static_cast<uint16_t>(entries.size()));
  AppendLe16(zip, static_cast<uint16_t>(entries.size()));
  AppendLe32(zip, cdSize);
  AppendLe32(zip, cdOffset);
  AppendLe16(zip, 0u);
  return zip;
}

std::vector<uint8_t> ToBytes(std::string_view text) {
  return std::vector<uint8_t>(text.begin(), text.end());
}

SVGDocument ParseSvgOrFail(std::string_view markup, SVGDocument::Settings settings = {},
                           parser::SVGParser::Options options = {}) {
  ParseWarningSink warnings;
  auto result = parser::SVGParser::ParseSVG(markup, warnings, options, std::move(settings));
  EXPECT_FALSE(result.hasError());
  if (result.hasError()) {
    ADD_FAILURE() << "Unexpected SVG parse error: " << result.error().reason;
    ParseWarningSink fallbackWarnings;
    return parser::SVGParser::ParseSVG(
               R"(<svg xmlns="http://www.w3.org/2000/svg" width="1" height="1"/>)",
               fallbackWarnings)
        .result();
  }
  return std::move(result.result());
}

RendererBitmap RenderDocumentWithZeroReadbacks(SVGDocument& document) {
  std::unique_ptr<RendererInterface> renderer = CreateActiveRendererInstance();
  EXPECT_THAT(renderer, NotNull());
  if (!renderer) {
    return {};
  }
  static_cast<void>(renderer->consumeReadbackStats());
  RendererDriver driver(*renderer);
  driver.draw(document);
  EXPECT_EQ(renderer->consumeReadbackStats().count, 0);
  const RendererBitmap bitmap = SnapshotActiveFrame(*renderer);
  static_cast<void>(renderer->consumeReadbackStats());
  return bitmap;
}

void ExpectSvgMatchesOracle(SVGDocument& actualDoc, std::string_view oracleMarkup,
                            std::string_view label) {
  SVGDocument oracleDoc = ParseSvgOrFail(oracleMarkup);
  const RendererBitmap actual = RenderDocumentWithZeroReadbacks(actualDoc);
  const RendererBitmap expected = RenderDocumentWithZeroReadbacks(oracleDoc);
  editor::tests::CompareBitmapToBitmap(actual, expected, label,
                                       editor::tests::PixelmatchIdentityParams());
}

TEST(LottieImageSvgTest, DataUriJsonRendersMatchesOracleWithZeroReadbacks) {
  const std::string dataUri =
      "data:application/lottie+json;base64," + EncodeBase64Data(ToBytes(kSlidingSquareLottie));
  const std::string svg =
      R"(<svg xmlns="http://www.w3.org/2000/svg" width="64" height="32"><image width="64" height="32" href=")" +
      dataUri + R"("/></svg>)";
  SVGDocument doc = ParseSvgOrFail(svg);
  ExpectSvgMatchesOracle(doc,
                         R"(<svg xmlns="http://www.w3.org/2000/svg" width="64" height="32">)"
                         R"(<rect x="0" y="0" width="16" height="32" fill="#ff0000"/></svg>)",
                         "lottie_image_svg_data_uri_t0");
}

TEST(LottieImageSvgTest, ExternalJsonAndDotLottieRenderViaResourceLoader) {
  auto loader = std::make_unique<MemoryResourceLoader>();
  loader->add("anim.json", ToBytes(kSlidingSquareLottie));
  loader->add("anim.lottie", BuildStoredDotLottieZip(kSlidingSquareLottie));

  SVGDocument::Settings settings;
  settings.resourceLoader = std::move(loader);
  SVGDocument doc =
      ParseSvgOrFail(R"(<svg xmlns="http://www.w3.org/2000/svg" width="64" height="64">)"
                     R"(<image x="0" y="0" width="64" height="32" href="anim.json"/>)"
                     R"(<image x="0" y="32" width="64" height="32" href="anim.lottie"/></svg>)",
                     std::move(settings));
  ExpectSvgMatchesOracle(doc,
                         R"(<svg xmlns="http://www.w3.org/2000/svg" width="64" height="64">)"
                         R"(<rect x="0" y="0" width="16" height="64" fill="#ff0000"/></svg>)",
                         "lottie_image_svg_external_json_and_dotlottie");
}

TEST(LottieImageSvgTest, HonorsPreserveAspectRatioAndViewportClip) {
  const std::string dataUri =
      "data:application/lottie+json;base64," + EncodeBase64Data(ToBytes(kWideBlueLottie));

  const std::string meetSvg =
      R"(<svg xmlns="http://www.w3.org/2000/svg" width="64" height="64">)"
      R"(<image x="16" y="16" width="32" height="32" preserveAspectRatio="xMidYMid meet" href=")" +
      dataUri + R"("/></svg>)";
  SVGDocument meetDoc = ParseSvgOrFail(meetSvg);
  ExpectSvgMatchesOracle(meetDoc,
                         R"(<svg xmlns="http://www.w3.org/2000/svg" width="64" height="64">)"
                         R"(<rect x="16" y="24" width="32" height="16" fill="#0000ff"/></svg>)",
                         "lottie_image_svg_par_meet");

  const std::string sliceSvg =
      R"(<svg xmlns="http://www.w3.org/2000/svg" width="64" height="64">)"
      R"(<image x="16" y="16" width="32" height="32" preserveAspectRatio="xMidYMid slice" href=")" +
      dataUri + R"("/></svg>)";
  SVGDocument sliceDoc = ParseSvgOrFail(sliceSvg);
  ExpectSvgMatchesOracle(sliceDoc,
                         R"(<svg xmlns="http://www.w3.org/2000/svg" width="64" height="64">)"
                         R"(<rect x="16" y="16" width="32" height="32" fill="#0000ff"/></svg>)",
                         "lottie_image_svg_par_slice");

  const std::string noneSvg =
      R"(<svg xmlns="http://www.w3.org/2000/svg" width="64" height="64">)"
      R"(<image x="16" y="16" width="32" height="32" preserveAspectRatio="none" href=")" +
      dataUri + R"("/></svg>)";
  SVGDocument noneDoc = ParseSvgOrFail(noneSvg);
  ExpectSvgMatchesOracle(noneDoc,
                         R"(<svg xmlns="http://www.w3.org/2000/svg" width="64" height="64">)"
                         R"(<rect x="16" y="16" width="32" height="32" fill="#0000ff"/></svg>)",
                         "lottie_image_svg_par_none");
}

TEST(LottieImageSvgTest, AppliesTransformsClipPathOpacityAndMask) {
  const std::string dataUri =
      "data:application/lottie+json;base64," + EncodeBase64Data(ToBytes(kWideBlueLottie));
  const std::string svg =
      R"(<svg xmlns="http://www.w3.org/2000/svg" width="64" height="64">)"
      R"(<defs><clipPath id="c"><rect x="16" y="8" width="16" height="16"/></clipPath>)"
      R"(<mask id="m"><rect x="0" y="0" width="64" height="32" fill="white"/></mask></defs>)"
      R"svg(<image x="0" y="0" width="64" height="32" transform="translate(8,8)" )svg"
      R"svg(opacity="0.5" clip-path="url(#c)" mask="url(#m)" href=")svg" +
      dataUri + R"("/></svg>)";
  SVGDocument doc = ParseSvgOrFail(svg);
  ExpectSvgMatchesOracle(
      doc,
      R"(<svg xmlns="http://www.w3.org/2000/svg" width="64" height="64">)"
      R"(<rect x="24" y="16" width="16" height="16" fill="#0000ff" opacity="0.5"/></svg>)",
      "lottie_image_svg_transform_clip_opacity_mask");
}

TEST(LottieImageSvgTest, SynchronizesAnimationClockRestartAndSecureStatic) {
  const std::string dataUri =
      "data:application/lottie+json;base64," + EncodeBase64Data(ToBytes(kSlidingSquareLottie));
  const std::string svg =
      R"(<svg xmlns="http://www.w3.org/2000/svg" width="64" height="32"><image id="anim" width="64" height="32" href=")" +
      dataUri + R"("/></svg>)";

  SVGDocument doc = ParseSvgOrFail(svg);
  doc.setTime(0.5);
  ExpectSvgMatchesOracle(doc,
                         R"(<svg xmlns="http://www.w3.org/2000/svg" width="64" height="32">)"
                         R"(<rect x="16" y="0" width="16" height="32" fill="#ff0000"/></svg>)",
                         "lottie_image_svg_clock_t05");

  const std::optional<double> nextTime =
      components::AnimationSystem().nextAnimationFrameTime(doc.registry());
  ASSERT_TRUE(nextTime.has_value());
  EXPECT_GT(*nextTime, 0.5);

  components::RestartAnimatedImages(doc.registry());
  doc.setTime(0.0);
  ExpectSvgMatchesOracle(doc,
                         R"(<svg xmlns="http://www.w3.org/2000/svg" width="64" height="32">)"
                         R"(<rect x="0" y="0" width="16" height="32" fill="#ff0000"/></svg>)",
                         "lottie_image_svg_clock_restarted");

  SVGDocument::Settings staticSettings;
  staticSettings.processingMode = ProcessingMode::SecureStatic;
  SVGDocument staticDoc = ParseSvgOrFail(svg, std::move(staticSettings));
  staticDoc.setTime(0.5);
  EXPECT_FALSE(
      components::AnimationSystem().nextAnimationFrameTime(staticDoc.registry()).has_value());
  ExpectSvgMatchesOracle(staticDoc,
                         R"(<svg xmlns="http://www.w3.org/2000/svg" width="64" height="32">)"
                         R"(<rect x="0" y="0" width="16" height="32" fill="#ff0000"/></svg>)",
                         "lottie_image_svg_secure_static");
}

TEST(LottieImageSvgTest, ClearsLoadedLottieComponentOnHrefEdit) {
  const std::string dataUri =
      "data:application/lottie+json;base64," + EncodeBase64Data(ToBytes(kSlidingSquareLottie));
  const std::string svg =
      R"(<svg xmlns="http://www.w3.org/2000/svg" width="64" height="32"><image id="anim" width="64" height="32" href=")" +
      dataUri + R"("/></svg>)";
  SVGDocument doc = ParseSvgOrFail(svg);
  static_cast<void>(RenderDocumentWithZeroReadbacks(doc));

  auto image = doc.querySelector("#anim");
  ASSERT_TRUE(image.has_value());
  EXPECT_TRUE(image->entityHandle().all_of<components::LoadedLottieImageComponent>());
  image->setAttribute("href", "");
  EXPECT_FALSE(image->entityHandle().all_of<components::LoadedLottieImageComponent>());
}

TEST(LottieImageSvgTest, BudgetRefusalDoesNotLatchFamilyBudget) {
  const std::string dataUri =
      "data:application/lottie+json;base64," + EncodeBase64Data(ToBytes(kSlidingSquareLottie));
  SVGDocument doc =
      ParseSvgOrFail(R"(<svg xmlns="http://www.w3.org/2000/svg" width="64" height="32">)"
                     R"(<image id="anim" width="64" height="32"/></svg>)");
  components::DocumentResourceFamilyBudget::Limits limits;
  limits.decodedImageBytes = 64u;
  auto family = std::make_shared<components::DocumentResourceFamilyBudget>(limits);
  doc.registry().ctx().get<components::DocumentResourceFamilyContext>().budget = family;

  auto image = doc.querySelector("#anim");
  ASSERT_TRUE(image.has_value());
  image->setAttribute("href", dataUri);
  static_cast<void>(RenderDocumentWithZeroReadbacks(doc));

  EXPECT_FALSE(image->entityHandle().all_of<components::LoadedLottieImageComponent>());
  EXPECT_FALSE(family->securityStats().rejected);
  EXPECT_TRUE(
      family->canReserve(components::DocumentResourceFamilyBudget::Kind::DecodedImage, 64u));
  EXPECT_EQ(family->retainedBytes(components::DocumentResourceFamilyBudget::Kind::DecodedImage),
            0u);
}

/// An animation that is nested deeper than the limit, so it is drawn only in part.
constexpr std::string_view kTooDeepLottie = R"({
  "v":"5.7.0","fr":30,"ip":0,"op":30,"w":64,"h":32,
  "assets":[{"id":"a","layers":[{
    "ind":1,"ty":0,"refId":"a","w":64,"h":32,"ip":0,"op":30,"st":0,
    "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}
  }]}],
  "layers":[{
    "ind":1,"ty":0,"refId":"a","w":64,"h":32,"ip":0,"op":30,"st":0,
    "ks":{"a":{"a":0,"k":[0,0]},"p":{"a":0,"k":[0,0]},"s":{"a":0,"k":[100,100]},"r":{"a":0,"k":0},"o":{"a":0,"k":100}}
  }]
})";

/// Expects that a mask of a white rectangle and an image of \p animation with \p attributes shows
/// its green element, or nothing of it if not \p shown.
void ExpectMaskWithLottieImage(std::string_view animation, std::string_view attributes, bool shown,
                               std::string_view label,
                               std::string_view type = "application/lottie+json") {
  SCOPED_TRACE(label);
  const std::string svg =
      R"(<svg xmlns="http://www.w3.org/2000/svg" width="64" height="32">)"
      R"(<mask id="m" maskUnits="userSpaceOnUse" x="0" y="0" width="64" height="32">)"
      R"(<rect width="64" height="32" fill="white"/>)"
      R"(<image href="data:)" +
      std::string(type) + ";base64," + EncodeBase64Data(ToBytes(animation)) + "\" " +
      std::string(attributes) +
      R"svg(/></mask><rect width="64" height="32" fill="green" mask="url(#m)"/></svg>)svg";
  SVGDocument document = ParseSvgOrFail(svg);
  ExpectSvgMatchesOracle(
      document,
      R"(<svg xmlns="http://www.w3.org/2000/svg" width="64" height="32">)" +
          std::string(shown ? R"(<rect width="64" height="32" fill="green"/>)" : "") + "</svg>",
      label);
}

/// An animation that a limit refuses could have hidden something, so the mask hides everything. A
/// broken one has nothing to hide.
TEST(LottieImageSvgTest, MaskWithARefusedAnimationHidesItsElement) {
  constexpr std::string_view kSize = R"(width="64" height="32")";
  // The frame rate is over the limit.
  ExpectMaskWithLottieImage(R"({"fr":1000,"ip":0,"op":30,"w":64,"h":32,"layers":[]})", kSize,
                            /*shown=*/false, "lottie_mask_refused");
  ExpectMaskWithLottieImage(R"({"fr":)", kSize, /*shown=*/true, "lottie_mask_broken");
}

/// The list of animations in a `.lottie` file has limits of its own.
TEST(LottieImageSvgTest, MaskWithAnAnimationInAFileWithARefusedManifestHidesItsElement) {
  const auto expectMask = [](std::string_view more, bool shown, std::string_view label) {
    const std::vector<uint8_t> file = BuildStoredDotLottieZip(
        R"({"fr":30,"ip":0,"op":30,"w":64,"h":32,"layers":[]})",
        R"({"version":"1","animations":[{"id":"a"}],"x":)" + std::string(more) + "}");
    ExpectMaskWithLottieImage(std::string(file.begin(), file.end()), R"(width="64" height="32")",
                              shown, label, "application/zip+dotlottie");
  };
  expectMask("[]", /*shown=*/true, "lottie_mask_manifest");
  const std::size_t depth = lottie::LottieLimits().maxJsonDepth;
  expectMask(std::string(depth, '[') + std::string(depth, ']'), /*shown=*/false,
             "lottie_mask_manifest_refused");
  expectMask("[", /*shown=*/true, "lottie_mask_manifest_broken");
}

/// The same for an animation that is drawn only in part, but not if the image has no size to show
/// it.
TEST(LottieImageSvgTest, MaskWithAPartlyDrawnAnimationHidesItsElementIfItIsSeen) {
  ExpectMaskWithLottieImage(kTooDeepLottie, R"(width="64" height="32")", /*shown=*/false,
                            "lottie_mask_partly_drawn");
  ExpectMaskWithLottieImage(kTooDeepLottie, R"(width="0" height="32")", /*shown=*/true,
                            "lottie_mask_partly_drawn_without_size");
}

}  // namespace
}  // namespace donner::svg
