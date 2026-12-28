#include "donner/svg/resources/ImageLoader.h"

#include <stb/stb_image.h>

#include <algorithm>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <variant>
#include <vector>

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

/// Detect if file contents look like SVG (XML starting with '<') or SVGZ (gzip magic bytes).
bool LooksLikeSvgContent(const std::vector<uint8_t>& data) {
  // Skip leading whitespace.
  size_t i = 0;
  while (i < data.size() &&
         (data[i] == ' ' || data[i] == '\t' || data[i] == '\r' || data[i] == '\n')) {
    ++i;
  }
  if (i >= data.size()) {
    return false;
  }
  // Check for XML start tag.
  if (data[i] == '<') {
    return true;
  }
  // Check for gzip magic bytes (SVGZ).
  if (data.size() >= 2 && data[0] == 0x1F && data[1] == 0x8B) {
    return true;
  }
  return false;
}

/// Returns true if \p data begins with the PNG magic bytes.
bool IsPng(std::span<const uint8_t> data) {
  // PNG: 89 50 4E 47 0D 0A 1A 0A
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

std::optional<int> StbiInputLength(size_t byteCount) {
  if (byteCount > static_cast<size_t>(std::numeric_limits<int>::max())) {
    return std::nullopt;
  }

  return static_cast<int>(byteCount);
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

/// Reads the size of a JPEG image without decoding it. After success, the length of the file fits
/// in an int, as stb_image requires.
std::variant<details::RasterImageInfo, UrlLoaderError> ReadJpegHeader(
    std::span<const uint8_t> fileContents, size_t decodedLimit) {
  const std::optional<int> inputLength = StbiInputLength(fileContents.size());
  if (!inputLength.has_value()) {
    return UrlLoaderError::DataCorrupt;
  }

  int width = 0;
  int height = 0;
  int channels = 0;
  if (stbi_info_from_memory(fileContents.data(), *inputLength, &width, &height, &channels) == 0) {
    return UrlLoaderError::DataCorrupt;
  }
  return CheckImageSize(width, height, decodedLimit);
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
  // Reads only the headers. If the file has a frame header, its dimensions agree with the canvas.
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

std::optional<GifAnimation> ParseGifForLoader(
    const std::shared_ptr<const std::vector<std::uint8_t>>& bytes, size_t decodedLimit) {
  GifAnimationLimits limits = AnimationLimits(decodedLimit);
  if (std::optional<GifAnimation> parsed = GifAnimation::Parse(bytes, limits)) {
    return parsed;
  }
  // The first frame alone may last longer than an animation.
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
  const details::RasterImageInfo& info = std::get<details::RasterImageInfo>(header);
  if (decodedImageAdmission && !decodedImageAdmission(info.rgbaBytes)) {
    decodedImageAdmissionRefused = true;
    return UrlLoaderError::ResourceTooLarge;
  }

  int width = 0;
  int height = 0;
  int channels = 0;
  uint8_t* data = stbi_load_from_memory(fileContents.data(), static_cast<int>(fileContents.size()),
                                        &width, &height, &channels, /*desired_channels=*/4);
  if (!data) {
    return UrlLoaderError::DataCorrupt;
  }
  if (width != info.width || height != info.height) {
    stbi_image_free(data);
    return UrlLoaderError::DataCorrupt;
  }

  ImageResource result;
  result.data = std::vector<uint8_t>(data, data + info.rgbaBytes);
  result.width = width;
  result.height = height;

  stbi_image_free(data);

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
    header = ReadJpegHeader(encoded, decodedLimit);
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

ImageLoader::Result ImageLoader::fromUri(std::string_view uri) {
  decodedImageAdmissionRefused_ = false;
  auto urlResultOrError = urlLoader_.fromUri(uri);
  if (std::holds_alternative<UrlLoaderError>(urlResultOrError)) {
    return std::get<UrlLoaderError>(urlResultOrError);
  }

  UrlLoader::Result& urlResult = std::get<UrlLoader::Result>(urlResultOrError);

  // Route SVG content to a separate path: return raw bytes for the caller to parse.
  // Also detect SVG when no MIME type is specified (e.g., `data:;base64,...`).
  if (urlResult.mimeType == "image/svg+xml" ||
      (urlResult.mimeType.empty() && LooksLikeSvgContent(urlResult.data))) {
    return SvgImageContent{std::move(urlResult.data)};
  }

  const size_t remainingDecodedBytes =
      remainingResourceBytes_ != nullptr ? *remainingResourceBytes_ : maximumDecodedImageSize_;
  const size_t decodedLimit = std::min(maximumDecodedImageSize_, remainingDecodedBytes);
  auto rasterResult =
      LoadImage(urlResult.mimeType, std::move(urlResult.data), decodedLimit, decodedImageAdmission_,
                animationAdmission_, decodedImageAdmissionRefused_);
  if (std::holds_alternative<UrlLoaderError>(rasterResult)) {
    const UrlLoaderError error = std::get<UrlLoaderError>(rasterResult);
    if (error == UrlLoaderError::ResourceTooLarge && remainingResourceBytes_ != nullptr &&
        !decodedImageAdmissionRefused_) {
      *remainingResourceBytes_ = 0;
    }
    return error;
  }

  ImageResource result = std::get<ImageResource>(std::move(rasterResult));
  if (remainingResourceBytes_ != nullptr) {
    // LoadImage checked this against the current budget before allocating decoded pixels.
    *remainingResourceBytes_ -= result.data.size();
  }
  return result;
}

}  // namespace donner::svg
