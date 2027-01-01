#include "donner/editor/EditorImportDispatch.h"

#include <algorithm>
#include <cstring>
#include <utility>

#include "donner/editor/BrowserFileDialog.h"
#include "donner/editor/ai_import/AiToSvgConverter.h"
#include "donner/editor/psd_import/PsdImporter.h"
#include "donner/svg/parser/SVGParser.h"

namespace donner::editor {
namespace {

/// Largest SVG that an import may produce. The browser editor cannot save a larger one, and each
/// character of the source pane takes several bytes of its small fixed heap.
#ifdef __EMSCRIPTEN__
constexpr std::size_t kMaximumImportedSvgBytes = BrowserFileDialog::kMaximumSourceBytes;
#else
constexpr std::size_t kMaximumImportedSvgBytes = svg::parser::SVGParser::kDefaultMaximumInputSize;
#endif

char ToAsciiLower(char ch) {
  return (ch >= 'A' && ch <= 'Z') ? static_cast<char>(ch + ('a' - 'A')) : ch;
}

std::string LowercaseExtension(std::string_view filename) {
  const size_t slash = filename.find_last_of("/\\");
  const std::string_view base =
      (slash == std::string_view::npos) ? filename : filename.substr(slash + 1);
  const size_t dot = base.rfind('.');
  if (dot == std::string_view::npos) {
    return "";
  }
  std::string ext;
  ext.reserve(base.size() - dot);
  for (size_t i = dot; i < base.size(); ++i) {
    ext.push_back(ToAsciiLower(base[i]));
  }
  return ext;
}

std::string_view FormatDisplayName(EditorImportFormat format) {
  switch (format) {
    case EditorImportFormat::Svg: return "SVG";
    case EditorImportFormat::Psd: return "PSD";
    case EditorImportFormat::Ai: return "Adobe Illustrator";
    case EditorImportFormat::Lottie: return "Lottie";
  }
  return "Unknown";
}

bool StartsWithPdfSignature(std::span<const uint8_t> bytes) {
  static constexpr char kPdfMagic[] = "%PDF-";
  return bytes.size() >= sizeof(kPdfMagic) - 1 &&
         std::memcmp(bytes.data(), kPdfMagic, sizeof(kPdfMagic) - 1) == 0;
}

Expected<EditorImportedDocument, EditorImportError> ImportPsdBytes(std::span<const uint8_t> bytes,
                                                                   std::string_view /*filename*/) {
  psd_import::PsdImportOptions options;
#ifdef __EMSCRIPTEN__
  options.limits = psd_import::BrowserPsdImportLimits();
#endif
  options.limits.maxOutputSvgBytes =
      std::min(options.limits.maxOutputSvgBytes, kMaximumImportedSvgBytes);
  auto result = psd_import::ImportPsdToSvg(bytes, options);
  if (!result) {
    return Unexpected(EditorImportError{
        .format = EditorImportFormat::Psd,
        .message = "Failed to import PSD: " + result.error().message,
    });
  }
  EditorImportedDocument doc;
  doc.format = EditorImportFormat::Psd;
  doc.svg = std::move(result->svg);
  doc.adoptsSaveTarget = false;
  doc.warnings.reserve(result->warnings.size());
  for (const psd_import::PsdImportWarning& warning : result->warnings) {
    doc.warnings.push_back(warning.message);
  }
  return doc;
}

Expected<EditorImportedDocument, EditorImportError> ImportAiBytes(std::span<const uint8_t> bytes,
                                                                  std::string_view /*filename*/) {
  ai_import::AiImportLimits limits;
  limits.maxSvgOutputBytes = std::min(limits.maxSvgOutputBytes, kMaximumImportedSvgBytes);
  auto result = ai_import::ConvertAiToSvg(bytes, limits);
  if (!result) {
    return Unexpected(EditorImportError{
        .format = EditorImportFormat::Ai,
        .message = "Failed to import Adobe Illustrator file: " + result.error().message,
    });
  }
  EditorImportedDocument doc;
  doc.format = EditorImportFormat::Ai;
  doc.svg = std::move(result->svg);
  doc.adoptsSaveTarget = false;
  doc.warnings.reserve(result->warnings.size());
  for (const ai_import::AiImportWarning& warning : result->warnings) {
    doc.warnings.push_back(warning.message);
  }
  return doc;
}

}  // namespace

void EditorImportDispatch::registerHandler(EditorImportFormat format, Handler handler) {
  LockGuard lock(mutex_);
  handlers_[FormatIndex(format)] = std::move(handler);
}

bool EditorImportDispatch::hasHandler(EditorImportFormat format) const {
  LockGuard lock(mutex_);
  return static_cast<bool>(handlers_[FormatIndex(format)]);
}

EditorImportFormat EditorImportDispatch::detectFormat(std::span<const uint8_t> bytes,
                                                      std::string_view filename) {
  if (psd_import::IsPsdData(bytes)) {
    return EditorImportFormat::Psd;
  }
  if (StartsWithPdfSignature(bytes)) {
    return EditorImportFormat::Ai;
  }
  const std::string ext = LowercaseExtension(filename);
  if (ext == ".psd") {
    return EditorImportFormat::Psd;
  }
  if (ext == ".ai") {
    return EditorImportFormat::Ai;
  }
  if (ext == ".lottie" || ext == ".json") {
    return EditorImportFormat::Lottie;
  }
  return EditorImportFormat::Svg;
}

Expected<EditorImportedDocument, EditorImportError> EditorImportDispatch::importBytes(
    std::span<const uint8_t> bytes, std::string_view filename) const {
  const EditorImportFormat format = detectFormat(bytes, filename);
  if (bytes.size() > kMaxImportInputBytes) {
    return Unexpected(EditorImportError{
        .format = format,
        .message = "File exceeds the maximum supported size.",
    });
  }

  Handler handler;
  {
    LockGuard lock(mutex_);
    handler = handlers_[FormatIndex(format)];
  }
  if (handler) {
    auto imported = handler(bytes, filename);
    if (!imported) {
      return imported;
    }
    if (imported->svg.size() > kMaximumImportedSvgBytes) {
      return Unexpected(EditorImportError{
          .format = format,
          .message = "Converted SVG exceeds the maximum supported size.",
      });
    }
    imported->format = format;
    if (format != EditorImportFormat::Svg) {
      // INVARIANT: Imported formats never adopt the source path as the Save target.
      imported->adoptsSaveTarget = false;
    }
    return imported;
  }

  if (format == EditorImportFormat::Svg) {
    if (bytes.size() > svg::parser::SVGParser::kDefaultMaximumInputSize) {
      return Unexpected(EditorImportError{
          .format = EditorImportFormat::Svg,
          .message = "SVG file exceeds the maximum supported size.",
      });
    }
    EditorImportedDocument doc;
    doc.format = EditorImportFormat::Svg;
    doc.svg.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    doc.adoptsSaveTarget = true;
    return doc;
  }

  return Unexpected(EditorImportError{
      .format = format,
      .message = "Importing " + std::string(FormatDisplayName(format)) +
                 " files is not enabled in this build.",
  });
}

EditorImportDispatch& DefaultEditorImportDispatch() {
  static EditorImportDispatch dispatch;
  static OnceFlag initialized;
  CallOnce(initialized, []() {
    dispatch.registerHandler(EditorImportFormat::Psd, &ImportPsdBytes);
    dispatch.registerHandler(EditorImportFormat::Ai, &ImportAiBytes);
  });
  return dispatch;
}

std::string FormatImportWarningsSummary(std::span<const std::string> warnings, size_t maxShown) {
  if (warnings.empty()) {
    return "";
  }
  const size_t shown = std::min(warnings.size(), maxShown);
  std::string summary = "Imported with " + std::to_string(warnings.size()) +
                        (warnings.size() == 1 ? " warning:\n" : " warnings:\n");
  for (size_t i = 0; i < shown; ++i) {
    summary.append("- ");
    summary.append(warnings[i]);
    if (i + 1 < shown) {
      summary.push_back('\n');
    }
  }
  if (warnings.size() > shown) {
    summary.append("\n... and " + std::to_string(warnings.size() - shown) + " more.");
  }
  return summary;
}

}  // namespace donner::editor
