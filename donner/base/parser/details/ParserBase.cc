#include "donner/base/parser/details/ParserBase.h"

#include "donner/base/parser/NumberParser.h"

namespace donner::parser {

ParserBase::ParserBase(std::string_view str) : str_(str), remaining_(str) {}

std::string_view ParserBase::take(size_t count) {
  std::string_view result = remaining_.substr(0, count);
  remaining_.remove_prefix(count);
  return result;
}

void ParserBase::skipWhitespace() {
  while (!remaining_.empty() && isWhitespace(remaining_[0])) {
    remaining_.remove_prefix(1);
  }
}

void ParserBase::skipCommaWhitespace() {
  bool foundComma = false;
  while (!remaining_.empty()) {
    const char ch = remaining_[0];
    if (!foundComma && ch == ',') {
      foundComma = true;
      remaining_.remove_prefix(1);
    } else if (isWhitespace(ch)) {
      remaining_.remove_prefix(1);
    } else {
      break;
    }
  }
}

bool ParserBase::isWhitespace(char ch) const {
  // SPEC: CSS Transforms 1, section 7.2 (wsp) and XML 1.0, section 2.3 (S): form feed is not
  // whitespace here, unlike in SVG path data.
  return ch == '\t' || ch == ' ' || ch == '\n' || ch == '\r';
}

FileOffset ParserBase::currentOffset(int index) const {
  return FileOffset::Offset(consumedChars() + index);
}

SourceRange ParserBase::currentRange(int startIndex, int endIndex) const {
  return {currentOffset(startIndex), currentOffset(endIndex)};
}

SourceRange ParserBase::rangeFrom(size_t startOffset) const {
  return {FileOffset::Offset(startOffset), currentOffset()};
}

size_t ParserBase::consumedChars() const {
  return remaining_.data() - str_.data();
}

ParseResult<double> ParserBase::readNumber() {
  if (remaining_.empty()) {
    return ParseDiagnostic::Error("Failed to parse number: Unexpected end of string",
                                  currentOffset());
  }

  auto maybeResult = NumberParser::Parse(remaining_);
  if (maybeResult.hasError()) {
    ParseDiagnostic err = std::move(maybeResult.error());
    err.range.start = err.range.start.addParentOffset(currentOffset());
    err.range.end = err.range.end.addParentOffset(currentOffset());
    return err;
  }

  const NumberParser::Result& result = maybeResult.result();
  remaining_.remove_prefix(result.consumedChars);
  return result.number;
}

std::optional<ParseDiagnostic> ParserBase::readNumbers(std::span<double> resultStorage) {
  for (size_t i = 0; i < resultStorage.size(); ++i) {
    if (i != 0) {
      ParserBase::skipCommaWhitespace();
    }

    auto maybeNumber = ParserBase::readNumber();
    if (maybeNumber.hasError()) {
      return std::move(maybeNumber.error());
    }

    resultStorage[i] = maybeNumber.result();
  }

  return std::nullopt;
}

}  // namespace donner::parser
