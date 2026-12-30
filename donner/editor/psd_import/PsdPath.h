#pragma once
/// @file
///
/// Adobe 8BIM path record and `vmsk`/`vsms` vector mask parsing and SVG path data formatting.

#include <cstdint>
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

/// An open or closed subpath consisting of ordered Bezier knots.
struct PsdSubpath {
  bool closed = false;
  std::vector<PsdPathKnot> knots;
};

/// Complete path parsed from a `vmsk`/`vsms` vector mask or an 8BIM path resource (`2000-2997`).
struct PsdPath {
  bool invert = false;
  bool disabled = false;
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

}  // namespace donner::editor::psd_import
