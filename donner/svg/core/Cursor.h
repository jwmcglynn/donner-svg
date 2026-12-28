#pragma once
/// @file

#include <cstddef>
#include <optional>
#include <ostream>
#include <vector>

#include "donner/base/RcString.h"
#include "donner/base/Vector2.h"
#include "donner/svg/core/CursorType.h"

namespace donner::svg {

/// One authored option of an `image-set()` cursor image.
struct CursorImageSetOption {
  RcString url;  ///< URL as authored, either inside `url()` or as a string.
  /// Authored resolution in dots per `px` unit (`dppx`), finite and never negative. If absent, the
  /// option counts as `1dppx` when options are compared, and a resolution stored in the image file
  /// applies when it is drawn.
  std::optional<double> resolution;
  std::optional<RcString> type;  ///< Authored `type()` string, which may not be a valid MIME type.

  /// Compare all authored values.
  bool operator==(const CursorImageSetOption&) const = default;
};

/// One authored cursor image candidate, either a `url()` or an `image-set()`, and its optional
/// hotspot.
struct CursorImage {
  RcString url;                     ///< URL as authored inside `url()`. Empty for `image-set()`.
  std::optional<Vector2d> hotspot;  ///< Optional hotspot in image coordinates.
  /// Options of an `image-set()` in authored order, or empty for `url()`. Donner does not choose
  /// one. To choose, skip the options with an unsupported type, then those that repeat an earlier
  /// resolution, and pick any of the rest. If none is left, continue with the next candidate. See
  /// https://drafts.csswg.org/css-images-4/#image-set-notation.
  std::vector<CursorImageSetOption> imageSet;

  /// Compare authored images and hotspot values.
  bool operator==(const CursorImage&) const = default;
};

/// Cascaded CSS cursor value with authored image candidates and a required keyword fallback.
struct Cursor {
  std::vector<CursorImage> images;         ///< Authored image candidates in priority order.
  CursorType fallback = CursorType::Auto;  ///< Required keyword when images cannot be used.

  /// Compare image candidates and keyword fallback.
  bool operator==(const Cursor&) const = default;
};

/// Human-readable output for diagnostics and tests.
inline std::ostream& operator<<(std::ostream& os, const CursorImageSetOption& option) {
  os << "url(" << option.url << ")";
  if (option.resolution) {
    os << " " << *option.resolution << "dppx";
  }
  if (option.type) {
    os << " type(\"" << *option.type << "\")";
  }
  return os;
}

/// Human-readable output for diagnostics and tests.
inline std::ostream& operator<<(std::ostream& os, const CursorImage& image) {
  if (image.imageSet.empty()) {
    os << "url(" << image.url << ")";
  } else {
    os << "image-set(";
    for (std::size_t i = 0; i < image.imageSet.size(); ++i) {
      os << (i == 0 ? "" : ", ") << image.imageSet[i];
    }
    os << ")";
  }
  if (image.hotspot) {
    os << " " << image.hotspot->x << " " << image.hotspot->y;
  }
  return os;
}

/// Human-readable output for diagnostics and tests.
inline std::ostream& operator<<(std::ostream& os, const Cursor& cursor) {
  for (const CursorImage& image : cursor.images) {
    os << image << ", ";
  }
  return os << cursor.fallback;
}

}  // namespace donner::svg
