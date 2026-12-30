#pragma once
/// @file
///
/// Format detection and handler dispatch for opening or importing external documents in the editor
/// without coupling unrelated importers together or allowing non-SVG inputs to fall through to XML
/// parsing.

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <ostream>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "donner/base/Expected.h"
#include "donner/base/Mutex.h"

namespace donner::editor {

/// Document format recognized by the editor open/import pipeline.
enum class EditorImportFormat : uint8_t {
  Svg,
  Psd,
  Ai,
  Lottie,
};

/// Writes a human-readable name for \p format.
inline std::ostream& operator<<(std::ostream& os, EditorImportFormat format) {
  switch (format) {
    case EditorImportFormat::Svg: return os << "SVG";
    case EditorImportFormat::Psd: return os << "PSD";
    case EditorImportFormat::Ai: return os << "Adobe Illustrator";
    case EditorImportFormat::Lottie: return os << "Lottie";
  }
  return os << "Unknown";
}

/// Successful output from \ref EditorImportDispatch::importBytes.
struct EditorImportedDocument {
  EditorImportFormat format = EditorImportFormat::Svg;  //!< Detected source format.
  std::string svg;                                      //!< Resulting SVG source text.
  std::vector<std::string> warnings;  //!< Non-fatal import diagnostics to surface to the user.
  /// Whether Save may target the opened path. True only for native SVG files.
  bool adoptsSaveTarget = false;
};

/// Failure output from \ref EditorImportDispatch::importBytes.
struct EditorImportError {
  EditorImportFormat format = EditorImportFormat::Svg;  //!< Detected source format.
  std::string message;                                  //!< User-facing failure explanation.
};

/// Thread-safe registry mapping recognized editor import formats to binary-safe converters.
class EditorImportDispatch {
public:
  /// Upper bound on raw bytes read before format-specific limits are applied.
  static constexpr size_t kMaxImportInputBytes = 64ULL * 1024 * 1024;

  /// Converter invoked for a matched format.
  using Handler = std::function<Expected<EditorImportedDocument, EditorImportError>(
      std::span<const uint8_t> bytes, std::string_view filename)>;

  /// Register or replace the importer for \p format.
  /// @param format Format handled by \p handler.
  /// @param handler Conversion callback; passing an empty function unregisters \p format.
  void registerHandler(EditorImportFormat format, Handler handler);

  /// Whether \p format currently has a registered handler.
  /// @param format Format to query.
  [[nodiscard]] bool hasHandler(EditorImportFormat format) const;

  /// Detect the format from unambiguous magic bytes first, then filename extension.
  /// @param bytes Leading or complete file bytes.
  /// @param filename Path or display filename used for extension checks.
  [[nodiscard]] static EditorImportFormat detectFormat(std::span<const uint8_t> bytes,
                                                       std::string_view filename);

  /// Convert or pass through \p bytes according to the detected format.
  /// Non-SVG formats never fall through to SVG parsing when unregistered or failing.
  /// @param bytes Complete raw file bytes.
  /// @param filename Path or display filename used for format detection.
  [[nodiscard]] Expected<EditorImportedDocument, EditorImportError> importBytes(
      std::span<const uint8_t> bytes, std::string_view filename) const;

private:
  static constexpr size_t FormatIndex(EditorImportFormat format) {
    return static_cast<size_t>(format);
  }

  mutable Mutex mutex_;
  std::array<Handler, 4> handlers_ DONNER_GUARDED_BY(mutex_);
};

/// Process-wide editor import dispatcher initialized with built-in editor importers.
[[nodiscard]] EditorImportDispatch& DefaultEditorImportDispatch();

/// Build a concise user-facing summary string from import warnings.
/// @param warnings Ordered list of warning messages from an import.
/// @param maxShown Maximum individual warnings displayed before summarizing the remainder.
[[nodiscard]] std::string FormatImportWarningsSummary(std::span<const std::string> warnings,
                                                      size_t maxShown = 5);

}  // namespace donner::editor
