#include "donner/svg/resources/ImageLoader.h"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <variant>
#include <vector>

#include "donner/base/encoding/JpegDecoder.h"
#include "donner/base/encoding/PngDecoder.h"
#include "donner/svg/resources/GifAnimation.h"
#include "donner/svg/resources/RasterImageDecoder.h"
#ifdef DONNER_WEBP_ENABLED
#include "donner/svg/resources/WebpAnimation.h"
#include "donner/svg/resources/WebpWorkingMemory.h"
// clang-format off: the new names have to be defined before the library's header.
#include "donner/svg/resources/WebpLibrarySymbols.h"
#include <webp/decode.h>
// clang-format on
#endif

namespace donner::svg {

namespace {

/// Detect if file contents look like SVG ('<' after optional whitespace) or SVGZ (gzip magic
/// bytes). For data without a MIME type, such as `data:;base64,...`.
bool LooksLikeSvgContent(const std::vector<uint8_t>& data) {
  size_t i = 0;
  while (i < data.size() &&
         (data[i] == ' ' || data[i] == '\t' || data[i] == '\r' || data[i] == '\n')) {
    ++i;
  }
  if (i >= data.size()) {
    return false;
  }
  if (data[i] == '<') {
    return true;
  }
  if (data.size() >= 2 && data[0] == 0x1F && data[1] == 0x8B) {
    return true;
  }
  return false;
}

/// Returns true if \p data begins with the PNG magic bytes.
bool IsPng(std::span<const uint8_t> data) {
  return data.size() >= 8 && data[0] == 0x89 && data[1] == 0x50 && data[2] == 0x4E &&
         data[3] == 0x47 && data[4] == 0x0D && data[5] == 0x0A && data[6] == 0x1A &&
         data[7] == 0x0A;
}

/// Returns true if \p data begins with the GIF87a or GIF89a signature.
bool IsGif(std::span<const uint8_t> data) {
  return data.size() >= 6 && data[0] == 'G' && data[1] == 'I' && data[2] == 'F' && data[3] == '8' &&
         (data[4] == '7' || data[4] == '9') && data[5] == 'a';
}

/// Returns true if \p data is a RIFF container of the WebP form.
bool IsWebp(std::span<const uint8_t> data) {
  return data.size() >= 12 && data[0] == 'R' && data[1] == 'I' && data[2] == 'F' &&
         data[3] == 'F' && data[8] == 'W' && data[9] == 'E' && data[10] == 'B' && data[11] == 'P';
}

/// Returns true if \p data begins with the JPEG magic bytes.
bool IsJpeg(std::span<const uint8_t> data) {
  return data.size() >= 3 && data[0] == 0xFF && data[1] == 0xD8 && data[2] == 0xFF;
}

std::optional<size_t> RgbaByteSize(int width, int height) {
  if (width <= 0 || height <= 0 || width > kMaxImageDimension || height > kMaxImageDimension) {
    return std::nullopt;
  }

  constexpr size_t kRgbaChannels = 4u;
  const size_t widthSize = static_cast<size_t>(width);
  const size_t heightSize = static_cast<size_t>(height);

  if (widthSize > std::numeric_limits<size_t>::max() / heightSize / kRgbaChannels) {
    return std::nullopt;
  }

  return widthSize * heightSize * kRgbaChannels;
}

size_t AmplificationBudget(size_t inputBytes, size_t maximumDecodedImageSize) {
  constexpr size_t kRatio = ImageLoader::kMaximumDecodedBytesPerInputByte;
  const size_t ratioBudget = inputBytes > std::numeric_limits<size_t>::max() / kRatio
                                 ? maximumDecodedImageSize
                                 : inputBytes * kRatio;
  return std::min(maximumDecodedImageSize,
                  std::max(ImageLoader::kMinimumDecodedImageAllowance, ratioBudget));
}

/// Returns the size of an image from the dimensions in its header, or why the loader rejects it.
/// It is too large if its pixels need more than \p decodedLimit bytes.
std::variant<details::RasterImageInfo, UrlLoaderError> CheckImageSize(int width, int height,
                                                                      size_t decodedLimit) {
  const std::optional<size_t> rgbaBytes = RgbaByteSize(width, height);
  if (!rgbaBytes.has_value()) {
    return UrlLoaderError::DataCorrupt;
  }
  if (*rgbaBytes > decodedLimit) {
    return UrlLoaderError::ResourceTooLarge;
  }
  return details::RasterImageInfo{width, height, *rgbaBytes};
}

/// Reads the size of a PNG image without decoding it.
std::variant<details::RasterImageInfo, UrlLoaderError> ReadPngHeader(
    std::span<const uint8_t> fileContents, size_t decodedLimit) {
  const std::variant<PngDecoder::Size, PngDecoder::Error> header =
      PngDecoder::ReadSize(fileContents);
  const auto* size = std::get_if<PngDecoder::Size>(&header);
  if (size == nullptr) {
    return UrlLoaderError::DataCorrupt;
  }
  static_assert(PngDecoder::kMaxDimension <=
                static_cast<std::uint32_t>(std::numeric_limits<int>::max()));
  return CheckImageSize(static_cast<int>(size->width), static_cast<int>(size->height),
                        decodedLimit);
}

/// Reads the size of a GIF image without decoding it.
std::variant<details::RasterImageInfo, UrlLoaderError> ReadGifHeader(
    std::span<const uint8_t> fileContents, size_t decodedLimit) {
  if (fileContents.size() < 13) {
    return UrlLoaderError::DataCorrupt;
  }
  const int width = static_cast<int>(fileContents[6]) | (static_cast<int>(fileContents[7]) << 8);
  const int height = static_cast<int>(fileContents[8]) | (static_cast<int>(fileContents[9]) << 8);
  return CheckImageSize(width, height, decodedLimit);
}

/**
 * Returns how much working memory the loader accepts for a JPEG image whose pixels need at most
 * \p decodedLimit bytes.
 *
 * It is large enough for each such image. \ref JpegDecoder::Header::workingBytes is at most
 * `25 / 8 * n * (width + 7) * (height + 7) + n * (width + 3) + kFixedWorkingBytes` for `n`
 * components, and there are at most 4. That is `25 / 8 * (4 * width * height)`, or 25/8 of the size
 * of the pixels, plus terms that are largest at \ref kMaxImageDimension.
 */
std::uint64_t JpegWorkingMemoryLimit(size_t decodedLimit) {
  constexpr std::uint64_t kDimension = kMaxImageDimension;
  constexpr std::uint64_t kMaxPixelBytes = 4 * kDimension * kDimension;
  constexpr std::uint64_t kPaddingBytes = 4 * 7 * (kDimension + kDimension + 7);
  constexpr std::uint64_t kRowBytes = 4 * (kDimension + 3);
  const std::uint64_t paddedBytes =
      std::min<std::uint64_t>(decodedLimit, kMaxPixelBytes) + kPaddingBytes;
  return 25 * paddedBytes / 8 + kRowBytes + JpegDecoder::kFixedWorkingBytes;
}

/// The header of a JPEG image that is within the limits of the loader.
struct JpegImageInfo {
  details::RasterImageInfo image;  //!< Size of the image.
  std::uint64_t workingBytes = 0;  //!< Memory that decoding needs besides the pixels.
};

/// Reads the size of a JPEG image without decoding it.
std::variant<JpegImageInfo, UrlLoaderError> ReadJpegHeader(std::span<const uint8_t> fileContents,
                                                           size_t decodedLimit) {
  const std::variant<JpegDecoder::Header, JpegDecoder::Error> result =
      JpegDecoder::ReadHeader(fileContents);
  const auto* header = std::get_if<JpegDecoder::Header>(&result);
  if (header == nullptr) {
    return UrlLoaderError::DataCorrupt;
  }
  const auto size = CheckImageSize(static_cast<int>(header->width),
                                   static_cast<int>(header->height), decodedLimit);
  if (const auto* error = std::get_if<UrlLoaderError>(&size)) {
    return *error;
  }
  if (header->workingBytes > JpegWorkingMemoryLimit(decodedLimit)) {
    return UrlLoaderError::ResourceTooLarge;
  }
  return JpegImageInfo{std::get<details::RasterImageInfo>(size), header->workingBytes};
}

/// Limits for an animation whose canvas is admitted at up to \p decodedLimit bytes.
ImageAnimationLimits AnimationLimits(size_t decodedLimit) {
  ImageAnimationLimits limits;
  limits.maxDimension = kMaxImageDimension;
  limits.maxDecodedBytesPerPass =
      std::max(limits.maxDecodedBytesPerPass, static_cast<std::uint64_t>(decodedLimit));
  return limits;
}

/// Takes the first frame, which \p decoder has drawn, as the image, and attaches \p animation if it
/// has more frames and \p animationAdmission admits what it holds.
ImageResource TakeFirstFrame(ImageFrameDecoder& decoder,
                             std::shared_ptr<const ImageAnimation> animation, int width, int height,
                             const ImageLoader::DecodedImageAdmission& animationAdmission) {
  ImageResource result;
  result.data = decoder.takeCanvas();
  result.width = width;
  result.height = height;
  if (animation->frameCount() > 1 &&
      (!animationAdmission || animationAdmission(animation->heldBytes()))) {
    result.animation = std::move(animation);
  }
  return result;
}

#ifdef DONNER_WEBP_ENABLED
/// Decodes the first frame of an animated file whose canvas size is within the limits.
std::variant<ImageResource, UrlLoaderError> LoadAnimatedWebpImage(
    std::vector<uint8_t>&& fileContents, size_t canvasBytes, size_t decodedLimit,
    const ImageLoader::DecodedImageAdmission& decodedImageAdmission,
    const ImageLoader::DecodedImageAdmission& animationAdmission,
    bool& decodedImageAdmissionRefused) {
  std::variant<WebpAnimation, UrlLoaderError> parsed =
      WebpAnimation::Parse(std::make_shared<const std::vector<uint8_t>>(std::move(fileContents)),
                           AnimationLimits(decodedLimit));
  if (const UrlLoaderError* error = std::get_if<UrlLoaderError>(&parsed)) {
    return *error;
  }
  if (decodedImageAdmission && !decodedImageAdmission(canvasBytes)) {
    decodedImageAdmissionRefused = true;
    return UrlLoaderError::ResourceTooLarge;
  }

  auto animation =
      std::make_shared<const WebpAnimation>(std::get<WebpAnimation>(std::move(parsed)));
  const std::unique_ptr<WebpFrameDecoder> decoder = WebpFrameDecoder::Create(animation, {});
  if (!decoder) {
    return UrlLoaderError::ResourceTooLarge;
  }
  if (!decoder->advance()) {
    return decoder->workingMemoryRefused() ? UrlLoaderError::ResourceTooLarge
                                           : UrlLoaderError::DataCorrupt;
  }
  const Vector2i size = animation->size();
  return TakeFirstFrame(*decoder, std::move(animation), size.x, size.y, animationAdmission);
}

std::variant<ImageResource, UrlLoaderError> LoadWebpImage(
    std::vector<uint8_t>&& fileContents, size_t maximumDecodedImageSize,
    const ImageLoader::DecodedImageAdmission& decodedImageAdmission,
    const ImageLoader::DecodedImageAdmission& animationAdmission,
    bool& decodedImageAdmissionRefused) {
  // INVARIANT: Check the canvas size from the headers before decoding, or a small file can request
  // a huge image. For a still image, WebPGetFeatures also requires that the frame has the size of
  // the canvas.
  WebPBitstreamFeatures features{};
  if (WebPGetFeatures(fileContents.data(), fileContents.size(), &features) != VP8_STATUS_OK) {
    return UrlLoaderError::DataCorrupt;
  }
  const std::optional<size_t> dataSize = RgbaByteSize(features.width, features.height);
  if (!dataSize.has_value()) {
    return UrlLoaderError::DataCorrupt;
  }
  const size_t decodedLimit = AmplificationBudget(fileContents.size(), maximumDecodedImageSize);
  if (*dataSize > decodedLimit) {
    return UrlLoaderError::ResourceTooLarge;
  }
  if (features.has_animation) {
    return LoadAnimatedWebpImage(std::move(fileContents), *dataSize, decodedLimit,
                                 decodedImageAdmission, animationAdmission,
                                 decodedImageAdmissionRefused);
  }
  if (decodedImageAdmission && !decodedImageAdmission(*dataSize)) {
    decodedImageAdmissionRefused = true;
    return UrlLoaderError::ResourceTooLarge;
  }

  ImageResource result;
  result.data.resize(*dataSize);
  result.width = features.width;
  result.height = features.height;
  const int stride = features.width * 4;
  WebpWorkingMemory workingMemory(
      WebpWorkingMemory::LimitForDimensions(features.width, features.height));
  if (WebPDecodeRGBAInto(fileContents.data(), fileContents.size(), result.data.data(),
                         result.data.size(), stride) == nullptr) {
    return workingMemory.refused() ? UrlLoaderError::ResourceTooLarge : UrlLoaderError::DataCorrupt;
  }
  return result;
}
#else
std::variant<ImageResource, UrlLoaderError> LoadWebpImage(std::vector<uint8_t>&&, size_t,
                                                          const ImageLoader::DecodedImageAdmission&,
                                                          const ImageLoader::DecodedImageAdmission&,
                                                          bool&) {
  return UrlLoaderError::WebpNotBuiltIn;
}
#endif  // DONNER_WEBP_ENABLED

/// Indexes a GIF file within the limits for animations. If the first frame alone lasts longer than
/// an animation may, only that frame is kept.
std::optional<GifAnimation> ParseGifForLoader(
    const std::shared_ptr<const std::vector<std::uint8_t>>& bytes, size_t decodedLimit) {
  GifAnimationLimits limits = AnimationLimits(decodedLimit);
  if (std::optional<GifAnimation> parsed = GifAnimation::Parse(bytes, limits)) {
    return parsed;
  }
  limits.maxFrames = 1;
  limits.maxTotalDurationMs = std::numeric_limits<std::uint64_t>::max();
  return GifAnimation::Parse(bytes, limits);
}

std::variant<ImageResource, UrlLoaderError> LoadGifImage(
    std::vector<uint8_t>&& fileContents, size_t maximumDecodedImageSize,
    const ImageLoader::DecodedImageAdmission& decodedImageAdmission,
    const ImageLoader::DecodedImageAdmission& animationAdmission,
    bool& decodedImageAdmissionRefused) {
  const size_t decodedLimit = AmplificationBudget(fileContents.size(), maximumDecodedImageSize);
  const auto header = ReadGifHeader(fileContents, decodedLimit);
  if (const auto* error = std::get_if<UrlLoaderError>(&header)) {
    return *error;
  }
  const details::RasterImageInfo& info = std::get<details::RasterImageInfo>(header);

  auto sharedBytes = std::make_shared<const std::vector<std::uint8_t>>(std::move(fileContents));
  std::optional<GifAnimation> parsed = ParseGifForLoader(sharedBytes, decodedLimit);
  if (!parsed.has_value()) {
    return UrlLoaderError::DataCorrupt;
  }
  if (decodedImageAdmission && !decodedImageAdmission(info.rgbaBytes)) {
    decodedImageAdmissionRefused = true;
    return UrlLoaderError::ResourceTooLarge;
  }

  auto animation = std::make_shared<const GifAnimation>(std::move(*parsed));
  const std::unique_ptr<GifFrameDecoder> decoder = GifFrameDecoder::Create(animation, {});
  if (!decoder || !decoder->advance()) {
    return UrlLoaderError::DataCorrupt;
  }
  return TakeFirstFrame(*decoder, std::move(animation), info.width, info.height,
                        animationAdmission);
}

std::variant<ImageResource, UrlLoaderError> LoadPngImage(
    std::span<const uint8_t> fileContents, size_t maximumDecodedImageSize,
    const ImageLoader::DecodedImageAdmission& decodedImageAdmission,
    bool& decodedImageAdmissionRefused) {
  const auto header = ReadPngHeader(
      fileContents, AmplificationBudget(fileContents.size(), maximumDecodedImageSize));
  if (const auto* error = std::get_if<UrlLoaderError>(&header)) {
    return *error;
  }
  const details::RasterImageInfo& info = std::get<details::RasterImageInfo>(header);
  if (decodedImageAdmission && !decodedImageAdmission(info.rgbaBytes)) {
    decodedImageAdmissionRefused = true;
    return UrlLoaderError::ResourceTooLarge;
  }

  ImageResource result;
  result.data.resize(info.rgbaBytes);
  result.width = info.width;
  result.height = info.height;
  if (PngDecoder::Decode(fileContents, result.data).has_value()) {
    return UrlLoaderError::DataCorrupt;
  }
  return result;
}

std::variant<ImageResource, UrlLoaderError> LoadJpegImage(
    std::span<const uint8_t> fileContents, size_t maximumDecodedImageSize,
    const ImageLoader::DecodedImageAdmission& decodedImageAdmission,
    bool& decodedImageAdmissionRefused) {
  const auto header = ReadJpegHeader(
      fileContents, AmplificationBudget(fileContents.size(), maximumDecodedImageSize));
  if (const auto* error = std::get_if<UrlLoaderError>(&header)) {
    return *error;
  }
  const JpegImageInfo& info = std::get<JpegImageInfo>(header);
  if (decodedImageAdmission && !decodedImageAdmission(info.image.rgbaBytes)) {
    decodedImageAdmissionRefused = true;
    return UrlLoaderError::ResourceTooLarge;
  }

  ImageResource result;
  result.data.resize(info.image.rgbaBytes);
  result.width = info.image.width;
  result.height = info.image.height;
  if (const std::optional<JpegDecoder::Error> error =
          JpegDecoder::Decode(fileContents, result.data, info.workingBytes)) {
    return *error == JpegDecoder::Error::WorkingMemoryExceeded ? UrlLoaderError::ResourceTooLarge
                                                               : UrlLoaderError::DataCorrupt;
  }
  return result;
}

/// Returns true if \p mimeType names a raster format the loader accepts. An empty type is unknown.
bool IsAcceptedRasterType(std::string_view mimeType) {
  return mimeType.empty() || mimeType == "image/png" || mimeType == "image/jpeg" ||
         mimeType == "image/jpg" || mimeType == "image/gif" || mimeType == "image/webp";
}

/// Decodes a raster image. The contents select the decoder, whichever accepted type was declared.
/// Contents without the signature of an accepted format are corrupt data, not an unsupported type.
std::variant<ImageResource, UrlLoaderError> LoadImage(
    std::string_view mimeType, std::vector<uint8_t>&& fileContents, size_t maximumDecodedImageSize,
    const ImageLoader::DecodedImageAdmission& decodedImageAdmission,
    const ImageLoader::DecodedImageAdmission& animationAdmission,
    bool& decodedImageAdmissionRefused) {
  if (!IsAcceptedRasterType(mimeType)) {
    return UrlLoaderError::UnsupportedFormat;
  }

  if (IsWebp(fileContents)) {
    return LoadWebpImage(std::move(fileContents), maximumDecodedImageSize, decodedImageAdmission,
                         animationAdmission, decodedImageAdmissionRefused);
  }

  if (IsPng(fileContents)) {
    return LoadPngImage(fileContents, maximumDecodedImageSize, decodedImageAdmission,
                        decodedImageAdmissionRefused);
  }
  if (IsGif(fileContents)) {
    return LoadGifImage(std::move(fileContents), maximumDecodedImageSize, decodedImageAdmission,
                        animationAdmission, decodedImageAdmissionRefused);
  }
  if (IsJpeg(fileContents)) {
    return LoadJpegImage(fileContents, maximumDecodedImageSize, decodedImageAdmission,
                         decodedImageAdmissionRefused);
  }
  return UrlLoaderError::DataCorrupt;
}

}  // namespace

namespace details {

std::optional<RasterImageInfo> InspectRasterImage(std::span<const std::uint8_t> encoded,
                                                  std::size_t maximumDecodedBytes) {
  const size_t decodedLimit = AmplificationBudget(encoded.size(), maximumDecodedBytes);
  std::variant<RasterImageInfo, UrlLoaderError> header = UrlLoaderError::DataCorrupt;
  if (IsPng(encoded)) {
    header = ReadPngHeader(encoded, decodedLimit);
  } else if (IsGif(encoded)) {
    header = ReadGifHeader(encoded, decodedLimit);
  } else if (IsJpeg(encoded)) {
    const auto jpegHeader = ReadJpegHeader(encoded, decodedLimit);
    if (const auto* jpeg = std::get_if<JpegImageInfo>(&jpegHeader)) {
      header = jpeg->image;
    }
  }
  const auto* info = std::get_if<RasterImageInfo>(&header);
  return info ? std::optional(*info) : std::nullopt;
}

std::optional<ImageResource> DecodeRasterImage(std::span<const std::uint8_t> encoded,
                                               const RasterImageInfo& admitted,
                                               std::size_t maximumDecodedBytes) {
  const auto current = InspectRasterImage(encoded, maximumDecodedBytes);
  if (!current || *current != admitted) {
    return std::nullopt;
  }
  bool refused = false;
  const auto isAdmittedSize = [&admitted](size_t rgbaBytes) {
    return rgbaBytes == admitted.rgbaBytes;
  };
  const auto refuseAnimation = [](size_t) { return false; };
  std::variant<ImageResource, UrlLoaderError> decoded = UrlLoaderError::DataCorrupt;
  if (IsPng(encoded)) {
    decoded = LoadPngImage(encoded, maximumDecodedBytes, isAdmittedSize, refused);
  } else if (IsGif(encoded)) {
    decoded = LoadGifImage(std::vector<uint8_t>(encoded.begin(), encoded.end()),
                           maximumDecodedBytes, isAdmittedSize, refuseAnimation, refused);
  } else if (IsJpeg(encoded)) {
    decoded = LoadJpegImage(encoded, maximumDecodedBytes, isAdmittedSize, refused);
  }
  auto* image = std::get_if<ImageResource>(&decoded);
  if (!image || image->width != admitted.width || image->height != admitted.height ||
      image->data.size() != admitted.rgbaBytes) {
    return std::nullopt;
  }
  return std::move(*image);
}

}  // namespace details

bool ImageLoader::IsWebpBuiltIn() {
#ifdef DONNER_WEBP_ENABLED
  return true;
#else
  return false;
#endif
}

bool ImageLoader::IsLottieBuiltIn() {
#ifdef DONNER_LOTTIE_ENABLED
  return true;
#else
  return false;
#endif
}

namespace {

#ifdef DONNER_LOTTIE_ENABLED
std::string_view StripQueryAndFragment(std::string_view uri) {
  const std::size_t cut = uri.find_first_of("?#");
  return cut == std::string_view::npos ? uri : uri.substr(0, cut);
}

bool EndsWithIgnoreCase(std::string_view text, std::string_view suffix) {
  if (text.size() < suffix.size()) {
    return false;
  }
  const std::size_t offset = text.size() - suffix.size();
  for (std::size_t i = 0; i < suffix.size(); ++i) {
    unsigned char a = static_cast<unsigned char>(text[offset + i]);
    unsigned char b = static_cast<unsigned char>(suffix[i]);
    if (a >= 'A' && a <= 'Z') {
      a = static_cast<unsigned char>(a - 'A' + 'a');
    }
    if (a != b) {
      return false;
    }
  }
  return true;
}

bool EqualsIgnoreCase(std::string_view text, std::string_view lowercaseExpected) {
  return text.size() == lowercaseExpected.size() && EndsWithIgnoreCase(text, lowercaseExpected);
}

bool LooksLikeJsonObject(std::span<const uint8_t> data) {
  std::size_t i = 0;
  while (i < data.size() &&
         (data[i] == ' ' || data[i] == '\t' || data[i] == '\r' || data[i] == '\n')) {
    ++i;
  }
  return i < data.size() && data[i] == '{';
}

bool LooksLikeZipSignature(std::span<const uint8_t> data) {
  if (data.size() < 4 || data[0] != 'P' || data[1] != 'K') {
    return false;
  }
  return (data[2] == 0x03 && data[3] == 0x04) || (data[2] == 0x05 && data[3] == 0x06);
}

bool IsLottieMimeType(std::string_view mimeType, std::span<const uint8_t> data) {
  if (EqualsIgnoreCase(mimeType, "application/lottie+json") ||
      EqualsIgnoreCase(mimeType, "application/x-lottie") ||
      EqualsIgnoreCase(mimeType, "application/json") || EqualsIgnoreCase(mimeType, "text/json")) {
    return LooksLikeJsonObject(data);
  }
  if (EqualsIgnoreCase(mimeType, "application/dotlottie") ||
      EqualsIgnoreCase(mimeType, "application/zip+dotlottie")) {
    return LooksLikeZipSignature(data);
  }
  return false;
}

bool IsLottieExtensionMatch(std::string_view uri, std::string_view mimeType,
                            std::span<const uint8_t> data) {
  if (uri.starts_with("data:")) {
    return false;
  }
  const std::string_view path = StripQueryAndFragment(uri);
  const bool genericMime =
      mimeType.empty() || EqualsIgnoreCase(mimeType, "application/octet-stream");
  if (genericMime && EndsWithIgnoreCase(path, ".json")) {
    return LooksLikeJsonObject(data);
  }
  if ((genericMime || EqualsIgnoreCase(mimeType, "application/zip")) &&
      EndsWithIgnoreCase(path, ".lottie")) {
    return LooksLikeZipSignature(data);
  }
  return false;
}

bool IsLottieResource(std::string_view uri, std::string_view mimeType,
                      std::span<const uint8_t> data) {
  return IsLottieMimeType(mimeType, data) || IsLottieExtensionMatch(uri, mimeType, data);
}
#endif

/// Wraps \p inner so an admitted decode records its RGBA byte count in \p admittedBytes.
ImageLoader::DecodedImageAdmission TrackAdmittedDecodedBytes(
    const ImageLoader::DecodedImageAdmission& inner, size_t& admittedBytes) {
  return [&inner, &admittedBytes](size_t bytes) {
    if (inner && !inner(bytes)) {
      return false;
    }
    admittedBytes = bytes;
    return true;
  };
}

/// Applies the byte charge of a raster decode attempt to \p remainingResourceBytes.
void ChargeRasterDecodeOutcome(size_t* remainingResourceBytes,
                               const std::variant<ImageResource, UrlLoaderError>& rasterResult,
                               size_t admittedBytes, bool decodedImageAdmissionRefused) {
  if (remainingResourceBytes == nullptr) {
    return;
  }
  if (const auto* image = std::get_if<ImageResource>(&rasterResult)) {
    // INVARIANT: LoadImage checked the image size against *remainingResourceBytes, so this
    // subtraction cannot wrap around.
    *remainingResourceBytes -= image->data.size();
    return;
  }
  const UrlLoaderError error = std::get<UrlLoaderError>(rasterResult);
  if (error == UrlLoaderError::ResourceTooLarge && !decodedImageAdmissionRefused) {
    *remainingResourceBytes = 0;
    return;
  }
  if (admittedBytes > 0) {
    // INVARIANT: LoadImage checked the admitted size against *remainingResourceBytes before
    // invoking the admission callback, so this subtraction cannot wrap around.
    *remainingResourceBytes -= admittedBytes;
  }
}

}  // namespace

bool IsSvgResult(const UrlLoader::Result& urlResult) {
  return urlResult.mimeType == "image/svg+xml" ||
         (urlResult.mimeType.empty() && LooksLikeSvgContent(urlResult.data));
}

ImageLoader::Result ImageLoader::fromUri(std::string_view uri) {
  decodedImageAdmissionRefused_ = false;
  auto urlResultOrError = urlLoader_.fromUri(uri);
  if (std::holds_alternative<UrlLoaderError>(urlResultOrError)) {
    return std::get<UrlLoaderError>(urlResultOrError);
  }

  UrlLoader::Result& urlResult = std::get<UrlLoader::Result>(urlResultOrError);

  if (IsSvgResult(urlResult)) {
    return SvgImageContent{std::move(urlResult.data)};
  }
#ifdef DONNER_LOTTIE_ENABLED
  if (IsLottieResource(uri, urlResult.mimeType, urlResult.data)) {
    return LottieImageContent{std::move(urlResult.data)};
  }
#endif

  const size_t remainingDecodedBytes =
      remainingResourceBytes_ != nullptr ? *remainingResourceBytes_ : maximumDecodedImageSize_;
  const size_t decodedLimit = std::min(maximumDecodedImageSize_, remainingDecodedBytes);
  size_t admittedBytes = 0;
  const DecodedImageAdmission trackingAdmission =
      TrackAdmittedDecodedBytes(decodedImageAdmission_, admittedBytes);
  auto rasterResult =
      LoadImage(urlResult.mimeType, std::move(urlResult.data), decodedLimit, trackingAdmission,
                animationAdmission_, decodedImageAdmissionRefused_);
  ChargeRasterDecodeOutcome(remainingResourceBytes_, rasterResult, admittedBytes,
                            decodedImageAdmissionRefused_);
  if (const auto* error = std::get_if<UrlLoaderError>(&rasterResult)) {
    return *error;
  }
  return std::get<ImageResource>(std::move(rasterResult));
}

}  // namespace donner::svg
