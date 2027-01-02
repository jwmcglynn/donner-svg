#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "donner/base/tests/Runfiles.h"
#include "donner/svg/resources/GifAnimation.h"
#include "donner/svg/resources/ImageLoader.h"

namespace donner::svg {

namespace {

/// Prints the \p expectation that does not hold, with the \p file it is about if any, then aborts.
[[noreturn]] void FuzzInvariantFailed(const char* expectation, const char* file = "") {
  std::fprintf(stderr, "image loader fuzzer: expected %s %s\n", expectation, file);
  std::abort();
}

/// A corpus file that the image loader must decode.
struct ValidSeed {
  const char* path;            ///< Runfiles path of the file.
  std::vector<uint8_t> bytes;  ///< Content of the file.
};

/// Resource loader that returns the fuzz input verbatim for any URL. This is used to feed raw
/// bytes directly into the raster image decoders (Donner's own and libwebp), which are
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

/// Loads the valid GIF and JPEG corpus files once so the fuzzer aborts if any of them is refused
/// instead of decoded by `ImageLoader`.
const std::vector<ValidSeed>& ValidGifAndJpegSeeds() {
  static const std::vector<ValidSeed> seeds = [] {
    static constexpr std::array<const char*, 8> kSeedPaths = {
        "donner/svg/resources/tests/image_loader_corpus/valid-15x13-baseline-444.jpg",
        "donner/svg/resources/tests/image_loader_corpus/valid-16x12-baseline-gray.jpg",
        "donner/svg/resources/tests/image_loader_corpus/valid-16x16-baseline-420-restart.jpg",
        "donner/svg/resources/tests/image_loader_corpus/valid-16x16-progressive-420.jpg",
        "donner/svg/resources/tests/image_loader_corpus/valid-1x1.gif",
        "donner/svg/resources/tests/image_loader_corpus/valid-9x16-progressive-gray.jpg",
        "donner/svg/resources/tests/image_loader_corpus/valid-animated-disposals.gif",
        "donner/svg/resources/tests/image_loader_corpus/valid-animated-interlaced.gif",
    };
    std::vector<ValidSeed> loaded;
    loaded.reserve(kSeedPaths.size());
    for (const char* relPath : kSeedPaths) {
      const std::string path = Runfiles::instance().Rlocation(relPath);
      std::ifstream file(path, std::ios::binary);
      std::vector<uint8_t> content((std::istreambuf_iterator<char>(file)),
                                   std::istreambuf_iterator<char>());
      if (content.empty()) {
        FuzzInvariantFailed("to read", relPath);
      }
      loaded.push_back({relPath, std::move(content)});
    }
    return loaded;
  }();
  return seeds;
}

/// Aborts when \p rawInput matches a valid GIF or JPEG corpus seed but \p decoded is false.
void CheckValidCorpusSeedDecoded(std::span<const uint8_t> rawInput, bool decoded) {
  if (decoded) {
    return;
  }
  for (const ValidSeed& seed : ValidGifAndJpegSeeds()) {
    if (std::ranges::equal(rawInput, seed.bytes)) {
      FuzzInvariantFailed("to decode", seed.path);
    }
  }
}

/// Decodes every frame of an animated image twice, across a restart, checking that the retained
/// bytes stay within two canvases plus one byte per canvas pixel whatever the frames declare, that
/// the canvas keeps its size of \p canvasBytes, and that no more frames play than were admitted.
void DecodeEveryFrame(const ImageAnimation& animation, std::size_t canvasBytes) {
  const std::unique_ptr<ImageFrameDecoder> decoder =
      animation.createDecoder([canvasBytes](std::size_t bytes) {
        if (bytes > canvasBytes * 2u + canvasBytes / 4u) {
          FuzzInvariantFailed("to retain at most two canvases and one byte per pixel");
        }
        return true;
      });
  if (decoder == nullptr) {
    FuzzInvariantFailed("a decoder for each admitted animation");
  }
  for (int pass = 0; pass < 2; ++pass) {
    std::size_t frames = 0;
    while (decoder->advance()) {
      ++frames;
      if (decoder->canvas().size() != canvasBytes || frames > animation.frameCount() ||
          decoder->decodedBytesForTesting() != std::uint64_t{frames} * canvasBytes) {
        FuzzInvariantFailed("each frame to fill one canvas, and no more frames than admitted");
      }
    }
    decoder->restart();
  }
}

/// Exercises `GifAnimation::Parse` directly with its own limits.
void ExerciseGifAnimation(const std::vector<uint8_t>& bytes, std::size_t fuzzCanvasCap) {
  GifAnimationLimits gifLimits;
  gifLimits.maxDimension = 16384;
  gifLimits.maxDecodedBytesPerInputByte = ImageLoader::kMaximumDecodedBytesPerInputByte;
  gifLimits.minimumDecodedBytes = ImageLoader::kMinimumDecodedImageAllowance;
  std::optional<GifAnimation> animation =
      GifAnimation::Parse(std::make_shared<const std::vector<uint8_t>>(bytes), gifLimits);
  if (!animation) {
    return;
  }
  if (animation->frames().size() > gifLimits.maxFrames ||
      animation->totalDurationMs() > gifLimits.maxTotalDurationMs ||
      animation->decodedBytesPerPass() > gifLimits.maxDecodedBytesPerPass) {
    FuzzInvariantFailed("an admitted GIF animation to stay within its limits");
  }
  const std::uint64_t canvasBytes =
      std::uint64_t(animation->size().x) * std::uint64_t(animation->size().y) * 4u;
  const std::uint64_t maxFuzzPassBytes = std::uint64_t{fuzzCanvasCap} * 4u;
  if (canvasBytes <= fuzzCanvasCap && animation->decodedBytesPerPass() <= maxFuzzPassBytes) {
    DecodeEveryFrame(*std::make_shared<const GifAnimation>(std::move(*animation)),
                     static_cast<std::size_t>(canvasBytes));
  }
}

#ifndef DONNER_IMAGE_LOADER_FUZZ_PRODUCTION_BUDGET
/// Explicit prefix selecting a small per-input decoded-byte budget (`DLIM` + 1 scale byte) so real
/// image files (including GIF ending in `00 3B` and JPEG ending in `FF D9`) always use the full
/// fuzz decode budget.
constexpr std::array<uint8_t, 4> kSmallBudgetPrefix = {'D', 'L', 'I', 'M'};
#endif

}  // namespace

/// Fuzzer entry point, see https://llvm.org/docs/LibFuzzer.html
extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  const std::span<const uint8_t> rawInput(data, size);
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
  if (size >= kSmallBudgetPrefix.size() + 1 &&
      std::ranges::equal(rawInput.first(kSmallBudgetPrefix.size()), kSmallBudgetPrefix)) {
    maximumDecodedImageSize = 4u * (static_cast<size_t>(data[kSmallBudgetPrefix.size()]) + 1u);
    bytes.assign(data + kSmallBudgetPrefix.size() + 1, data + size);
  }
#endif

  FuzzResourceLoader loader(bytes);
  const size_t payloadSize = bytes.size();
  const bool canAccountInput =
      payloadSize <= UrlLoader::kDefaultMaximumResourceSize &&
      payloadSize <= std::numeric_limits<size_t>::max() - maximumDecodedImageSize;
  size_t remainingResourceBytes =
      canAccountInput ? payloadSize + maximumDecodedImageSize : maximumDecodedImageSize;
  ImageLoader imageLoader(loader, UrlLoader::kDefaultMaximumResourceSize, &remainingResourceBytes,
                          maximumDecodedImageSize);

  // Use a fixed URL with a raster image extension. The leading bytes, not the extension, select the
  // decoder, so this exercises PNG, JPEG, GIF, and WebP on arbitrary fuzz bytes.
  auto result = imageLoader.fromUri("fuzz-input.png");
  const bool decoded = std::holds_alternative<ImageResource>(result);
  CheckValidCorpusSeedDecoded(rawInput, decoded);
  if (decoded) {
    const ImageResource& image = std::get<ImageResource>(result);
    if (image.data.size() > maximumDecodedImageSize || !canAccountInput ||
        remainingResourceBytes != maximumDecodedImageSize - image.data.size()) {
      FuzzInvariantFailed("a decoded image to stay within the budget and to be charged to it");
    }
    // The GIF index is also checked below, against limits of its own.
    if (image.animation != nullptr &&
        std::uint64_t{image.animation->frameCount()} * image.data.size() <=
            std::uint64_t{fuzzCanvasCap} * 4u) {
      DecodeEveryFrame(*image.animation, image.data.size());
    }
  }

  ExerciseGifAnimation(bytes, fuzzCanvasCap);
  return 0;
}

}  // namespace donner::svg
