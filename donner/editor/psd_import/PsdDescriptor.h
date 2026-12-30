#pragma once
/// @file
///
/// Bounded Adobe Action Descriptor parser and typed extraction helpers for `.psd` metadata.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <ostream>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "donner/base/Expected.h"
#include "donner/base/Utils.h"
#include "donner/editor/psd_import/PsdImporter.h"
#include "donner/editor/psd_import/PsdReader.h"

namespace donner::editor::psd_import {

/// RGB 8-bit sRGB color with straight alpha.
struct PsdRgba8 {
  uint8_t r = 0;
  uint8_t g = 0;
  uint8_t b = 0;
  uint8_t a = 255;

  bool operator==(const PsdRgba8& other) const = default;
};

/// Enumerated value inside an Action Descriptor (`enum`).
struct PsdEnumValue {
  std::string typeId;
  std::string valueId;
};

/// Unit-qualified floating-point value inside an Action Descriptor (`UntF`).
struct PsdUnitFloat {
  FourCC unit;
  double value = 0.0;
};

/// Class identifier value inside an Action Descriptor (`type` / `GlbC`).
struct PsdClassValue {
  std::string name;
  std::string classId;
};

/// Raw opaque byte blob inside an Action Descriptor (`tdta`, `alis`, `Pth `).
struct PsdRawData {
  std::vector<uint8_t> bytes;
};

struct PsdDescriptor;
struct PsdDescriptorList;

/// Tagged value stored under a key inside an Action Descriptor.
using PsdDescriptorVariant =
    std::variant<double, PsdUnitFloat, std::string, PsdEnumValue, int32_t, int64_t, bool,
                 PsdClassValue, PsdRawData, std::unique_ptr<PsdDescriptor>,
                 std::unique_ptr<PsdDescriptorList>>;

/// One key/value item in an Action Descriptor.
struct PsdDescriptorEntry {
  std::string key;
  PsdDescriptorVariant value;
};

/// Ordered list of descriptor values (`VlLs`).
struct PsdDescriptorList {
  std::vector<PsdDescriptorVariant> items;
};

/// Parsed Adobe Action Descriptor (`Objc` / `GlbO`).
struct PsdDescriptor {
  std::string name;
  std::string classId;
  std::vector<PsdDescriptorEntry> entries;

  /// Look up the first entry matching \p key.
  [[nodiscard]] const PsdDescriptorVariant* find(std::string_view key) const UTILS_LIFETIME_BOUND;
  /// Look up a `doub` or `UntF` numeric value.
  [[nodiscard]] std::optional<double> findNumber(std::string_view key) const;
  /// Look up an `UntF` unit float.
  [[nodiscard]] std::optional<PsdUnitFloat> findUnitFloat(std::string_view key) const;
  /// Look up a `bool` value.
  [[nodiscard]] std::optional<bool> findBool(std::string_view key) const;
  /// Look up a `long` integer value.
  [[nodiscard]] std::optional<int32_t> findLong(std::string_view key) const;
  /// Look up an `enum` value.
  [[nodiscard]] const PsdEnumValue* findEnum(std::string_view key) const UTILS_LIFETIME_BOUND;
  /// Look up a `TEXT` string value.
  [[nodiscard]] const std::string* findString(std::string_view key) const UTILS_LIFETIME_BOUND;
  /// Look up a nested `Objc`/`GlbO` descriptor.
  [[nodiscard]] const PsdDescriptor* findDescriptor(std::string_view key) const
      UTILS_LIFETIME_BOUND;
  /// Look up a `VlLs` list.
  [[nodiscard]] const PsdDescriptorList* findList(std::string_view key) const UTILS_LIFETIME_BOUND;
  /// Look up a `tdta`/`alis`/`Pth ` raw byte blob.
  [[nodiscard]] const PsdRawData* findRawData(std::string_view key) const UTILS_LIFETIME_BOUND;
};

/// Gradient stop parsed from a `GdFl` descriptor.
struct PsdGradientStop {
  double offset = 0.0;  ///< Normalized stop position in [0, 1].
  PsdRgba8 color;       ///< Straight sRGB color with opacity in alpha.
};

/// Linear or radial gradient fill parsed from a `GdFl` or stroke gradient descriptor.
struct PsdGradient {
  enum class Type : uint8_t { Linear, Radial, Unsupported };

  Type type = Type::Linear;
  std::string rawType;
  double angleDegrees = 0.0;
  double scalePercent = 100.0;
  double offsetXPercent = 0.0;
  double offsetYPercent = 0.0;
  bool reverse = false;
  bool alignWithLayer = true;
  bool isNoise = false;
  std::vector<PsdGradientStop> stops;
};

/// Writes a human-readable name for \p type.
inline std::ostream& operator<<(std::ostream& os, PsdGradient::Type type) {
  switch (type) {
    case PsdGradient::Type::Linear: return os << "Linear";
    case PsdGradient::Type::Radial: return os << "Radial";
    case PsdGradient::Type::Unsupported: return os << "Unsupported";
  }
  return os << "Unknown";
}

/// Vector stroke style parsed from a `vstk` descriptor.
struct PsdVectorStroke {
  enum class LineCap : uint8_t { Butt, Round, Square };
  enum class LineJoin : uint8_t { Miter, Round, Bevel };
  enum class LineAlignment : uint8_t { Inside, Center, Outside };

  bool strokeEnabled = false;
  bool fillEnabled = true;
  double lineWidth = 1.0;
  LineCap lineCap = LineCap::Butt;
  LineJoin lineJoin = LineJoin::Miter;
  LineAlignment lineAlignment = LineAlignment::Center;
  double miterLimit = 100.0;
  std::vector<double> dashArray;
  double dashOffset = 0.0;
  double opacity = 1.0;
  std::optional<PsdRgba8> solidColor;
  std::optional<PsdGradient> gradient;
};

/// Writes a human-readable name for \p cap.
inline std::ostream& operator<<(std::ostream& os, PsdVectorStroke::LineCap cap) {
  switch (cap) {
    case PsdVectorStroke::LineCap::Butt: return os << "Butt";
    case PsdVectorStroke::LineCap::Round: return os << "Round";
    case PsdVectorStroke::LineCap::Square: return os << "Square";
  }
  return os << "Unknown";
}

/// Writes a human-readable name for \p join.
inline std::ostream& operator<<(std::ostream& os, PsdVectorStroke::LineJoin join) {
  switch (join) {
    case PsdVectorStroke::LineJoin::Miter: return os << "Miter";
    case PsdVectorStroke::LineJoin::Round: return os << "Round";
    case PsdVectorStroke::LineJoin::Bevel: return os << "Bevel";
  }
  return os << "Unknown";
}

/// Writes a human-readable name for \p align.
inline std::ostream& operator<<(std::ostream& os, PsdVectorStroke::LineAlignment align) {
  switch (align) {
    case PsdVectorStroke::LineAlignment::Inside: return os << "Inside";
    case PsdVectorStroke::LineAlignment::Center: return os << "Center";
    case PsdVectorStroke::LineAlignment::Outside: return os << "Outside";
  }
  return os << "Unknown";
}

/// Axis-aligned primitive geometry parsed from a `vogk` descriptor entry.
struct PsdOriginShape {
  enum class Kind : uint8_t { Unknown, Rectangle, RoundedRectangle, Line, Ellipse };

  Kind kind = Kind::Unknown;
  bool invalidated = true;
  double top = 0.0;
  double left = 0.0;
  double bottom = 0.0;
  double right = 0.0;
  double radiusTopLeft = 0.0;
  double radiusTopRight = 0.0;
  double radiusBottomRight = 0.0;
  double radiusBottomLeft = 0.0;
};

/// Writes a human-readable name for \p kind.
inline std::ostream& operator<<(std::ostream& os, PsdOriginShape::Kind kind) {
  switch (kind) {
    case PsdOriginShape::Kind::Unknown: return os << "Unknown";
    case PsdOriginShape::Kind::Rectangle: return os << "Rectangle";
    case PsdOriginShape::Kind::RoundedRectangle: return os << "RoundedRectangle";
    case PsdOriginShape::Kind::Line: return os << "Line";
    case PsdOriginShape::Kind::Ellipse: return os << "Ellipse";
  }
  return os << "Unknown";
}

/// Basic text payload extracted from a `TySh` type tool layer.
struct PsdTextData {
  std::string text;
  double xx = 1.0;
  double xy = 0.0;
  double yx = 0.0;
  double yy = 1.0;
  double tx = 0.0;
  double ty = 0.0;
  std::optional<double> fontSizePoints;
  std::optional<PsdRgba8> fillColor;
  std::optional<std::string> fontName;
  bool hadInvalidChars = false;
};

/// Convert CMYK values in [0, 1] (where 1 means full ink) to sRGB 8-bit color.
[[nodiscard]] PsdRgba8 CmykToSrgb(double c, double m, double y, double k, uint8_t alpha = 255);

/// Running counters enforced across all Action Descriptors in a `.psd` file.
struct PsdDescriptorBudget {
  size_t totalItems = 0;
  size_t totalRawBytes = 0;
};

/// Parse an Action Descriptor starting directly at its class name (without the 4-byte version).
[[nodiscard]] Expected<PsdDescriptor, PsdImportError> ParseActionDescriptor(
    ByteReader* reader, const PsdImportLimits& limits, PsdDescriptorBudget* budget,
    size_t depth = 0, std::string_view trackedStringKey = {},
    bool* trackedStringReplaced = nullptr);

/// Parse a versioned Action Descriptor (leading uint32 version == 16).
[[nodiscard]] Expected<PsdDescriptor, PsdImportError> ParseVersionedDescriptor(
    ByteReader* reader, const PsdImportLimits& limits, PsdDescriptorBudget* budget,
    std::string_view trackedStringKey = {}, bool* trackedStringReplaced = nullptr);

/// Extract an sRGB color from a Photoshop color descriptor (`RGBC`, `Grsc`, `CMYC`, `HSBC`).
[[nodiscard]] std::optional<PsdRgba8> ParseColorDescriptor(const PsdDescriptor& colorDesc);

/// Extract a gradient definition from a `GdFl` descriptor.
[[nodiscard]] std::optional<PsdGradient> ParseGradientDescriptor(const PsdDescriptor& desc,
                                                                 size_t maxStops);

/// Extract a vector stroke definition from a `vstk` descriptor.
[[nodiscard]] PsdVectorStroke ParseVectorStrokeDescriptor(const PsdDescriptor& desc,
                                                          size_t maxStops, double dpiX = 72.0);

/// Extract the unique valid vector originating primitive from a `vogk` descriptor.
[[nodiscard]] std::optional<PsdOriginShape> ParseOriginShapeDescriptor(const PsdDescriptor& desc);

/// Extract basic text metadata from a `TySh` additional-layer-info block.
[[nodiscard]] Expected<PsdTextData, PsdImportError> ParseTypeToolBlock(
    std::span<const uint8_t> blockBytes, const PsdImportLimits& limits,
    PsdDescriptorBudget* budget);

}  // namespace donner::editor::psd_import
