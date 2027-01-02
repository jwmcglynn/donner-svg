#include "donner/svg/resources/CursorLoader.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "donner/base/StringUtils.h"
#include "donner/base/encoding/UrlDecode.h"
#include "donner/svg/resources/ImageLoader.h"
#include "donner/svg/resources/NullResourceLoader.h"

namespace donner::svg {
namespace {

double NormalizeScale(double scale) {
  return std::isfinite(scale) && scale > 0.0 ? scale : 1.0;
}

double EffectiveOptionResolution(const std::optional<double>& authored) {
  return authored.has_value() && std::isfinite(*authored) && *authored >= 0.0 ? *authored : 1.0;
}

CursorLoaderOptions ClampOptions(CursorLoaderOptions options) {
  options.deviceScaleFactor = NormalizeScale(options.deviceScaleFactor);
  options.maximumEncodedBytes =
      std::min(options.maximumEncodedBytes, CursorLoader::kMaximumCursorEncodedBytes);
  options.maximumDecodedBytes =
      std::min(options.maximumDecodedBytes, CursorLoader::kMaximumCursorDecodedBytes);
  options.maximumDimension =
      std::clamp(options.maximumDimension, 1, CursorLoader::kMaximumCursorImageDimension);
  options.maximumAttempts =
      std::clamp(options.maximumAttempts, size_t{1}, CursorLoader::kMaximumCursorCandidates);
  options.maximumTotalBytes =
      std::min(options.maximumTotalBytes, CursorLoader::kDefaultMaximumTotalCursorBytes);
  return options;
}

bool IsDataUrl(std::string_view url) {
  // INVARIANT: Match UrlLoader's case-sensitive `data:` check so uppercase `DATA:` can never slip
  // past `allowExternalResources = false` into the external resource loader.
  return url.starts_with("data:");
}

bool IsValidCursorBitmap(const ImageResource& pixels, int maxDimension, size_t maxDecodedBytes) {
  if (pixels.width <= 0 || pixels.height <= 0 || pixels.width > maxDimension ||
      pixels.height > maxDimension) {
    return false;
  }
  const size_t width = static_cast<size_t>(pixels.width);
  const size_t height = static_cast<size_t>(pixels.height);
  if (width > std::numeric_limits<size_t>::max() / height / 4u) {
    return false;
  }
  const size_t expectedBytes = width * height * 4u;
  return expectedBytes <= maxDecodedBytes && pixels.data.size() == expectedBytes;
}

Vector2d ResolveHotspot(const std::optional<Vector2d>& authored, int width, int height) {
  if (!authored.has_value() || !std::isfinite(authored->x) || !std::isfinite(authored->y)) {
    return Vector2d(0.0, 0.0);
  }
  const double maxX = static_cast<double>(std::max(0, width - 1));
  const double maxY = static_cast<double>(std::max(0, height - 1));
  return Vector2d(std::clamp(authored->x, 0.0, maxX), std::clamp(authored->y, 0.0, maxY));
}

class CountingResourceLoader final : public ResourceLoaderInterface {
public:
  explicit CountingResourceLoader(ResourceLoaderInterface& inner) : inner_(inner) {}

  std::variant<std::vector<uint8_t>, ResourceLoaderError> fetchExternalResource(
      std::string_view url) override {
    auto result = inner_.fetchExternalResource(url);
    if (const auto* bytes = std::get_if<std::vector<uint8_t>>(&result)) {
      observedBytes_ = bytes->size();
    }
    return result;
  }

  size_t observedBytes() const { return observedBytes_; }

private:
  ResourceLoaderInterface& inner_;
  size_t observedBytes_ = 0;
};

void ReconcileRemainingTotalBytes(size_t& remainingTotalBytes, size_t candidateRemainingBytes,
                                  const ImageLoader::Result& loaded, std::string_view stripped,
                                  size_t observedExternalBytes) {
  const auto* error = std::get_if<UrlLoaderError>(&loaded);
  // INVARIANT: Only ResourceTooLarge latches the shared budget to zero; any other error at zero
  // remaining bytes spent the exact budget on encoded and admitted decoded bytes.
  if (error == nullptr || *error != UrlLoaderError::ResourceTooLarge ||
      candidateRemainingBytes > 0) {
    remainingTotalBytes = candidateRemainingBytes;
    return;
  }
  const size_t charged = IsDataUrl(stripped) ? stripped.size() : observedExternalBytes;
  remainingTotalBytes -= std::min(remainingTotalBytes, charged);
}

std::optional<ImageResource> ExtractCursorBitmap(ImageLoader::Result& loaded,
                                                 const CursorLoaderOptions& options,
                                                 size_t& remainingTotalBytes) {
  std::optional<ImageResource> pixels;
  if (auto* raster = std::get_if<ImageResource>(&loaded)) {
    pixels = std::move(*raster);
  } else if (auto* svg = std::get_if<SvgImageContent>(&loaded);
             svg != nullptr && options.svgRasterizer) {
    pixels =
        options.svgRasterizer(svg->data, options.maximumDimension, options.maximumDecodedBytes);
    if (pixels.has_value()) {
      if (pixels->data.size() > remainingTotalBytes) {
        remainingTotalBytes = 0;
        return std::nullopt;
      }
      remainingTotalBytes -= pixels->data.size();
    }
  }
  if (!pixels.has_value() ||
      !IsValidCursorBitmap(*pixels, options.maximumDimension, options.maximumDecodedBytes)) {
    return std::nullopt;
  }
  // INVARIANT: Cursors are single static frames; drop any attached animation state defensively.
  pixels->animation.reset();
  return pixels;
}

std::optional<ResolvedCursorImage> TryLoadCandidateUrl(
    ResourceLoaderInterface& resourceLoader, const CursorLoaderOptions& options,
    size_t& remainingTotalBytes, size_t& remainingAttempts, const RcString& rawUrl,
    const std::optional<Vector2d>& hotspot, double scale) {
  std::string storage;
  const std::string_view stripped = StripUrlWhitespace(std::string_view(rawUrl), storage);
  if (stripped.empty() || (!options.allowExternalResources && !IsDataUrl(stripped)) ||
      remainingAttempts == 0 || remainingTotalBytes == 0) {
    return std::nullopt;
  }
  --remainingAttempts;

  const size_t maxDecoded = options.maximumDecodedBytes;
  const ImageLoader::DecodedImageAdmission strictCap = [maxDecoded](size_t bytes) {
    return bytes <= maxDecoded;
  };
  const ImageLoader::DecodedImageAdmission denyAnimation = [](size_t) { return false; };
  NullResourceLoader nullLoader;
  ResourceLoaderInterface& baseLoader = options.allowExternalResources
                                            ? resourceLoader
                                            : static_cast<ResourceLoaderInterface&>(nullLoader);
  CountingResourceLoader countingLoader(baseLoader);
  // INVARIANT: Pass a per-candidate budget so a single oversized candidate cannot latch
  // `remainingTotalBytes` to zero and abort fallback candidates, while still charging actual
  // observed bytes when ImageLoader/UrlLoader latches on failure.
  size_t candidateRemainingBytes = remainingTotalBytes;
  ImageLoader imageLoader(countingLoader, options.maximumEncodedBytes, &candidateRemainingBytes,
                          maxDecoded, strictCap, denyAnimation);
  ImageLoader::Result loaded = imageLoader.fromUri(stripped);
  ReconcileRemainingTotalBytes(remainingTotalBytes, candidateRemainingBytes, loaded, stripped,
                               countingLoader.observedBytes());

  std::optional<ImageResource> pixels = ExtractCursorBitmap(loaded, options, remainingTotalBytes);
  if (!pixels.has_value()) {
    return std::nullopt;
  }
  const Vector2d resolvedHotspot = ResolveHotspot(hotspot, pixels->width, pixels->height);
  return ResolvedCursorImage{
      .pixels = std::move(*pixels),
      .hotspot = resolvedHotspot,
      .resolvedUrl = RcString(std::string(stripped)),
      .scale = scale,
  };
}

}  // namespace

CursorLoader::CursorLoader(ResourceLoaderInterface& resourceLoader, CursorLoaderOptions options)
    : resourceLoader_(resourceLoader), options_(ClampOptions(std::move(options))) {}

bool CursorLoader::DefaultSupportsMimeType(std::string_view mimeType, bool hasSvgRasterizer) {
  const std::string_view trimmed = StringUtils::TrimCssWhitespace(mimeType);
  if (trimmed.empty()) {
    return false;
  }
  if (StringUtils::EqualsLowercase(trimmed, std::string_view("image/png")) ||
      StringUtils::EqualsLowercase(trimmed, std::string_view("image/gif")) ||
      StringUtils::EqualsLowercase(trimmed, std::string_view("image/jpeg")) ||
      StringUtils::EqualsLowercase(trimmed, std::string_view("image/jpg"))) {
    return true;
  }
  if (StringUtils::EqualsLowercase(trimmed, std::string_view("image/webp"))) {
    return ImageLoader::IsWebpBuiltIn();
  }
  if (StringUtils::EqualsLowercase(trimmed, std::string_view("image/svg+xml"))) {
    return hasSvgRasterizer;
  }
  return false;
}

std::vector<size_t> CursorLoader::OrderImageSetOptions(
    std::span<const CursorImageSetOption> options, double deviceScaleFactor,
    const std::function<bool(std::string_view)>& supportsMimeType) {
  const double targetScale = NormalizeScale(deviceScaleFactor);
  std::vector<double> seenResolutions;
  std::vector<size_t> filtered;
  filtered.reserve(options.size());

  for (size_t i = 0; i < options.size(); ++i) {
    const CursorImageSetOption& option = options[i];
    std::string storage;
    if (StripUrlWhitespace(std::string_view(option.url), storage).empty()) {
      continue;
    }
    if (option.type.has_value() && supportsMimeType && !supportsMimeType(*option.type)) {
      continue;
    }
    const double resolution = EffectiveOptionResolution(option.resolution);
    if (std::ranges::find(seenResolutions, resolution) != seenResolutions.end()) {
      continue;
    }
    seenResolutions.push_back(resolution);
    filtered.push_back(i);
  }

  std::stable_sort(filtered.begin(), filtered.end(), [&](size_t lhs, size_t rhs) {
    const double lhsRes = EffectiveOptionResolution(options[lhs].resolution);
    const double rhsRes = EffectiveOptionResolution(options[rhs].resolution);
    const bool lhsCovers = lhsRes >= targetScale;
    const bool rhsCovers = rhsRes >= targetScale;
    if (lhsCovers != rhsCovers) {
      return lhsCovers;
    }
    return lhsCovers ? lhsRes < rhsRes : lhsRes > rhsRes;
  });
  return filtered;
}

ResolvedCursor CursorLoader::resolve(const Cursor& cursor) {
  ResolvedCursor result;
  result.fallback = cursor.fallback;
  result.platformCursor = MapCursorTypeToPlatform(cursor.fallback, options_.overSelectableText);

  const std::function<bool(std::string_view)> mimePredicate =
      options_.supportsMimeType
          ? options_.supportsMimeType
          : std::function<bool(std::string_view)>([this](std::string_view mimeType) {
              return DefaultSupportsMimeType(mimeType, static_cast<bool>(options_.svgRasterizer));
            });

  size_t remainingTotalBytes = options_.maximumTotalBytes;
  size_t remainingAttempts = options_.maximumAttempts;

  for (const CursorImage& candidate : cursor.images) {
    if (remainingAttempts == 0 || remainingTotalBytes == 0) {
      break;
    }
    if (candidate.imageSet.empty()) {
      if (auto loaded =
              TryLoadCandidateUrl(resourceLoader_, options_, remainingTotalBytes, remainingAttempts,
                                  candidate.url, candidate.hotspot, /*scale=*/1.0)) {
        result.image = std::move(loaded);
        break;
      }
      continue;
    }

    const std::vector<size_t> order =
        OrderImageSetOptions(candidate.imageSet, options_.deviceScaleFactor, mimePredicate);
    for (const size_t optionIndex : order) {
      const CursorImageSetOption& option = candidate.imageSet[optionIndex];
      const double scale = EffectiveOptionResolution(option.resolution);
      if (auto loaded =
              TryLoadCandidateUrl(resourceLoader_, options_, remainingTotalBytes, remainingAttempts,
                                  option.url, candidate.hotspot, scale)) {
        result.image = std::move(loaded);
        return result;
      }
    }
  }

  return result;
}

}  // namespace donner::svg
