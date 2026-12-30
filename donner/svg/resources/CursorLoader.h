#pragma once
/// @file

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "donner/base/RcString.h"
#include "donner/base/Vector2.h"
#include "donner/svg/core/Cursor.h"
#include "donner/svg/core/PlatformCursor.h"
#include "donner/svg/resources/ImageResource.h"
#include "donner/svg/resources/ResourceLoaderInterface.h"

namespace donner::svg {

/// Loaded and validated custom cursor image selected from a CSS `cursor` candidate list.
struct ResolvedCursorImage {
  /// Decoded RGBA pixels, guaranteed non-empty, within \ref
  /// CursorLoader::kMaximumCursorImageDimension on both axes, and at most \ref
  /// CursorLoader::kMaximumCursorDecodedBytes bytes.
  ImageResource pixels;
  /// Hotspot clamped to `[0, width - 1] x [0, height - 1]`, or `(0, 0)` when omitted or non-finite.
  Vector2d hotspot;
  /// Resolved URL that produced this image.
  RcString resolvedUrl;
  /// Selected `image-set()` resolution in `dppx` (including `0.0` if authored), or `1.0` for plain
  /// `url()` candidates or omitted/invalid resolutions.
  double scale = 1.0;
};

/// Result of resolving a CSS \ref Cursor value against resource loading and platform fallback.
struct ResolvedCursor {
  /// Loaded custom cursor image, or `std::nullopt` when no candidate succeeded.
  std::optional<ResolvedCursorImage> image;
  /// Authored fallback CSS cursor keyword.
  CursorType fallback = CursorType::Auto;
  /// Platform cursor role mapped from \ref fallback.
  PlatformCursor platformCursor = PlatformCursor::Arrow;
};

/// Options controlling \ref CursorLoader decoding limits, candidate selection, and security policy.
struct CursorLoaderOptions {
  /// Target output scale in `dppx` used to order `image-set()` options. Non-finite or non-positive
  /// values are treated as `1.0`.
  double deviceScaleFactor = 1.0;
  /// Whether external (non-`data:`) URLs may be requested from the resource loader.
  bool allowExternalResources = true;
  /// Whether \ref CursorType::Auto hints toward selectable text when mapping \ref PlatformCursor.
  bool overSelectableText = false;
  /// Per-candidate encoded input byte limit, clamped to \ref
  /// CursorLoader::kMaximumCursorEncodedBytes.
  size_t maximumEncodedBytes = 1024 * 1024;
  /// Strict decoded RGBA frame byte cap, clamped to \ref CursorLoader::kMaximumCursorDecodedBytes.
  size_t maximumDecodedBytes = 128 * 128 * 4;
  /// Maximum cursor width and height in pixels, clamped to `[1, 128]`.
  int maximumDimension = 128;
  /// Maximum candidate/option load attempts per \ref CursorLoader::resolve call, clamped to `[1,
  /// 16]`.
  size_t maximumAttempts = 16;
  /// Aggregate encoded+decoded byte budget across all fallback attempts in one resolve call.
  size_t maximumTotalBytes = 4 * 1024 * 1024;
  /// Optional MIME-type support predicate for `image-set()` `type()` filtering.
  std::function<bool(std::string_view mimeType)> supportsMimeType;
  /// Optional host hook to rasterize static SVG cursor bytes within `(maxDimension,
  /// maxDecodedBytes)`.
  std::function<std::optional<ImageResource>(std::span<const uint8_t> svgBytes, int maxDimension,
                                             size_t maxDecodedBytes)>
      svgRasterizer;
};

/**
 * Resolves a CSS \ref Cursor candidate list into either a strictly bounded decoded cursor image or
 * the fallback keyword and mapped \ref PlatformCursor.
 *
 * Candidates are tried in authored order. Within an `image-set()`, options with unsupported
 * `type()` strings are skipped, duplicate effective resolutions are deduplicated keeping the first
 * option, and the remaining options are ordered to match \ref
 * CursorLoaderOptions::deviceScaleFactor. Failed fetches, unsupported formats, corrupt payloads,
 * and images exceeding the strict dimension or decoded-frame byte cap fall through cleanly to the
 * next candidate and finally to the fallback keyword. Animated images keep only their static first
 * frame.
 */
class CursorLoader {
public:
  /// Maximum cursor image width or height in pixels.
  static constexpr int kMaximumCursorImageDimension = 128;
  /// Strict decoded RGBA frame byte cap (`128 * 128 * 4` = 64 KiB).
  static constexpr size_t kMaximumCursorDecodedBytes =
      static_cast<size_t>(kMaximumCursorImageDimension) *
      static_cast<size_t>(kMaximumCursorImageDimension) * 4u;
  /// Maximum encoded bytes accepted for a single cursor candidate.
  static constexpr size_t kMaximumCursorEncodedBytes = 1024 * 1024;
  /// Maximum number of candidate/option fetch attempts during one \ref resolve call.
  static constexpr size_t kMaximumCursorCandidates = 16;
  /// Default aggregate encoded+decoded byte budget across all attempts in one \ref resolve call.
  static constexpr size_t kDefaultMaximumTotalCursorBytes = 4 * 1024 * 1024;

  /**
   * Constructs a loader bound to \p resourceLoader.
   *
   * @param resourceLoader Loader supplying external bytes (never invoked for `data:` URLs).
   * @param options Security bounds, scale factor, and optional SVG rasterizer.
   */
  explicit CursorLoader(ResourceLoaderInterface& resourceLoader, CursorLoaderOptions options = {});

  /**
   * Resolves \p cursor into a validated image (if any candidate succeeds) and fallback metadata.
   *
   * @param cursor Cascaded CSS cursor value with URLs already resolved against declaration/document
   * base.
   * @return Resolved cursor image (if loaded within limits) plus fallback keyword and platform
   * cursor.
   */
  ResolvedCursor resolve(const Cursor& cursor);

  /**
   * Returns whether \p mimeType is supported by default (PNG, GIF, JPEG, WebP when built in, and
   * SVG when \p hasSvgRasterizer is true).
   *
   * @param mimeType Authored MIME type string.
   * @param hasSvgRasterizer Whether an SVG cursor rasterizer callback is configured.
   */
  static bool DefaultSupportsMimeType(std::string_view mimeType, bool hasSvgRasterizer);

  /**
   * Filters, deduplicates, and orders `image-set()` options by match quality for
   * \p deviceScaleFactor, returning indices into \p options.
   *
   * @param options Authored `image-set()` options.
   * @param deviceScaleFactor Target scale in `dppx`.
   * @param supportsMimeType Predicate selecting accepted `type()` strings.
   * @return Ordered indices into \p options to attempt.
   */
  static std::vector<size_t> OrderImageSetOptions(
      std::span<const CursorImageSetOption> options, double deviceScaleFactor,
      const std::function<bool(std::string_view)>& supportsMimeType);

private:
  ResourceLoaderInterface& resourceLoader_;
  CursorLoaderOptions options_;
};

}  // namespace donner::svg
