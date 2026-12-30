#pragma once
/// @file

#include <cstdint>
#include <span>

#include "donner/base/Expected.h"
#include "donner/editor/ai_import/AiImportLimits.h"

namespace donner::editor::ai_import {

/// Convert a PDF-compatible Adobe Illustrator (`.ai`) byte stream into an editable SVG document.
///
/// Legacy pre-PDF PostScript `.ai` files and encrypted PDFs fail with explicit error codes
/// (`LegacyPostScriptUnsupported` and `EncryptedPdfUnsupported`). All emitted SVG elements and
/// attributes are built as an `XMLDocument` and serialized via `WriteXmlDocument`.
///
/// @param bytes Full `.ai` file contents.
/// @param limits Untrusted-input resource limits and target artboard/page index.
[[nodiscard]] Expected<AiImportResult, AiImportError> ConvertAiToSvg(
    std::span<const uint8_t> bytes, const AiImportLimits& limits = {});

}  // namespace donner::editor::ai_import
