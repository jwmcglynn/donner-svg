#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "donner/svg/resources/GifAnimation.h"
#include "donner/svg/resources/ImageLoader.h"

namespace donner::svg {

namespace {

/// Resource loader that returns the fuzz input verbatim for any URL. This is used to feed raw
/// bytes directly into the raster image decoders (Donner's own, stb_image and libwebp), which are
/// the highest-risk untrusted input surfaces in this directory.
class FuzzResourceLoader : public ResourceLoaderInterface {
public:
  explicit FuzzResourceLoader(std::vector<uint8_t> data) : data_(std::move(data)) {}

  std::variant<std::vector<uint8_t>, ResourceLoaderError> fetchExternalResource(
      std::string_view /*url*/) override {
    return data_;
  }

private:
  std::vector<uint8_t> data_;
};

/// Decodes every frame of an animated image twice, across a restart, checking that the retained
/// bytes stay within two canvases plus one byte per canvas pixel whatever the frames declare, that
/// the canvas keeps its size of \p canvasBytes, and that no more frames play than were admitted.
void DecodeEveryFrame(const ImageAnimation& animation, std::size_t canvasBytes) {
  const std::unique_ptr<ImageFrameDecoder> decoder =
      animation.createDecoder([canvasBytes](std::size_t bytes) {
        if (bytes > canvasBytes * 2u + canvasBytes / 4u) {
          std::abort();
        }
        return true;
      });
  if (decoder == nullptr) {
    std::abort();
  }
  for (int pass = 0; pass < 2; ++pass) {
    std::size_t frames = 0;
    while (decoder->advance()) {
      ++frames;
      if (decoder->canvas().size() != canvasBytes || frames > animation.frameCount() ||
          decoder->decodedBytesForTesting() != std::uint64_t{frames} * canvasBytes) {
        std::abort();
      }
    }
    decoder->restart();
  }
}

}  // namespace

/// Fuzzer entry point, see https://llvm.org/docs/LibFuzzer.html
extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  std::vector<uint8_t> bytes(data, data + size);

  // The short PR-gate corpus keeps its 1 MiB decode budget. The separate nightly target uses the
  // product's 64 MiB budget and a longer per-input deadline, including a valid 16 MiB PNG seed.
  // Both paths also exercise the loader's encoded-to-decoded amplification guard.
#ifdef DONNER_IMAGE_LOADER_FUZZ_PRODUCTION_BUDGET
  const size_t fuzzCanvasCap = ImageLoader::kDefaultMaximumDecodedImageSize;
  const size_t maximumDecodedImageSize = fuzzCanvasCap;
#else
  constexpr size_t kMaximumFuzzDecodedImageSize = 1u << 20;
  const size_t fuzzCanvasCap = kMaximumFuzzDecodedImageSize;
  size_t maximumDecodedImageSize = kMaximumFuzzDecodedImageSize;
  if (size >= 2 && (data[size - 1] & 1u) != 0) {
    maximumDecodedImageSize = 4u * (static_cast<size_t>(data[size - 2]) + 1u);
  }
#endif

  FuzzResourceLoader loader(bytes);
  const bool canAccountInput = size <= UrlLoader::kDefaultMaximumResourceSize &&
                               size <= std::numeric_limits<size_t>::max() - maximumDecodedImageSize;
  size_t remainingResourceBytes =
      canAccountInput ? size + maximumDecodedImageSize : maximumDecodedImageSize;
  ImageLoader imageLoader(loader, UrlLoader::kDefaultMaximumResourceSize, &remainingResourceBytes,
                          maximumDecodedImageSize);

  // Use a fixed URL with a raster image extension. The leading bytes, not the extension, select the
  // decoder, so this exercises PNG, JPEG, GIF, and WebP on arbitrary fuzz bytes.
  auto result = imageLoader.fromUri("fuzz-input.png");
  if (std::holds_alternative<ImageResource>(result)) {
    const ImageResource& image = std::get<ImageResource>(result);
    if (image.data.size() > maximumDecodedImageSize || !canAccountInput ||
        remainingResourceBytes != maximumDecodedImageSize - image.data.size()) {
      std::abort();
    }
    // The GIF index is also checked below, against limits of its own.
    if (image.animation != nullptr &&
        std::uint64_t{image.animation->frameCount()} * image.data.size() <=
            std::uint64_t{fuzzCanvasCap} * 4u) {
      DecodeEveryFrame(*image.animation, image.data.size());
    }
  }

  GifAnimationLimits gifLimits;
  gifLimits.maxDimension = 16384;
  gifLimits.maxDecodedBytesPerInputByte = ImageLoader::kMaximumDecodedBytesPerInputByte;
  gifLimits.minimumDecodedBytes = ImageLoader::kMinimumDecodedImageAllowance;
  std::optional<GifAnimation> animation =
      GifAnimation::Parse(std::make_shared<const std::vector<uint8_t>>(bytes), gifLimits);
  if (animation) {
    if (animation->frames().size() > gifLimits.maxFrames ||
        animation->totalDurationMs() > gifLimits.maxTotalDurationMs ||
        animation->decodedBytesPerPass() > gifLimits.maxDecodedBytesPerPass) {
      std::abort();
    }
    const std::uint64_t canvasBytes =
        std::uint64_t(animation->size().x) * std::uint64_t(animation->size().y) * 4u;
    const std::uint64_t maxFuzzPassBytes = std::uint64_t{fuzzCanvasCap} * 4u;
    if (canvasBytes <= fuzzCanvasCap && animation->decodedBytesPerPass() <= maxFuzzPassBytes) {
      DecodeEveryFrame(*std::make_shared<const GifAnimation>(std::move(*animation)),
                       static_cast<std::size_t>(canvasBytes));
    }
  }

  return 0;
}

}  // namespace donner::svg
