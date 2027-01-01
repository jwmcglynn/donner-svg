#pragma once
/// @file

#include <functional>
#include <utility>

#include "donner/svg/resources/ImageResource.h"
#include "donner/svg/resources/UrlLoader.h"

namespace donner::svg {

/**
 * Contains raw SVG document bytes, returned by \ref ImageLoader when the referenced resource is an
 * SVG image (`image/svg+xml`). This must be parsed into an \ref SVGDocument separately.
 */
struct SvgImageContent {
  /// Raw SVG document bytes (XML text).
  std::vector<uint8_t> data;
};

/**
 * Contains raw Lottie animation bytes (`.json` or `.lottie` ZIP container), returned by
 * \ref ImageLoader when Lottie support is built in.
 */
struct LottieImageContent {
  /// Raw Lottie JSON or `.lottie` ZIP bytes.
  std::vector<uint8_t> data;
};

/**
 * Utility class for loading images from a URI. Supports raster images (PNG, JPEG, GIF, and
 * still-image WebP) and SVG images. Raster images are decoded into pixel data
 * (\ref ImageResource), while SVG images are returned as raw bytes (\ref SvgImageContent) for
 * parsing by the caller.
 */
class ImageLoader {
public:
  /// Default maximum number of decoded RGBA bytes for one raster image. Decoding a JPEG image can
  /// temporarily use up to 25/8 of that in addition, plus 3 MiB.
  static constexpr size_t kDefaultMaximumDecodedImageSize = 64 * 1024 * 1024;

  /**
   * Decode-amplification budget: output RGBA bytes may not exceed 4096 times the encoded input
   * size, with a 1 MiB floor for small ordinary images. The configured per-image limit and shared
   * document budget remain additional caps. This bounds synchronous work from tiny inputs.
   */
  static constexpr size_t kMaximumDecodedBytesPerInputByte = 4096;
  /// Minimum decoded-byte allowance for small encoded image inputs.
  static constexpr size_t kMinimumDecodedImageAllowance = 1 * 1024 * 1024;

  /// Result type returned by \ref fromUri. Contains decoded raster pixels, raw SVG content, raw
  /// Lottie content, or an error.
  using Result = std::variant<ImageResource, SvgImageContent, LottieImageContent, UrlLoaderError>;

  /// Callback that reserves exact decoded RGBA bytes after dimensions are known but before decode.
  /// Returning false fails the load with `UrlLoaderError::ResourceTooLarge` without exhausting the
  /// shared byte budget; \ref decodedImageAdmissionRefused then returns true.
  using DecodedImageAdmission = std::function<bool(size_t)>;

  /**
   * Create a new image loader that uses the given resource loader to fetch external resources.
   *
   * @param resourceLoader Resource loader to use for fetching external resources.
   * @param maximumResourceSize Maximum encoded bytes accepted from one resource.
   * @param remainingResourceBytes Optional shared byte budget charged for encoded input and
   * decoded raster output.
   * @param maximumDecodedImageSize Maximum decoded RGBA bytes accepted for one image.
   * @param decodedImageAdmission Optional exact decoded-byte admission callback.
   * @param animationAdmission Optional non-fatal admission callback for the retained index bytes of
   * an animated GIF or WebP; returning false keeps the static first frame without animation.
   */
  explicit ImageLoader(ResourceLoaderInterface& resourceLoader,
                       size_t maximumResourceSize = UrlLoader::kDefaultMaximumResourceSize,
                       size_t* remainingResourceBytes = nullptr,
                       size_t maximumDecodedImageSize = kDefaultMaximumDecodedImageSize,
                       DecodedImageAdmission decodedImageAdmission = {},
                       DecodedImageAdmission animationAdmission = {})
      : urlLoader_(resourceLoader, maximumResourceSize, remainingResourceBytes),
        remainingResourceBytes_(remainingResourceBytes),
        maximumDecodedImageSize_(maximumDecodedImageSize),
        decodedImageAdmission_(std::move(decodedImageAdmission)),
        animationAdmission_(std::move(animationAdmission)) {}

  /**
   * Whether this build decodes WebP. The `//donner/svg/resources:webp` build setting, or
   * `DONNER_WEBP` in CMake, turns it off; WebP images then fail with
   * \ref UrlLoaderError::WebpNotBuiltIn.
   */
  static bool IsWebpBuiltIn();

  /**
   * Whether this build recognizes Lottie animation references (`.json`, `.lottie`, and matching
   * `data:` URIs). Controlled by the `//donner/lottie:lottie` build flag.
   */
  static bool IsLottieBuiltIn();

  /// Destructor.
  ~ImageLoader() = default;

  ImageLoader(const ImageLoader&) = delete;
  ImageLoader(ImageLoader&&) = delete;
  ImageLoader& operator=(const ImageLoader&) = delete;
  ImageLoader& operator=(ImageLoader&&) = delete;

  /**
   * Read an image from a URI, which can be a file path, a URL, or a data URL (e.g.
   * "data:image/png;base64,...").
   *
   * If the resource is an SVG image (`image/svg+xml`), returns \ref SvgImageContent with raw bytes.
   * Otherwise, decodes the image into RGBA pixel data and returns \ref ImageResource.
   *
   * @param uri URI of the image, or data URL containing a base64 embedded image.
   * @return A variant containing the loaded ImageResource, SvgImageContent, or a UrlLoaderError.
   */
  Result fromUri(std::string_view uri);

  /// Whether the last load was refused specifically by the decoded-byte admission callback.
  bool decodedImageAdmissionRefused() const { return decodedImageAdmissionRefused_; }

private:
  /// Loader used for decoding the data URL or fetching the external resources.
  UrlLoader urlLoader_;

  /// Optional shared byte budget for raw and decoded resources in one document.
  size_t* remainingResourceBytes_;

  /// Maximum decoded RGBA bytes returned for one raster image.
  size_t maximumDecodedImageSize_;

  /// Optional exact decoded-byte admission callback.
  DecodedImageAdmission decodedImageAdmission_;

  /// Optional admission callback for retained multi-frame GIF index bytes.
  DecodedImageAdmission animationAdmission_;

  /// Whether the last request reached and was refused by the admission callback.
  bool decodedImageAdmissionRefused_ = false;
};

}  // namespace donner::svg
