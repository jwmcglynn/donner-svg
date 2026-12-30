#include "donner/base/xml/XMLParser.h"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "donner/base/ChunkedString.h"
#include "donner/base/FileOffset.h"
#include "donner/base/MathUtils.h"
#include "donner/base/ParseDiagnostic.h"
#include "donner/base/RcString.h"
#include "donner/base/RcStringOrRef.h"
#include "donner/base/Utf8.h"
#include "donner/base/Utils.h"
#include "donner/base/parser/IntegerParser.h"
#include "donner/base/parser/LineOffsets.h"
#include "donner/base/xml/XMLDocument.h"
#include "donner/base/xml/XMLEscape.h"
#include "donner/base/xml/XMLNode.h"
#include "donner/base/xml/XMLQualifiedName.h"
#include "donner/base/xml/components/AttributesComponent.h"
#include "donner/base/xml/components/EntityDeclarationsContext.h"
#include "donner/base/xml/components/XMLDocumentContext.h"
#include "donner/base/xml/components/XMLNamespaceContext.h"

namespace donner::xml {

using donner::ParseDiagnostic;
using donner::ParseResult;

namespace {

std::atomic<std::uint64_t> gPublicParseInvocations{0};

/// The maximum length for a string's entity resolution, to prevent "fork bomb" style attacks like
/// "Billion Laughs".
/// @see https://en.wikipedia.org/wiki/Billion_laughs_attack
static constexpr size_t kMaxEntityResolutionLength = 1024 * 64;

// LCOV_EXCL_START: Compile-time only
template <typename Lambda>
constexpr std::array<unsigned char, 256> BuildLookupTable(Lambda lambda) {
  std::array<unsigned char, 256> table = {};
  for (int i = 0; i < 256; ++i) {
    table[i] = lambda(static_cast<char>(i)) ? 1 : 0;
  }
  return table;
}
// LCOV_EXCL_STOP

/// The number of attributes that \p node has, each name counted once.
std::uint64_t AttributeCountOf(const XMLNode& node) {
  const auto* attributes = node.entityHandle().try_get<donner::components::AttributesComponent>();
  return attributes != nullptr ? attributes->attributeCount() : 0;
}

/// Finds the '>' that ends an entity declaration, skipping any '>' inside quoted text.
/// @param start Offset just after "<!ENTITY".
/// @return Offset of the '>', or std::string_view::npos if none found.
static size_t FindEntityDeclEnd(const ChunkedString& text, size_t start) {
  bool inSingleQuote = false;
  bool inDoubleQuote = false;

  for (size_t pos = start; pos < text.size(); ++pos) {
    const char c = text[pos];
    if (c == '\0') {
      break;
    }
    if (!inSingleQuote && !inDoubleQuote) {
      if (c == '\'') {
        inSingleQuote = true;
      } else if (c == '"') {
        inDoubleQuote = true;
      } else if (c == '>') {
        return pos;
      }
    } else if (inSingleQuote) {
      if (c == '\'') {
        inSingleQuote = false;
      }
    } else {
      if (c == '"') {
        inDoubleQuote = false;
      }
    }
  }
  return std::string_view::npos;
}

struct ParsedAttribute {
  XMLQualifiedNameRef name;
  RcStringOrRef value;
  SourceRange fullRange;
  SourceRange valueRange;
  char quote = '"';
};

std::optional<SourceRange> MakeTrimmedRange(FileOffset start, FileOffset end,
                                            std::size_t trimStart = 0, std::size_t trimEnd = 0) {
  if (!start.offset.has_value() || !end.offset.has_value() || *end.offset < trimEnd ||
      *end.offset < *start.offset + trimStart || *end.offset - trimEnd < *start.offset) {
    return std::nullopt;
  }

  const std::size_t rangeStart = *start.offset + trimStart;
  const std::size_t rangeEnd = *end.offset - trimEnd;
  if (rangeEnd < rangeStart) {
    return std::nullopt;
  }

  return SourceRange{FileOffset::Offset(rangeStart), FileOffset::Offset(rangeEnd)};
}

/// Returns true if the Unicode codepoint is a valid NameStartChar per XML 1.0 production [4].
/// @see https://www.w3.org/TR/xml/#NT-NameStartChar
///
/// NameStartChar ::= ":" | [A-Z] | "_" | [a-z] | [#xC0-#xD6] | [#xD8-#xF6] | [#xF8-#x2FF] |
///                   [#x370-#x37D] | [#x37F-#x1FFF] | [#x200C-#x200D] | [#x2070-#x218F] |
///                   [#x2C00-#x2FEF] | [#x3001-#xD7FF] | [#xF900-#xFDCF] | [#xFDF0-#xFFFD] |
///                   [#x10000-#xEFFFF]
bool IsNameStartChar(char32_t ch) {
  // clang-format off
  return ch == ':' ||
         (ch >= 'A' && ch <= 'Z') ||
         ch == '_' ||
         (ch >= 'a' && ch <= 'z') ||
         (ch >= 0xC0 && ch <= 0xD6) ||
         (ch >= 0xD8 && ch <= 0xF6) ||
         (ch >= 0xF8 && ch <= 0x2FF) ||
         (ch >= 0x370 && ch <= 0x37D) ||
         (ch >= 0x37F && ch <= 0x1FFF) ||
         (ch >= 0x200C && ch <= 0x200D) ||
         (ch >= 0x2070 && ch <= 0x218F) ||
         (ch >= 0x2C00 && ch <= 0x2FEF) ||
         (ch >= 0x3001 && ch <= 0xD7FF) ||
         (ch >= 0xF900 && ch <= 0xFDCF) ||
         (ch >= 0xFDF0 && ch <= 0xFFFD) ||
         (ch >= 0x10000 && ch <= 0xEFFFF);
  // clang-format on
}

/// Returns true if the Unicode codepoint is a valid NameChar per XML 1.0 production [4a].
/// @see https://www.w3.org/TR/xml/#NT-NameChar
///
/// NameChar ::= NameStartChar | "-" | "." | [0-9] | #xB7 | [#x0300-#x036F] | [#x203F-#x2040]
bool IsNameChar(char32_t ch) {
  // clang-format off
  return IsNameStartChar(ch) ||
         ch == '-' ||
         ch == '.' ||
         (ch >= '0' && ch <= '9') ||
         ch == 0xB7 ||
         (ch >= 0x0300 && ch <= 0x036F) ||
         (ch >= 0x203F && ch <= 0x2040);
  // clang-format on
}

/// Returns true if the ASCII character (< 0x80) is a valid NameStartChar, excluding ':'.
/// Used as a fast path for single-byte characters; ':' is handled separately for namespace parsing.
bool IsAsciiNameStartCharNoColon(char ch) {
  return (ch >= 'A' && ch <= 'Z') || ch == '_' || (ch >= 'a' && ch <= 'z');
}

/// Returns true if the ASCII character (< 0x80) is a valid NameChar, excluding ':'.
bool IsAsciiNameCharNoColon(char ch) {
  return IsAsciiNameStartCharNoColon(ch) || ch == '-' || ch == '.' || (ch >= '0' && ch <= '9');
}

/// Detects digits for numeric entities (0-9, a-f, A-F)
struct DigitsPredicate {
  /// Digits (0-9, a-f, A-F for hex values)
  static constexpr std::array<unsigned char, 256> kLookupDigits = BuildLookupTable([](char ch) {
    return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F');
  });

  static unsigned char test(char ch) { return kLookupDigits[static_cast<unsigned char>(ch)]; }
};

/// Detects text data between nodes, e.g. between <tag> and </tag>, including entities (anything
/// but `<` `\0`)
struct TextPredicate {
  /// Text (i.e. PCDATA) (anything but `<` `\0`)
  static constexpr std::array<unsigned char, 256> kLookupText =
      BuildLookupTable([](char ch) { return ch != '<' && ch != '\0'; });

  static bool test(char ch) { return kLookupText[static_cast<unsigned char>(ch)] != 0; }
};

/// Detects text data within nodes, e.g. between <tag> and </tag> which does not require
/// reprocessing (anything but `<` `\0` `&`)
struct TextNoEntityPredicate {
  /// Text (i.e. PCDATA) that does not require reprocessing (anything but `<` `\0` `&`)
  static constexpr std::array<unsigned char, 256> kLookupTextNoEntity =
      BuildLookupTable([](char ch) { return ch != '<' && ch != '\0' && ch != '&'; });

  static bool test(char ch) { return kLookupTextNoEntity[static_cast<unsigned char>(ch)] != 0; }
};

/// Matches quoted attribute value characters (any character except `\0` or the closing quote)
template <char Quote>
struct QuotedStringPredicate {
  /// Quoted string contents (anything but the quote and `\0`)
  static constexpr std::array<unsigned char, 256> kLookupStringData =
      BuildLookupTable([](char ch) { return ch != Quote && ch != '\0'; });

  static bool test(char ch) { return kLookupStringData[static_cast<unsigned char>(ch)] != 0; }
};

/// Matches quoted attribute value characters except entity references (e.g. `&amp;`), any
/// character except `&`, `\0`, or the closing quote.
template <char Quote>
struct QuotedStringNoEntityPredicate {
  /// Quoted string contents which does not require processing (anything but the quote and `\0`
  /// `&`)
  static constexpr std::array<unsigned char, 256> kLookupStringDataNoEntity =
      BuildLookupTable([](char ch) { return ch != Quote && ch != '\0' && ch != '&'; });

  static bool test(char ch) {
    return kLookupStringDataNoEntity[static_cast<unsigned char>(ch)] != 0;
  }
};

/// Matches characters except `\0`.
struct AnyPredicate {
  static bool test(char ch) { return ch != '\0'; }
};

/// Matches characters except parameter entity references (e.g. `%amp;`), any character except `%`
/// and `\0`.
struct NoParameterEntityPredicate {
  /// Quoted string contents which does not require processing (anything but `%` and `\0`)
  static constexpr std::array<unsigned char, 256> kLookupNoEntity =
      BuildLookupTable([](char ch) { return ch != '%' && ch != '\0'; });

  static bool test(char ch) { return kLookupNoEntity[static_cast<unsigned char>(ch)] != 0; }
};

XMLSourceEncoding DetectInputEncoding(std::string_view source) {
  using std::string_view_literals::operator""sv;
  if (source.starts_with("\xFF\xFE"sv)) {
    return XMLSourceEncoding::Utf16LeBom;
  }
  if (source.starts_with("\xFE\xFF"sv)) {
    return XMLSourceEncoding::Utf16BeBom;
  }
  if (source.starts_with("\x3C\x00\x3F\x00"sv)) {
    return XMLSourceEncoding::Utf16LeNoBom;
  }
  if (source.starts_with("\x00\x3C\x00\x3F"sv)) {
    return XMLSourceEncoding::Utf16BeNoBom;
  }
  return XMLSourceEncoding::Utf8;
}

bool IsLittleEndian(XMLSourceEncoding encoding) {
  return encoding == XMLSourceEncoding::Utf16LeBom || encoding == XMLSourceEncoding::Utf16LeNoBom;
}

bool HasUtf16Bom(XMLSourceEncoding encoding) {
  return encoding == XMLSourceEncoding::Utf16LeBom || encoding == XMLSourceEncoding::Utf16BeBom;
}

uint16_t ReadUtf16CodeUnit(std::string_view input, std::size_t offset, bool littleEndian) {
  const auto b0 = static_cast<uint16_t>(static_cast<unsigned char>(input[offset]));
  const auto b1 = static_cast<uint16_t>(static_cast<unsigned char>(input[offset + 1]));
  return littleEndian ? static_cast<uint16_t>(b0 | (b1 << 8))
                      : static_cast<uint16_t>((b0 << 8) | b1);
}

bool IsCompatibleDeclaredEncoding(XMLSourceEncoding detected, const RcString& declared) {
  switch (detected) {
    case XMLSourceEncoding::Utf8: return declared.equalsLowercase("utf-8");
    case XMLSourceEncoding::Utf16LeBom:
    case XMLSourceEncoding::Utf16LeNoBom:
      return declared.equalsLowercase("utf-16") || declared.equalsLowercase("utf-16le");
    case XMLSourceEncoding::Utf16BeBom:
    case XMLSourceEncoding::Utf16BeNoBom:
      return declared.equalsLowercase("utf-16") || declared.equalsLowercase("utf-16be");
  }
  return false;
}

ParseResult<char32_t> DecodeUtf16Scalar(std::string_view input, std::size_t& offset,
                                        bool littleEndian, const std::string& decodedSoFar) {
  const uint16_t first = ReadUtf16CodeUnit(input, offset, littleEndian);
  if (first >= 0xDC00 && first <= 0xDFFF) {
    return ParseDiagnostic::Error(
        "Invalid UTF-16 sequence: unpaired low surrogate",
        parser::LineOffsets(decodedSoFar).fileOffset(decodedSoFar.size()));
  }

  if (first >= 0xD800 && first <= 0xDBFF) {
    if (input.size() - offset < 4) {
      return ParseDiagnostic::Error(
          "Invalid UTF-16 sequence: unpaired high surrogate",
          parser::LineOffsets(decodedSoFar).fileOffset(decodedSoFar.size()));
    }
    const uint16_t second = ReadUtf16CodeUnit(input, offset + 2, littleEndian);
    if (second < 0xDC00 || second > 0xDFFF) {
      return ParseDiagnostic::Error(
          "Invalid UTF-16 sequence: unpaired high surrogate",
          parser::LineOffsets(decodedSoFar).fileOffset(decodedSoFar.size()));
    }
    offset += 4;
    return static_cast<char32_t>(0x10000 + ((static_cast<char32_t>(first - 0xD800) << 10) |
                                            static_cast<char32_t>(second - 0xDC00)));
  }

  offset += 2;
  return static_cast<char32_t>(first);
}

std::size_t Utf8EncodedLength(char32_t codepoint) {
  if (codepoint <= 0x7F) {
    return 1;
  }
  if (codepoint <= 0x7FF) {
    return 2;
  }
  if (codepoint <= 0xFFFF) {
    return 3;
  }
  return 4;
}

ParseResult<std::string> TranscodeUtf16ToUtf8(std::string_view input, XMLSourceEncoding encoding,
                                              std::size_t maximumOutputSize) {
  const bool littleEndian = IsLittleEndian(encoding);
  const std::size_t startOffset = HasUtf16Bom(encoding) ? 2 : 0;
  if ((input.size() - startOffset) % 2 != 0) {
    return ParseDiagnostic::Error("Invalid UTF-16 sequence: odd byte count",
                                  FileOffset::Offset(input.size() - 1));
  }

  std::string output;
  output.reserve(std::min(input.size() - startOffset, maximumOutputSize));

  std::size_t offset = startOffset;
  while (offset < input.size()) {
    auto maybeScalar = DecodeUtf16Scalar(input, offset, littleEndian, output);
    if (maybeScalar.hasError()) {
      return std::move(maybeScalar.error());
    }
    const char32_t codepoint = maybeScalar.result();
    if (!IsValidXmlCharacter(codepoint)) {
      return ParseDiagnostic::Error("Invalid XML character",
                                    parser::LineOffsets(output).fileOffset(output.size()));
    }

    if (Utf8EncodedLength(codepoint) > maximumOutputSize - output.size()) {
      return ParseDiagnostic::Error("XML source exceeds maximum input size", FileOffset::Offset(0),
                                    DiagnosticKind::SourceSizeLimit);
    }
    Utf8::Append(codepoint, std::back_inserter(output));
  }

  return output;
}

void AppendUtf16CodeUnit(std::string& output, uint16_t unit, bool littleEndian) {
  const char high = static_cast<char>(unit >> 8);
  const char low = static_cast<char>(unit & 0xFF);
  output.push_back(littleEndian ? low : high);
  output.push_back(littleEndian ? high : low);
}

ParseResult<std::string> TranscodeUtf8ToUtf16(std::string_view source, XMLSourceEncoding encoding,
                                              std::size_t maximumOutputSize) {
  const bool littleEndian = IsLittleEndian(encoding);
  std::string output;
  output.reserve(std::min(source.size() * 2 + 2, maximumOutputSize));
  // INVARIANT: Without a byte order mark, only a leading `<?` shows that the bytes are UTF-16.
  if (HasUtf16Bom(encoding) || !source.starts_with("<?")) {
    AppendUtf16CodeUnit(output, 0xFEFF, littleEndian);
  }

  std::size_t offset = 0;
  while (offset < source.size()) {
    const auto [codepoint, length] = Utf8::NextCodepoint(source.substr(offset, 4));
    if (codepoint == Utf8::kUnicodeReplacementCharacter && length == 1) {
      return ParseDiagnostic::Error("Invalid UTF-8 sequence",
                                    parser::LineOffsets(source).fileOffset(offset));
    }
    if (codepoint > 0xFFFF) {
      const char32_t value = codepoint - 0x10000;
      AppendUtf16CodeUnit(output, static_cast<uint16_t>(0xD800 + (value >> 10)), littleEndian);
      AppendUtf16CodeUnit(output, static_cast<uint16_t>(0xDC00 + (value & 0x3FF)), littleEndian);
    } else {
      AppendUtf16CodeUnit(output, static_cast<uint16_t>(codepoint), littleEndian);
    }
    if (output.size() > maximumOutputSize) {
      return ParseDiagnostic::Error("XML source exceeds maximum input size", FileOffset::Offset(0),
                                    DiagnosticKind::SourceSizeLimit);
    }
    offset += static_cast<std::size_t>(length);
  }
  return output;
}

/// Reject invalid source bytes before allocating parser-owned source or document state.
std::optional<ParseDiagnostic> ValidateXmlSource(std::string_view source) {
  size_t offset = 0;
  while (offset < source.size()) {
    // INVARIANT: Pass at most four bytes. NextCodepoint() narrows the length to int, so it can
    // reject valid input above INT_MAX bytes.
    const auto [codepoint, length] = Utf8::NextCodepoint(source.substr(offset, 4));
    const char* error = nullptr;
    // INVARIANT: Check the length too. An invalid byte gives U+FFFD with length 1, but a U+FFFD
    // that is written in the source has three bytes and is valid.
    if (codepoint == Utf8::kUnicodeReplacementCharacter && length == 1) {
      error = "Invalid UTF-8 sequence";
    } else if (!IsValidXmlCharacter(codepoint)) {
      error = "Invalid XML character";
    }
    if (error) {
      return ParseDiagnostic::Error(error, parser::LineOffsets(source).fileOffset(offset));
    }

    offset += static_cast<size_t>(length);
  }
  return std::nullopt;
}

/// Append a codepoint as a new string to the pieces vector.
std::optional<ParseDiagnostic> AppendUnicodeCharToNewString(std::uint64_t codepoint,
                                                            ChunkedString& chunkedString,
                                                            size_t offset) {
  // SPEC: XML 1.0, section 4.1 (Legal Character): a character reference must match Char.
  if (!IsValidXmlCharacter(codepoint)) {
    return ParseDiagnostic::Error("Invalid numeric character entity", FileOffset::Offset(offset));
  }

  std::string str;
  Utf8::Append(static_cast<char32_t>(codepoint), std::back_inserter(str));
  chunkedString.append(RcString(str));
  return std::nullopt;
}

class XMLParserImpl {
private:
  XMLDocument document_;
  components::EntityDeclarationsContext& entityCtx_;

  /// The original string.
  const std::string_view str_;

  /// Remaining characters from \ref str_, potentially modified for entity resolution.
  ChunkedString remaining_;

  XMLParser::Options options_;
  XMLSourceEncoding detectedEncoding_ = XMLSourceEncoding::Utf8;
  std::optional<parser::LineOffsets> lineOffsets_;

  static constexpr uint64_t kTotalAllocatedNodesMultiplier = 3;

  static uint64_t SaturatingMul(uint64_t value, uint64_t multiplier) {
    if (multiplier == 0) {
      return 0;
    }
    if (value > std::numeric_limits<uint64_t>::max() / multiplier) {
      return std::numeric_limits<uint64_t>::max();
    }
    return value * multiplier;
  }

  const int maxEntityDepth_;
  const uint64_t maxEntitySubstitutions_;
  const uint64_t maxElements_;
  const uint64_t maxTotalAllocatedNodes_;
  const uint64_t maxAttributesPerElement_;
  const uint64_t maxTotalAttributes_;
  const uint64_t maxEntityDeclarations_;
  const uint64_t maxEntityDeclarationBytes_;
  const int maxNestingDepth_;
  uint64_t entitySubstitutionCount_ = 0;
  uint64_t elementCount_ = 0;
  uint64_t totalAllocatedNodes_ = 0;
  uint64_t totalAttributeCount_ = 0;
  uint64_t entityDeclarationCount_ = 0;
  uint64_t entityDeclarationBytes_ = 0;
  /// Elements that are still open, from the root element to the innermost one. This list is on the
  /// heap, so the call stack does not grow with the nesting depth of the document.
  std::vector<XMLNode> openElements_;
  bool sawRootElement_ = false;
  bool sawDoctype_ = false;
  ParseWarningSink* warningSink_ = nullptr;

public:
  explicit XMLParserImpl(std::string_view text, const XMLParser::Options& options,
                         XMLSourceEncoding detectedEncoding = XMLSourceEncoding::Utf8,
                         ParseWarningSink* warningSink = nullptr)
      : entityCtx_(document_.registry().ctx().emplace<components::EntityDeclarationsContext>()),
        str_(text),
        remaining_(text),
        options_(options),
        detectedEncoding_(detectedEncoding),
        maxEntityDepth_(options.maxEntityDepth),
        maxEntitySubstitutions_(options.maxEntitySubstitutions),
        maxElements_(options.maxElements),
        maxTotalAllocatedNodes_(SaturatingMul(options.maxElements, kTotalAllocatedNodesMultiplier)),
        maxAttributesPerElement_(options.maxAttributesPerElement),
        maxTotalAttributes_(options.maxTotalAttributes),
        maxEntityDeclarations_(options.maxEntityDeclarations),
        maxEntityDeclarationBytes_(options.maxEntityDeclarationBytes),
        maxNestingDepth_(options.maxNestingDepth),
        warningSink_(warningSink) {
    auto& documentContext = document_.registry().ctx().get<components::XMLDocumentContext>();
    documentContext.maximumSourceEditTreeNodes = options.maxElements;
    documentContext.maximumSourceEditTreeDepth = options.maxNestingDepth;
    documentContext.maximumSourceEditTotalAttributes = options.maxTotalAttributes;
    documentContext.maximumSourceEditAttributesPerElement = options.maxAttributesPerElement;
  }

  bool isWhitespace(char ch) const {
    // SPEC: CSS Transforms 1, section 7.2 (wsp) and XML 1.0, section 2.3 (S): form feed is not
    // whitespace.
    return ch == '\t' || ch == ' ' || ch == '\n' || ch == '\r';
  }

  /**
   * Return the byte offset of \p sourceString within the original source text.
   *
   * This is deliberately cheap: it resolves a pointer difference and never computes line or
   * column numbers. Line information is only needed when a diagnostic is emitted, see \ref
   * resolveLineInfo.
   *
   * @param sourceString Cursor into the source text.
   * @param index Character index relative to the cursor.
   * @return Offset, or \ref FileOffset::EndOfString if the cursor is in text from an entity, whose
   *   position in the source is not tracked.
   */
  FileOffset currentOffset(ChunkedString& sourceString, int index = 0) const {
    if (sourceString.empty()) {
      return FileOffset::Offset(str_.size());
    }

    ChunkedString oneChar = sourceString.substr(index, 1);

    std::string_view oneCharView = oneChar.firstChunk();
    assert(!oneCharView.empty());

    if (oneCharView.data() >= str_.data() && oneCharView.data() < str_.data() + str_.size()) {
      const size_t offset = static_cast<size_t>(oneCharView.data() - str_.data());
      return FileOffset::Offset(offset);

    } else {
      return FileOffset::EndOfString();
    }
  }

  static constexpr size_t kMaxWarningEchoBytes = 128;

  static std::string TruncateForWarning(std::string_view text) {
    if (text.size() <= kMaxWarningEchoBytes) {
      return std::string(text);
    }
    std::string truncated(text.substr(0, kMaxWarningEchoBytes));
    truncated += "...";
    return truncated;
  }

  void addWarning(std::string_view reason, const FileOffset& offset) {
    if (warningSink_ != nullptr) {
      warningSink_->add(
          [&] { return ParseDiagnostic::Warning(RcString(reason), resolveLineInfo(offset)); });
    }
  }

  template <typename Factory>
  void addWarningLazy(Factory&& buildMessage, const FileOffset& offset) {
    if (warningSink_ != nullptr) {
      warningSink_->add([&] {
        return ParseDiagnostic::Warning(RcString(buildMessage()), resolveLineInfo(offset));
      });
    }
  }

  void addWarning(std::string_view reason) { addWarning(reason, currentOffset(remaining_)); }

  bool warningsActive() const {
    return warningSink_ != nullptr && warningSink_->isEnabled() &&
           !warningSink_->resourceLimitExceeded();
  }

  std::string_view rawSourceSlice(const FileOffset& start, const FileOffset& end) const {
    if (!start.offset.has_value() || !end.offset.has_value()) {
      return std::string_view();
    }
    const size_t startOff = *start.offset;
    const size_t endOff = *end.offset;
    if (endOff < startOff || endOff > str_.size()) {
      return std::string_view();
    }
    return str_.substr(startOff, endOff - startOff);
  }

  void checkPrefixedNamespaceDeclarationWarning(const ParsedAttribute& attribute) {
    const std::string_view name = attribute.name.name;
    const std::string_view value = attribute.value;
    if (value.empty()) {
      addWarningLazy(
          [&] {
            return "Prefixed namespace declaration '" +
                   TruncateForWarning(attribute.name.toString()) + "' cannot have an empty URI";
          },
          attribute.fullRange.start);
    } else if (name == "xml" && value != components::kXmlNamespaceUri) {
      addWarningLazy(
          [&] {
            return "Reserved prefix 'xml' cannot be bound to '" + TruncateForWarning(value) + "'";
          },
          attribute.fullRange.start);
    } else if (name == "xmlns") {
      addWarning("Reserved prefix 'xmlns' cannot be declared", attribute.fullRange.start);
    } else if (name != "xml" && value == components::kXmlNamespaceUri) {
      addWarningLazy(
          [&] {
            return "Prefix '" + TruncateForWarning(name) +
                   "' cannot be bound to the reserved 'xml' URI";
          },
          attribute.fullRange.start);
    } else if (value == components::kXmlnsNamespaceUri) {
      addWarningLazy(
          [&] {
            return "Prefix '" + TruncateForWarning(name) +
                   "' cannot be bound to the reserved 'xmlns' URI";
          },
          attribute.fullRange.start);
    }
  }

  void checkNamespaceDeclarationWarning(const ParsedAttribute& attribute) {
    if (!warningsActive()) {
      return;
    }
    const std::string_view prefix = attribute.name.namespacePrefix;
    if (prefix.empty() && attribute.name.name == "xmlns") {
      const std::string_view value = attribute.value;
      if (value == components::kXmlNamespaceUri || value == components::kXmlnsNamespaceUri) {
        addWarning("Default namespace cannot be bound to a reserved XML namespace URI",
                   attribute.fullRange.start);
      }
      return;
    }
    if (prefix == "xmlns") {
      checkPrefixedNamespaceDeclarationWarning(attribute);
    }
  }

  std::optional<ParseDiagnostic> parseTopLevelNode(const FileOffset& startOffset,
                                                   bool allowXmlDeclaration) {
    auto maybeNode = parseNode(startOffset, allowXmlDeclaration);
    if (maybeNode.hasError()) {
      return std::move(maybeNode.error());
    }
    if (maybeNode.result().has_value()) {
      appendNode(maybeNode.result().value());
    }
    return parseOpenElements();
  }

  /// Append a complete node to the innermost open element, or to the document if none is open.
  void appendNode(const XMLNode& node) {
    if (!openElements_.empty()) {
      openElements_.back().appendChild(node);
      return;
    }

    if (node.type() == XMLNode::Type::Element) {
      sawRootElement_ = true;
    }
    document_.root().appendChild(node);
  }

  ParseResult<XMLDocument> parse() {
    if (str_.empty()) {
      return document_;
    }

    assert(!remaining_.empty() && "parse() already called");

    parseBOM();

    bool allowXmlDeclaration = true;

    while (true) {
      skipWhitespace(remaining_);
      if (remaining_.empty() || peek(remaining_) == '\0') {
        break;
      }

      const FileOffset startOffset = currentOffset(remaining_);

      if (tryConsume(remaining_, "<")) {
        auto err = parseTopLevelNode(startOffset, allowXmlDeclaration);
        allowXmlDeclaration = false;
        if (err) {
          return std::move(*err);
        }
      } else {
        // INVARIANT: Empty text is not an error. An entity reference can expand to a node, which
        // the next pass parses.
        auto maybeData = consumePCDataOnce();
        allowXmlDeclaration = false;
        if (maybeData.hasError()) {
          return std::move(maybeData.error());
        }

        if (!maybeData.result().empty()) {
          return createParseError("Expected '<' to start a node", startOffset);
        }

        continue;
      }
    }

    return document_;
  }

  /**
   * Used by GetAttributeLocation to re-parse just the attributes of a single element starting at
   * `<element`, or of an XML declaration starting at `<?xml`.
   *
   * If the attribute is repeated, this is the last one, whose value the element has. Malformed
   * input behind an attribute does not matter for it.
   *
   * Returns `std::nullopt` on other malformed input - historically this function
   * `UTILS_RELEASE_ASSERT`ed that the caller had previously parsed the same element
   * successfully, but the editor's structured-editing path needs to call this with
   * offsets derived from source text that may no longer be well-formed (the user is
   * actively typing). Rather than crash the editor, degrade gracefully: on any parse
   * failure return `std::nullopt` and let the caller fall back to its "attribute not
   * found" path.
   */
  std::optional<SourceRange> getElementAttributeLocation(const XMLQualifiedNameRef& name) {
    if (!tryConsume(remaining_, "<")) {
      return std::nullopt;
    }
    (void)tryConsume(remaining_, "?");

    auto maybeName = consumeQualifiedName();
    if (maybeName.hasError()) {
      return std::nullopt;
    }

    std::optional<SourceRange> last;
    while (true) {
      skipWhitespace(remaining_);
      const ParseResult<std::optional<ParsedAttribute>> maybeAttribute = parseNextAttribute();
      if (maybeAttribute.hasError() || !maybeAttribute.result().has_value()) {
        break;
      }

      const ParsedAttribute& attribute = maybeAttribute.result().value();
      if (attribute.name == name) {
        last = attribute.fullRange;
      }
    }

    if (!last.has_value()) {
      return std::nullopt;
    }
    // INVARIANT: Resolve the line here. Without it, addParentOffset() assumes that the attribute is
    // on the same line as the start of the element.
    return SourceRange{resolveLineInfo(last->start), resolveLineInfo(last->end)};
  }

  /// Used by \ref XMLParser::IsCompleteOpeningTag.
  bool isCompleteOpeningTag(const XMLQualifiedNameRef& tagName) {
    if (!tryConsume(remaining_, "<")) {
      return false;
    }
    const bool isDeclaration = tryConsume(remaining_, "?");

    const auto maybeName = consumeQualifiedName();
    if (maybeName.hasError() || maybeName.result() != tagName) {
      return false;
    }

    bool hasMoreAttributes = true;
    while (hasMoreAttributes) {
      skipWhitespace(remaining_);
      const ParseResult<std::optional<ParsedAttribute>> maybeAttribute = parseNextAttribute();
      if (maybeAttribute.hasError()) {
        return false;
      }
      hasMoreAttributes = maybeAttribute.result().has_value();
    }

    const bool isClosed = isDeclaration
                              ? tryConsume(remaining_, "?>")
                              : tryConsume(remaining_, "/>") || tryConsume(remaining_, ">");
    return isClosed && remaining_.empty();
  }

private:
  /// Line table for the source text, scanned on first use. A document that parses without
  /// emitting any diagnostic never pays for it.
  const parser::LineOffsets& lineOffsets() {
    if (!lineOffsets_) {
      lineOffsets_.emplace(str_);
    }

    return *lineOffsets_;
  }

  /**
   * Attach line and column information to a byte offset.
   *
   * Offsets recorded on the parsed tree stay as plain byte offsets, since resolving line and
   * column numbers for every node and attribute costs more than the whole rest of the parse for
   * documents that never emit a diagnostic. Call this at the point a diagnostic is created.
   *
   * @param offset Byte offset to resolve, or an unresolved offset which is returned unchanged.
   */
  FileOffset resolveLineInfo(FileOffset offset) {
    if (!offset.offset) {
      return offset;
    }

    return lineOffsets().fileOffset(offset.offset.value());
  }

  ParseDiagnostic createParseError(std::string_view reason,
                                   std::optional<FileOffset> location = std::nullopt,
                                   DiagnosticKind kind = DiagnosticKind::General) {
    return ParseDiagnostic::Error(
        RcString(reason), resolveLineInfo(location.value_or(currentOffset(remaining_))), kind);
  }

  [[nodiscard]] std::optional<ParseDiagnostic> recordEntitySubstitution(
      const FileOffset& entityOffset) {
    if (entitySubstitutionCount_ >= maxEntitySubstitutions_) {
      return createParseError("Entity substitution limit exceeded", entityOffset,
                              DiagnosticKind::EntityLimit);
    }

    ++entitySubstitutionCount_;
    return std::nullopt;
  }

  /**
   * Insert a decoded unicode character, an integer in the range [0, 0x10FFFF], and inserts Utf8
   * codepoints into the \c it output iterator.
   *
   * @param ch Unicode character to insert, in the range [0, 0x10FFFF].
   * @param it Output iterator to insert UTF-8 codepoints.
   * @return An error if the character is invalid, or \c std::nullopt if the character was
   * inserted
   */
  template <std::output_iterator<char> OutputIterator>
  [[nodiscard]] std::optional<ParseDiagnostic> insertUtf8(char32_t ch, OutputIterator it) {
    if (UTILS_PREDICT_FALSE(!IsValidXmlCharacter(ch))) {
      return createParseError("Invalid numeric character entity");
    }

    Utf8::Append(ch, it);
    return std::nullopt;
  }

  /**
   * Character reader for a scanning loop over a ChunkedString.
   *
   * ChunkedString::operator[] has to find the chunk holding the requested position and unwrap a
   * variant to reach its bytes, which a loop pays for on every character. A string that is still
   * one chunk - the usual case, since extra chunks only appear once entity expansion has spliced
   * content together - is read straight out of a view hoisted at construction.
   *
   * The reader must not outlive the string it was built from, and the string must not be modified
   * while the reader is in use.
   */
  class CharScanner {
  public:
    /**
     * Construct a reader over \p source.
     *
     * @param source String to read from; must outlive this reader and must not be modified while
     *   the reader is in use.
     */
    explicit CharScanner(const ChunkedString& source UTILS_LIFETIME_BOUND)
        : contiguous_(source.singleChunkView()), source_(source) {}

    /**
     * Return the character at \p pos.
     *
     * @param pos Position of the character to read; behavior is undefined if out of range.
     */
    char operator[](size_t pos) const {
      return contiguous_.has_value() ? (*contiguous_)[pos] : source_[pos];
    }

  private:
    std::optional<std::string_view> contiguous_;
    const ChunkedString& source_;
  };

  /// Skip whitespace characters
  void skipWhitespace(ChunkedString& sourceString) {
    size_t skipCount = 0;
    const size_t len = sourceString.size();

    {
      const CharScanner chars(sourceString);
      while (skipCount < len && isWhitespace(chars[skipCount])) {
        ++skipCount;
      }
    }

    sourceString.remove_prefix(skipCount);
  }

  /// Consume and return a substring while a predicate evaluates to true
  template <class MatchPredicate>
  static ChunkedString consumeMatching(ChunkedString& sourceString) {
    size_t i = 0;
    const size_t len = sourceString.size();

    {
      const CharScanner chars(sourceString);
      while (i < len && MatchPredicate::test(chars[i])) {
        ++i;
      }
    }

    const ChunkedString result = sourceString.substr(0, i);
    sourceString.remove_prefix(i);
    return result;
  }

  /**
   * Decode a UTF-8 codepoint from a ChunkedString starting at position \p pos.
   *
   * @param sourceString The source string.
   * @param pos The byte position to start decoding from.
   * @return A tuple of (codepoint, byte_length). Returns (replacementChar, 1) on invalid UTF-8,
   *   which includes overlong encodings.
   */
  static std::tuple<char32_t, int> decodeCodepointAt(const ChunkedString& sourceString,
                                                     size_t pos) {
    const char leadingByte = sourceString[pos];
    const int seqLen = Utf8::SequenceLength(leadingByte);
    if (seqLen == 0 || pos + seqLen > sourceString.size()) {
      return {Utf8::kUnicodeReplacementCharacter, 1};
    }

    char32_t codepoint = 0;
    switch (seqLen) {
      case 1: codepoint = static_cast<uint8_t>(leadingByte); break;
      case 2:
        if ((sourceString[pos + 1] & 0b11000000) != 0b10000000) {
          return {Utf8::kUnicodeReplacementCharacter, 1};
        }
        codepoint = ((static_cast<uint8_t>(leadingByte) & 0b00011111) << 6) |
                    (static_cast<uint8_t>(sourceString[pos + 1]) & 0b00111111);
        if (codepoint < 0x80) {
          return {Utf8::kUnicodeReplacementCharacter, 1};
        }
        break;
      case 3:
        for (int j = 1; j < 3; ++j) {
          if ((sourceString[pos + j] & 0b11000000) != 0b10000000) {
            return {Utf8::kUnicodeReplacementCharacter, 1};
          }
        }
        codepoint = ((static_cast<uint8_t>(leadingByte) & 0b00001111) << 12) |
                    ((static_cast<uint8_t>(sourceString[pos + 1]) & 0b00111111) << 6) |
                    (static_cast<uint8_t>(sourceString[pos + 2]) & 0b00111111);
        if (codepoint < 0x800) {
          return {Utf8::kUnicodeReplacementCharacter, 1};
        }
        break;
      case 4:
        for (int j = 1; j < 4; ++j) {
          if ((sourceString[pos + j] & 0b11000000) != 0b10000000) {
            return {Utf8::kUnicodeReplacementCharacter, 1};
          }
        }
        codepoint = ((static_cast<uint8_t>(leadingByte) & 0b00000111) << 18) |
                    ((static_cast<uint8_t>(sourceString[pos + 1]) & 0b00111111) << 12) |
                    ((static_cast<uint8_t>(sourceString[pos + 2]) & 0b00111111) << 6) |
                    (static_cast<uint8_t>(sourceString[pos + 3]) & 0b00111111);
        if (codepoint < 0x10000) {
          return {Utf8::kUnicodeReplacementCharacter, 1};
        }
        break;
      default: return {Utf8::kUnicodeReplacementCharacter, 1};
    }

    if (!Utf8::IsValidCodepoint(codepoint)) {
      return {Utf8::kUnicodeReplacementCharacter, 1};
    }

    return {codepoint, seqLen};
  }

  /**
   * Consume an XML Name token per XML 1.0 productions [4], [4a], [5], excluding ':'.
   * The colon is excluded so that namespace prefix parsing can handle it separately.
   *
   * Name ::= NameStartChar (NameChar)*
   *
   * @param sourceString The input to consume from.
   * @return The consumed name substring (empty if the first character is not a NameStartChar).
   */
  static ChunkedString consumeName(ChunkedString& sourceString) {
    const size_t len = sourceString.size();
    if (len == 0) {
      return sourceString.substr(0, 0);
    }

    size_t i = 0;

    // INVARIANT: End this scope before sourceString changes below, which invalidates `chars`.
    {
      const CharScanner chars(sourceString);

      {
        const char firstByte = chars[0];
        const uint8_t ub = static_cast<uint8_t>(firstByte);
        if (ub < 0x80) {
          if (!IsAsciiNameStartCharNoColon(firstByte)) {
            return sourceString.substr(0, 0);
          }
          i = 1;
        } else {
          auto [codepoint, seqLen] = decodeCodepointAt(sourceString, 0);
          if (!IsNameStartChar(codepoint)) {
            return sourceString.substr(0, 0);
          }
          i = seqLen;
        }
      }

      while (i < len) {
        const char byte = chars[i];
        const uint8_t ub = static_cast<uint8_t>(byte);
        if (ub < 0x80) {
          if (!IsAsciiNameCharNoColon(byte)) {
            break;
          }
          ++i;
        } else {
          auto [codepoint, seqLen] = decodeCodepointAt(sourceString, i);
          if (!IsNameChar(codepoint)) {
            break;
          }
          i += seqLen;
        }
      }
    }

    const ChunkedString result = sourceString.substr(0, i);
    sourceString.remove_prefix(i);
    return result;
  }

  /**
   * Consume an XML Name token that may include ':' (used for PI target names).
   * Unlike consumeName(), this allows ':' as both NameStartChar and NameChar per the XML spec.
   */
  static ChunkedString consumeNameAllowColon(ChunkedString& sourceString) {
    const size_t len = sourceString.size();
    if (len == 0) {
      return sourceString.substr(0, 0);
    }

    size_t i = 0;

    // INVARIANT: End this scope before sourceString changes below, which invalidates `chars`.
    {
      const CharScanner chars(sourceString);

      {
        const char firstByte = chars[0];
        const uint8_t ub = static_cast<uint8_t>(firstByte);
        if (ub < 0x80) {
          if (!IsAsciiNameStartCharNoColon(firstByte) && firstByte != ':') {
            return sourceString.substr(0, 0);
          }
          i = 1;
        } else {
          auto [codepoint, seqLen] = decodeCodepointAt(sourceString, 0);
          if (!IsNameStartChar(codepoint)) {
            return sourceString.substr(0, 0);
          }
          i = seqLen;
        }
      }

      while (i < len) {
        const char byte = chars[i];
        const uint8_t ub = static_cast<uint8_t>(byte);
        if (ub < 0x80) {
          if (!IsAsciiNameCharNoColon(byte) && byte != ':') {
            break;
          }
          ++i;
        } else {
          auto [codepoint, seqLen] = decodeCodepointAt(sourceString, i);
          if (!IsNameChar(codepoint)) {
            break;
          }
          i += seqLen;
        }
      }
    }

    const ChunkedString result = sourceString.substr(0, i);
    sourceString.remove_prefix(i);
    return result;
  }

  /**
   * Attempt to parse a built-in or numeric entity. If we successfully parse one, we append the
   * decoded text (e.g. "<") to `out` and return true. Otherwise, we return false.
   *
   * An error in text that came from an entity can lack a usable source location, since the parser
   * does not track where that text is in the source.
   *
   * @param entityOffset Offset of the reference in the source, used for errors.
   * @param sourceString The input string to parse.
   * @param out The output string to append the decoded text to.
   * @return true if we successfully parsed a built-in or numeric entity, false otherwise.
   */
  ParseResult<bool> tryParseBuiltInOrNumericEntity(const FileOffset& entityOffset,
                                                   ChunkedString& sourceString,
                                                   ChunkedString& out) {
    using std::string_view_literals::operator""sv;
    using parser::IntegerParser;

    if (tryConsume(sourceString, "&amp;")) {
      out.append("&"sv);
      return true;
    } else if (tryConsume(sourceString, "&apos;")) {
      out.append("'"sv);
      return true;
    } else if (tryConsume(sourceString, "&quot;")) {
      out.append("\""sv);
      return true;
    } else if (tryConsume(sourceString, "&lt;")) {
      out.append("<"sv);
      return true;
    } else if (tryConsume(sourceString, "&gt;")) {
      out.append(">"sv);
      return true;
    } else if (tryConsume(sourceString, "&#")) {
      const bool hex = tryConsume(sourceString, "x");
      const FileOffset digitsOffset = currentOffset(sourceString);

      const RcString digits = consumeMatching<DigitsPredicate>(sourceString).toSingleRcString();
      if (digits.empty()) {
        return ParseDiagnostic::Error("Invalid numeric entity syntax (missing digits)",
                                      resolveLineInfo(entityOffset));
      }

      auto parseRes = hex ? IntegerParser::ParseHex(digits) : IntegerParser::Parse(digits);
      if (parseRes.hasError()) {
        ParseDiagnostic err = parseRes.error();
        if (digitsOffset.offset) {
          const FileOffset parentOffset = resolveLineInfo(digitsOffset);
          err.range.start = err.range.start.addParentOffset(parentOffset);
          err.range.end = err.range.end.addParentOffset(parentOffset);
        } else {
          // INVARIANT: Clear these offsets. They count from the first digit, so they would point at
          // unrelated source text.
          err.range.start.offset = std::nullopt;
          err.range.end.offset = std::nullopt;
        }
        return err;
      }

      const size_t codepoint = parseRes.result().number;

      if (!tryConsume(sourceString, ";")) {
        return ParseDiagnostic::Error("Numeric character entity missing closing ';'",
                                      resolveLineInfo(currentOffset(sourceString)));
      }

      if (auto maybeErr =
              AppendUnicodeCharToNewString(codepoint, out, entityOffset.offset.value_or(0))) {
        return maybeErr.value();
      }

      return true;
    }

    return false;
  }

  struct EntityExpansionState {
    size_t previousPrependRemaining = 0;
    size_t totalPrependRemaining = 0;
    size_t expandedCustomEntityBytes = 0;
    int depth = 0;

    void consumeVerbatim(size_t consumedBytes) {
      const size_t consumedFromTotalPrepend = Min(totalPrependRemaining, consumedBytes);
      expandedCustomEntityBytes += consumedFromTotalPrepend;
      totalPrependRemaining -= consumedFromTotalPrepend;
      previousPrependRemaining -= Min(previousPrependRemaining, consumedBytes);
    }

    void consumeTransformed(size_t consumedBytes, size_t emittedBytes) {
      const size_t consumedFromTotalPrepend = Min(totalPrependRemaining, consumedBytes);
      if (consumedFromTotalPrepend > 0) {
        expandedCustomEntityBytes += emittedBytes;
        totalPrependRemaining -= consumedFromTotalPrepend;
      }
      previousPrependRemaining -= Min(previousPrependRemaining, consumedBytes);
    }

    [[nodiscard]] bool exceedsResolutionLimit(size_t consumedBytes, size_t replacementBytes) const {
      const size_t remainingPrependAfterConsume =
          totalPrependRemaining - Min(totalPrependRemaining, consumedBytes);
      if (expandedCustomEntityBytes >= kMaxEntityResolutionLength) {
        return true;
      }
      const size_t remainingBudget = kMaxEntityResolutionLength - expandedCustomEntityBytes;
      if (remainingPrependAfterConsume >= remainingBudget) {
        return true;
      }
      return replacementBytes >= remainingBudget - remainingPrependAfterConsume;
    }
  };

  /// Matches one XML NameStartChar or NameChar (excluding ':') at \p pos, returning its UTF-8
  /// byte length if matched or 0 otherwise.
  static size_t matchEntityNameChar(const ChunkedString& sourceString, size_t pos,
                                    bool isStartChar) {
    const uint8_t byte = static_cast<uint8_t>(sourceString[pos]);
    if (byte < 0x80) {
      const char ch = static_cast<char>(byte);
      const bool ok = isStartChar ? IsAsciiNameStartCharNoColon(ch) : IsAsciiNameCharNoColon(ch);
      return ok ? 1 : 0;
    }

    auto [codepoint, seqLen] = decodeCodepointAt(sourceString, pos);
    const bool ok = isStartChar ? IsNameStartChar(codepoint) : IsNameChar(codepoint);
    return ok ? seqLen : 0;
  }

  /// Scans an entity name starting at index 1 of \p sourceString (after '&' or '%') and returns
  /// the index of the terminating ';' if well-formed, or std::nullopt otherwise.
  static std::optional<size_t> findCustomEntityEnd(const ChunkedString& sourceString) {
    size_t entPos = 1;
    if (entPos >= sourceString.size() || sourceString[entPos] == ';') {
      return std::nullopt;
    }

    const size_t startLen = matchEntityNameChar(sourceString, entPos, /*isStartChar=*/true);
    if (startLen == 0) {
      return std::nullopt;
    }
    entPos += startLen;

    while (entPos < sourceString.size() && sourceString[entPos] != ';') {
      const size_t charLen = matchEntityNameChar(sourceString, entPos, /*isStartChar=*/false);
      if (charLen == 0) {
        break;
      }
      entPos += charLen;
    }

    if (entPos >= sourceString.size() || sourceString[entPos] != ';') {
      return std::nullopt;
    }
    return entPos;
  }

  static void emitLiteralEntity(ChunkedString& sourceString, ChunkedString& decodedText,
                                size_t length, EntityExpansionState& state) {
    decodedText.append(sourceString.substr(0, length));
    sourceString.remove_prefix(length);
    state.consumeVerbatim(length);
  }

  [[nodiscard]] std::optional<ParseDiagnostic> expandCustomEntityAtCursor(
      components::EntityType type, std::string_view entityPrefix, const FileOffset& entityOffset,
      ChunkedString& sourceString, ChunkedString& decodedText, EntityExpansionState& state) {
    const std::optional<size_t> maybeEnd = findCustomEntityEnd(sourceString);
    if (!maybeEnd) {
      addWarning(entityPrefix == "&" ? "Malformed entity reference starting with '&'"
                                     : "Malformed parameter entity reference starting with '%'",
                 entityOffset);
      sourceString.remove_prefix(1);
      state.consumeVerbatim(1);
      decodedText.append(entityPrefix);
      return std::nullopt;
    }

    const size_t entPos = *maybeEnd;
    const RcString entityNameStr = sourceString.substr(1, entPos - 1).toSingleRcString();
    auto decl = entityCtx_.getEntityDeclaration(type, entityNameStr);
    if (!decl) {
      addWarningLazy(
          [&] {
            return "Undeclared entity reference '" + std::string(entityPrefix) +
                   TruncateForWarning(entityNameStr) + ";'";
          },
          entityOffset);
      emitLiteralEntity(sourceString, decodedText, entPos + 1, state);
      return std::nullopt;
    }
    if (decl->second) {
      // INVARIANT: Never fetch an external entity, or a document can read files and use the
      // network.
      addWarningLazy(
          [&] {
            return "External entity reference '" + std::string(entityPrefix) +
                   TruncateForWarning(entityNameStr) + ";' is not fetched";
          },
          entityOffset);
      emitLiteralEntity(sourceString, decodedText, entPos + 1, state);
      return std::nullopt;
    }

    int newDepth = state.depth;
    if (state.previousPrependRemaining > 0) {
      ++newDepth;
    } else if (newDepth > 0) {
      --newDepth;
    }

    if (newDepth >= maxEntityDepth_) {
      addWarningLazy(
          [&] {
            return "Entity expansion depth limit exceeded for '" + std::string(entityPrefix) +
                   TruncateForWarning(entityNameStr) + ";'";
          },
          entityOffset);
      emitLiteralEntity(sourceString, decodedText, entPos + 1, state);
      return std::nullopt;
    }

    if (auto maybeErr = recordEntitySubstitution(entityOffset)) {
      return maybeErr;
    }

    state.depth = newDepth;
    if (state.exceedsResolutionLimit(entPos + 1, decl->first.size())) {
      addWarningLazy(
          [&] {
            return "Entity expansion size limit exceeded for '" + std::string(entityPrefix) +
                   TruncateForWarning(entityNameStr) + ";'";
          },
          entityOffset);
      emitLiteralEntity(sourceString, decodedText, entPos + 1, state);
      return std::nullopt;
    }

    const size_t remainingPrependAfterConsume =
        state.totalPrependRemaining - Min(state.totalPrependRemaining, entPos + 1);
    sourceString.remove_prefix(entPos + 1);
    sourceString.prepend(decl->first);
    state.previousPrependRemaining = decl->first.size();
    state.totalPrependRemaining = remainingPrependAfterConsume + decl->first.size();
    return std::nullopt;
  }

  template <typename MatchPredicate, typename MatchPredicateNoEntity>
  ParseResult<ChunkedString> consumeAndExpandEntities(components::EntityType type,
                                                      ChunkedString& sourceString) {
    using std::string_view_literals::operator""sv;

    if (UTILS_PREDICT_FALSE(options_.disableEntityTranslation)) {
      return consumeMatching<MatchPredicate>(sourceString);
    }

    const std::string_view kEntityPrefix = type == components::EntityType::General ? "&"sv : "%"sv;
    ChunkedString decodedText;
    EntityExpansionState state;

    while (!sourceString.empty()) {
      ChunkedString rawChunk = consumeMatching<MatchPredicateNoEntity>(sourceString);
      if (!rawChunk.empty()) {
        decodedText.append(rawChunk);
        state.consumeVerbatim(rawChunk.size());
      }

      const std::optional<char> nextChar = peek(sourceString);
      if (!nextChar || !MatchPredicate::test(nextChar.value())) {
        break;
      }

      assert(nextChar == kEntityPrefix[0]);
      const FileOffset entityOffset = currentOffset(sourceString);

      const size_t sizeBeforeBuiltIn = sourceString.size();
      const size_t decodedSizeBeforeBuiltIn = decodedText.size();
      auto parseResult = tryParseBuiltInOrNumericEntity(entityOffset, sourceString, decodedText);
      if (parseResult.hasError()) {
        return parseResult.error();
      }

      if (parseResult.result()) {
        // INVARIANT: Do not count predefined and numeric references toward maxEntitySubstitutions_.
        // They cannot amplify the input, and ordinary files can have thousands of them (#2681).
        state.consumeTransformed(sizeBeforeBuiltIn - sourceString.size(),
                                 decodedText.size() - decodedSizeBeforeBuiltIn);
        continue;
      }

      if (auto maybeErr = expandCustomEntityAtCursor(type, kEntityPrefix, entityOffset,
                                                     sourceString, decodedText, state)) {
        return std::move(maybeErr.value());
      }
    }

    return decodedText;
  }

  ParseResult<ChunkedString> consumePCDataOnce() {
    return consumeAndExpandEntities<TextPredicate, TextNoEntityPredicate>(
        components::EntityType::General, remaining_);
  }

  template <char Quote>
  ParseResult<ChunkedString> consumeAttributeExpandEntities() {
    return consumeAndExpandEntities<QuotedStringPredicate<Quote>,
                                    QuotedStringNoEntityPredicate<Quote>>(
        components::EntityType::General, remaining_);
  }

  bool tryConsume(ChunkedString& sourceString, std::string_view token) {
    if (sourceString.starts_with(token)) {
      sourceString.remove_prefix(token.size());
      return true;
    }

    return false;
  }

  [[nodiscard]] std::optional<char> peek(ChunkedString& sourceString) {
    if (sourceString.empty()) {
      return std::nullopt;
    }

    return sourceString[0];
  };

  // INVARIANT: Skip a BOM only in UTF-8 input. Transcoding already removed the one from UTF-16, so
  // a U+FEFF that is still here is content and must not be dropped silently.
  void parseBOM() {
    if (detectedEncoding_ == XMLSourceEncoding::Utf8) {
      (void)tryConsume(remaining_, "\xEF\xBB\xBF");
    }
  }

  /**
   * Consume text until given substring is found and removed.
   *
   * For example:
   *   "abc-->123".consumeAndConsume("-->") -> "abc", where remaining_ = "123"
   *
   * If the substring is not found, returns \c std::nullopt and \ref remaining_ is left unchanged.
   *
   * @param substr Substring to search for.
   * @return The text before the substring, or \c std::nullopt if the substring was not found.
   */
  std::optional<ChunkedString> consumeContentsUntilEndString(std::string_view endString) {
    auto it = remaining_.find(endString);
    if (it == std::string_view::npos) {
      return std::nullopt;
    }

    ChunkedString result = remaining_.substr(0, it);
    remaining_.remove_prefix(it + endString.size());
    return result;
  }

  /// Parse XML declaration (<?xml...)
  ParseResult<XMLNode> parseXMLDeclaration(FileOffset startOffset) {
    if (auto maybeError = countTreeNode(startOffset)) {
      return std::move(maybeError.value());
    }
    XMLNode declaration = XMLNode::CreateXMLDeclarationNode(document_);
    if (options_.trackSourceOffsets) {
      declaration.setSourceStartOffset(startOffset);
    }

    skipWhitespace(remaining_);

    if (auto maybeError = parseNodeAttributes(declaration)) {
      return std::move(maybeError.value());
    }

    if (const auto encoding = declaration.getAttribute("encoding");
        encoding && !IsCompatibleDeclaredEncoding(detectedEncoding_, *encoding)) {
      return createParseError(
          "Unsupported XML encoding; transcode input to UTF-8 and update or "
          "remove the encoding declaration",
          startOffset);
    }

    if (!tryConsume(remaining_, "?>")) {
      return createParseError("XML declaration missing closing '?>'");
    }

    const FileOffset endOffset = currentOffset(remaining_);
    if (options_.trackSourceOffsets) {
      declaration.setSourceEndOffset(endOffset);
      declaration.setOpeningTagLocation(SourceRange{startOffset, endOffset});
    }
    return declaration;
  }

  RcString materializeCommentBody(const ChunkedString& commentStr) const {
    return (warningsActive() || options_.parseComments) ? commentStr.toSingleRcString()
                                                        : RcString();
  }

  void warnIfCommentContainsDoubleHyphen(std::string_view commentView,
                                         const FileOffset& startOffset) {
    if (!warningsActive()) {
      return;
    }
    if (commentView.find("--") != std::string_view::npos || commentView.ends_with('-')) {
      addWarning("Comment contains '--'", startOffset);
    }
  }

  void recordDelimitedNodeLocations(XMLNode& node, FileOffset startOffset, std::size_t openLen,
                                    std::size_t closeLen,
                                    std::optional<FileOffset> valueStartOverride = std::nullopt) {
    if (!options_.trackSourceOffsets) {
      return;
    }
    node.setSourceStartOffset(startOffset);
    const FileOffset endOffset = currentOffset(remaining_);
    node.setSourceEndOffset(endOffset);
    if (std::optional<SourceRange> openingRange =
            MakeTrimmedRange(startOffset, endOffset, 0, closeLen);
        openingRange.has_value() && openingRange->start.offset.has_value() &&
        openingRange->end.offset.has_value() &&
        *openingRange->end.offset >= *openingRange->start.offset + openLen) {
      node.setOpeningTagLocation(SourceRange{
          openingRange->start,
          FileOffset::Offset(*openingRange->start.offset + openLen),
      });
    }
    if (std::optional<SourceRange> closingRange =
            MakeTrimmedRange(startOffset, endOffset, openLen, 0);
        closingRange.has_value() && closingRange->end.offset.has_value() &&
        *closingRange->end.offset >= closeLen) {
      node.setClosingTagLocation(SourceRange{
          FileOffset::Offset(*closingRange->end.offset - closeLen),
          closingRange->end,
      });
    }
    const std::size_t trimStart = valueStartOverride.has_value() ? 0 : openLen;
    if (std::optional<SourceRange> valueRange = MakeTrimmedRange(
            valueStartOverride.value_or(startOffset), endOffset, trimStart, closeLen)) {
      node.setValueLocation(*valueRange);
    }
  }

  /// Parse XML comment (<!--...)
  ParseResult<std::optional<XMLNode>> parseComment(FileOffset startOffset) {
    const FileOffset valueStartOffset = currentOffset(remaining_);
    const auto maybeComment = consumeContentsUntilEndString("-->");
    if (!maybeComment) {
      return createParseError("Comment node does not end with '-->'", std::nullopt,
                              DiagnosticKind::UnclosedSection);
    }

    const RcString commentBody = materializeCommentBody(maybeComment.value());
    warnIfCommentContainsDoubleHyphen(commentBody, startOffset);

    if (!options_.parseComments) {
      return std::optional<XMLNode>(std::nullopt);
    }
    if (auto maybeError = countTreeNode(startOffset)) {
      return std::move(maybeError.value());
    }
    XMLNode commentNode = XMLNode::CreateCommentNode(document_, commentBody);
    recordDelimitedNodeLocations(commentNode, startOffset, 4, 3, valueStartOffset);
    return std::make_optional(commentNode);
  }

  /**
   * Find the '[' or '>' after the name and the external identifier of a DOCTYPE. Nothing is
   * consumed.
   *
   * @return Its index in \ref remaining_, or the size of \ref remaining_ if there is none. An error
   *   if a quoted identifier is not closed, or if other text follows it.
   */
  ParseResult<size_t> findDoctypeExternalIdentifierEnd() {
    const CharScanner chars(remaining_);
    const size_t size = remaining_.size();
    const auto errorAt = [this](std::string_view reason, size_t index) {
      ChunkedString source = remaining_.substr(index);
      return createParseError(reason, currentOffset(source));
    };

    bool hasLiteral = false;
    size_t i = 0;
    while (i < size && chars[i] != '[' && chars[i] != '>') {
      const char ch = chars[i];
      if (ch == '"' || ch == '\'') {
        // SPEC: XML 1.0, section 2.3 (SystemLiteral, PubidLiteral): only the same quote ends a
        // quoted identifier, so it can contain '[' and '>'.
        const size_t openingQuote = i;
        do {
          ++i;
        } while (i < size && chars[i] != ch);
        if (i == size) {
          return errorAt("Unterminated quoted identifier in DOCTYPE", openingQuote);
        }
        hasLiteral = true;
      } else if (hasLiteral && !isWhitespace(ch)) {
        // INVARIANT: Reject this text. If a quote is not closed, a later apostrophe in the document
        // can close it, and the DOCTYPE would silently take in the elements before it.
        return errorAt("Expected '[' or '>' after quoted identifier in DOCTYPE", i);
      }
      ++i;
    }
    return i;
  }

  std::optional<ParseDiagnostic> parseDoctypeEntityAt(size_t& i) {
    const size_t closePos = FindEntityDeclEnd(remaining_, i + 8);
    if (closePos == std::string_view::npos) {
      return createParseError("Unterminated <!ENTITY declaration in DOCTYPE");
    }
    ChunkedString entityDecl = remaining_.substr(i, closePos - i + 1);
    if (auto maybeErr = parseEntityDeclInDoctype(entityDecl)) {
      return maybeErr;
    }
    i = closePos;
    return std::nullopt;
  }

  bool startsEntityDeclAt(size_t i, bool inInternalSubset) const {
    return options_.parseCustomEntities && inInternalSubset && i + 8 < remaining_.size() &&
           remaining_.substr(i, 8) == std::string_view("<!ENTITY");
  }

  void recordDoctypeInternalSubsetOpen(bool isFirstDoctype) {
    // INVARIANT: Record this even when `parseDoctype` is off. Entities are expanded either way, so
    // code that writes the tree back out needs to know.
    if (isFirstDoctype) {
      document_.registry()
          .ctx()
          .get<components::XMLDocumentContext>()
          .declaredDoctypeInternalSubset = true;
    }
  }

  std::optional<ParseDiagnostic> maybeParseDoctypeEntity(bool isFirstDoctype, size_t& i,
                                                         bool inInternalSubset) {
    if (!isFirstDoctype || !startsEntityDeclAt(i, inInternalSubset)) {
      return std::nullopt;
    }
    return parseDoctypeEntityAt(i);
  }

  ParseResult<size_t> scanDoctypeEnd(bool isFirstDoctype) {
    // INVARIANT: Quotes count only before the internal subset. A comment in it can have a single
    // apostrophe, which would hide the end of the DOCTYPE.
    const ParseResult<size_t> maybeExternalIdentifierEnd = findDoctypeExternalIdentifierEnd();
    if (maybeExternalIdentifierEnd.hasError()) {
      return maybeExternalIdentifierEnd.error();
    }

    int bracketLevel = 0;
    bool inInternalSubset = false;
    const CharScanner chars(remaining_);
    for (size_t i = maybeExternalIdentifierEnd.result(); i < remaining_.size(); ++i) {
      const char c = chars[i];
      if (c == '\0') {
        return createParseError("Unexpected end of data, found embedded null character");
      }
      if (c == '[') {
        ++bracketLevel;
        inInternalSubset = true;
        recordDoctypeInternalSubsetOpen(isFirstDoctype);
      } else if (c == ']') {
        // INVARIANT: A `]` without a `[` must not leave the level below 0, or the end of the
        // declaration is never found.
        bracketLevel = std::max(0, bracketLevel - 1);
        inInternalSubset = bracketLevel > 0;
      } else if (c == '>' && bracketLevel == 0) {
        return i;
      } else if (auto maybeErr = maybeParseDoctypeEntity(isFirstDoctype, i, inInternalSubset)) {
        return std::move(*maybeErr);
      }
    }
    return createParseError(inInternalSubset ? "Doctype node missing closing ']'"
                                             : "Doctype node missing closing '>'");
  }

  /**
   * Parse DOCTYPE, e.g. `<!DOCTYPE root [ ... ]>`
   *
   * We store the entire doctype text in the node's value(), but also
   * detect `<!ENTITY>` declarations in the internal subset and record them.
   */
  ParseResult<std::optional<XMLNode>> parseDoctype(FileOffset startOffset, bool isFirstDoctype) {
    const FileOffset valueStartOffset = currentOffset(remaining_);
    auto maybeEndIndex = scanDoctypeEnd(isFirstDoctype);
    if (maybeEndIndex.hasError()) {
      return std::move(maybeEndIndex.error());
    }
    const size_t i = maybeEndIndex.result();

    ChunkedString doctypeStr = remaining_.substr(0, i);
    remaining_.remove_prefix(i + 1);
    const FileOffset endOffset = currentOffset(remaining_);
    if (isFirstDoctype) {
      document_.registry().ctx().get<components::XMLDocumentContext>().doctypeRanges.push_back(
          SourceRange{startOffset, endOffset});
    }

    if (!options_.parseDoctype) {
      return std::optional<XMLNode>(std::nullopt);
    }
    if (auto maybeError = countTreeNode(startOffset)) {
      return std::move(maybeError.value());
    }
    XMLNode docNode = XMLNode::CreateDocTypeNode(document_, doctypeStr.toSingleRcString());
    if (options_.trackSourceOffsets) {
      docNode.setSourceStartOffset(startOffset);
      docNode.setSourceEndOffset(endOffset);
      docNode.setOpeningTagLocation(SourceRange{startOffset, endOffset});
      if (std::optional<SourceRange> valueRange =
              MakeTrimmedRange(valueStartOffset, endOffset, 0, 1)) {
        docNode.setValueLocation(*valueRange);
      }
    }
    return std::optional<XMLNode>(docNode);
  }

  /// Parse PI nodes, e.g. `<?php ... ?>`
  ParseResult<std::optional<XMLNode>> parseProcessingInstructions(FileOffset startOffset) {
    const ChunkedString piName = consumeNameAllowColon(remaining_);
    if (piName.empty()) {
      return createParseError("PI target does not begin with a name, e.g. '<?tag'");
    }

    if (isReservedXmlTarget(piName)) {
      return createParseError("Reserved PI target 'xml' is not allowed", startOffset);
    }

    skipWhitespace(remaining_);
    const FileOffset valueStartOffset = currentOffset(remaining_);

    const auto maybePiValue = consumeContentsUntilEndString("?>");
    if (!maybePiValue) {
      return createParseError("PI node does not end with '?>'", std::nullopt,
                              DiagnosticKind::UnclosedSection);
    }

    const ChunkedString& piValue = maybePiValue.value();

    if (options_.parseProcessingInstructions) {
      if (auto maybeError = countTreeNode(startOffset)) {
        return std::move(maybeError.value());
      }
      XMLNode pi = XMLNode::CreateProcessingInstructionNode(document_, piName.toSingleRcString(),
                                                            piValue.toSingleRcString());
      if (options_.trackSourceOffsets) {
        pi.setSourceStartOffset(startOffset);
        const FileOffset endOffset = currentOffset(remaining_);
        pi.setSourceEndOffset(endOffset);
        pi.setOpeningTagLocation(SourceRange{startOffset, endOffset});
        if (std::optional<SourceRange> valueRange =
                MakeTrimmedRange(valueStartOffset, endOffset, 0, 2)) {
          pi.setValueLocation(*valueRange);
        }
      }
      return std::make_optional(pi);
    } else {
      return std::optional<XMLNode>(std::nullopt);
    }
  }

  bool isWhitespaceOnly(const ChunkedString& str) const {
    const CharScanner chars(str);
    const size_t len = str.size();
    for (size_t i = 0; i < len; ++i) {
      if (!isWhitespace(chars[i])) {
        return false;
      }
    }
    return true;
  }

  /**
   * Read raw text (PCDATA) until `<` or `\0`
   */
  std::optional<ParseDiagnostic> parseAndAppendData(XMLNode& node) {
    const FileOffset startOffset = currentOffset(remaining_);

    auto maybeData = consumePCDataOnce();
    if (maybeData.hasError()) {
      return maybeData.error();
    }

    ChunkedString& dataStr = maybeData.result();

    if (!dataStr.empty()) {
      if (!isWhitespaceOnly(dataStr)) {
        if (auto maybeError = countTreeNode(startOffset)) {
          return maybeError;
        }
      } else if (auto maybeError = countWhitespaceDataNode(startOffset)) {
        return maybeError;
      }

      const RcString dataStrAllocated = dataStr.toSingleRcString();
      const FileOffset endOffset = currentOffset(remaining_);
      if (warningsActive() &&
          rawSourceSlice(startOffset, endOffset).find("]]>") != std::string_view::npos) {
        addWarning("Character data contains ']]>'", startOffset);
      }

      XMLNode data = XMLNode::CreateDataNode(document_, dataStrAllocated);
      if (options_.trackSourceOffsets) {
        data.setSourceStartOffset(startOffset);
        data.setSourceEndOffset(endOffset);
        data.setTextLocation(SourceRange{startOffset, endOffset},
                             rawSourceSlice(startOffset, endOffset));
        node.appendChild(data);

        node.setValue(dataStrAllocated);
        node.setValueLocation(SourceRange{startOffset, endOffset});
      } else {
        node.appendChild(data);
        node.setValue(dataStrAllocated);
      }
    }

    return std::nullopt;
  }

  /**
   * parseCData: e.g. `<![CDATA[ ... ]]>`
   */
  ParseResult<XMLNode> parseCData(FileOffset startOffset) {
    auto maybeCData = consumeContentsUntilEndString("]]>");
    if (!maybeCData) {
      return createParseError("CDATA node does not end with ']]>'", std::nullopt,
                              DiagnosticKind::UnclosedSection);
    }

    if (auto maybeError = countTreeNode(startOffset)) {
      return std::move(maybeError.value());
    }

    const ChunkedString& cdataStr = maybeCData.value();

    XMLNode cdata = XMLNode::CreateCDataNode(document_, cdataStr.toSingleRcString());
    recordDelimitedNodeLocations(cdata, startOffset, 9, 3);
    if (const std::optional<SourceRange> range = cdata.getValueLocation()) {
      cdata.setTextLocation(*range, rawSourceSlice(range->start, range->end));
    }
    return cdata;
  }

  /**
   * parseEntityDeclInDoctype: given a snippet like `<!ENTITY name "value">`
   * or `<!ENTITY % name "value">` or with SYSTEM, store it in the entity registry.
   *
   * We do not fully expand parameter entities inside the entity value except for
   * what your test suite already covers. If you need more advanced expansions, you
   * can unify this with a more thorough parser approach.
   */
  std::optional<ParseDiagnostic> parseEntityDeclInDoctype(ChunkedString& decl) {
    static constexpr std::string_view kPrefix = "<!ENTITY";
    assert(decl.starts_with(kPrefix) && "Expected '<!ENTITY' in parseEntityDeclInDoctype");
    decl.remove_prefix(kPrefix.size());

    skipWhitespace(decl);

    components::EntityType entityType = components::EntityType::General;
    if (tryConsume(decl, "%")) {
      entityType = components::EntityType::Parameter;
      skipWhitespace(decl);
    }

    ChunkedString entityName = consumeName(decl);
    if (entityName.empty()) {
      return createParseError("Expected entity name");
    }

    skipWhitespace(decl);

    bool isExternal = false;
    ChunkedString entityValue;

    if (tryConsume(decl, "SYSTEM") || tryConsume(decl, "PUBLIC")) {
      isExternal = true;
      skipWhitespace(decl);
    }

    const char quote = decl[0];
    if (quote == '"' || quote == '\'') {
      decl.remove_prefix(1);

      if (quote == '"') {
        entityValue = consumeMatching<QuotedStringPredicate<'"'>>(decl);
      } else {
        entityValue = consumeMatching<QuotedStringPredicate<'\''>>(decl);
      }

      assert(peek(decl) == quote);
      decl.remove_prefix(1);

      // SPEC: XML 1.0, section 4.2.2 (ExternalID): a system literal follows the public identifier,
      // as in `<!ENTITY e PUBLIC "pubid" "uri">`.
      if (isExternal) {
        skipWhitespace(decl);
        if (!decl.empty() && (decl[0] == '"' || decl[0] == '\'')) {
          const char quote2 = decl[0];
          decl.remove_prefix(1);
          if (quote2 == '"') {
            consumeMatching<QuotedStringPredicate<'"'>>(decl);
          } else {
            consumeMatching<QuotedStringPredicate<'\''>>(decl);
          }
          if (!decl.empty() && peek(decl) == quote2) {
            decl.remove_prefix(1);
          }
        }
      }

    } else {
      return createParseError("Expected quoted string in entity decl");
    }

    auto maybePieces = consumeAndExpandEntities<AnyPredicate, NoParameterEntityPredicate>(
        components::EntityType::Parameter, entityValue);
    if (maybePieces.hasError()) {
      return maybePieces.error();
    }

    if (!tryConsume(decl, ">")) {
      return createParseError("Expected '>' at end of entity declaration");
    }

    const uint64_t declarationBytes = entityName.size() + maybePieces.result().size();
    if (entityDeclarationCount_ >= maxEntityDeclarations_ ||
        declarationBytes > maxEntityDeclarationBytes_ - entityDeclarationBytes_) {
      return createParseError("Maximum entity declaration budget exceeded", std::nullopt,
                              DiagnosticKind::EntityLimit);
    }

    RcString expandedEntityValue = maybePieces.result().toSingleRcString();

    entityCtx_.addEntityDeclaration(entityType, entityName.toSingleRcString(), expandedEntityValue,
                                    isExternal);
    ++entityDeclarationCount_;
    entityDeclarationBytes_ += declarationBytes;
    return std::nullopt;
  }

  void recordOpeningTagLocation(XMLNode& element, FileOffset startOffset) {
    if (options_.trackSourceOffsets) {
      element.setOpeningTagLocation(SourceRange{startOffset, currentOffset(remaining_)});
    }
  }

  /**
   * Parse the opening tag of an element, of form `<tag ...>` or `<tag .../>`.
   *
   * @return The element if it is complete, or \c std::nullopt if it was added to \ref openElements_
   * because its contents follow.
   */
  ParseResult<std::optional<XMLNode>> parseElement(FileOffset startOffset) {
    if (auto maybeError = countTreeNode(startOffset)) {
      return std::move(maybeError.value());
    }

    auto maybeName = consumeQualifiedName();
    if (maybeName.hasError()) {
      return ParseDiagnostic::Error(RcString("Invalid element name: " + maybeName.error().reason),
                                    maybeName.error().range.start);
    }

    XMLNode element = XMLNode::CreateElementNode(document_, maybeName.result());
    if (options_.trackSourceOffsets) {
      element.setSourceStartOffset(startOffset);
    }

    skipWhitespace(remaining_);

    if (auto maybeError = parseNodeAttributes(element)) {
      return std::move(maybeError.value());
    }

    if (tryConsume(remaining_, ">")) {
      recordOpeningTagLocation(element, startOffset);
      if (std::ssize(openElements_) >= maxNestingDepth_) {
        return createParseError("Maximum element nesting depth exceeded", startOffset,
                                DiagnosticKind::DepthLimit);
      }
      openElements_.push_back(element);
      return std::optional<XMLNode>(std::nullopt);
    } else if (tryConsume(remaining_, "/>")) {
      recordOpeningTagLocation(element, startOffset);
    } else {
      return createParseError("Node not closed with '>' or '/>'");
    }

    if (options_.trackSourceOffsets) {
      element.setSourceEndOffset(currentOffset(remaining_));
    }
    return std::make_optional(element);
  }

  /// Complete the innermost open element after its closing tag, and append it to its parent.
  void closeElement() {
    XMLNode element = openElements_.back();
    openElements_.pop_back();
    if (options_.trackSourceOffsets) {
      element.setSourceEndOffset(currentOffset(remaining_));
    }
    appendNode(element);
  }

  /// Increment the element/significant-node counter and total allocated tree-node counter,
  /// returning an error if either configured cap would be exceeded. Called once per parsed
  /// element, non-whitespace data node, retained comment, retained doctype, CDATA, retained
  /// processing instruction, or XML declaration.
  [[nodiscard]] std::optional<ParseDiagnostic> countTreeNode(const FileOffset& where) {
    if (elementCount_ >= maxElements_ || totalAllocatedNodes_ >= maxTotalAllocatedNodes_) {
      return createParseError("Maximum element count exceeded", where, DiagnosticKind::NodeLimit);
    }
    ++elementCount_;
    ++totalAllocatedNodes_;
    return std::nullopt;
  }

  /// Increment only the total allocated tree-node counter for whitespace-only Data nodes,
  /// bounding total ECS entity allocations against floods of whitespace split by ignored
  /// comments or processing instructions while keeping pretty-printed indentation outside
  /// `elementCount_`.
  [[nodiscard]] std::optional<ParseDiagnostic> countWhitespaceDataNode(const FileOffset& where) {
    if (totalAllocatedNodes_ >= maxTotalAllocatedNodes_) {
      return createParseError("Maximum element count exceeded", where, DiagnosticKind::NodeLimit);
    }
    ++totalAllocatedNodes_;
    return std::nullopt;
  }

  static bool isAsciiXmlTriple(char c0, char c1, char c2) {
    return (c0 == 'x' || c0 == 'X') && (c1 == 'm' || c1 == 'M') && (c2 == 'l' || c2 == 'L');
  }

  /// Returns true if \p name is the 3-character ASCII target `"xml"` in any letter case,
  /// which is reserved by XML 1.0 production [17] (`PITarget`).
  static bool isReservedXmlTarget(const ChunkedString& name) {
    return name.size() == 3 && isAsciiXmlTriple(name[0], name[1], name[2]);
  }

  /// Returns true if \p source starts with `"xml"` (any ASCII case) followed by XML whitespace
  /// or `?>`. Targets that merely begin with `"xml"` (such as `xml-stylesheet` or `xmlfoo`)
  /// are ordinary processing instructions.
  bool startsWithXmlDeclarationTarget(const ChunkedString& source) const {
    if (source.size() < 4 || !isAsciiXmlTriple(source[0], source[1], source[2])) {
      return false;
    }

    const char next = source[3];
    if (isWhitespace(next)) {
      return true;
    }

    return next == '?' && source.size() >= 5 && source[4] == '>';
  }

  void recordDoctypePlacement(const FileOffset& startOffset) {
    if (!openElements_.empty() || sawRootElement_) {
      addWarning("DOCTYPE declaration is only allowed in the prolog", startOffset);
    } else if (sawDoctype_) {
      addWarning("Duplicate DOCTYPE declaration", startOffset);
    }
    sawDoctype_ = true;
  }

  /**
   * Parse a node, dispatch on what comes after `<`
   *
   * @return The node, or \c std::nullopt if the options ignore it or if it is an element whose
   * contents follow, see \ref parseElement.
   */
  ParseResult<std::optional<XMLNode>> parseNode(FileOffset startOffset, bool allowXmlDeclaration) {
    switch (peek(remaining_).value_or('\0')) {
      default: return parseElement(startOffset);

      case '?':
        remaining_.remove_prefix(1);
        if (startsWithXmlDeclarationTarget(remaining_)) {
          if (!allowXmlDeclaration) {
            return createParseError("XML declaration is only allowed at the start of the document",
                                    startOffset);
          }
          remaining_.remove_prefix(3);
          return parseXMLDeclaration(startOffset)
              .template map<std::optional<XMLNode>>(
                  [](auto result) { return std::make_optional(result); });
        } else {
          return parseProcessingInstructions(startOffset);
        }

        UTILS_UNREACHABLE();

      case '!':
        if (tryConsume(remaining_, "!--")) {
          return parseComment(startOffset);
        } else if (tryConsume(remaining_, "![CDATA[")) {
          return parseCData(startOffset).template map<std::optional<XMLNode>>([](auto result) {
            return std::make_optional(result);
          });
        } else if (tryConsume(remaining_, "!DOCTYPE")) {
          const bool isFirstDoctype = !sawDoctype_;
          recordDoctypePlacement(startOffset);

          if (!isWhitespace(peek(remaining_).value_or('\0'))) {
            return createParseError("Expected whitespace after '<!DOCTYPE'");
          }

          skipWhitespace(remaining_);
          return parseDoctype(startOffset, isFirstDoctype);
        } else {
          return createParseError("Unrecognized node starting with '<!'");
        }

        UTILS_UNREACHABLE();
    }
  }

  ParseResult<XMLQualifiedNameRef> consumeQualifiedName() {
    const ChunkedString name = consumeName(remaining_);
    if (name.empty()) {
      return createParseError("Expected qualified name, found invalid character");
    }

    if (tryConsume(remaining_, ":")) {
      const ChunkedString localName = consumeName(remaining_);
      if (localName.empty()) {
        return createParseError("Expected local part of name after ':', found invalid character");
      }

      return XMLQualifiedNameRef(RcStringOrRef(name.toSingleRcString()),
                                 RcStringOrRef(localName.toSingleRcString()));
    } else {
      return XMLQualifiedNameRef(RcStringOrRef(name.toSingleRcString()));
    }
  }

  /**
   * Parse the contents of \ref openElements_, gather child nodes or text until the last `</tag>`
   */
  [[nodiscard]] std::optional<ParseDiagnostic> parseOpenElements() {
    while (!openElements_.empty()) {
      XMLNode& node = openElements_.back();

      const size_t sizeBefore = remaining_.size();
      ChunkedString contentsStart = remaining_;
      skipWhitespace(remaining_);
      const bool hadLeadingWhitespace = (remaining_.size() != sizeBefore);
      std::optional<char> nextChar = peek(remaining_);

      if (!nextChar || nextChar == '\0') {
        return createParseError("Unexpected end of data parsing node contents", std::nullopt,
                                DiagnosticKind::UnclosedElement);
      }

      if (nextChar == '<') {
        // SPEC: XML 1.0, section 2.10 (White Space Handling): keep whitespace-only text. SVG text
        // content and xml:space need it.
        if (hadLeadingWhitespace) {
          remaining_ = contentsStart;
          if (auto maybeError = parseAndAppendData(node)) {
            return maybeError;
          }
          continue;
        }

        if (tryConsume(remaining_, "</")) {
          const FileOffset closingTagOpenStart = currentOffset(contentsStart);
          const FileOffset closingTagStart = currentOffset(remaining_);

          auto maybeClosingName = consumeQualifiedName();
          if (maybeClosingName.hasError()) {
            return ParseDiagnostic::Error(
                RcString("Invalid closing tag name: " + maybeClosingName.error().reason),
                maybeClosingName.error().range.start);
          }

          if (node.tagName() != maybeClosingName.result()) {
            return createParseError("Mismatched closing tag", closingTagStart,
                                    DiagnosticKind::UnclosedElement);
          }

          skipWhitespace(remaining_);

          if (!tryConsume(remaining_, ">")) {
            return createParseError("Expected '>' for closing tag", std::nullopt,
                                    DiagnosticKind::UnclosedElement);
          }

          if (options_.trackSourceOffsets) {
            node.setClosingTagLocation(SourceRange{closingTagOpenStart, currentOffset(remaining_)});
          }
          closeElement();
        } else {
          FileOffset startOffset = currentOffset(remaining_);

          remaining_.remove_prefix(1);

          // INVARIANT: Do not use `node` after this call, which can add to `openElements_`.
          auto maybeNode = parseNode(startOffset, /*allowXmlDeclaration=*/false);
          if (maybeNode.hasError()) {
            return maybeNode.error();
          }

          if (maybeNode.result().has_value()) {
            appendNode(maybeNode.result().value());
          }
        }
      } else {
        // SPEC: XML 1.0, section 2.10 (White Space Handling): leading whitespace belongs to the
        // text.
        remaining_ = contentsStart;

        if (auto maybeError = parseAndAppendData(node)) {
          return maybeError;
        }
      }
    }

    return std::nullopt;
  }

  /**
   * Attempt to parse a single attr `name="value"`
   *
   * @returns nullopt if none found.
   */
  ParseResult<std::optional<ParsedAttribute>> parseNextAttribute() {
    const FileOffset attributeStartOffset = currentOffset(remaining_);
    {
      const char nextCh = peek(remaining_).value_or('\0');
      const uint8_t ub = static_cast<uint8_t>(nextCh);
      // INVARIANT: Reject only ASCII here, or attribute names that start with a non-ASCII character
      // are lost. consumeQualifiedName() checks those.
      if (ub < 0x80 && !IsAsciiNameStartCharNoColon(nextCh)) {
        return std::optional<ParsedAttribute>(std::nullopt);
      }
    }

    auto maybeName = consumeQualifiedName();
    if (maybeName.hasError()) {
      return ParseDiagnostic::Error(RcString("Invalid attribute name: " + maybeName.error().reason),
                                    maybeName.error().range.start);
    }

    const XMLQualifiedNameRef& name = maybeName.result();

    skipWhitespace(remaining_);

    if (!tryConsume(remaining_, "=")) {
      return createParseError("Attribute name without value, expected '=' followed by a string");
    }

    skipWhitespace(remaining_);

    auto maybeQuote = peek(remaining_);
    if (!maybeQuote || (*maybeQuote != '\'' && *maybeQuote != '"')) {
      return createParseError("Attribute value not enclosed in quotes, expected \" or '",
                              std::nullopt, DiagnosticKind::UnclosedElement);
    }

    const char quote = maybeQuote.value();
    remaining_.remove_prefix(1);
    const FileOffset valueStartOffset = currentOffset(remaining_);

    auto maybeValue = quote == '\'' ? consumeAttributeExpandEntities<'\''>()
                                    : consumeAttributeExpandEntities<'"'>();
    if (maybeValue.hasError()) {
      return std::move(maybeValue.error());
    }
    const FileOffset valueEndOffset = currentOffset(remaining_);

    if (!tryConsume(remaining_, std::string_view(&quote, 1))) {
      if (quote == '\'') {
        return createParseError("Attribute value not closed with \"'\"");
      } else {
        return createParseError("Attribute value not closed with '\"'");
      }
    }
    const FileOffset attributeEndOffset = currentOffset(remaining_);

    ParsedAttribute result{
        .name = name,
        .value = maybeValue.result().toSingleRcString(),
        .fullRange = SourceRange{attributeStartOffset, attributeEndOffset},
        .valueRange = SourceRange{valueStartOffset, valueEndOffset},
        .quote = quote,
    };
    return std::make_optional(result);
  }

  /**
   * Parse XML attributes of the node, gather all attributes until `>` or `/>`
   */
  [[nodiscard]] std::optional<ParseDiagnostic> parseNodeAttributes(XMLNode& node) {
    const uint64_t maxAttributes =
        openElements_.empty() ? options_.maxTopLevelAttributes.value_or(maxAttributesPerElement_)
                              : maxAttributesPerElement_;
    uint64_t attributeCount = 0;
    bool requireWhitespaceBeforeNext = false;
    bool hadWhitespaceBeforeCurrent = true;
    while (true) {
      const FileOffset beforeAttribute = currentOffset(remaining_);
      ParseResult<std::optional<ParsedAttribute>> maybeAttribute = parseNextAttribute();
      if (maybeAttribute.hasError()) {
        return std::move(maybeAttribute.error());
      }

      const size_t sizeBeforeWhitespace = remaining_.size();
      skipWhitespace(remaining_);
      const bool hadTrailingWhitespace = remaining_.size() != sizeBeforeWhitespace;

      if (maybeAttribute.result().has_value()) {
        if (requireWhitespaceBeforeNext && !hadWhitespaceBeforeCurrent) {
          addWarning("Expected whitespace between attributes", beforeAttribute);
        }
        const ParsedAttribute& attribute = maybeAttribute.result().value();
        if (warningsActive()) {
          if (node.hasAttribute(attribute.name)) {
            addWarningLazy(
                [&] {
                  return "Duplicate attribute '" + TruncateForWarning(attribute.name.toString()) +
                         "'";
                },
                attribute.fullRange.start);
          }
          if (rawSourceSlice(attribute.valueRange.start, attribute.valueRange.end).find('<') !=
              std::string_view::npos) {
            addWarningLazy(
                [&] {
                  return "Attribute value for '" + TruncateForWarning(attribute.name.toString()) +
                         "' contains '<'";
                },
                attribute.valueRange.start);
          }
          checkNamespaceDeclarationWarning(attribute);
        }
        node.setAttribute(attribute.name, attribute.value);

        // INVARIANT: Count a repeated attribute once, as ExecuteTreeChanges() does. Otherwise the
        // text of a document can be over a limit that the document itself fits in.
        const uint64_t previousCount = attributeCount;
        attributeCount = AttributeCountOf(node);
        totalAttributeCount_ += attributeCount - previousCount;
        if (attributeCount > maxAttributes) {
          return createParseError("Maximum attributes-per-element count exceeded", beforeAttribute,
                                  DiagnosticKind::AttributeLimit);
        }
        if (totalAttributeCount_ > maxTotalAttributes_) {
          return createParseError("Maximum total attribute count exceeded", beforeAttribute,
                                  DiagnosticKind::AttributeLimit);
        }

        if (options_.trackSourceOffsets) {
          node.setAttributeSourceLocation(attribute.name, attribute.fullRange, attribute.valueRange,
                                          attribute.quote);
        }
        requireWhitespaceBeforeNext = true;
        hadWhitespaceBeforeCurrent = hadTrailingWhitespace;
      } else {
        break;
      }
    }

    skipWhitespace(remaining_);

    return std::nullopt;
  }

  static bool HasPseudoAttributeName(const std::vector<XMLParser::XMLPseudoAttribute>& attrs,
                                     const RcString& name) {
    for (const XMLParser::XMLPseudoAttribute& existing : attrs) {
      if (existing.name == name) {
        return true;
      }
    }
    return false;
  }

  static bool IsPredefinedOrNumericEntity(std::string_view entity) {
    if (entity.starts_with('#')) {
      return entity.size() >= 2;
    }
    return entity == "amp" || entity == "lt" || entity == "gt" || entity == "quot" ||
           entity == "apos";
  }

  /// W3C `xml-stylesheet` PseudoAttValue forbids literal `<` and unknown/custom entity references.
  static bool HasValidPseudoAttrRawValue(std::string_view rawValue) {
    if (rawValue.find('<') != std::string_view::npos) {
      return false;
    }
    for (std::size_t pos = rawValue.find('&'); pos != std::string_view::npos;
         pos = rawValue.find('&', pos + 1)) {
      const std::size_t semi = rawValue.find(';', pos + 1);
      if (semi == std::string_view::npos ||
          !IsPredefinedOrNumericEntity(rawValue.substr(pos + 1, semi - pos - 1))) {
        return false;
      }
      pos = semi;
    }
    return true;
  }

public:
  std::optional<std::vector<XMLParser::XMLPseudoAttribute>> parsePseudoAttributes(
      std::size_t maxAttributes) {
    std::vector<XMLParser::XMLPseudoAttribute> result;
    skipWhitespace(remaining_);
    while (!remaining_.empty()) {
      if (result.size() >= maxAttributes) {
        return std::nullopt;
      }
      ParseResult<std::optional<ParsedAttribute>> maybeAttr = parseNextAttribute();
      if (maybeAttr.hasError() || !maybeAttr.result().has_value()) {
        return std::nullopt;
      }
      const ParsedAttribute& attr = maybeAttr.result().value();
      const std::size_t valStart = attr.valueRange.start.offset.value_or(0);
      const std::size_t valEnd = attr.valueRange.end.offset.value_or(valStart);
      if (!attr.name.namespacePrefix.empty() ||
          !HasValidPseudoAttrRawValue(str_.substr(valStart, valEnd - valStart))) {
        return std::nullopt;
      }
      const RcString attrName(attr.name.name);
      if (HasPseudoAttributeName(result, attrName)) {
        return std::nullopt;
      }
      result.push_back(XMLParser::XMLPseudoAttribute{.name = attrName, .value = attr.value});

      const std::size_t remainingBeforeWs = remaining_.size();
      skipWhitespace(remaining_);
      if (!remaining_.empty() && remaining_.size() == remainingBeforeWs) {
        // SPEC: XML Stylesheet 1.0, section 3 (PseudoAtts): whitespace separates pseudo-attributes.
        return std::nullopt;
      }
    }
    return result;
  }
};

/// Removes \p prefix from the start of \p text, if it is there.
bool ConsumeText(std::string_view& text, std::string_view prefix) {
  if (!text.starts_with(prefix)) {
    return false;
  }
  text.remove_prefix(prefix.size());
  return true;
}

/// Removes \p name from the start of \p text, if it is there.
bool ConsumeName(std::string_view& text, const XMLQualifiedNameRef& name) {
  return (name.namespacePrefix.empty() ||
          (ConsumeText(text, name.namespacePrefix) && ConsumeText(text, ":"))) &&
         ConsumeText(text, name.name);
}

/// The encoding that the XML declaration of \p source names, if the declaration is well-formed.
std::optional<RcString> DeclaredEncoding(std::string_view source) {
  std::ignore = ConsumeText(source, "\xEF\xBB\xBF");
  const std::optional<XMLOpeningTagLocation> tag = XMLParser::GetOpeningTagLocation(
      source, 0, XMLQualifiedNameRef("xml"), XMLNode::Type::XMLDeclaration);
  if (!tag.has_value()) {
    return std::nullopt;
  }

  std::string_view data = source.substr(0, tag->closeStart);
  std::ignore = ConsumeText(data, "<?xml");
  const auto attributes = XMLParser::ParsePseudoAttributes(data);
  if (!attributes.has_value()) {
    return std::nullopt;
  }
  for (const XMLParser::XMLPseudoAttribute& attribute : *attributes) {
    if (attribute.name == "encoding") {
      return attribute.value;
    }
  }
  return std::nullopt;
}

}  // namespace

ParseResult<std::string> XMLParser::EncodeSource(std::string_view source,
                                                 XMLSourceEncoding encoding,
                                                 const Options& options) {
  if (const std::optional<RcString> declared = DeclaredEncoding(source);
      declared.has_value() && !IsCompatibleDeclaredEncoding(encoding, *declared)) {
    return ParseDiagnostic::Error(
        "The encoding in the XML declaration is not the encoding of the file",
        FileOffset::Offset(0));
  }
  if (encoding != XMLSourceEncoding::Utf8) {
    return TranscodeUtf8ToUtf16(source, encoding, options.maximumInputSize);
  }
  if (source.size() > options.maximumInputSize) {
    return ParseDiagnostic::Error("XML source exceeds maximum input size", FileOffset::Offset(0),
                                  DiagnosticKind::SourceSizeLimit);
  }
  return std::string(source);
}

ParseResult<XMLDocument> XMLParser::Parse(std::string_view str, const Options& options) {
  ParseWarningSink disabledSink = ParseWarningSink::Disabled();
  return Parse(str, disabledSink, options);
}

ParseResult<XMLDocument> XMLParser::Parse(std::string_view str, ParseWarningSink& warningSink,
                                          const Options& options) {
  gPublicParseInvocations.fetch_add(1, std::memory_order_relaxed);
  if (str.size() > options.maximumInputSize) {
    return ParseDiagnostic::Error("XML source exceeds maximum input size", FileOffset::Offset(0),
                                  DiagnosticKind::SourceSizeLimit);
  }

  const XMLSourceEncoding detectedEncoding = DetectInputEncoding(str);
  std::string transcodedUtf8;
  std::string_view utf8Source = str;
  if (detectedEncoding != XMLSourceEncoding::Utf8) {
    auto maybeTranscoded = TranscodeUtf16ToUtf8(str, detectedEncoding, options.maximumInputSize);
    if (maybeTranscoded.hasError()) {
      return std::move(maybeTranscoded.error());
    }
    transcodedUtf8 = std::move(maybeTranscoded.result());
    utf8Source = transcodedUtf8;
  } else if (auto diagnostic = ValidateXmlSource(utf8Source)) {
    return std::move(*diagnostic);
  }

  XMLParserImpl parser(utf8Source, options, options.decodedFrom.value_or(detectedEncoding),
                       &warningSink);
  return parser.parse();
}

std::optional<std::vector<XMLParser::XMLPseudoAttribute>> XMLParser::ParsePseudoAttributes(
    std::string_view data, std::size_t maxAttributes) {
  Options options;
  options.parseCustomEntities = false;
  if (data.size() > options.maximumInputSize || ValidateXmlSource(data).has_value()) {
    return std::nullopt;
  }
  XMLParserImpl parser(data, options, XMLSourceEncoding::Utf8);
  return parser.parsePseudoAttributes(maxAttributes);
}

namespace internal {
std::uint64_t PublicParseInvocationCountForTesting() {
  return gPublicParseInvocations.load(std::memory_order_relaxed);
}
}  // namespace internal

XMLSourceEncoding XMLParser::DetectEncoding(std::string_view bytes) {
  return DetectInputEncoding(bytes);
}

ParseResult<std::optional<std::string>> XMLParser::TranscodeToUtf8(std::string_view str,
                                                                   std::size_t maximumInputSize) {
  if (str.size() > maximumInputSize) {
    return ParseDiagnostic::Error("XML source exceeds maximum input size", FileOffset::Offset(0),
                                  DiagnosticKind::SourceSizeLimit);
  }
  const XMLSourceEncoding detectedEncoding = DetectInputEncoding(str);
  if (detectedEncoding != XMLSourceEncoding::Utf8) {
    auto maybeTranscoded = TranscodeUtf16ToUtf8(str, detectedEncoding, maximumInputSize);
    if (maybeTranscoded.hasError()) {
      return std::move(maybeTranscoded.error());
    }
    return std::optional<std::string>(std::move(maybeTranscoded.result()));
  }
  if (auto diagnostic = ValidateXmlSource(str)) {
    return std::move(*diagnostic);
  }
  return std::optional<std::string>(std::nullopt);
}

std::optional<SourceRange> XMLParser::GetAttributeLocation(
    std::string_view str, FileOffset elementStartOffset, const XMLQualifiedNameRef& attributeName) {
  if (!elementStartOffset.offset) {
    return std::nullopt;
  }

  // INVARIANT: Check the offset, which can come from an older version of the source. substr() past
  // the end terminates the process under -fno-exceptions.
  const std::size_t offset = elementStartOffset.offset.value();
  if (offset > str.size()) {
    return std::nullopt;
  }

  Options reparseOptions;
  reparseOptions.disableEntityTranslation = true;

  const std::string_view elementToEnd = str.substr(offset);
  XMLParserImpl parser(elementToEnd, reparseOptions);
  if (auto attributeLocationInElement = parser.getElementAttributeLocation(attributeName)) {
    SourceRange result{attributeLocationInElement->start.addParentOffset(elementStartOffset),
                       attributeLocationInElement->end.addParentOffset(elementStartOffset)};
    return result;
  }

  return std::nullopt;
}

std::optional<std::size_t> XMLParser::FindOpeningTagEnd(std::string_view source,
                                                        std::size_t tagStart) {
  if (tagStart >= source.size() || source[tagStart] != '<') {
    return std::nullopt;
  }

  constexpr std::string_view kDelimiters = "<>\"'";
  std::size_t pos = source.find_first_of(kDelimiters, tagStart + 1);
  while (pos != std::string_view::npos && (source[pos] == '"' || source[pos] == '\'')) {
    const std::size_t closingQuote = source.find(source[pos], pos + 1);
    if (closingQuote == std::string_view::npos) {
      return std::nullopt;
    }
    pos = source.find_first_of(kDelimiters, closingQuote + 1);
  }

  if (pos == std::string_view::npos || source[pos] != '>') {
    return std::nullopt;
  }
  return pos + 1;
}

std::optional<XMLOpeningTagLocation> XMLParser::GetOpeningTagLocation(
    std::string_view source, std::size_t tagStart, const XMLQualifiedNameRef& tagName,
    XMLNode::Type type) {
  const std::optional<std::size_t> end = FindOpeningTagEnd(source, tagStart);
  if (!end.has_value()) {
    return std::nullopt;
  }

  const std::string_view tag = source.substr(tagStart, *end - tagStart);
  std::string_view afterName = tag;
  const bool hasName = type == XMLNode::Type::XMLDeclaration
                           ? ConsumeText(afterName, "<?xml")
                           : ConsumeText(afterName, "<") && ConsumeName(afterName, tagName);
  if (!hasName || afterName.find_first_of(" \t\r\n/>?") != 0) {
    return std::nullopt;
  }

  const bool selfClosing = tag.ends_with("/>");
  return XMLOpeningTagLocation{
      .start = tagStart,
      .closeStart = *end - (selfClosing || tag.ends_with("?>") ? 2 : 1),
      .end = *end,
      .selfClosing = selfClosing,
  };
}

bool XMLParser::IsCompleteOpeningTag(std::string_view str, const XMLQualifiedNameRef& tagName) {
  Options options;
  options.disableEntityTranslation = true;
  XMLParserImpl parser(str, options);
  return parser.isCompleteOpeningTag(tagName);
}

}  // namespace donner::xml
