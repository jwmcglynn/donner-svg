#pragma once
/// @file

#include <array>
#include <cstddef>
#include <cstdint>
#include <ostream>
#include <span>
#include <string>
#include <vector>

#include "donner/base/Expected.h"
#include "donner/editor/ai_import/AiImportLimits.h"
#include "donner/editor/ai_import/PdfDocument.h"

namespace donner::editor::ai_import {

/// Normalized sRGB color in `[0.0, 1.0]`.
struct RgbColor {
  double r = 0.0;  //!< Red component.
  double g = 0.0;  //!< Green component.
  double b = 0.0;  //!< Blue component.

  /// Format as lowercase `#rrggbb`.
  [[nodiscard]] std::string toHexString() const;

  /// Equality comparison.
  bool operator==(const RgbColor& other) const = default;
};

/// Convert DeviceGray component to RGB.
/// @param gray Gray component in `[0.0, 1.0]`.
[[nodiscard]] RgbColor GrayToRgb(double gray);

/// Clamp DeviceRGB components into `[0.0, 1.0]`.
/// @param r Red component.
/// @param g Green component.
/// @param b Blue component.
[[nodiscard]] RgbColor ClampRgb(double r, double g, double b);

/// Convert DeviceCMYK components into approximate sRGB (`(1-c)*(1-k)`, etc.).
/// @param c Cyan component.
/// @param m Magenta component.
/// @param y Yellow component.
/// @param k Black component.
[[nodiscard]] RgbColor CmykToRgb(double c, double m, double y, double k);

/// Bounded PDF function evaluator supporting Types 0 (sampled), 2 (exponential), 3 (stitching),
/// and 4 (safe PostScript calculator subset) for spot/tint color transforms.
class PdfFunction {
public:
  /// Parse a PDF function dictionary or stream.
  /// @param doc Owning PDF document.
  /// @param spec Function dictionary, stream reference, or indirect reference.
  /// @param depth Current recursion depth.
  /// @param parsedNodes Optional running node counter bounding Type 3 DAG expansion.
  /// @param remainingValues Optional document-wide budget of parsed numeric array values.
  [[nodiscard]] static Expected<PdfFunction, AiImportError> Parse(
      const PdfDocument& doc, const PdfValue& spec, std::size_t depth = 0u,
      std::size_t* parsedNodes = nullptr, std::size_t* remainingValues = nullptr);

  /// Evaluate the function on @p inputs, clamping to domain/range bounds.
  /// @param inputs Input operand values.
  /// @param limits Resource limits for PostScript calculator evaluation.
  [[nodiscard]] std::vector<double> evaluate(std::span<const double> inputs,
                                             const AiImportLimits& limits) const;

  /// Expected number of outputs (from `/Range` or `/C0`).
  [[nodiscard]] std::size_t outputCount() const { return outputCount_; }

private:
  int type_ = -1;
  std::vector<double> domain_;
  std::vector<double> range_;
  std::size_t outputCount_ = 0u;

  std::vector<int> sizes_;                 //!< Sample counts per input dimension (Type 0).
  int bitsPerSample_ = 8;                  //!< Bits per sample entry (Type 0).
  std::vector<double> encode_;             //!< Input-to-table mapping pairs (Type 0).
  std::vector<double> decode_;             //!< Sample-to-output mapping pairs (Type 0).
  std::vector<uint8_t> samples_;           //!< Raw decoded sample bytes (Type 0).
  std::vector<double> c0_;                 //!< Output values at t=0 (Type 2).
  std::vector<double> c1_;                 //!< Output values at t=1 (Type 2).
  double exponent_ = 1.0;                  //!< Interpolation exponent (Type 2).
  std::vector<PdfFunction> subFunctions_;  //!< Stitched sub-functions (Type 3).
  std::vector<double> bounds_;             //!< Partition bounds (Type 3).
  std::vector<double> stitchEncode_;       //!< Per-sub-function input ranges (Type 3).
  std::vector<std::string> psTokens_;      //!< PostScript calculator tokens (Type 4).
};

/// Color-space classification used during content-stream conversion.
enum class AiColorSpaceKind : std::uint8_t {
  DeviceGray,
  DeviceRGB,
  DeviceCMYK,
  Separation,
  DeviceN,
  Indexed,
  CalGray,
  CalRGB,
};

/// Stream output operator for \ref AiColorSpaceKind.
inline std::ostream& operator<<(std::ostream& os, AiColorSpaceKind kind) {
  switch (kind) {
    case AiColorSpaceKind::DeviceGray: return os << "DeviceGray";
    case AiColorSpaceKind::DeviceRGB: return os << "DeviceRGB";
    case AiColorSpaceKind::DeviceCMYK: return os << "DeviceCMYK";
    case AiColorSpaceKind::Separation: return os << "Separation";
    case AiColorSpaceKind::DeviceN: return os << "DeviceN";
    case AiColorSpaceKind::Indexed: return os << "Indexed";
    case AiColorSpaceKind::CalGray: return os << "CalGray";
    case AiColorSpaceKind::CalRGB: return os << "CalRGB";
  }
  return os << "Unknown";
}

/// Parsed PDF color space with optional alternate space, tint transform, or lookup table.
struct AiColorSpace {
  AiColorSpaceKind kind = AiColorSpaceKind::DeviceGray;        //!< Resolved space kind.
  std::size_t componentCount = 1u;                             //!< Number of input color operands.
  std::vector<double> gamma = {1.0, 1.0, 1.0};                 //!< Gamma for CalGray/CalRGB.
  std::array<double, 3> whitePoint = {0.95047, 1.0, 1.08883};  //!< CIE XYZ white point (D65).
  std::array<double, 9> calMatrix = {1.0, 0.0, 0.0, 0.0, 1.0,  //!< CalRGB column-major XYZ
                                     0.0, 0.0, 0.0, 1.0};      //!< matrix.
  std::vector<PdfFunction> tintTransform;  //!< Optional tint function (size 0 or 1).
  std::vector<AiColorSpace> alternate;     //!< Base/alternate space (size 0 or 1).
  int hival = 0;                           //!< Max index for Indexed space.
  std::vector<uint8_t> lookup;             //!< Lookup table bytes for Indexed space.
  bool isNoneSeparation = false;           //!< True for `/Separation /None`.
};

/// Resolve a PDF color-space specification (name, array, or indirect reference).
/// @param doc Owning PDF document.
/// @param spec Color-space object specification.
/// @param resources Active page/form `/Resources` dictionary.
/// @param depth Current recursion depth.
/// @param remainingFunctionValues Optional document-wide budget for tint-function array values.
[[nodiscard]] Expected<AiColorSpace, AiImportError> ParseColorSpace(
    const PdfDocument& doc, const PdfValue& spec, const PdfDict& resources, std::size_t depth = 0u,
    std::size_t* remainingFunctionValues = nullptr);

/// Convert color-space operands in @p components into an `RgbColor`.
/// @param space Parsed color space.
/// @param components Color operand values.
/// @param limits Resource limits for tint-function evaluation.
[[nodiscard]] RgbColor EvaluateColor(const AiColorSpace& space, std::span<const double> components,
                                     const AiImportLimits& limits);

}  // namespace donner::editor::ai_import
