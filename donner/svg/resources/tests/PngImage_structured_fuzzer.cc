#include <fuzzer/FuzzedDataProvider.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "donner/base/Utils.h"
#include "donner/base/encoding/tests/PngFuzzFile.h"
#include "donner/svg/resources/tests/ImageFuzzerUtils.h"

namespace donner::svg::tests {
namespace {

namespace png = ::donner::tests::png;

/// Most bytes of rows in one file, which bounds the time to encode and decode them. This is enough
/// for the largest images at one bit per pixel, whose pixels exceed the decode budget. If they are
/// also flat, they exceed the limit on decoded bytes per input byte by far.
constexpr std::size_t kMaximumStoredBytes = kProductionBudget ? 5 << 19 : 1 << 18;

/// Largest sides of the samples that the input gives. They repeat over larger images.
constexpr std::size_t kMaximumPatternSide = 64;

/// Bytes of the input that select the damage and the budget: more than three faults take.
constexpr std::size_t kLoadChoiceBytes = 24;

/// Returns \p bytes, a file with intact chunks, with the fields of its header and the lengths and
/// checksums of its chunks as fields.
FileBuilder MarkFields(std::span<const std::uint8_t> bytes) {
  constexpr std::size_t kSignatureSize = 8;
  constexpr std::array<int, 7> kHeaderFieldSizes = {4, 4, 1, 1, 1, 1, 1};
  FileBuilder file;
  const auto copyData = [&](std::size_t size) { file.append(bytes.subspan(file.size(), size)); };
  const auto copyField = [&](int size) {
    std::uint32_t value = 0;
    for (const std::uint8_t byte : bytes.subspan(file.size(), static_cast<std::size_t>(size))) {
      value = value << 8 | byte;
    }
    file.bigEndian(value, size);
    return value;
  };

  copyData(kSignatureSize);
  while (file.size() < bytes.size()) {
    const bool isHeader = file.size() == kSignatureSize;
    const std::uint32_t length = copyField(4);
    copyData(4);  // The type.
    if (isHeader) {
      for (const int size : kHeaderFieldSizes) {
        copyField(size);
      }
    } else {
      copyData(length);
    }
    copyField(4);  // The checksum.
  }
  return file;
}

/// Checks \p image, which comes from a valid file that \p spec describes.
void CheckValidFile(const png::FileSpec& spec, const ImageResource& image) {
  UTILS_RELEASE_ASSERT_MSG(static_cast<std::size_t>(image.width) == spec.width &&
                               static_cast<std::size_t>(image.height) == spec.height,
                           "Wrong dimensions");
  UTILS_RELEASE_ASSERT_MSG(image.animation == nullptr, "Still image with an animation");
  CheckSamePixels(image.width, image.data, png::ExpectedPixels(spec));
}

}  // namespace

/// Fuzzer entry point, see https://llvm.org/docs/LibFuzzer.html
///
/// Builds a PNG from the input and checks its pixels against the samples that went into it. With
/// faults, only what holds for any file is checked, and that some of them make it fail.
extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  FuzzedDataProvider provider(data, size);
  // The specification uses up the input, so that these choices have to come first.
  const std::vector<std::uint8_t> loadChoices =
      provider.ConsumeBytes<std::uint8_t>(kLoadChoiceBytes);
  FuzzedDataProvider loadProvider(loadChoices.data(), loadChoices.size());
  const png::SizeLimits limits = {.side = static_cast<std::size_t>(ConsumeImageSide(provider)),
                                  .patternSide = kMaximumPatternSide,
                                  .storedBytes = kMaximumStoredBytes};
  const png::FileSpec spec(provider, limits);
  const std::size_t imageBytes = spec.width * spec.height * 4;

  const png::Bytes file = png::BuildFile(spec);
  const png::Bytes bytes =
      spec.fault == png::Fault::None ? InjectFaults(loadProvider, MarkFields(file)) : file;
  const LoadBudget budget = ConsumeLoadBudget(loadProvider, bytes.size(), imageBytes);
  const bool isValid = spec.fault == png::Fault::LateTransparency ||
                       (spec.fault == png::Fault::None && bytes == file);
  const std::array<LoadedImage, 2> loads =
      LoadImageTwice(bytes, budget, isValid ? std::optional(imageBytes) : std::nullopt);

  const std::optional<ImageResource>& image = loads[0].image;
  UTILS_RELEASE_ASSERT_MSG(!image || !png::AlwaysFails(spec.fault), "Broken file loaded");
  if (!isValid) {
    // A fault can turn the file into another format.
    CheckPlayback(loads, {});
  } else if (image) {
    CheckValidFile(spec, *image);
  }
  return 0;
}

}  // namespace donner::svg::tests
