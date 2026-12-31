#pragma once
/// @file

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

namespace donner::xml::internal {

/// What \ref DoctypeScanner found.
enum class DoctypeTokenType : std::uint8_t {
  SubsetStart,  ///< The '[' that starts the internal subset.
  Declaration,  ///< A markup declaration in the internal subset, e.g. `<!ENTITY a "b">`.
  End,          ///< The '>' that ends the DOCTYPE.

  UnterminatedIdentifier,             ///< Error: a quoted external identifier is not closed.
  TextAfterIdentifier,                ///< Error: other text follows a quoted external identifier.
  UnterminatedComment,                ///< Error: a comment is not closed.
  UnterminatedProcessingInstruction,  ///< Error: a processing instruction is not closed.
  UnterminatedDeclaration,            ///< Error: a declaration, or a quoted value in it, is open.
  UnexpectedMarkup,                   ///< Error: a '<' that is not allowed there.
  MissingSubsetEnd,                   ///< Error: the text ends in the internal subset.
  MissingEnd,                         ///< Error: the text ends before the '>' of the DOCTYPE.
};

/// A part of a DOCTYPE, or the error that stopped the scan.
struct DoctypeToken {
  DoctypeTokenType type;  ///< Kind of token.
  /// Offset of the first character of the construct. For `UnterminatedIdentifier` and
  /// `TextAfterIdentifier`, the offset of the first quoted identifier.
  std::size_t start;
  /// Offset after the last character. For an error, the offset of the character to report.
  std::size_t end;
};

/**
 * Finds the end of a DOCTYPE and the declarations in its internal subset.
 *
 * It reads forward only and does not recurse, so the work is linear in the length of the text. It
 * does not check the grammar of a declaration, and it skips parameter entity references.
 *
 * @tparam CharSource Type with a `char operator[](std::size_t) const`.
 */
template <typename CharSource>
class DoctypeScanner {
public:
  /**
   * Create a scanner.
   *
   * @param source Text after `<!DOCTYPE`. Must outlive the scanner.
   * @param size Number of characters in \p source.
   */
  DoctypeScanner(const CharSource& source, std::size_t size) : source_(source), size_(size) {}

  /// Return the next token. Do not call this again after `End` or an error.
  DoctypeToken next() {
    if (!externalIdentifierDone_) {
      externalIdentifierDone_ = true;
      if (const std::optional<DoctypeToken> error = skipExternalIdentifier()) {
        return *error;
      }
    }

    while (pos_ < size_) {
      if (const std::optional<DoctypeToken> token = scanCharacter()) {
        return *token;
      }
    }
    return {bracketLevel_ > 0 ? DoctypeTokenType::MissingSubsetEnd : DoctypeTokenType::MissingEnd,
            0, 0};
  }

private:
  static bool isWhitespace(char ch) { return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r'; }

  static bool isAsciiLetter(char ch) {
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z');
  }

  bool startsWith(std::string_view text) const {
    if (size_ - pos_ < text.size()) {
      return false;
    }
    for (std::size_t i = 0; i < text.size(); ++i) {
      if (source_[pos_ + i] != text[i]) {
        return false;
      }
    }
    return true;
  }

  /// Move past the next \p terminator. Return false if there is none.
  bool skipPast(std::string_view terminator) {
    while (pos_ < size_) {
      if (startsWith(terminator)) {
        pos_ += terminator.size();
        return true;
      }
      ++pos_;
    }
    return false;
  }

  /// Move to the '[' or '>' after the name and the external identifier, or to the end of the text.
  /// Return an error if the identifier is malformed.
  std::optional<DoctypeToken> skipExternalIdentifier() {
    std::optional<std::size_t> firstLiteral;
    while (pos_ < size_ && source_[pos_] != '[' && source_[pos_] != '>') {
      const std::size_t start = pos_;
      const char ch = source_[pos_++];
      if (ch == '"' || ch == '\'') {
        // SPEC: XML 1.0, section 2.3 (SystemLiteral, PubidLiteral): only the same quote ends a
        // quoted identifier, so it can contain '[' and '>'.
        if (!skipPast(std::string_view(&ch, 1))) {
          return DoctypeToken{DoctypeTokenType::UnterminatedIdentifier,
                              firstLiteral.value_or(start), start};
        }
        firstLiteral = firstLiteral.value_or(start);
      } else if (firstLiteral.has_value() && !isWhitespace(ch)) {
        // INVARIANT: Reject this text. If a quote is not closed, a later apostrophe in the document
        // can close it, and the DOCTYPE would silently take in the elements before it.
        return DoctypeToken{DoctypeTokenType::TextAfterIdentifier, *firstLiteral, start};
      } else if (ch == '<') {
        return DoctypeToken{DoctypeTokenType::UnexpectedMarkup, start, start};
      }
    }
    return std::nullopt;
  }

  /// Scan the next character after the external identifier, and the markup that it starts. Return
  /// std::nullopt if there is nothing to report.
  std::optional<DoctypeToken> scanCharacter() {
    const std::size_t start = pos_;
    const char ch = source_[pos_++];
    if (ch == '[') {
      ++bracketLevel_;
      if (bracketLevel_ == 1) {
        return DoctypeToken{DoctypeTokenType::SubsetStart, start, pos_};
      }
    } else if (bracketLevel_ == 0) {
      if (ch == '>') {
        return DoctypeToken{DoctypeTokenType::End, start, pos_};
      }
      if (ch == '<') {
        return DoctypeToken{DoctypeTokenType::UnexpectedMarkup, start, start};
      }
    } else if (ch == ']') {
      --bracketLevel_;
    } else if (ch == '<') {
      return scanMarkup(start);
    }
    return std::nullopt;
  }

  /// Scan the markup in the internal subset whose '<' is at \p start, just before \ref pos_.
  /// Return a declaration or an error, or std::nullopt if the markup was skipped.
  std::optional<DoctypeToken> scanMarkup(std::size_t start) {
    // SPEC: XML 1.0, sections 2.5 and 2.6: a comment or a processing instruction ends only at its
    // own terminator. Declarations, quotes and parameter entity references in it are just text.
    if (startsWith("!--")) {
      pos_ += 3;
      return skipOrFail("-->", {DoctypeTokenType::UnterminatedComment, start, start});
    }
    if (startsWith("?")) {
      ++pos_;
      return skipOrFail("?>", {DoctypeTokenType::UnterminatedProcessingInstruction, start, start});
    }
    // SPEC: XML 1.0, sections 2.8 (intSubset) and 3.4: only declarations, comments and processing
    // instructions start with '<' in the internal subset. Conditional sections, "<![", are allowed
    // only in the external subset.
    if (!startsWith("!") || size_ - pos_ < 2 || !isAsciiLetter(source_[pos_ + 1])) {
      // INVARIANT: Reject other markup. If the subset is not closed, a later "]>" in the document
      // can close it, and the DOCTYPE would silently take in the elements before it.
      return DoctypeToken{DoctypeTokenType::UnexpectedMarkup, start, start};
    }
    return scanDeclaration(start);
  }

  /// Move past the next \p terminator. Return \p error if there is none.
  std::optional<DoctypeToken> skipOrFail(std::string_view terminator, DoctypeToken error) {
    return skipPast(terminator) ? std::nullopt : std::make_optional(error);
  }

  /// Scan the rest of the declaration whose '<' is at \p start.
  DoctypeToken scanDeclaration(std::size_t start) {
    while (pos_ < size_) {
      const std::size_t charStart = pos_;
      const char ch = source_[pos_++];
      if (ch == '>') {
        return {DoctypeTokenType::Declaration, start, pos_};
      }
      if (ch == '<') {
        return {DoctypeTokenType::UnexpectedMarkup, start, charStart};
      }
      // SPEC: XML 1.0, section 2.3 (EntityValue, AttValue, SystemLiteral): only the same quote ends
      // a quoted value, so it can contain '[', ']' and '>'.
      if ((ch == '"' || ch == '\'') && !skipPast(std::string_view(&ch, 1))) {
        return {DoctypeTokenType::UnterminatedDeclaration, start, charStart};
      }
    }
    return {DoctypeTokenType::UnterminatedDeclaration, start, start};
  }

  const CharSource& source_;
  std::size_t size_;
  std::size_t pos_ = 0;
  std::size_t bracketLevel_ = 0;
  bool externalIdentifierDone_ = false;
};

/// The extent of a DOCTYPE for code that continues after an error.
struct DoctypeExtent {
  std::size_t end;  ///< Offset after the DOCTYPE, or where to continue after an error.
  bool foundEnd;    ///< Whether the scan found the end without an error.
};

/**
 * Find where to continue after an error in a DOCTYPE.
 *
 * @param source Text after `<!DOCTYPE`.
 * @param size Number of characters in \p source.
 * @param error Error from \ref DoctypeScanner.
 */
template <typename CharSource>
std::size_t FindDoctypeRecoveryEnd(const CharSource& source, std::size_t size,
                                   const DoctypeToken& error) {
  switch (error.type) {
    case DoctypeTokenType::UnterminatedComment:
    case DoctypeTokenType::UnterminatedProcessingInstruction:
    case DoctypeTokenType::MissingSubsetEnd:
    case DoctypeTokenType::MissingEnd: return size;
    case DoctypeTokenType::UnexpectedMarkup:
      if (error.start == error.end) {
        return error.end;
      }
      break;
    default: break;
  }

  // INVARIANT: Search from the start of the construct and ignore its quotes. If a quote is not
  // closed, a quote in a later element can close it, so the error can be far behind that element.
  for (std::size_t pos = error.start + 1; pos < size; ++pos) {
    if (source[pos] == '>') {
      return pos + 1;
    }
    if (source[pos] == '<') {
      return pos;
    }
  }
  return size;
}

/**
 * Find the extent of a DOCTYPE, also if it is malformed. After an error, it ends:
 *
 * - For a quote that is not closed, or text after a quoted identifier: after the next '>' or before
 *   the next '<', whichever comes first. The search starts at the first quoted identifier or in the
 *   declaration, and also finds these characters in quoted text.
 * - For a '<' that is not allowed there: before that '<', or as above if it is in a declaration.
 * - For a comment or a processing instruction that is not closed, or if neither character follows:
 *   at the end of the text.
 *
 * @param source Text after `<!DOCTYPE`.
 * @param size Number of characters in \p source.
 */
template <typename CharSource>
DoctypeExtent FindDoctypeExtent(const CharSource& source, std::size_t size) {
  DoctypeScanner scanner(source, size);
  DoctypeToken token = scanner.next();
  while (token.type == DoctypeTokenType::SubsetStart ||
         token.type == DoctypeTokenType::Declaration) {
    token = scanner.next();
  }
  if (token.type == DoctypeTokenType::End) {
    return {token.end, true};
  }
  return {FindDoctypeRecoveryEnd(source, size, token), false};
}

}  // namespace donner::xml::internal
