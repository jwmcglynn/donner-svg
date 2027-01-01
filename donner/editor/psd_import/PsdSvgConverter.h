#pragma once
/// @file
///
/// Converts a parsed \ref PsdDocument into an editable, XML-escaped SVG document string.

#include "donner/base/Expected.h"
#include "donner/editor/psd_import/PsdImporter.h"
#include "donner/editor/psd_import/PsdParser.h"

namespace donner::editor::psd_import {

/**
 * Convert a parsed \ref PsdDocument into an SVG document string.
 *
 * @param doc Parsed PSD document.
 * @param options Conversion options and output byte caps.
 * @param isMissingVisibleLayer If not null, receives whether the SVG lacks a visible layer, or a
 * part of one, that calls for the flat picture.
 * @return Converted SVG result with warnings on success, or OutputTooLarge / LimitExceeded.
 */
[[nodiscard]] Expected<PsdImportResult, PsdImportError> ConvertPsdDocumentToSvg(
    const PsdDocument& doc, const PsdImportOptions& options, bool* isMissingVisibleLayer = nullptr);

}  // namespace donner::editor::psd_import
