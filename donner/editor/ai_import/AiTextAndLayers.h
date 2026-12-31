#pragma once
/// @file

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "donner/base/Expected.h"
#include "donner/editor/ai_import/AiImportLimits.h"
#include "donner/editor/ai_import/PdfDocument.h"

namespace donner::editor::ai_import {

/// Decode a PDF text string (UTF-16BE, UTF-8, or single-byte PDFDocEncoding) to valid XML UTF-8.
/// @param raw Raw decoded PDF string bytes.
[[nodiscard]] std::string DecodePdfTextString(std::string_view raw);

/// Build a unique, XML-safe SVG `id` attribute derived from a layer name.
/// @param name Human-readable layer name.
/// @param usedIds Set of IDs already emitted in the document; updated with the returned ID.
/// @param nextSuffixByBase Optional per-base next suffix cache to keep repeated names O(1).
[[nodiscard]] std::string SanitizeSvgLayerId(
    std::string_view name, std::unordered_set<std::string>* usedIds,
    std::unordered_map<std::string, std::size_t>* nextSuffixByBase = nullptr);

/// Parsed font metadata used to decode PDF text strings into editable SVG `<text>` content.
struct PdfFontInfo {
  /// Single-byte base encoding for fonts without `/ToUnicode`.
  enum class BaseEncoding : std::uint8_t {
    Standard,  //!< Adobe StandardEncoding (default for Type 1 / MMType 1 fonts).
    WinAnsi,   //!< Windows ANSI (CP1252-compatible).
    MacRoman,  //!< Macintosh Roman encoding.
  };

  /// Stream output operator for \ref BaseEncoding.
  friend std::ostream& operator<<(std::ostream& os, BaseEncoding encoding) {
    switch (encoding) {
      case BaseEncoding::Standard: return os << "Standard";
      case BaseEncoding::WinAnsi: return os << "WinAnsi";
      case BaseEncoding::MacRoman: return os << "MacRoman";
    }
    return os << "Unknown";
  }

  /// CSS/SVG `font-style` extracted from standard PDF face names.
  enum class FontStyle : std::uint8_t {
    Normal,   //!< Upright face.
    Italic,   //!< True italic face.
    Oblique,  //!< Oblique/slanted face.
  };

  /// Stream output operator for \ref FontStyle.
  friend std::ostream& operator<<(std::ostream& os, FontStyle style) {
    switch (style) {
      case FontStyle::Normal: return os << "Normal";
      case FontStyle::Italic: return os << "Italic";
      case FontStyle::Oblique: return os << "Oblique";
    }
    return os << "Unknown";
  }

  /// Declared CMap code-space range (`begincodespacerange` .. `endcodespacerange`).
  struct CodeSpaceRange {
    std::uint32_t low = 0u;   //!< Inclusive lower code bound.
    std::uint32_t high = 0u;  //!< Inclusive upper code bound.
  };

  std::string familyName;                              //!< Sanitized CSS/SVG `font-family` name.
  int fontWeight = 400;                                //!< CSS numeric `font-weight` (400 or 700).
  FontStyle fontStyle = FontStyle::Normal;             //!< CSS `font-style` face property.
  BaseEncoding baseEncoding = BaseEncoding::Standard;  //!< Base single-byte encoding.
  std::unordered_map<std::uint8_t, std::string>
      differences;  //!< `/Encoding /Differences` overrides.
  std::unordered_map<std::uint64_t, std::string>
      toUnicode;  //!< Bounded `/ToUnicode` lookup keyed by `(byteLen << 32) | code`.
  std::array<std::vector<CodeSpaceRange>, 5>
      codeSpaceByLen;                             //!< Sorted disjoint ranges per byte width.
  std::array<bool, 256> singleByteInCodeSpace{};  //!< O(1) lookup for 1-byte code-space ranges.
  std::array<bool, 5> hasToUnicodeLength{};       //!< Present source byte lengths (indices 1..4).
  std::size_t codeSpaceCount = 0u;                //!< Total accepted code-space ranges.
  int firstChar = 0;                              //!< `/FirstChar` base code for \ref simpleWidths.
  std::vector<double> simpleWidths;  //!< Simple font glyph widths in 1/1000 text space units.
  double defaultWidth = 500.0;       //!< Fallback width (`/MissingWidth` or 500) in 1/1000 units.
};

/// Lazy per-resource cache for PDF `/Font` dictionaries and Optional Content metadata.
class PdfFontCache {
public:
  /// @param doc Owning PDF document (must outlive this cache).
  /// @param limits Untrusted-input limits (e.g. `maxCmapEntries`).
  /// @param warnings Optional output vector receiving non-fatal skip warnings.
  PdfFontCache(const PdfDocument& doc, const AiImportLimits& limits,
               std::vector<AiImportWarning>* warnings = nullptr);

  /// Look up or parse font @p resourceName from @p resources.
  /// @param resourceName PDF resource name (e.g. `"F1"`).
  /// @param resources Current `/Resources` dictionary.
  /// @return Shared font metadata (or `nullptr` if absent), or `LimitExceeded` when the
  ///         document-wide CMap cache budget is exhausted.
  [[nodiscard]] Expected<std::shared_ptr<const PdfFontInfo>, AiImportError> getFont(
      const std::string& resourceName, const PdfDict& resources);

  /// Decode PDF text operator string bytes using @p font (or PDFDocEncoding if null), failing
  /// with `LimitExceeded` before decoded UTF-8 output exceeds @p maxOutputBytes.
  /// @param raw Raw bytes from a PDF string operand.
  /// @param font Active font metadata, if resolved.
  /// @param maxOutputBytes Maximum UTF-8 bytes allowed for the decoded string.
  /// @param offset Content-stream byte offset for error reporting.
  [[nodiscard]] static Expected<std::string, AiImportError> decodeString(
      std::string_view raw, const PdfFontInfo* font,
      std::size_t maxOutputBytes = std::numeric_limits<std::size_t>::max(),
      std::size_t offset = 0u);

  /// Compute horizontal text-space advance for raw PDF string @p raw using @p font's glyph widths
  /// (falling back to `/MissingWidth` or 500 units per source character code).
  /// @param raw Raw bytes from a PDF string operand.
  /// @param font Active font metadata, if resolved.
  /// @param fontSize Current PDF text font size (`Tf`).
  [[nodiscard]] static double measureAdvance(std::string_view raw, const PdfFontInfo* font,
                                             double fontSize);

private:
  struct CMapBudget {
    std::size_t maxEntries = 0u;
    std::size_t usedEntries = 0u;
    std::size_t maxBytes = 0u;
    std::size_t usedBytes = 0u;
  };

  Expected<PdfFontInfo, AiImportError> parseFontDict(const PdfDict& fontDict);
  Expected<void, AiImportError> parseToUnicodeCMap(const PdfValue& cMapRef, PdfFontInfo* info);

  const PdfDocument& doc_;
  const AiImportLimits& limits_;
  std::vector<AiImportWarning>* warnings_ = nullptr;
  CMapBudget cmapBudget_;
  std::unordered_map<std::uint64_t, std::shared_ptr<const PdfFontInfo>> byRefKey_;
};

/// Optional Content Group (`/OC`) visibility metadata extracted from `/OCProperties`.
class OptionalContentState {
public:
  /// Load `/OCProperties` from @p doc's catalog dictionary.
  /// @param doc Parsed PDF document.
  explicit OptionalContentState(const PdfDocument& doc);

  /// Resolved layer entry for a `/OC` marked-content `BDC` operator.
  struct LayerInfo {
    std::string name;     //!< Sanitized SVG layer ID base name.
    bool visible = true;  //!< False when listed in `/OCProperties /D /OFF`.
  };

  /// Resolve a `/OC` resource name against @p resources `/Properties`, caching decoded/sanitized
  /// indirect OCG metadata and charging decoded `/Name` bytes against a document-wide budget.
  /// @param doc Parsed PDF document.
  /// @param propName Property name operand from `BDC`.
  /// @param resources Current `/Resources` dictionary.
  [[nodiscard]] Expected<std::optional<LayerInfo>, AiImportError> resolveLayer(
      const PdfDocument& doc, std::string_view propName, const PdfDict& resources);

private:
  bool defaultVisible_ = true;
  std::unordered_set<std::uint32_t> explicitOnObjNums_;
  std::unordered_set<std::uint32_t> explicitOffObjNums_;
  std::unordered_map<std::uint32_t, LayerInfo> layerCacheByObjNum_;
  std::size_t remainingNameBytes_ = 0u;
};

}  // namespace donner::editor::ai_import
