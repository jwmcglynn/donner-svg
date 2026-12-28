#include "donner/svg/parser/SvgViewSpecParser.h"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "donner/base/StringUtils.h"
#include "donner/svg/parser/PreserveAspectRatioParser.h"
#include "donner/svg/parser/TransformParser.h"
#include "donner/svg/parser/ViewBoxParser.h"

namespace donner::svg::parser {
namespace {

constexpr std::string_view kPrefix = "svgView(";

ParseDiagnostic MakeError(std::string reason, size_t start, size_t end) {
  ParseDiagnostic err;
  err.reason = std::move(reason);
  err.range = {FileOffset::Offset(start), FileOffset::Offset(end)};
  return err;
}

ParseDiagnostic RebaseError(ParseDiagnostic err, std::string_view value, size_t valueOffset) {
  const FileOffset parentOffset = FileOffset::Offset(valueOffset);
  err.range.start = err.range.start.resolveOffset(value).addParentOffset(parentOffset);
  err.range.end = err.range.end.resolveOffset(value).addParentOffset(parentOffset);
  return err;
}

ParseResult<size_t> FindNextSegmentEnd(std::string_view inner, size_t start, size_t baseOffset) {
  int depth = 0;
  for (size_t i = start; i < inner.size(); ++i) {
    const char ch = inner[i];
    if (ch == '(') {
      ++depth;
    } else if (ch == ')') {
      if (depth == 0) {
        return MakeError("Unexpected ')' in svgView()", baseOffset + i, baseOffset + i + 1);
      }
      --depth;
    } else if (ch == ';' && depth == 0) {
      return i;
    }
  }
  if (depth != 0) {
    return MakeError("Unclosed '(' in svgView()", baseOffset + start, baseOffset + inner.size());
  }
  return inner.size();
}

bool HasSingleOuterParens(std::string_view segment, size_t openParen) {
  int depth = 0;
  for (size_t i = openParen; i < segment.size(); ++i) {
    if (segment[i] == '(') {
      ++depth;
    } else if (segment[i] == ')') {
      --depth;
      if (depth == 0) {
        return i == segment.size() - 1;
      }
    }
  }
  return false;
}

std::optional<ParseDiagnostic> ApplyViewBox(SvgViewSpec& spec, std::string_view value,
                                            size_t valueOffset) {
  if (spec.viewBox.has_value()) {
    return MakeError("Duplicate viewBox parameter in svgView()", valueOffset,
                     valueOffset + value.size());
  }
  ParseResult<Box2d> parsed = ViewBoxParser::Parse(value);
  if (parsed.hasError()) {
    return RebaseError(std::move(parsed.error()), value, valueOffset);
  }
  spec.viewBox = parsed.result();
  return std::nullopt;
}

std::optional<ParseDiagnostic> ApplyPreserveAspectRatio(SvgViewSpec& spec, std::string_view value,
                                                        size_t valueOffset) {
  if (spec.preserveAspectRatio.has_value()) {
    return MakeError("Duplicate preserveAspectRatio parameter in svgView()", valueOffset,
                     valueOffset + value.size());
  }
  ParseResult<PreserveAspectRatio> parsed = PreserveAspectRatioParser::Parse(value);
  if (parsed.hasError()) {
    return RebaseError(std::move(parsed.error()), value, valueOffset);
  }
  spec.preserveAspectRatio = parsed.result();
  return std::nullopt;
}

std::optional<ParseDiagnostic> ApplyTransform(SvgViewSpec& spec, std::string_view value,
                                              size_t valueOffset) {
  if (spec.unzoomedCanvasFromRoot.has_value()) {
    return MakeError("Duplicate transform parameter in svgView()", valueOffset,
                     valueOffset + value.size());
  }
  if (StringUtils::TrimCssWhitespace(value).empty()) {
    return MakeError("Empty transform parameter in svgView()", valueOffset,
                     valueOffset + value.size());
  }
  ParseResult<Transform2d> parsed = TransformParser::Parse(value);
  if (parsed.hasError()) {
    return RebaseError(std::move(parsed.error()), value, valueOffset);
  }
  spec.unzoomedCanvasFromRoot = parsed.result();
  return std::nullopt;
}

std::optional<ParseDiagnostic> ParseAttribute(SvgViewSpec& spec, std::string_view segment,
                                              size_t segmentOffset) {
  const size_t openParen = segment.find('(');
  if (openParen == std::string_view::npos || !segment.ends_with(')')) {
    return MakeError("Expected name(value) parameter in svgView()", segmentOffset,
                     segmentOffset + segment.size());
  }
  if (!HasSingleOuterParens(segment, openParen)) {
    return MakeError("Unexpected trailing content after parameter in svgView()", segmentOffset,
                     segmentOffset + segment.size());
  }
  const std::string_view name = segment.substr(0, openParen);
  const std::string_view value = segment.substr(openParen + 1, segment.size() - openParen - 2);
  const size_t valueOffset = segmentOffset + openParen + 1;

  if (name == "viewBox") {
    return ApplyViewBox(spec, value, valueOffset);
  }
  if (name == "preserveAspectRatio") {
    return ApplyPreserveAspectRatio(spec, value, valueOffset);
  }
  if (name == "transform") {
    return ApplyTransform(spec, value, valueOffset);
  }
  return MakeError("Unsupported svgView() parameter: '" + std::string(name) + "'", segmentOffset,
                   segmentOffset + openParen);
}

}  // namespace

ParseResult<SvgViewSpec> SvgViewSpecParser::Parse(std::string_view str) {
  if (!str.starts_with(kPrefix) || !str.ends_with(')')) {
    return MakeError("Expected svgView(...) specification", 0, str.size());
  }
  const std::string_view inner = str.substr(kPrefix.size(), str.size() - kPrefix.size() - 1);
  if (inner.empty()) {
    return MakeError("Empty svgView() specification", 0, str.size());
  }

  SvgViewSpec spec;
  size_t pos = 0;
  while (pos <= inner.size()) {
    ParseResult<size_t> endResult = FindNextSegmentEnd(inner, pos, kPrefix.size());
    if (endResult.hasError()) {
      return std::move(endResult.error());
    }
    const size_t end = endResult.result();
    if (end == pos) {
      return MakeError("Empty parameter in svgView()", kPrefix.size() + pos, kPrefix.size() + end);
    }
    if (auto err = ParseAttribute(spec, inner.substr(pos, end - pos), kPrefix.size() + pos)) {
      return std::move(*err);
    }
    if (end == inner.size()) {
      break;
    }
    pos = end + 1;
  }

  return spec;
}

}  // namespace donner::svg::parser
