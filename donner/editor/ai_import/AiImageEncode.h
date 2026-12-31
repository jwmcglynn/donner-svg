#pragma once
/// @file

#include <optional>
#include <string>
#include <vector>

#include "donner/base/Expected.h"
#include "donner/editor/ai_import/AiImportLimits.h"
#include "donner/editor/ai_import/PdfDocument.h"

namespace donner::editor::ai_import {

/// Convert a PDF `/Subtype /Image` XObject stream into a bounded `data:` URI (JPEG or PNG).
///
/// Returns `std::nullopt` (and appends a warning) for unsupported encodings or bit depths so
/// vector content on the page continues importing. Returns `LimitExceeded` when image dimensions,
/// pixel count, or encoded payload exceed @p limits.
///
/// @param doc Parsed PDF document owning the stream.
/// @param stream Image XObject stream (`/Subtype /Image`).
/// @param resources Active `/Resources` dictionary (used for `/ColorSpace` lookup).
/// @param limits Untrusted-input resource limits.
/// @param warnings Output vector receiving non-fatal skip warnings.
/// @param remainingFunctionValues Optional document-wide budget for tint-function array values.
[[nodiscard]] Expected<std::optional<std::string>, AiImportError> EncodeImageXObjectDataUri(
    const PdfDocument& doc, const PdfStream& stream, const PdfDict& resources,
    const AiImportLimits& limits, std::vector<AiImportWarning>* warnings,
    std::size_t* remainingFunctionValues = nullptr);

}  // namespace donner::editor::ai_import
