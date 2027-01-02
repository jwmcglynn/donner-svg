#pragma once
/// @file
/// Shared parts of the fuzzers that build an image file field by field: writing the file, damaging
/// it, loading it within a chosen budget, and checking what holds for every image format.
///
/// The structured image fuzzers compare pixels themselves. This is an approved exception to the
/// rule in `AGENTS.md` that such comparisons use pixelmatch (#3866), and it covers only these
/// fuzzers. `CompareBitmapToBitmap` reports failures to GoogleTest, but a fuzzer has to abort, and
/// `PngDecoder_structured_fuzzer.cc` checks the bytes of the decoder, transparent pixels included.
/// The checks are as strict as each format allows:
/// - PNG and GIF: every byte is equal.
/// - JPEG: every pixel is opaque. Colors are compared where the file alone defines them: they are
///   equal in gray and RGB files, and may differ by 1 in YCbCr, CMYK and YCCK files, because
///   decoders round the conversion to RGB in different ways. If that does not settle every value,
///   the pixels must also equal those of a plain file with the same coefficients.
/// - WebP: a blended value may be rounded up or down, and other pixels are equal. The color of a
///   pixel without any alpha does not matter.
///
/// Unit tests of the decoders use `CompareBitmapToBitmap` with `PixelmatchIdentityParams`.

#include <fuzzer/FuzzedDataProvider.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "donner/base/Utils.h"
#include "donner/svg/resources/ImageAnimation.h"
#include "donner/svg/resources/ImageLoader.h"
#include "donner/svg/resources/ImageResource.h"
#include "donner/svg/resources/RasterImageDecoder.h"
#include "donner/svg/resources/ResourceLoaderInterface.h"
#include "donner/svg/resources/UrlLoader.h"

namespace donner::svg::tests {

/// Whether this binary runs with the product's decode budget. The other build keeps images small,
/// so that it runs many more inputs per second.
#ifdef DONNER_IMAGE_LOADER_FUZZ_PRODUCTION_BUDGET
inline constexpr bool kProductionBudget = true;
#else
inline constexpr bool kProductionBudget = false;
#endif

/// Largest decoded image the loader may produce, in bytes. Above the loader's 1 MiB floor in both
/// builds, so that the limit on decoded bytes per input byte can be the one that applies.
inline constexpr std::size_t kMaximumDecodedImageBytes =
    kProductionBudget ? ImageLoader::kDefaultMaximumDecodedImageSize : std::size_t{4} * 1024 * 1024;

/// Largest side of an image that these fuzzers build. The product of two such sides exceeds the
/// decode budget, so that some GIF, PNG and WebP files are too large. JPEG files also have a limit
/// on their blocks, which keeps them within the product's decode budget.
inline constexpr int kMaximumImageSide = kProductionBudget ? 4200 : 1200;

/// Chooses a side of an image, mostly a short one, or a long one half the time at the product's
/// decode budget.
inline int ConsumeImageSide(FuzzedDataProvider& provider) {
  const int sizeClass = provider.ConsumeIntegralInRange<int>(0, 7);
  if (sizeClass >= (kProductionBudget ? 4 : 7)) {
    return provider.ConsumeIntegralInRange<int>(1, kMaximumImageSide);
  }
  return provider.ConsumeIntegralInRange<int>(1,
                                              sizeClass >= (kProductionBudget ? 2 : 6) ? 300 : 40);
}

/// Pseudo-random values for content whose exact bytes do not matter, such as pixels, so that it
/// does not use up the fuzz input.
class PatternGenerator {
public:
  /// Starts the sequence that \p seed selects.
  explicit PatternGenerator(std::uint32_t seed) : state_(seed) {}

  /// The next value, below \p limit, which is from 1 to 65536.
  std::uint32_t below(std::uint32_t limit) {
    state_ = state_ * 1664525u + 1013904223u;
    return (state_ >> 16) % limit;
  }

  /// The next byte.
  std::uint8_t byte() { return static_cast<std::uint8_t>(below(256)); }

private:
  std::uint32_t state_;
};

/// Collects the bytes of a file and remembers where its fields are, so that \ref InjectFaults can
/// change one field and leave the rest of the file intact.
class FileBuilder {
public:
  /// A field in the file.
  struct Field {
    std::size_t offset = 0;
    int size = 0;
    bool bigEndian = false;
  };

  /// Appends a field of \p size bytes that holds \p value, its lowest byte first.
  void littleEndian(std::uint32_t value, int size) {
    fields_.push_back({bytes_.size(), size, false});
    for (int i = 0; i < size; ++i) {
      bytes_.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
    }
  }

  /// Appends a field of \p size bytes that holds \p value, its highest byte first.
  void bigEndian(std::uint32_t value, int size) {
    fields_.push_back({bytes_.size(), size, true});
    for (int i = size - 1; i >= 0; --i) {
      bytes_.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
    }
  }

  /// Appends a field of one byte.
  void byte(std::uint32_t value) { littleEndian(value, 1); }

  /// Appends \p data, which is not a field.
  void append(std::span<const std::uint8_t> data) {
    bytes_.insert(bytes_.end(), data.begin(), data.end());
  }

  /// Appends the characters of \p text, which are not a field.
  void append(std::string_view text) { bytes_.insert(bytes_.end(), text.begin(), text.end()); }

  /// Appends \p count bytes from \p pattern, which are not a field.
  void appendPattern(PatternGenerator& pattern, std::size_t count) {
    for (std::size_t i = 0; i < count; ++i) {
      bytes_.push_back(pattern.byte());
    }
  }

  /// Appends \p count bytes of \p value, which are not a field.
  void fill(std::size_t count, std::uint8_t value) { bytes_.insert(bytes_.end(), count, value); }

  /// Replaces the \p size bytes at \p offset with \p value, its lowest byte first.
  void patchLittleEndian(std::size_t offset, std::uint32_t value, int size) {
    for (int i = 0; i < size; ++i) {
      bytes_[offset + static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(value >> (8 * i));
    }
  }

  /// Replaces the \p size bytes at \p offset with \p value, its highest byte first.
  void patchBigEndian(std::size_t offset, std::uint32_t value, int size) {
    for (int i = 0; i < size; ++i) {
      bytes_[offset + static_cast<std::size_t>(i)] =
          static_cast<std::uint8_t>(value >> (8 * (size - 1 - i)));
    }
  }

  /// Bytes so far.
  [[nodiscard]] std::size_t size() const { return bytes_.size(); }

  /// The file so far.
  [[nodiscard]] const std::vector<std::uint8_t>& bytes() const UTILS_LIFETIME_BOUND {
    return bytes_;
  }

  /// The fields so far, in file order.
  [[nodiscard]] const std::vector<Field>& fields() const UTILS_LIFETIME_BOUND { return fields_; }

private:
  std::vector<std::uint8_t> bytes_;
  std::vector<Field> fields_;
};

/**
 * Returns the bytes of \p file with up to three faults that \p provider selects: a field with
 * another value, a changed byte, a missing end, or a missing or repeated range. Without any input
 * left there are no faults.
 */
inline std::vector<std::uint8_t> InjectFaults(FuzzedDataProvider& provider,
                                              const FileBuilder& file) {
  constexpr std::array<std::uint32_t, 16> kEdgeValues = {
      0,      1,      2,      0x7f,    0x80,     0xff,       0x100,       0x3fff,
      0x7fff, 0x8000, 0xffff, 0x10000, 0xffffff, 0x7fffffff, 0x80000000u, 0xffffffffu};
  std::vector<std::uint8_t> bytes = file.bytes();
  const int faults = provider.ConsumeIntegralInRange<int>(0, 3);
  for (int fault = 0; fault < faults && !bytes.empty(); ++fault) {
    const int kind = provider.ConsumeIntegralInRange<int>(0, 5);
    if (kind <= 1) {
      const FileBuilder::Field field =
          file.fields()[provider.ConsumeIntegralInRange<std::size_t>(0, file.fields().size() - 1)];
      const std::uint32_t value =
          kind == 0
              ? kEdgeValues[provider.ConsumeIntegralInRange<std::size_t>(0, kEdgeValues.size() - 1)]
              : provider.ConsumeIntegral<std::uint32_t>();
      const std::size_t size = static_cast<std::size_t>(field.size);
      for (std::size_t i = 0; i < size && field.offset + i < bytes.size(); ++i) {
        const std::size_t shift = 8 * (field.bigEndian ? size - 1 - i : i);
        bytes[field.offset + i] = static_cast<std::uint8_t>(value >> shift);
      }
      continue;
    }
    const std::size_t offset = provider.ConsumeIntegralInRange<std::size_t>(0, bytes.size() - 1);
    const auto start = bytes.begin() + static_cast<std::ptrdiff_t>(offset);
    if (kind == 2) {
      *start ^= provider.ConsumeIntegralInRange<std::uint8_t>(1, 255);
    } else if (kind == 3) {
      bytes.erase(start, bytes.end());
    } else {
      const auto end =
          start + static_cast<std::ptrdiff_t>(provider.ConsumeIntegralInRange<std::size_t>(
                      1, std::min<std::size_t>(64, bytes.size() - offset)));
      if (kind == 4) {
        bytes.erase(start, end);
      } else {
        const std::vector<std::uint8_t> range(start, end);
        bytes.insert(end, range.begin(), range.end());
      }
    }
  }
  return bytes;
}

/// What the loader may use for one image.
struct LoadBudget {
  /// Limit for the decoded image.
  std::size_t maximumImageBytes = kMaximumDecodedImageBytes;
  /// Bytes left for the whole document, for the encoded and the decoded image together.
  std::size_t documentBytes = 0;
  /// Whether the caller refuses the decoded image once its size is known.
  bool refuseImage = false;
  /// Whether the caller refuses to keep the animation.
  bool refuseAnimation = false;
};

/// Selects a budget for a file of \p fileBytes bytes whose image takes \p imageBytes bytes: ample,
/// exactly enough, or one step too small.
inline LoadBudget ConsumeLoadBudget(FuzzedDataProvider& provider, std::size_t fileBytes,
                                    std::size_t imageBytes) {
  LoadBudget budget{.documentBytes = fileBytes + kMaximumDecodedImageBytes};
  switch (provider.ConsumeIntegralInRange<int>(0, 9)) {
    case 1: budget.documentBytes = fileBytes + imageBytes; break;
    case 2: budget.documentBytes = fileBytes + imageBytes - 1; break;
    case 3: budget.maximumImageBytes = imageBytes; break;
    case 4: budget.maximumImageBytes = imageBytes - 1; break;
    case 5: budget.refuseImage = true; break;
    case 6: budget.refuseAnimation = true; break;
    default: break;
  }
  return budget;
}

/// The most decoded bytes that \p budget allows for a file of \p fileBytes bytes.
inline std::size_t MaximumImageBytes(const LoadBudget& budget, std::size_t fileBytes) {
  if (fileBytes > UrlLoader::kDefaultMaximumResourceSize) {
    return 0;
  }
  const std::size_t documentBytes =
      budget.documentBytes > fileBytes ? budget.documentBytes - fileBytes : 0;
  const std::size_t amplified = std::max(ImageLoader::kMinimumDecodedImageAllowance,
                                         fileBytes * ImageLoader::kMaximumDecodedBytesPerInputByte);
  return std::min({budget.maximumImageBytes, documentBytes, amplified});
}

/// Returns the same bytes for every URL.
class FixedResourceLoader final : public ResourceLoaderInterface {
public:
  /// Serves \p data, which has to outlive this loader.
  explicit FixedResourceLoader(const std::vector<std::uint8_t>& data UTILS_LIFETIME_BOUND)
      : data_(data) {}

  std::variant<std::vector<std::uint8_t>, ResourceLoaderError> fetchExternalResource(
      std::string_view /*url*/) override {
    return data_;
  }

private:
  const std::vector<std::uint8_t>& data_;
};

/// Result of \ref LoadImage.
struct LoadedImage {
  /// The image, or null when it did not load.
  std::optional<ImageResource> image;
  /// Why it did not load.
  std::optional<UrlLoaderError> error;
  /// Decoded size that the caller was asked to admit, if the loader got that far.
  std::optional<std::size_t> requestedBytes;
  /// Bytes left in the document's budget.
  std::size_t remainingDocumentBytes = 0;
};

/// Checks what holds for \p animation, loaded from \p fileBytes bytes, whatever its format: several
/// frames, within the limits on their number, their duration and the work of one pass.
inline void CheckAnimationLimits(const ImageAnimation& animation, std::size_t fileBytes) {
  const ImageAnimationLimits limits;
  const std::size_t frames = animation.frameCount();
  UTILS_RELEASE_ASSERT_MSG(frames > 1 && frames <= limits.maxFrames, "Frame count out of range");
  std::uint64_t durationMs = 0;
  std::uint64_t workBytes = 0;
  for (std::size_t i = 0; i < frames; ++i) {
    UTILS_RELEASE_ASSERT_MSG(animation.frameDelayMs(i) > 0, "Frame without a duration");
    durationMs += animation.frameDelayMs(i);
    workBytes += animation.frameWorkBytes(i);
  }
  UTILS_RELEASE_ASSERT_MSG(durationMs <= limits.maxTotalDurationMs, "Animation lasts too long");
  UTILS_RELEASE_ASSERT_MSG(
      workBytes <= std::max(limits.minimumDecodedBytes,
                            std::uint64_t{fileBytes} * limits.maxDecodedBytesPerInputByte),
      "One pass takes more work than the file pays for");
}

/// Returns the document bytes left after a failed image load: zero when `ResourceTooLarge`
/// latched the budget, \p uncharged when the image was refused or failed before admission, and
/// \p uncharged minus the admitted decoded bytes otherwise.
inline std::size_t ExpectedRemainingDocumentBytesOnFailure(
    UrlLoaderError error, bool admissionRefused, std::optional<std::size_t> requestedBytes,
    std::size_t uncharged) {
  if (error == UrlLoaderError::ResourceTooLarge && !admissionRefused) {
    return 0;
  }
  if (admissionRefused || !requestedBytes.has_value()) {
    return uncharged;
  }
  UTILS_RELEASE_ASSERT_MSG(*requestedBytes <= uncharged, "Admitted bytes exceed remaining budget");
  return uncharged - *requestedBytes;
}

/// Loads \p bytes within \p budget and checks the sizes, the charges to the budget and the
/// callbacks, which are the same for every format and for damaged files.
inline LoadedImage LoadImage(const std::vector<std::uint8_t>& bytes, const LoadBudget& budget) {
  FixedResourceLoader resourceLoader(bytes);
  LoadedImage loaded{.remainingDocumentBytes = budget.documentBytes};
  std::vector<std::size_t> imageRequests;
  std::vector<std::size_t> animationRequests;
  ImageLoader loader(
      resourceLoader, UrlLoader::kDefaultMaximumResourceSize, &loaded.remainingDocumentBytes,
      budget.maximumImageBytes,
      [&](std::size_t size) {
        imageRequests.push_back(size);
        return !budget.refuseImage;
      },
      [&](std::size_t size) {
        animationRequests.push_back(size);
        return !budget.refuseAnimation;
      });
  // The contents select the decoder, not the extension, which only rules out an SVG.
  ImageLoader::Result result = loader.fromUri("image.png");

  UTILS_RELEASE_ASSERT_MSG(imageRequests.size() <= 1, "Image admitted more than once");
  UTILS_RELEASE_ASSERT_MSG(
      loader.decodedImageAdmissionRefused() == (!imageRequests.empty() && budget.refuseImage),
      "Refusal of the image reported wrongly");
  if (!imageRequests.empty()) {
    loaded.requestedBytes = imageRequests.front();
  }
  const std::size_t uncharged = budget.documentBytes - std::min(budget.documentBytes, bytes.size());
  if (auto* image = std::get_if<ImageResource>(&result)) {
    const std::size_t size = image->data.size();
    UTILS_RELEASE_ASSERT_MSG(image->width > 0 && image->height > 0, "Image without pixels");
    UTILS_RELEASE_ASSERT_MSG(size == static_cast<std::size_t>(image->width) *
                                         static_cast<std::size_t>(image->height) * 4,
                             "Pixel data does not match the dimensions");
    UTILS_RELEASE_ASSERT_MSG(size <= MaximumImageBytes(budget, bytes.size()),
                             "Decoded image exceeds its budget");
    UTILS_RELEASE_ASSERT_MSG(imageRequests == std::vector<std::size_t>{size},
                             "Image admitted with another size");
    UTILS_RELEASE_ASSERT_MSG(loaded.remainingDocumentBytes == uncharged - size,
                             "Document not charged exactly the encoded and the decoded bytes");
    if (image->animation != nullptr) {
      UTILS_RELEASE_ASSERT_MSG(!budget.refuseAnimation, "Refused animation kept");
      UTILS_RELEASE_ASSERT_MSG(
          animationRequests == std::vector<std::size_t>{image->animation->heldBytes()},
          "Animation admitted with another size");
      UTILS_RELEASE_ASSERT_MSG(image->animation->heldBytes() >= bytes.size(),
                               "Animation does not count the file it holds");
      CheckAnimationLimits(*image->animation, bytes.size());
    }
    loaded.image = std::move(*image);
  } else {
    const auto* error = std::get_if<UrlLoaderError>(&result);
    UTILS_RELEASE_ASSERT_MSG(error != nullptr, "Raster image taken for an SVG");
    // Data that is too large uses up the document's budget. An image that the caller refused, or
    // one that failed before admission, only costs its encoded bytes. Any other failure after
    // admission also costs its admitted decoded bytes.
    const std::size_t expectedRemaining = ExpectedRemainingDocumentBytesOnFailure(
        *error, loader.decodedImageAdmissionRefused(), loaded.requestedBytes, uncharged);
    UTILS_RELEASE_ASSERT_MSG(loaded.remainingDocumentBytes == expectedRemaining,
                             "Document not charged exactly for a failed image");
    loaded.error = *error;
  }
  return loaded;
}

/// Checks that two loads of the same file gave the same result.
inline void CheckSameResult(const LoadedImage& first, const LoadedImage& second) {
  UTILS_RELEASE_ASSERT_MSG(first.error == second.error, "Second load failed differently");
  UTILS_RELEASE_ASSERT_MSG(first.remainingDocumentBytes == second.remainingDocumentBytes,
                           "Second load charged differently");
  UTILS_RELEASE_ASSERT_MSG(first.image.has_value() == second.image.has_value(),
                           "Only one of two loads gave an image");
  if (!first.image) {
    return;
  }
  UTILS_RELEASE_ASSERT_MSG(first.image->width == second.image->width &&
                               first.image->height == second.image->height &&
                               first.image->data == second.image->data,
                           "Second load gave other pixels");
  const ImageAnimation* const animation = first.image->animation.get();
  const ImageAnimation* const other = second.image->animation.get();
  UTILS_RELEASE_ASSERT_MSG((animation == nullptr) == (other == nullptr),
                           "Only one of two loads gave an animation");
  if (animation == nullptr) {
    return;
  }
  UTILS_RELEASE_ASSERT_MSG(animation->frameCount() == other->frameCount() &&
                               animation->loopCount() == other->loopCount() &&
                               animation->heldBytes() == other->heldBytes(),
                           "Second load gave another animation");
  for (std::size_t i = 0; i < animation->frameCount(); ++i) {
    UTILS_RELEASE_ASSERT_MSG(animation->frameDelayMs(i) == other->frameDelayMs(i) &&
                                 animation->frameWorkBytes(i) == other->frameWorkBytes(i),
                             "Second load gave another frame");
  }
}

/// Whether \p bytes start like a WebP file.
inline bool IsWebpFile(const std::vector<std::uint8_t>& bytes) {
  const std::string_view contents(reinterpret_cast<const char*>(bytes.data()), bytes.size());
  return contents.size() >= 12 && contents.starts_with("RIFF") && contents.substr(8, 4) == "WEBP";
}

/// Checks \p info, which the header of \p bytes gave within \p maximumBytes: the limit may be as
/// low as the size of the image but not lower, and the image does not decode with another size.
inline void CheckRasterImageInfo(const std::vector<std::uint8_t>& bytes,
                                 const details::RasterImageInfo& info, std::size_t maximumBytes) {
  UTILS_RELEASE_ASSERT_MSG(info.width > 0 && info.height > 0 &&
                               info.rgbaBytes == static_cast<std::size_t>(info.width) *
                                                     static_cast<std::size_t>(info.height) * 4,
                           "Inspected size does not match the dimensions");
  UTILS_RELEASE_ASSERT_MSG(details::InspectRasterImage(bytes, info.rgbaBytes) == info,
                           "Image rejected at its exact size");
  UTILS_RELEASE_ASSERT_MSG(!details::InspectRasterImage(bytes, info.rgbaBytes - 1),
                           "Image accepted above the limit");
  details::RasterImageInfo otherInfo = info;
  ++otherInfo.width;
  UTILS_RELEASE_ASSERT_MSG(!details::DecodeRasterImage(bytes, otherInfo, maximumBytes),
                           "Image decoded with another size than the admitted one");
}

/// Checks that \p decoded, decoded with the admitted size \p info, is the image that the loader
/// gave as \p loaded, or that both rejected it.
inline void CheckDecodedRasterImage(const std::optional<ImageResource>& decoded,
                                    const details::RasterImageInfo& info,
                                    const std::optional<ImageResource>& loaded) {
  UTILS_RELEASE_ASSERT_MSG(decoded.has_value() == loaded.has_value(),
                           "Only one of the decoder and the loader accepts the image");
  if (!decoded) {
    return;
  }
  UTILS_RELEASE_ASSERT_MSG(decoded->width == info.width && decoded->height == info.height &&
                               decoded->animation == nullptr,
                           "Decoded image does not match its header");
  UTILS_RELEASE_ASSERT_MSG(decoded->width == loaded->width && decoded->height == loaded->height &&
                               decoded->data == loaded->data,
                           "Decoder and loader give other pixels");
}

/// Checks that the functions which decode the bitmaps of fonts agree with \p loaded, the result of
/// loading \p bytes within \p budget: on the size, which the first of them reads from the header
/// alone, on the limits and on the pixels. They do not support WebP.
inline void CheckRasterImageDecoder(const std::vector<std::uint8_t>& bytes,
                                    const LoadBudget& budget, const LoadedImage& loaded) {
  if (bytes.size() > UrlLoader::kDefaultMaximumResourceSize ||
      bytes.size() > budget.documentBytes) {
    return;  // Only the loader limits the encoded bytes.
  }
  const std::size_t maximumBytes =
      std::min(budget.maximumImageBytes, budget.documentBytes - bytes.size());
  const std::optional<details::RasterImageInfo> info =
      details::InspectRasterImage(bytes, maximumBytes);
  if (IsWebpFile(bytes)) {
    UTILS_RELEASE_ASSERT_MSG(!info, "WebP image accepted for a font");
    return;
  }
  if (!info) {
    UTILS_RELEASE_ASSERT_MSG(!loaded.requestedBytes, "Only the loader accepts the header");
    return;
  }

  CheckRasterImageInfo(bytes, *info, maximumBytes);
  UTILS_RELEASE_ASSERT_MSG(info->rgbaBytes <= MaximumImageBytes(budget, bytes.size()),
                           "Inspected image exceeds its budget");
  UTILS_RELEASE_ASSERT_MSG(loaded.requestedBytes ? loaded.requestedBytes == info->rgbaBytes
                                                 : loaded.error == UrlLoaderError::DataCorrupt,
                           "Loader treats the header differently");
  if (!budget.refuseImage) {
    CheckDecodedRasterImage(details::DecodeRasterImage(bytes, *info, maximumBytes), *info,
                            loaded.image);
  }
}

/**
 * Loads \p bytes twice and checks that both loads agree, also with the decoder for the bitmaps of
 * fonts.
 *
 * @param bytes The file.
 * @param budget What the loader may use.
 * @param validImageBytes Decoded size of a valid file, or null for a damaged one. A valid file has
 *   to load if the budget allows its size, and only then.
 * @return Both results.
 */
inline std::array<LoadedImage, 2> LoadImageTwice(const std::vector<std::uint8_t>& bytes,
                                                 const LoadBudget& budget,
                                                 std::optional<std::size_t> validImageBytes) {
  std::array<LoadedImage, 2> loads = {LoadImage(bytes, budget), LoadImage(bytes, budget)};
  CheckSameResult(loads[0], loads[1]);
  CheckRasterImageDecoder(bytes, budget, loads[0]);
  if (validImageBytes) {
    const bool allowed =
        !budget.refuseImage && *validImageBytes <= MaximumImageBytes(budget, bytes.size());
    if (allowed && loads[0].error) {
      const std::string_view reason = ToString(*loads[0].error);
      std::fprintf(stderr, "Valid file rejected: %.*s\n", static_cast<int>(reason.size()),
                   reason.data());
      std::abort();
    }
    UTILS_RELEASE_ASSERT_MSG(loads[0].image.has_value() == allowed,
                             "Valid file does not follow its budget");
    UTILS_RELEASE_ASSERT_MSG(allowed || loads[0].error == UrlLoaderError::ResourceTooLarge,
                             "File over its budget failed for another reason");
  }
  return loads;
}

/// What the limits on an animation count for one frame of a valid file.
struct FrameCost {
  /// Stored duration, in milliseconds.
  std::uint32_t storedDelayMs = 0;
  /// Expected \ref ImageAnimation::frameWorkBytes.
  std::uint64_t workBytes = 0;
};

/// How long a frame with a stored duration of \p storedDelayMs has to be shown.
inline std::uint32_t ShownDelayMs(std::uint32_t storedDelayMs) {
  return storedDelayMs <= 10 ? 100 : storedDelayMs;
}

/// How many frames of a valid file of \p fileBytes bytes the limits admit: all those before the
/// first that does not fit, and always the first frame.
inline std::size_t CountAdmittedFrames(std::span<const FrameCost> frames, std::size_t fileBytes) {
  const ImageAnimationLimits limits;
  const std::uint64_t workBudget = std::max(
      limits.minimumDecodedBytes, std::uint64_t{fileBytes} * limits.maxDecodedBytesPerInputByte);
  std::uint64_t durationMs = 0;
  std::uint64_t workBytes = 0;
  std::size_t count = 0;
  for (const FrameCost& frame : frames) {
    durationMs += ShownDelayMs(frame.storedDelayMs);
    workBytes += frame.workBytes;
    if (durationMs > limits.maxTotalDurationMs || workBytes > workBudget) {
      break;
    }
    ++count;
  }
  return std::max<std::size_t>(count, 1);
}

/// Checks the frame count, the timing and the loop count of a valid file. \p loaded has an image
/// whose animation was not refused.
inline void CheckTiming(const LoadedImage& loaded, std::span<const FrameCost> frames,
                        std::size_t fileBytes, std::optional<std::uint16_t> loopCount) {
  const std::size_t admitted = CountAdmittedFrames(frames, fileBytes);
  const ImageAnimation* const animation = loaded.image->animation.get();
  UTILS_RELEASE_ASSERT_MSG((animation != nullptr) == (admitted > 1),
                           "Animation does not match the number of admitted frames");
  if (animation == nullptr) {
    return;
  }
  UTILS_RELEASE_ASSERT_MSG(animation->frameCount() == admitted, "Wrong number of frames");
  UTILS_RELEASE_ASSERT_MSG(animation->loopCount() == loopCount, "Wrong loop count");
  for (std::size_t i = 0; i < admitted; ++i) {
    UTILS_RELEASE_ASSERT_MSG(animation->frameDelayMs(i) == ShownDelayMs(frames[i].storedDelayMs),
                             "Wrong frame duration");
    UTILS_RELEASE_ASSERT_MSG(animation->frameWorkBytes(i) == frames[i].workBytes,
                             "Wrong work for a frame");
  }
}

/// Checks the composited canvas of one frame.
using FrameCheck = std::function<void(std::size_t, const std::vector<std::uint8_t>&)>;

/// Plays \p decoder to its end and returns a digest of each frame. \p check, if set, sees every
/// frame. \p canvasBytes is the size of the canvas.
inline std::vector<std::size_t> PlayFrames(ImageFrameDecoder& decoder, std::size_t canvasBytes,
                                           const FrameCheck& check = {}) {
  const std::size_t admitted = decoder.playableFrameCount();
  std::vector<std::size_t> digests;
  while (decoder.advance()) {
    const std::size_t frame = digests.size();
    const std::vector<std::uint8_t>& canvas = decoder.canvas();
    UTILS_RELEASE_ASSERT_MSG(frame < admitted, "More frames played than admitted");
    UTILS_RELEASE_ASSERT_MSG(decoder.currentFrame() == frame, "Frames played out of order");
    UTILS_RELEASE_ASSERT_MSG(canvas.size() == canvasBytes, "Canvas changed its size");
    UTILS_RELEASE_ASSERT_MSG(
        decoder.decodedBytesForTesting() == std::uint64_t{frame + 1} * canvasBytes,
        "Decoded bytes counted wrongly");
    digests.push_back(std::hash<std::string_view>()(
        std::string_view(reinterpret_cast<const char*>(canvas.data()), canvas.size())));
    if (check) {
      check(frame, canvas);
    }
  }
  UTILS_RELEASE_ASSERT_MSG(decoder.playableFrameCount() == digests.size(),
                           "Playable frames do not match the frames played");
  UTILS_RELEASE_ASSERT_MSG(!decoder.advance(), "Frame played after the end");
  return digests;
}

/// Creates a decoder of \p animation and checks that it asks once, for memory between one canvas
/// of \p canvasBytes and the most any format keeps: two canvases and one byte per canvas pixel.
inline std::unique_ptr<ImageFrameDecoder> CreateCheckedDecoder(const ImageAnimation& animation,
                                                               std::size_t canvasBytes) {
  UTILS_RELEASE_ASSERT_MSG(animation.createDecoder([](std::size_t) { return false; }) == nullptr,
                           "Refused decoder created");
  int requests = 0;
  std::unique_ptr<ImageFrameDecoder> decoder = animation.createDecoder([&](std::size_t size) {
    ++requests;
    UTILS_RELEASE_ASSERT_MSG(size >= canvasBytes && size <= canvasBytes * 2 + canvasBytes / 4,
                             "Decoder asks for the wrong amount of memory");
    return true;
  });
  UTILS_RELEASE_ASSERT_MSG(decoder != nullptr && requests == 1, "Admitted decoder not created");
  return decoder;
}

/**
 * Plays the animations of \p loads, if there are any: once with \p check, again after a restart,
 * after a restart in the middle, and from the second load. Every pass has to give the same frames,
 * and the first frame has to be the image that was loaded.
 *
 * @param loads Two loads of the same file.
 * @param check Checks a frame of a valid file; empty for a damaged one, whose frames may also fail
 *   to decode.
 */
inline void CheckPlayback(const std::array<LoadedImage, 2>& loads, const FrameCheck& check) {
  if (!loads[0].image || loads[0].image->animation == nullptr) {
    return;
  }
  const std::vector<std::uint8_t>& image = loads[0].image->data;
  const ImageAnimation& animation = *loads[0].image->animation;
  if (std::uint64_t{animation.frameCount()} * image.size() > kMaximumDecodedImageBytes) {
    UTILS_RELEASE_ASSERT_MSG(!check, "Valid file has too many frames to play");
    return;
  }
  const std::unique_ptr<ImageFrameDecoder> decoder = CreateCheckedDecoder(animation, image.size());
  const std::vector<std::size_t> digests = PlayFrames(
      *decoder, image.size(), [&](std::size_t frame, const std::vector<std::uint8_t>& canvas) {
        UTILS_RELEASE_ASSERT_MSG(frame != 0 || canvas == image,
                                 "First frame differs from the loaded image");
        if (check) {
          check(frame, canvas);
        }
      });
  UTILS_RELEASE_ASSERT_MSG(!digests.empty(), "Animation without a playable frame");
  UTILS_RELEASE_ASSERT_MSG(!check || digests.size() == animation.frameCount(),
                           "Frame of a valid file does not decode");

  decoder->restart();
  UTILS_RELEASE_ASSERT_MSG(!decoder->currentFrame() && decoder->decodedBytesForTesting() == 0,
                           "Restart keeps the current frame");
  UTILS_RELEASE_ASSERT_MSG(PlayFrames(*decoder, image.size()) == digests,
                           "Frames differ after a restart");
  const std::unique_ptr<ImageFrameDecoder> other =
      CreateCheckedDecoder(*loads[1].image->animation, image.size());
  for (std::size_t i = 0; i < (digests.size() + 1) / 2; ++i) {
    UTILS_RELEASE_ASSERT_MSG(other->advance(), "Frame of the second load does not decode");
  }
  other->restart();
  UTILS_RELEASE_ASSERT_MSG(PlayFrames(*other, image.size()) == digests,
                           "Frames of the second load differ");
}

/// Prints a pixel that differs from what the file describes, and aborts.
[[noreturn]] inline void FailPixel(std::size_t frame, int x, int y,
                                   std::span<const std::uint8_t> actual,
                                   std::span<const std::uint8_t> expected) {
  std::fprintf(stderr,
               "Frame %zu differs at (%d, %d): rgba(%d, %d, %d, %d), not (%d, %d, %d, %d)\n", frame,
               x, y, actual[0], actual[1], actual[2], actual[3], expected[0], expected[1],
               expected[2], expected[3]);
  std::abort();
}

/// Requires \p actual, a still image that is \p width pixels wide, to be \p expected.
inline void CheckSamePixels(int width, const std::vector<std::uint8_t>& actual,
                            const std::vector<std::uint8_t>& expected) {
  UTILS_RELEASE_ASSERT_MSG(actual.size() == expected.size(), "Images have different sizes");
  if (actual == expected) {
    return;
  }
  const auto difference = static_cast<std::size_t>(
      std::mismatch(actual.begin(), actual.end(), expected.begin()).first - actual.begin());
  const std::size_t pixel = difference / 4;
  FailPixel(0, static_cast<int>(pixel % static_cast<std::size_t>(width)),
            static_cast<int>(pixel / static_cast<std::size_t>(width)),
            std::span(actual).subspan(pixel * 4, 4), std::span(expected).subspan(pixel * 4, 4));
}

}  // namespace donner::svg::tests
