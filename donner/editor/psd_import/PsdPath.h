#pragma once
/// @file
///
/// Adobe 8BIM path record and `vmsk`/`vsms` vector mask parsing and SVG path data formatting.

#include <cstdint>
#include <ostream>
#include <span>
#include <string>
#include <vector>

#include "donner/base/Expected.h"
#include "donner/editor/psd_import/PsdImporter.h"

namespace donner::editor::psd_import {

/// A single cubic Bezier knot in normalized Photoshop document coordinates `[0, 1]`.
struct PsdPathKnot {
  double precedingX = 0.0;
  double precedingY = 0.0;
  double anchorX = 0.0;
  double anchorY = 0.0;
  double leavingX = 0.0;
  double leavingY = 0.0;
  bool linked = true;
};

/// Boolean path operation stored on a Photoshop subpath length record.
enum class PsdPathOperation : uint8_t {
  Exclude = 0,    //!< XOR / exclude overlapping shapes (matches even-odd default).
  Combine = 1,    //!< Union / combine shapes.
  Subtract = 2,   //!< Subtract front shape from prior shapes.
  Intersect = 3,  //!< Keep only area intersecting prior shapes.
  Merge = 4,      //!< Continue preceding compound subpath component (`0xFFFF` / `-1`).
};

/// Writes a human-readable name for \p op.
inline std::ostream& operator<<(std::ostream& os, PsdPathOperation op) {
  switch (op) {
    case PsdPathOperation::Exclude: return os << "Exclude";
    case PsdPathOperation::Combine: return os << "Combine";
    case PsdPathOperation::Subtract: return os << "Subtract";
    case PsdPathOperation::Intersect: return os << "Intersect";
    case PsdPathOperation::Merge: return os << "Merge";
  }
  return os << "Unknown";
}

/// An open or closed subpath consisting of ordered Bezier knots.
struct PsdSubpath {
  bool closed = false;
  PsdPathOperation operation = PsdPathOperation::Exclude;
  std::vector<PsdPathKnot> knots;
};

/// Complete path parsed from a `vmsk`/`vsms` vector mask or an 8BIM path resource (`2000-2997`).
struct PsdPath {
  bool invert = false;
  bool disabled = false;
  bool initialFillAll = false;
  std::vector<PsdSubpath> subpaths;
};

/**
 * Parse raw 26-byte Photoshop path records into normalized subpaths and Bezier knots.
 *
 * @param recordsBytes Raw bytes containing a sequence of 26-byte path records.
 * @param limits Resource limits for record, subpath, and knot counts.
 * @param offset Base file offset used in error diagnostics.
 * @return Parsed path on success, or an error when limits are exceeded or records are truncated.
 */
[[nodiscard]] Expected<PsdPath, PsdImportError> ParsePsdPathRecords(
    std::span<const uint8_t> recordsBytes, const PsdImportLimits& limits, size_t offset = 0);

/**
 * Parse a `vmsk` or `vsms` vector mask additional-layer-info block.
 *
 * @param blockBytes Raw bytes of the `vmsk`/`vsms` block (version, flags, then path records).
 * @param limits Resource limits for record, subpath, and knot counts.
 * @param offset Base file offset used in error diagnostics.
 * @return Parsed path with invert/disabled flags populated.
 */
[[nodiscard]] Expected<PsdPath, PsdImportError> ParseVectorMaskBlock(
    std::span<const uint8_t> blockBytes, const PsdImportLimits& limits, size_t offset = 0);

/**
 * Convert a parsed \ref PsdPath into an SVG path data (`d`) attribute string.
 *
 * @param path Normalized path in `[0, 1]` document coordinates.
 * @param docWidth Canvas width in pixels.
 * @param docHeight Canvas height in pixels.
 * @return SVG path data string, or empty if \p path contains no drawable subpaths.
 */
[[nodiscard]] std::string PsdPathToSvgD(const PsdPath& path, uint32_t docWidth, uint32_t docHeight);

/// Convert a single \ref PsdSubpath into an SVG path data (`d`) attribute string.
[[nodiscard]] std::string PsdSubpathToSvgD(const PsdSubpath& subpath, uint32_t docWidth,
                                           uint32_t docHeight);

}  // namespace donner::editor::psd_import
