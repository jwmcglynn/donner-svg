#include "donner/editor/TextTool.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "donner/base/FormatNumber.h"
#include "donner/base/parser/NumberParser.h"
#include "donner/css/CSS.h"
#include "donner/editor/EditorApp.h"
#include "donner/editor/EditorCommand.h"
#include "donner/editor/LockState.h"
#include "donner/editor/SelectionAabb.h"
#include "donner/editor/SelectionTransformHandles.h"
#include "donner/svg/DonnerController.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/SVGGraphicsElement.h"
#include "donner/svg/SVGTSpanElement.h"
#include "donner/svg/SVGTextContentElement.h"
#include "donner/svg/core/WhiteSpace.h"
#include "donner/svg/properties/PropertyRegistry.h"

namespace donner::editor {

namespace {

constexpr unsigned char kBold = 1u;
constexpr unsigned char kItalic = 2u;
constexpr unsigned char kUnderline = 4u;

unsigned char StyleFromComputed(const svg::SVGElement& element, unsigned char ancestorStyle) {
  const svg::PropertyRegistry& style = element.getComputedStyle();
  unsigned char result = 0;
  if (style.fontWeight.get().value() >= 600) {
    result |= kBold;
  }
  if (style.fontStyle.get().value() != svg::FontStyle::Normal) {
    result |= kItalic;
  }
  if ((ancestorStyle & kUnderline) != 0 ||
      svg::hasFlag(style.textDecoration.get().value(), svg::TextDecoration::Underline)) {
    result |= kUnderline;
  }
  return result;
}

/// Returns the element the new text should be inserted into: the selected
/// element when it is a compatible container (a `<g>` or the root `<svg>`),
/// otherwise the document's root `<svg>`.
bool CanContainText(const svg::SVGElement& element) {
  switch (element.tryType().value_or(svg::ElementType::Unknown)) {
    case svg::ElementType::G:
    case svg::ElementType::SVG:
    case svg::ElementType::Symbol: return true;
    default: return false;
  }
}

std::optional<svg::SVGElement> ResolveInsertParent(EditorApp& editor) {
  const std::vector<svg::SVGElement>& selection = editor.selectedElements();
  if (selection.size() == 1u && CanContainText(selection.front())) {
    return selection.front();
  }
  if (const auto& scope = editor.editingScope()) {
    return CanContainText(*scope) ? scope : std::nullopt;
  }
  return editor.document().document().svgElement();
}

Transform2d TextInsertionTransform(const EditorApp& editor, const svg::SVGElement& parent) {
  if (!editor.editingScope()) {
    return Transform2d();
  }
  return parent.cast<svg::SVGGraphicsElement>().elementFromWorld() *
         editor.focusedInstanceFromSource();
}

std::string Utf8FromCodepoints(const std::u32string& codepoints) {
  std::string out;
  out.reserve(codepoints.size());
  for (const char32_t cp : codepoints) {
    if (cp < 0x80) {
      out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
      out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
      out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
      out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
  }
  return out;
}

/// Whether \p cp ends a line of the session's content. That is the '\n' of the session, which has
/// no character in the DOM, or a character of an opened document that the layout breaks lines at.
bool IsHardBreak(char32_t cp) {
  return cp == U'\n' || svg::ForcedBreakControl(cp) != 0;
}

bool EndsWithHardBreak(const std::u32string& line) {
  return !line.empty() && IsHardBreak(line.back());
}

/// Returns the length of \p line without the hard break at its end.
std::size_t VisibleLength(const std::u32string& line) {
  return line.size() - (EndsWithHardBreak(line) ? 1u : 0u);
}

/// True for code points the session accepts from the keyboard queue.
bool IsInsertableCodepoint(char32_t cp) {
  // INVARIANT: Enter and Tab have their own handlers. A break that comes in here would start a line
  // that the session does not store as '\n'.
  if (IsHardBreak(cp) || cp == U'\r' || cp == U'\t') {
    return false;
  }
  return cp >= 0x20 && cp != 0x7F;
}

std::u32string CodepointsFromUtf8(std::string_view utf8) {
  std::u32string out;
  out.reserve(utf8.size());
  std::size_t i = 0;
  while (i < utf8.size()) {
    const unsigned char lead = static_cast<unsigned char>(utf8[i]);
    char32_t cp = 0;
    std::size_t length = 1;
    if (lead < 0x80) {
      cp = lead;
    } else if ((lead & 0xE0) == 0xC0) {
      cp = lead & 0x1F;
      length = 2;
    } else if ((lead & 0xF0) == 0xE0) {
      cp = lead & 0x0F;
      length = 3;
    } else if ((lead & 0xF8) == 0xF0) {
      cp = lead & 0x07;
      length = 4;
    } else {
      ++i;  // Skip a stray continuation byte.
      continue;
    }
    if (i + length > utf8.size()) {
      break;
    }
    bool valid = true;
    for (std::size_t k = 1; k < length; ++k) {
      const unsigned char continuation = static_cast<unsigned char>(utf8[i + k]);
      if ((continuation & 0xC0) != 0x80) {
        valid = false;
        break;
      }
      cp = (cp << 6) | (continuation & 0x3F);
    }
    if (!valid) {
      ++i;
      continue;
    }
    out.push_back(cp);
    i += length;
  }
  return out;
}

/// Parse @p name as a plain SVG number, or nullopt when absent/malformed.
std::optional<double> ParseNumericAttribute(const svg::SVGElement& element, std::string_view name) {
  const std::optional<RcString> value = element.getAttribute(name);
  if (!value.has_value()) {
    return std::nullopt;
  }
  const auto result = ::donner::parser::NumberParser::Parse(std::string_view(*value));
  if (result.hasError()) {
    return std::nullopt;
  }
  return result.result().number;
}

bool IsSupportedInlineStyleDeclaration(const css::Declaration& declaration) {
  const std::string cssText = declaration.toCssText();
  return cssText == "font-weight: bold" || cssText == "font-weight: normal" ||
         cssText == "font-style: italic" || cssText == "font-style: normal" ||
         cssText == "text-decoration: underline" || cssText == "text-decoration: none";
}

bool HasSupportedInlineStyle(const svg::SVGElement& span) {
  const auto value = span.getAttribute("style");
  if (!value.has_value()) {
    return false;
  }
  const std::vector<css::Declaration> declarations =
      css::CSS::ParseStyleAttribute(std::string_view(*value));
  return !declarations.empty() &&
         std::all_of(declarations.begin(), declarations.end(), IsSupportedInlineStyleDeclaration);
}

bool HasSupportedPresentationAttribute(const svg::SVGElement& span, std::string_view name) {
  const auto value = span.getAttribute(name);
  if (!value.has_value()) {
    return false;
  }
  const std::string_view text = *value;
  if (name == "font-weight") {
    return text == "bold" || text == "normal";
  }
  if (name == "font-style") {
    return text == "italic" || text == "normal";
  }
  return text == "underline" || text == "none";
}

bool IsSupportedTspanAttribute(const svg::SVGElement& span,
                               const xml::XMLQualifiedNameRef& attribute) {
  if (!attribute.namespacePrefix.empty()) {
    return false;
  }
  const std::string_view name = attribute.name;
  if (name == "x" || name == "dy" || name == "data-donner-soft-wrap" ||
      name == "data-donner-same-line") {
    return true;
  }
  if (name == "style") {
    return HasSupportedInlineStyle(span);
  }
  if (name == "font-weight" || name == "font-style" || name == "text-decoration") {
    return HasSupportedPresentationAttribute(span, name);
  }
  return false;
}

bool HasSupportedTspanAttributes(const svg::SVGElement& span) {
  for (const xml::XMLQualifiedNameRef& attribute : span.attributes()) {
    if (!IsSupportedTspanAttribute(span, attribute)) {
      return false;
    }
  }
  return true;
}

bool HasMatchingOptionalTspanX(std::optional<double> spanX, std::optional<double> rootX) {
  return !spanX.has_value() || (rootX.has_value() && !(std::abs(*spanX - *rootX) > 1e-6));
}

bool HasSupportedNewLineTspanPosition(std::optional<double> spanX, std::optional<double> spanDy,
                                      std::optional<double> rootX, double lineHeight) {
  return rootX.has_value() && spanX.has_value() && spanDy.has_value() &&
         !(std::abs(*spanX - *rootX) > 1e-6) && !(std::abs(*spanDy - lineHeight) > 1e-6);
}

bool HasSupportedTspanPosition(const svg::SVGElement& span, bool sawTspan,
                               std::optional<double> rootX, double lineHeight) {
  const bool sameLine = span.getAttribute("data-donner-same-line").has_value();
  const bool softWrap = span.getAttribute("data-donner-soft-wrap").has_value();
  const std::optional<double> spanX = ParseNumericAttribute(span, "x");
  const std::optional<double> spanDy = ParseNumericAttribute(span, "dy");
  if (!sawTspan) {
    return !sameLine && !softWrap && !spanDy.has_value() && HasMatchingOptionalTspanX(spanX, rootX);
  }
  if (sameLine) {
    return !softWrap && !spanX.has_value() && !spanDy.has_value();
  }
  return HasSupportedNewLineTspanPosition(spanX, spanDy, rootX, lineHeight);
}

bool CanRebuildExistingText(const svg::SVGTextElement& text) {
  return text.withReadAccess([&text](svg::DocumentReadAccess&, EntityHandle) {
    const std::optional<double> rootX = ParseNumericAttribute(text, "x");
    const double lineHeight =
        ParseNumericAttribute(text, "font-size").value_or(TextTool::kDefaultFontSize) *
        TextTool::kLineHeightFactor;
    bool sawTspan = false;
    std::size_t spanTextSize = 0;
    for (auto child = text.firstChild(); child.has_value(); child = child->nextSibling()) {
      if (child->type() != svg::ElementType::TSpan || child->firstChild().has_value() ||
          !HasSupportedTspanAttributes(*child)) {
        return false;
      }
      if (!HasSupportedTspanPosition(*child, sawTspan, rootX, lineHeight)) {
        return false;
      }
      sawTspan = true;
      spanTextSize += child->textContent().size();
    }
    // Text outside the spans would be lost.
    return !sawTspan || text.textContent().size() == spanTextSize;
  });
}

/// Document-space corners (local TL, TR, BR, BL order) of @p frameLocal
/// mapped through @p documentFromText. An oriented quad: for a rotated text
/// element the corners carry the rotation instead of collapsing to the
/// axis-aligned envelope.
std::array<Vector2d, 4> FrameCornersDoc(const Transform2d& documentFromText,
                                        const Box2d& frameLocal) {
  const std::array<Vector2d, 4> cornersLocal = {
      frameLocal.topLeft, Vector2d(frameLocal.bottomRight.x, frameLocal.topLeft.y),
      frameLocal.bottomRight, Vector2d(frameLocal.topLeft.x, frameLocal.bottomRight.y)};
  std::array<Vector2d, 4> cornersDoc;
  for (std::size_t i = 0; i < cornersLocal.size(); ++i) {
    cornersDoc[i] = documentFromText.transformPosition(cornersLocal[i]);
  }
  return cornersDoc;
}

std::size_t DomUnitsForCodepoint(char32_t cp) {
  if (cp == U'\n') {
    return 0u;
  }
  return cp > 0xFFFF ? 2u : 1u;
}

std::size_t DomCharsBeforeLogicalIndex(const std::u32string& content, std::size_t logicalIndex) {
  std::size_t result = 0u;
  const std::size_t limit = std::min(logicalIndex, content.size());
  for (std::size_t i = 0; i < limit; ++i) {
    result += DomUnitsForCodepoint(content[i]);
  }
  return result;
}

std::size_t DomUnitsInLine(const std::u32string& line) {
  std::size_t units = 0u;
  for (const char32_t cp : line) {
    units += DomUnitsForCodepoint(cp);
  }
  return units;
}

std::pair<std::size_t, std::size_t> CaretLineColumnForIndex(
    const std::vector<std::u32string>& lines, std::size_t index) {
  std::size_t remaining = index;
  for (std::size_t line = 0; line < lines.size(); ++line) {
    const std::u32string& stored = lines[line];
    const bool hardBreak = EndsWithHardBreak(stored);
    const std::size_t visible = VisibleLength(stored);
    // INVARIANT: A caret at a hard break belongs to the end of this line, but one at a soft break
    // to the start of the next line, because the next typed character lands there.
    if (remaining < visible || (hardBreak && remaining == visible) || line + 1u == lines.size()) {
      return {line, std::min(remaining, visible)};
    }
    remaining -= stored.size();
    if (!hardBreak && remaining == 0u) {
      return {line + 1u, 0u};
    }
  }
  return {lines.empty() ? 0u : lines.size() - 1u, 0u};
}

struct TextVerticalMetrics {
  double ascent = 0.0;
  double descent = 0.0;
};

struct SelectedLineRange {
  double minX = 0.0;
  double maxX = 0.0;
  double baselineY = 0.0;
  bool initialized = false;
};

/// Resolve a stable ascender-to-descender cell from the text's em-box.
TextVerticalMetrics ResolveTextVerticalMetrics(const svg::SVGTextElement& text,
                                               double fallbackFontSize) {
  return text.withWriteAccess([&text, fallbackFontSize](svg::DocumentWriteAccess&, EntityHandle) {
    TextVerticalMetrics result{fallbackFontSize * 0.9, fallbackFontSize * 0.25};
    const long charCount = text.getNumberOfChars();
    if (charCount <= 0) {
      return result;
    }

    double minBaselineY = text.getStartPositionOfChar(0u).value_or(Vector2d()).y;
    double maxBaselineY = minBaselineY;
    for (long i = 1; i < charCount; ++i) {
      const double baselineY =
          text.getStartPositionOfChar(static_cast<std::size_t>(i)).value_or(Vector2d()).y;
      minBaselineY = std::min(minBaselineY, baselineY);
      maxBaselineY = std::max(maxBaselineY, baselineY);
    }

    const Box2d emBox = text.objectBoundingBox();
    const double ascent = minBaselineY - emBox.topLeft.y;
    const double descent = emBox.bottomRight.y - maxBaselineY;
    if (ascent > 0.0 && descent >= 0.0) {
      result = TextVerticalMetrics{ascent, descent};
    }
    return result;
  });
}

double VisibleLineHeight(
    const std::optional<svg::DonnerController::TextOccurrenceGeometry>& occurrence,
    double fallback) {
  return occurrence && occurrence->lineHeight > 0.0 ? occurrence->lineHeight : fallback;
}

/// Creation box for a text-box drag release, or nullopt for a click or a
/// degenerate horizontal/vertical drag. Short boxes grow to the minimum
/// height so the first baseline stays inside the frame.
std::optional<Box2d> CreationBoxForDrag(const Vector2d& dragDelta,
                                        const std::optional<Box2d>& dragBox, double tolerance) {
  const bool isBox = std::hypot(dragDelta.x, dragDelta.y) > tolerance && dragBox.has_value() &&
                     dragBox->size().x > tolerance && dragBox->size().y > tolerance;
  if (!isBox) {
    return std::nullopt;
  }
  Box2d box = *dragBox;
  if (box.size().y < TextTool::kMinBoxHeight) {
    box.bottomRight.y = box.topLeft.y + TextTool::kMinBoxHeight;
  }
  return box;
}

std::u32string StripHardBreak(const std::u32string& line) {
  return line.substr(0, VisibleLength(line));
}

/// Splits \p content into lines. Each line keeps the hard break at its end, so the sizes of the
/// lines add up to an index into the content.
std::vector<std::u32string> SplitAtHardBreaks(const std::u32string& content) {
  std::vector<std::u32string> lines(1);
  for (const char32_t cp : content) {
    lines.back().push_back(cp);
    if (IsHardBreak(cp)) {
      lines.emplace_back();
    }
  }
  return lines;
}

/// Wraps one line of the content into the width of a text box. A line breaks after its last space,
/// or else before the character that does not fit.
///
/// @param hardLine Line to wrap, with the hard break at its end.
/// @param widths Widths of the characters from the start of \p hardLine on. A character without an
///   entry has no width.
/// @param boxWidth Width of the box.
/// @param output List to append the wrapped lines to.
void AppendWrappedLines(const std::u32string& hardLine, std::span<const double> widths,
                        double boxWidth, std::vector<std::u32string>& output) {
  const auto widthAt = [&](std::size_t index) {
    return index < widths.size() ? widths[index] : 0.0;
  };
  std::size_t lineStart = 0;
  std::size_t afterSpace = 0;
  double lineWidth = 0.0;
  for (std::size_t index = 0; index < VisibleLength(hardLine); ++index) {
    lineWidth += widthAt(index);
    if (hardLine[index] == U' ') {
      afterSpace = index + 1u;
    }
    if (lineWidth <= boxWidth || index == lineStart) {
      continue;
    }
    const std::size_t nextStart =
        afterSpace > lineStart && afterSpace <= index ? afterSpace : index;
    output.push_back(hardLine.substr(lineStart, nextStart - lineStart));
    lineStart = nextStart;
    lineWidth = 0.0;
    for (std::size_t i = lineStart; i <= index; ++i) {
      lineWidth += widthAt(i);
    }
  }
  output.push_back(hardLine.substr(lineStart));
}

std::vector<std::u32string> BuildDisplayLines(const std::u32string& content,
                                              const std::optional<Box2d>& boxText,
                                              std::span<const double> cachedCharWidths) {
  std::vector<std::u32string> hardLines = SplitAtHardBreaks(content);
  if (!boxText.has_value() || cachedCharWidths.empty()) {
    return hardLines;
  }

  std::vector<std::u32string> wrapped;
  std::span<const double> widths = cachedCharWidths;
  for (const std::u32string& hardLine : hardLines) {
    AppendWrappedLines(hardLine, widths, boxText->size().x, wrapped);
    // INVARIANT: The widths are those of the characters that the DOM has, which are all but '\n'.
    // Without that, the widths after a break would belong to other characters.
    const std::size_t domCharacters = hardLine.size() - (hardLine.ends_with(U'\n') ? 1u : 0u);
    widths = widths.subspan(std::min(domCharacters, widths.size()));
  }
  return wrapped;
}

struct CharacterEdge {
  Vector2d position;
  std::optional<std::pair<double, double>> verticalBounds;
};

struct CaretPlacement {
  double x = 0.0;
  double baselineY = 0.0;
  double top = 0.0;
  double bottom = 0.0;
};

struct TextCaretLayout {
  const svg::DonnerController::TextOccurrenceGeometry* occurrence = nullptr;
  const svg::SVGTextElement* text = nullptr;
  std::size_t domCharCount = 0u;
  const std::u32string* content = nullptr;
  const std::vector<std::u32string>* lines = nullptr;
  Vector2d originText = Vector2d::Zero();
  double lineHeight = 0.0;
  TextVerticalMetrics verticalMetrics;

  std::optional<CharacterEdge> startOfCharacter(std::size_t domIndex) const {
    return characterEdge(domIndex, /*useEnd=*/false);
  }

  std::optional<CharacterEdge> endOfCharacter(std::size_t domIndex) const {
    return characterEdge(domIndex, /*useEnd=*/true);
  }

  std::optional<CharacterEdge> characterEdge(std::size_t domIndex, bool useEnd) const {
    if (domIndex >= domCharCount) {
      return std::nullopt;
    }
    if (occurrence != nullptr) {
      const auto& character = occurrence->characters[domIndex];
      const auto vertical = character.hasExtent
                                ? std::make_optional(std::pair(character.extent.topLeft.y,
                                                               character.extent.bottomRight.y))
                                : std::nullopt;
      return CharacterEdge{useEnd ? character.endPosition : character.startPosition, vertical};
    }
    const Vector2d position =
        (useEnd ? text->getEndPositionOfChar(domIndex) : text->getStartPositionOfChar(domIndex))
            .value_or(Vector2d());
    return CharacterEdge{position, std::nullopt};
  }
};

TextCaretLayout MakeTextCaretLayout(
    const std::optional<svg::DonnerController::TextOccurrenceGeometry>& occurrence,
    const svg::SVGTextElement& text, const std::u32string& content,
    const std::vector<std::u32string>& lines, const Vector2d& originText, double fontSize) {
  const bool hasOccurrenceVertical =
      occurrence.has_value() && occurrence->ascent > 0.0 && occurrence->descent >= 0.0;
  const TextVerticalMetrics verticalMetrics =
      hasOccurrenceVertical ? TextVerticalMetrics{occurrence->ascent, occurrence->descent}
                            : ResolveTextVerticalMetrics(text, fontSize);
  const std::size_t domCharCount =
      occurrence.has_value() ? occurrence->characters.size()
                             : static_cast<std::size_t>(std::max(0L, text.getNumberOfChars()));
  return TextCaretLayout{
      .occurrence = occurrence.has_value() ? &*occurrence : nullptr,
      .text = &text,
      .domCharCount = domCharCount,
      .content = &content,
      .lines = &lines,
      .originText = originText,
      .lineHeight = VisibleLineHeight(occurrence, fontSize * TextTool::kLineHeightFactor),
      .verticalMetrics = verticalMetrics};
}

CaretPlacement FallbackCaretPlacement(const TextCaretLayout& layout, std::size_t line) {
  const double baselineY = layout.originText.y + static_cast<double>(line) * layout.lineHeight;
  return CaretPlacement{.x = layout.originText.x,
                        .baselineY = baselineY,
                        .top = baselineY - layout.verticalMetrics.ascent,
                        .bottom = baselineY + layout.verticalMetrics.descent};
}

CaretPlacement CaretPlacementFromEdge(const CharacterEdge& edge,
                                      const TextVerticalMetrics& metrics) {
  const double top =
      edge.verticalBounds ? edge.verticalBounds->first : edge.position.y - metrics.ascent;
  const double bottom =
      edge.verticalBounds ? edge.verticalBounds->second : edge.position.y + metrics.descent;
  return CaretPlacement{
      .x = edge.position.x, .baselineY = edge.position.y, .top = top, .bottom = bottom};
}

/// Returns the local-space cursor placement at (@p line, @p column) in @p layout.
///
/// At a mixed-direction boundary, the cursor takes the end of the character before it on the line,
/// and the start of the next character only when none precedes it on that line. Callers querying
/// the leading edge of a specific character pass @p preferNextCharacter = true.
CaretPlacement CaretPlacementOnLine(const TextCaretLayout& layout, std::size_t line,
                                    std::size_t column, std::size_t domCharsBefore,
                                    bool preferNextCharacter = false) {
  const std::size_t visible =
      line < layout.lines->size() ? VisibleLength((*layout.lines)[line]) : 0u;
  const bool hasPrev = column > 0u && domCharsBefore > 0u;
  const bool hasNext = column < visible;
  if (preferNextCharacter ? hasNext : (!hasPrev && hasNext)) {
    if (const auto edge = layout.startOfCharacter(domCharsBefore)) {
      return CaretPlacementFromEdge(*edge, layout.verticalMetrics);
    }
  } else if (hasPrev) {
    if (const auto edge = layout.endOfCharacter(domCharsBefore - 1u)) {
      return CaretPlacementFromEdge(*edge, layout.verticalMetrics);
    }
  }
  return FallbackCaretPlacement(layout, line);
}

CaretPlacement CaretPlacementAtIndex(const TextCaretLayout& layout, std::size_t index) {
  const auto [line, column] = CaretLineColumnForIndex(*layout.lines, index);
  return CaretPlacementOnLine(layout, line, column,
                              DomCharsBeforeLogicalIndex(*layout.content, index));
}

void ExtendSelectedLineRange(SelectedLineRange& range, double minX, double maxX, double baselineY) {
  if (range.initialized) {
    range.minX = std::min(range.minX, minX);
    range.maxX = std::max(range.maxX, maxX);
  } else {
    range = SelectedLineRange{minX, maxX, baselineY, true};
  }
}

std::optional<Box2d> BuildSelectedLineExtentForLine(const TextCaretLayout& layout,
                                                    const TextTool::SelectionRange& selection,
                                                    std::size_t lineIndex,
                                                    std::size_t lineLogicalStart,
                                                    std::size_t lineDomStart) {
  const std::u32string& line = (*layout.lines)[lineIndex];
  const std::size_t visible = VisibleLength(line);
  std::size_t domOffset = lineDomStart;
  SelectedLineRange range;
  for (std::size_t col = 0u; col < visible && domOffset < layout.domCharCount; ++col) {
    const std::size_t logical = lineLogicalStart + col;
    const std::size_t units = DomUnitsForCodepoint(line[col]);
    if (logical >= selection.start && logical < selection.end) {
      const CaretPlacement start =
          CaretPlacementOnLine(layout, lineIndex, col, domOffset, /*preferNextCharacter=*/true);
      const CaretPlacement end =
          CaretPlacementOnLine(layout, lineIndex, col + 1u, domOffset + units,
                               /*preferNextCharacter=*/false);
      ExtendSelectedLineRange(range, std::min(start.x, end.x), std::max(start.x, end.x),
                              start.baselineY);
    }
    domOffset += units;
  }
  if (!range.initialized) {
    return std::nullopt;
  }
  return Box2d(Vector2d(range.minX, range.baselineY - layout.verticalMetrics.ascent),
               Vector2d(range.maxX, range.baselineY + layout.verticalMetrics.descent));
}

std::vector<Box2d> BuildSelectedLineExtents(const TextCaretLayout& layout,
                                            const TextTool::SelectionRange& selection) {
  std::vector<Box2d> extents;
  if (layout.domCharCount == 0u) {
    return extents;
  }
  std::size_t lineLogicalStart = 0u;
  std::size_t lineDomStart = 0u;
  for (std::size_t lineIndex = 0u; lineIndex < layout.lines->size(); ++lineIndex) {
    const std::u32string& line = (*layout.lines)[lineIndex];
    if (const std::optional<Box2d> extent = BuildSelectedLineExtentForLine(
            layout, selection, lineIndex, lineLogicalStart, lineDomStart)) {
      extents.push_back(*extent);
    }
    lineLogicalStart += line.size();
    lineDomStart += DomUnitsInLine(line);
  }
  return extents;
}

struct CaretCell {
  std::size_t before = 0u;
  std::size_t after = 0u;
  double startX = 0.0;
  double endX = 0.0;
};

struct CaretLine {
  double baselineY = 0.0;
  double minX = 0.0;
  double maxX = 0.0;
  std::vector<CaretCell> cells;
};

constexpr double kBaselineYToleranceLocal = 0.25;

void AppendCaretCell(std::vector<CaretLine>& caretLines, std::size_t firstLineIndex,
                     std::size_t logical, const CaretPlacement& start, const CaretPlacement& end) {
  const double cellMinX = std::min(start.x, end.x);
  const double cellMaxX = std::max(start.x, end.x);
  if (caretLines.size() == firstLineIndex ||
      std::abs(start.baselineY - caretLines.back().baselineY) > kBaselineYToleranceLocal) {
    caretLines.push_back(
        CaretLine{.baselineY = start.baselineY, .minX = cellMinX, .maxX = cellMaxX});
  } else {
    caretLines.back().minX = std::min(caretLines.back().minX, cellMinX);
    caretLines.back().maxX = std::max(caretLines.back().maxX, cellMaxX);
  }
  caretLines.back().cells.push_back(
      CaretCell{.before = logical, .after = logical + 1u, .startX = start.x, .endX = end.x});
}

void AppendCaretLinesForDisplayLine(const TextCaretLayout& layout, std::size_t lineIndex,
                                    std::size_t lineLogicalStart, std::size_t lineDomStart,
                                    std::vector<CaretLine>& caretLines) {
  const std::u32string& line = (*layout.lines)[lineIndex];
  const std::size_t visible = VisibleLength(line);
  const std::size_t firstLineIndex = caretLines.size();
  std::size_t domOffset = lineDomStart;
  for (std::size_t col = 0u; col < visible && domOffset < layout.domCharCount; ++col) {
    const std::size_t units = DomUnitsForCodepoint(line[col]);
    const CaretPlacement start =
        CaretPlacementOnLine(layout, lineIndex, col, domOffset, /*preferNextCharacter=*/true);
    const CaretPlacement end = CaretPlacementOnLine(layout, lineIndex, col + 1u, domOffset + units,
                                                    /*preferNextCharacter=*/false);
    AppendCaretCell(caretLines, firstLineIndex, lineLogicalStart + col, start, end);
    domOffset += units;
  }
}

std::vector<CaretLine> BuildCaretLines(const TextCaretLayout& layout) {
  std::vector<CaretLine> lines;
  if (layout.domCharCount == 0u) {
    return lines;
  }
  std::size_t lineLogicalStart = 0u;
  std::size_t lineDomStart = 0u;
  for (std::size_t lineIndex = 0u; lineIndex < layout.lines->size(); ++lineIndex) {
    const std::u32string& line = (*layout.lines)[lineIndex];
    AppendCaretLinesForDisplayLine(layout, lineIndex, lineLogicalStart, lineDomStart, lines);
    lineLogicalStart += line.size();
    lineDomStart += DomUnitsInLine(line);
  }
  return lines;
}

double AxisDistanceToInterval(double value, double low, double high) {
  if (value < low) {
    return low - value;
  }
  return value > high ? value - high : 0.0;
}

const CaretLine* FindNearestCaretLine(const std::vector<CaretLine>& caretLines,
                                      const Vector2d& textPoint,
                                      const TextVerticalMetrics& verticalMetrics,
                                      bool clampToNearestLine) {
  const CaretLine* nearest = nullptr;
  double nearestY = 0.0;
  double nearestX = 0.0;
  for (const CaretLine& line : caretLines) {
    const double top = line.baselineY - verticalMetrics.ascent;
    const double bottom = line.baselineY + verticalMetrics.descent;
    const double distY = AxisDistanceToInterval(textPoint.y, top, bottom);
    const double distX = AxisDistanceToInterval(textPoint.x, line.minX, line.maxX);
    if (!clampToNearestLine && (distY > 0.0 || distX > 0.0)) {
      continue;
    }
    if (!nearest || distY < nearestY || (distY == nearestY && distX < nearestX)) {
      nearest = &line;
      nearestY = distY;
      nearestX = distX;
    }
  }
  return nearest;
}

std::size_t NearestCaretInLine(const CaretLine& line, double x) {
  // INVARIANT: In mixed-direction lines, two non-adjacent characters can share an x edge. Prefer
  // the character cell that contains x so clicks inside a glyph pick that character's side.
  for (const CaretCell& cell : line.cells) {
    const double minX = std::min(cell.startX, cell.endX);
    const double maxX = std::max(cell.startX, cell.endX);
    if (x >= minX && x <= maxX) {
      return std::abs(x - cell.endX) < std::abs(x - cell.startX) ? cell.after : cell.before;
    }
  }
  std::size_t nearestCaret = line.cells.front().before;
  double nearestDistance = std::abs(x - line.cells.front().startX);
  for (const CaretCell& cell : line.cells) {
    const double beforeDistance = std::abs(x - cell.startX);
    if (beforeDistance < nearestDistance) {
      nearestCaret = cell.before;
      nearestDistance = beforeDistance;
    }
    const double afterDistance = std::abs(x - cell.endX);
    if (afterDistance < nearestDistance) {
      nearestCaret = cell.after;
      nearestDistance = afterDistance;
    }
  }
  return nearestCaret;
}

}  // namespace

void TextTool::placeCaretFromPointer(std::size_t index, bool extendSelection) {
  if (extendSelection) {
    if (!selectionAnchorIndex_.has_value()) {
      selectionAnchorIndex_ = caretIndex_;
    }
  } else {
    selectionAnchorIndex_ = index;
  }
  caretIndex_ = index;
  updateActiveStyleFromCaret();
  selectingText_ = true;
  resetCaretBlinkPhase();
}

bool TextTool::handleEditingMouseDown(EditorApp& editor, const Vector2d& documentPoint,
                                      MouseModifiers modifiers) {
  if (!sessionText_.has_value()) {
    return false;
  }
  if (beginFrameGestureAtPoint(documentPoint, modifiers)) {
    return true;
  }
  if (const std::optional<std::size_t> caret = caretIndexAtPoint(documentPoint);
      caret.has_value()) {
    placeCaretFromPointer(*caret, modifiers.shift);
    return true;
  }
  if (const std::optional<Box2d> frameLocal = visibleSessionFrameLocal(); frameLocal.has_value()) {
    const Vector2d localPoint = documentFromText_.inverse().transformPosition(documentPoint);
    if (frameLocal->contains(localPoint)) {
      placeCaretFromPointer(content_.size(), modifiers.shift);
      return true;
    }
  }
  return false;
}

void TextTool::onMouseDown(EditorApp& editor, const Vector2d& documentPoint,
                           MouseModifiers modifiers) {
  if (!editor.document().hasDocument()) {
    cancel();
    return;
  }

  dragToleranceDoc_ = kBoxDragScreenTolerance / std::max(modifiers.pixelsPerDocUnit, 0.000001);

  if (state_ == State::Editing) {
    // Clicks on text and its frame stay in the session; outside clicks commit it.
    if (handleEditingMouseDown(editor, documentPoint, modifiers)) {
      return;
    }
    commit(editor);
  }

  // A click on existing (unlocked) text opens an editing session on it with
  // the caret at the clicked character.
  if (const std::optional<svg::SVGGraphicsElement> hit =
          editor.hitTest(documentPoint, modifiers.pixelsPerDocUnit);
      hit.has_value() && !IsLocked(*hit)) {
    const std::optional<svg::SVGTextElement> hitText = hit->withReadAccess(
        [&hit](svg::DocumentReadAccess&, EntityHandle) -> std::optional<svg::SVGTextElement> {
          return hit->isa<svg::SVGTextElement>()
                     ? std::make_optional(hit->cast<svg::SVGTextElement>())
                     : std::nullopt;
        });
    if (hitText.has_value()) {
      if (!CanRebuildExistingText(*hitText)) {
        editor.setSelection(*hitText);
        return;
      }
      beginEditingSessionForExisting(editor, *hitText, documentPoint);
      selectionAnchorIndex_ = caretIndex_;
      selectingText_ = true;
      return;
    }
  }

  // Empty canvas: start a (potential) box drag. Release decides between box
  // text (drag), point text (double-click), and nothing (plain click).
  state_ = State::DraggingBox;
  dragStartDoc_ = documentPoint;
  dragBoxDoc_.reset();
  pendingDoubleClick_ = modifiers.doubleClick;
}

void TextTool::onMouseMove(EditorApp& editor, const Vector2d& documentPoint, bool buttonHeld) {
  if (frameGesture_ != FrameGesture::None) {
    if (buttonHeld) {
      updateFrameGesture(editor, documentPoint);
    }
    return;
  }

  if (state_ == State::Editing && selectingText_) {
    if (buttonHeld) {
      if (const std::optional<std::size_t> caret =
              caretIndexAtPoint(documentPoint, /*clampToNearestLine=*/true);
          caret.has_value()) {
        caretIndex_ = *caret;
        updateActiveStyleFromCaret();
        resetCaretBlinkPhase();
      }
    }
    return;
  }

  if (state_ != State::DraggingBox || !buttonHeld) {
    return;
  }

  const Vector2d topLeft(std::min(dragStartDoc_.x, documentPoint.x),
                         std::min(dragStartDoc_.y, documentPoint.y));
  const Vector2d bottomRight(std::max(dragStartDoc_.x, documentPoint.x),
                             std::max(dragStartDoc_.y, documentPoint.y));
  dragBoxDoc_ = Box2d(topLeft, bottomRight);
}

void TextTool::onMouseUp(EditorApp& editor, const Vector2d& documentPoint) {
  if (frameGesture_ != FrameGesture::None) {
    if (frameGesture_ == FrameGesture::Resize) {
      // Capture the release position even when the platform did not deliver a
      // final move, then pay the DOM rewrap cost exactly once.
      updateFrameGesture(editor, documentPoint);
      commitFrameResize(editor);
    }
    // Frame gestures end on release; the editing session stays open.
    frameGesture_ = FrameGesture::None;
    return;
  }

  if (state_ == State::Editing && selectingText_) {
    onMouseMove(editor, documentPoint, /*buttonHeld=*/true);
    selectingText_ = false;
    if (selectionAnchorIndex_ == caretIndex_) {
      selectionAnchorIndex_.reset();
    }
    updateActiveStyleFromCaret();
    return;
  }

  if (state_ != State::DraggingBox) {
    return;
  }

  const Vector2d dragDelta = documentPoint - dragStartDoc_;
  const std::optional<Box2d> creationBox =
      CreationBoxForDrag(dragDelta, dragBoxDoc_, dragToleranceDoc_);
  const bool wantsPointText = pendingDoubleClick_;
  pendingDoubleClick_ = false;
  if (creationBox.has_value()) {
    // Box text: the origin is the box's top-left with the first baseline one
    // font-size below the top.
    const Box2d& box = *creationBox;
    beginEditingSession(editor, Vector2d(box.topLeft.x, box.topLeft.y + kDefaultFontSize), box);
  } else if (wantsPointText) {
    // Double-click on empty canvas: the click point is the first baseline
    // origin of new point text.
    beginEditingSession(editor, dragStartDoc_, std::nullopt);
  } else {
    // A plain click on empty canvas creates nothing (it already committed
    // any active session on mouse-down).
    state_ = State::Idle;
  }
  dragBoxDoc_.reset();
}

void TextTool::beginEditingSession(EditorApp& editor, const Vector2d& originDoc,
                                   const std::optional<Box2d>& boxDoc) {
  applyWaitingEdits(editor);
  auto parent = ResolveInsertParent(editor);
  if (!parent) {
    state_ = State::Idle;
    return;
  }
  beginSessionUndo(editor);

  const Transform2d docFromText = TextInsertionTransform(editor, *parent);
  const Transform2d textFromDoc = docFromText.inverse();
  const Vector2d originLocal = textFromDoc.transformPosition(originDoc);
  const auto boxLocal =
      boxDoc ? std::make_optional(textFromDoc.transformBox(*boxDoc)) : std::nullopt;
  svg::SVGDocument& document = editor.document().document();
  svg::SVGTextElement text = svg::SVGTextElement::Create(document);
  text.setAttribute("x", donner::detail::FormatNumberForSVG(originLocal.x));
  text.setAttribute("y", donner::detail::FormatNumberForSVG(originLocal.y));
  text.setAttribute("font-family", std::string(kDefaultFontFamily));
  text.setAttribute("font-size", donner::detail::FormatNumberForSVG(kDefaultFontSize));
  // Fill goes through the style attribute - the same channel the editor's
  // fill-color picker edits - rather than a presentation attribute. New text
  // inherits the current authoring foreground instead of resetting to black.
  const std::string& activeFill = editor.activePaintStyle().fill;
  text.setAttribute("style",
                    "fill: " + (activeFill.empty() ? std::string(kDefaultFill) : activeFill));
  if (boxLocal.has_value()) {
    text.setAttribute("data-donner-text-box-x",
                      donner::detail::FormatNumberForSVG(boxLocal->topLeft.x));
    text.setAttribute("data-donner-text-box-y",
                      donner::detail::FormatNumberForSVG(boxLocal->topLeft.y));
    text.setAttribute("data-donner-text-box-width",
                      donner::detail::FormatNumberForSVG(boxLocal->size().x));
    text.setAttribute("data-donner-text-box-height",
                      donner::detail::FormatNumberForSVG(boxLocal->size().y));
  }

  previousSelection_ = editor.selectedElements();
  sessionText_ = text;
  sessionEditor_ = &editor;
  createdBySession_ = true;
  documentFromText_ = docFromText;
  boxText_ = boxLocal;
  originText_ = originLocal;
  fontSize_ = kDefaultFontSize;
  content_.clear();
  characterStyles_.clear();
  baseStyle_ = 0;
  activeStyle_ = 0;
  cachedCharWidths_.clear();
  caretIndex_ = 0;
  selectionAnchorIndex_.reset();
  selectingText_ = false;
  state_ = State::Editing;
  pointFrameVisible_ = boxDoc.has_value();
  pointFrameFadeStart_.reset();
  pointFramePointerAnchorDoc_ = boxDoc.has_value() ? std::nullopt : std::make_optional(originDoc);
  resetCaretBlinkPhase();

  editor.applyMutation(EditorCommand::InsertTextCommand(*parent, text, ""));
  editor.setSelection(text);
  editor.flushFrame();
}

void TextTool::loadExistingTextContentAndStyles(const svg::SVGTextElement& text) {
  // Tool-authored soft wraps rejoin without a hard break; foreign tspans without
  // that marker become separate logical lines.
  content_.clear();
  characterStyles_.clear();
  baseStyle_ = StyleFromComputed(text, 0);
  bool sawTspan = false;
  for (std::optional<svg::SVGElement> child = text.firstChild(); child.has_value();
       child = child->nextSibling()) {
    if (child->type() != svg::ElementType::TSpan) {
      continue;
    }
    const bool softWrap = child->getAttribute("data-donner-soft-wrap").has_value();
    const bool sameLine = child->getAttribute("data-donner-same-line").has_value();
    if (sawTspan && !softWrap && !sameLine) {
      content_.push_back(U'\n');
      characterStyles_.push_back(baseStyle_);
    }
    const std::u32string spanContent =
        CodepointsFromUtf8(child->cast<svg::SVGTSpanElement>().textContent());
    content_ += spanContent;
    characterStyles_.insert(characterStyles_.end(), spanContent.size(),
                            StyleFromComputed(*child, baseStyle_));
    sawTspan = true;
  }
  if (!sawTspan) {
    content_ = CodepointsFromUtf8(text.textContent());
    characterStyles_.assign(content_.size(), baseStyle_);
  }
}

void TextTool::loadExistingTextGeometry(const svg::SVGTextElement& text) {
  fontSize_ = ParseNumericAttribute(text, "font-size").value_or(kDefaultFontSize);
  const std::optional<double> xAttr = ParseNumericAttribute(text, "x");
  const std::optional<double> yAttr = ParseNumericAttribute(text, "y");
  originText_ = Vector2d(xAttr.value_or(0.0), yAttr.value_or(0.0));
  if ((!xAttr.has_value() || !yAttr.has_value()) && text.getNumberOfChars() > 0) {
    const Vector2d firstPen = text.getStartPositionOfChar(0).value_or(Vector2d());
    originText_ = Vector2d(xAttr.value_or(firstPen.x), yAttr.value_or(firstPen.y));
  }
  boxText_.reset();
  const std::optional<double> boxWidth = ParseNumericAttribute(text, "data-donner-text-box-width");
  const std::optional<double> boxHeight =
      ParseNumericAttribute(text, "data-donner-text-box-height");
  if (boxWidth.has_value() && boxHeight.has_value()) {
    const Vector2d legacyTopLeft(originText_.x, originText_.y - fontSize_);
    const Vector2d topLeft(
        ParseNumericAttribute(text, "data-donner-text-box-x").value_or(legacyTopLeft.x),
        ParseNumericAttribute(text, "data-donner-text-box-y").value_or(legacyTopLeft.y));
    boxText_ = Box2d(topLeft, topLeft + Vector2d(*boxWidth, *boxHeight));
  }
}

void TextTool::beginEditingSessionForExisting(EditorApp& editor, const svg::SVGTextElement& text,
                                              const Vector2d& documentPoint) {
  applyWaitingEdits(editor);
  beginSessionUndo(editor);
  previousSelection_ = editor.selectedElements();
  sessionText_ = text;
  sessionEditor_ = &editor;
  createdBySession_ = false;
  // One write scope covers child text, attributes, transforms, and character geometry.
  text.withWriteAccess([this, &text, &editor](svg::DocumentWriteAccess&, EntityHandle) {
    documentFromText_ = text.elementFromWorld() * editor.focusedInstanceFromSource();
    loadExistingTextContentAndStyles(text);
    loadExistingTextGeometry(text);
  });

  dragBoxDoc_.reset();
  state_ = State::Editing;
  pointFrameVisible_ = boxText_.has_value() || !createdBySession_;
  pointFrameFadeStart_.reset();
  pointFramePointerAnchorDoc_ =
      boxText_.has_value() ? std::nullopt : std::make_optional(documentPoint);
  cachedCharWidths_ = boxText_.has_value() ? measureCharacterWidths(editor) : std::vector<double>{};
  caretIndex_ = caretIndexAtPoint(documentPoint).value_or(content_.size());
  updateActiveStyleFromCaret();
  selectionAnchorIndex_.reset();
  selectingText_ = false;
  resetCaretBlinkPhase();

  editor.setSelection(text);
  editor.flushFrame();
}

std::optional<svg::DonnerController::TextOccurrenceGeometry> TextTool::textOccurrenceGeometry()
    const {
  if (!sessionText_ || sessionEditor_ == nullptr || !sessionEditor_->focusedUse()) {
    return std::nullopt;
  }
  return svg::DonnerController(sessionEditor_->document().document())
      .textOccurrenceGeometry(sessionEditor_->focusedUse()->cast<svg::SVGGraphicsElement>(),
                              *sessionText_);
}

std::optional<std::size_t> TextTool::caretIndexAtPoint(const Vector2d& documentPoint,
                                                       bool clampToNearestLine) const {
  if (!sessionText_.has_value()) {
    return std::nullopt;
  }

  const Vector2d textPoint = documentFromText_.inverse().transformPosition(documentPoint);
  const std::vector<std::u32string> lines =
      BuildDisplayLines(content_, boxText_, cachedCharWidths_);
  const auto occurrence = textOccurrenceGeometry();
  return sessionText_->withWriteAccess(
      [&](svg::DocumentWriteAccess&, EntityHandle) -> std::optional<std::size_t> {
        const TextCaretLayout layout =
            MakeTextCaretLayout(occurrence, *sessionText_, content_, lines, originText_, fontSize_);
        const std::vector<CaretLine> caretLines = BuildCaretLines(layout);
        const CaretLine* nearestLine =
            FindNearestCaretLine(caretLines, textPoint, layout.verticalMetrics, clampToNearestLine);
        return nearestLine != nullptr
                   ? std::make_optional(NearestCaretInLine(*nearestLine, textPoint.x))
                   : std::nullopt;
      });
}

std::optional<Box2d> TextTool::sessionFrameLocal() const {
  if (!sessionText_.has_value()) {
    return std::nullopt;
  }
  if (boxText_.has_value()) {
    return boxText_;
  }

  // Point text: use the font em-box rather than glyph ink. Ascender and
  // descender extents then stay stable as the typed characters change.
  const Box2d emBoxLocal =
      sessionText_->withWriteAccess([this](svg::DocumentWriteAccess&, EntityHandle) {
        return sessionText_->objectBoundingBox();
      });
  if (emBoxLocal.isEmpty()) {
    return std::nullopt;
  }
  return emBoxLocal;
}

std::optional<Box2d> TextTool::visibleSessionFrameLocal() const {
  return visibleSessionFrameLocal(textOccurrenceGeometry());
}

std::optional<Box2d> TextTool::visibleSessionFrameLocal(
    const std::optional<svg::DonnerController::TextOccurrenceGeometry>& occurrence) const {
  if (occurrence) {
    if (const auto frame =
            TextOccurrenceFrameLocal(*sessionText_, *occurrence, documentFromText_)) {
      return frame;
    }
  }
  return sessionFrameLocal();
}

std::optional<Box2d> TextTool::interactiveSessionFrameLocal() const {
  if (state_ != State::Editing || !sessionText_.has_value() ||
      (!boxText_.has_value() && !pointFrameVisible_)) {
    return std::nullopt;
  }
  return visibleSessionFrameLocal();
}

SelectionTransformHandleIntent TextTool::frameHandleIntentAtFrame(const Vector2d& documentPoint,
                                                                  double pixelsPerDocUnit,
                                                                  bool includeRotate,
                                                                  const Box2d& frameLocal) const {
  const Vector2d localPoint = documentFromText_.inverse().transformPosition(documentPoint);
  const double docUnitsPerLocalUnit =
      documentFromText_.transformVector(Vector2d(1.0, 0.0)).length();
  const double pixelsPerLocalUnit = pixelsPerDocUnit * docUnitsPerLocalUnit;
  const std::array<Box2d, 1> bounds{frameLocal};
  return HitTestSelectionTransformHandles(std::span<const Box2d>(bounds), localPoint,
                                          pixelsPerLocalUnit, includeRotate);
}

SelectionTransformHandleIntent TextTool::frameHandleIntentAt(const Vector2d& documentPoint,
                                                             double pixelsPerDocUnit,
                                                             bool includeRotate) const {
  const std::optional<Box2d> frameLocal = interactiveSessionFrameLocal();
  if (!frameLocal.has_value()) {
    return {};
  }

  // Hit-test in the text's LOCAL space, where the frame is axis-aligned.
  // On a rotated frame this makes the handle zones (and the rotate ring)
  // track the oriented corners instead of the axis-aligned envelope, and it
  // keeps the returned corner identity in the frame's local space - which is
  // exactly the space the resize gesture operates in.
  return frameHandleIntentAtFrame(documentPoint, pixelsPerDocUnit, includeRotate, *frameLocal);
}

bool TextTool::beginFrameGestureAtPoint(const Vector2d& documentPoint, MouseModifiers modifiers) {
  const std::optional<Box2d> frameLocal = interactiveSessionFrameLocal();
  if (!frameLocal.has_value()) {
    return false;
  }
  const SelectionTransformHandleIntent intent = frameHandleIntentAtFrame(
      documentPoint, modifiers.pixelsPerDocUnit, /*includeRotate=*/!modifiers.shift, *frameLocal);
  if (intent.kind == SelectionTransformHandleKind::None) {
    return false;
  }

  frameStartLocal_ = *frameLocal;
  frameStartDocumentFromText_ = documentFromText_;
  frameCorner_ = intent.corner;
  if (intent.kind == SelectionTransformHandleKind::Resize) {
    frameGesture_ = FrameGesture::Resize;
  } else {
    frameGesture_ = FrameGesture::Rotate;
    // Pivot around the frame's center mapped through the text's transform -
    // for an already-rotated frame this is the oriented quad's center.
    rotateCenterDoc_ =
        documentFromText_.transformPosition((frameLocal->topLeft + frameLocal->bottomRight) * 0.5);
    rotateStartAngleRadians_ = AngleFromCenter(rotateCenterDoc_, documentPoint);
    rotateStartTransform_ = sessionText_->cast<svg::SVGGraphicsElement>().transform();
  }
  return true;
}

void TextTool::updateFrameGesture(EditorApp& editor, const Vector2d& documentPoint) {
  if (frameGesture_ == FrameGesture::None || !sessionText_.has_value()) {
    return;
  }

  if (frameGesture_ == FrameGesture::Rotate) {
    applyWaitingEdits(editor);
    const double angleDelta =
        AngleFromCenter(rotateCenterDoc_, documentPoint) - rotateStartAngleRadians_;
    const Transform2d documentFromStartDocument =
        TransformDocumentAroundPoint(rotateCenterDoc_, Transform2d::Rotate(angleDelta));
    Transform2d textTransform = rotateStartTransform_ * documentFromStartDocument;
    if (editor.focusedUse()) {
      const Transform2d documentFromParent =
          rotateStartTransform_.inverse() * frameStartDocumentFromText_;
      textTransform = rotateStartTransform_ * documentFromParent * documentFromStartDocument *
                      documentFromParent.inverse();
    }
    editor.applyMutation(EditorCommand::SetTransformCommand(*sessionText_, textTransform));
    editor.flushFrame();
    // The element transform changed under the session - refresh the local→
    // document mapping so caret math and subsequent frame hit-tests track
    // the rotated frame.
    documentFromText_ =
        sessionText_->withWriteAccess([this, &editor](svg::DocumentWriteAccess&, EntityHandle) {
          return sessionText_->elementFromWorld() * editor.focusedInstanceFromSource();
        });
    return;
  }

  // Frame resize: recompute a UI-thread preview in text-local space with the
  // opposite corner anchored. Glyphs never scale. DOM attributes and rewrap
  // are deferred to release so pointer moves do no text layout work.
  const Vector2d localPoint =
      frameStartDocumentFromText_.inverse().transformPosition(documentPoint);
  const Vector2d anchor = SelectionTransformCornerPoint(
      frameStartLocal_, OppositeSelectionTransformCorner(frameCorner_));
  const Vector2d startCorner = SelectionTransformCornerPoint(frameStartLocal_, frameCorner_);

  // Clamp the moving corner to its side of the anchor so the frame never
  // inverts or collapses.
  constexpr double kMinFrameExtent = 1.0;
  const double signX = startCorner.x >= anchor.x ? 1.0 : -1.0;
  const double signY = startCorner.y >= anchor.y ? 1.0 : -1.0;
  const double extentX = std::max(kMinFrameExtent, (localPoint.x - anchor.x) * signX);
  const double extentY = std::max(kMinFrameExtent, (localPoint.y - anchor.y) * signY);
  const Vector2d movingCorner = anchor + Vector2d(extentX * signX, extentY * signY);
  const Box2d newFrame(
      Vector2d(std::min(anchor.x, movingCorner.x), std::min(anchor.y, movingCorner.y)),
      Vector2d(std::max(anchor.x, movingCorner.x), std::max(anchor.y, movingCorner.y)));

  boxText_ = newFrame;
}

void TextTool::commitFrameResize(EditorApp& editor) {
  if (!sessionText_.has_value() || !boxText_.has_value()) {
    return;
  }

  applyWaitingEdits(editor);
  const Box2d newFrame = *boxText_;
  editor.applyMutation(EditorCommand::SetAttributeCommand(
      *sessionText_, "x", donner::detail::FormatNumberForSVG(originText_.x)));
  editor.applyMutation(EditorCommand::SetAttributeCommand(
      *sessionText_, "y", donner::detail::FormatNumberForSVG(originText_.y)));
  editor.applyMutation(
      EditorCommand::SetAttributeCommand(*sessionText_, "data-donner-text-box-x",
                                         donner::detail::FormatNumberForSVG(newFrame.topLeft.x)));
  editor.applyMutation(
      EditorCommand::SetAttributeCommand(*sessionText_, "data-donner-text-box-y",
                                         donner::detail::FormatNumberForSVG(newFrame.topLeft.y)));
  editor.applyMutation(
      EditorCommand::SetAttributeCommand(*sessionText_, "data-donner-text-box-width",
                                         donner::detail::FormatNumberForSVG(newFrame.size().x)));
  editor.applyMutation(
      EditorCommand::SetAttributeCommand(*sessionText_, "data-donner-text-box-height",
                                         donner::detail::FormatNumberForSVG(newFrame.size().y)));
  syncContentToDom(editor);
}

void TextTool::insertCodepoint(EditorApp& editor, char32_t codepoint) {
  const std::array<char32_t, 1> codepoints{codepoint};
  insertCodepoints(editor, codepoints);
}

void TextTool::insertCodepoints(EditorApp& editor, std::span<const char32_t> codepoints) {
  if (state_ != State::Editing || codepoints.empty()) {
    return;
  }

  std::u32string inserted;
  inserted.reserve(codepoints.size());
  for (const char32_t codepoint : codepoints) {
    if (IsInsertableCodepoint(codepoint)) {
      inserted.push_back(codepoint);
    }
  }
  if (inserted.empty()) {
    return;
  }

  deleteSelection();
  content_.insert(content_.begin() + static_cast<std::ptrdiff_t>(caretIndex_), inserted.begin(),
                  inserted.end());
  characterStyles_.insert(characterStyles_.begin() + static_cast<std::ptrdiff_t>(caretIndex_),
                          inserted.size(), activeStyle_);
  caretIndex_ += inserted.size();
  resetCaretBlinkPhase();
  hidePointFrameAfterTyping();
  syncContentToDom(editor);
}

void TextTool::insertNewline(EditorApp& editor) {
  if (state_ != State::Editing) {
    return;
  }
  deleteSelection();
  content_.insert(content_.begin() + static_cast<std::ptrdiff_t>(caretIndex_), U'\n');
  characterStyles_.insert(characterStyles_.begin() + static_cast<std::ptrdiff_t>(caretIndex_),
                          activeStyle_);
  ++caretIndex_;
  resetCaretBlinkPhase();
  hidePointFrameAfterTyping();
  syncContentToDom(editor);
}

void TextTool::backspace(EditorApp& editor) {
  if (state_ != State::Editing) {
    return;
  }
  if (deleteSelection()) {
    resetCaretBlinkPhase();
    hidePointFrameAfterTyping();
    syncContentToDom(editor);
    return;
  }
  if (caretIndex_ == 0) {
    return;
  }
  content_.erase(content_.begin() + static_cast<std::ptrdiff_t>(caretIndex_) - 1);
  characterStyles_.erase(characterStyles_.begin() + static_cast<std::ptrdiff_t>(caretIndex_) - 1);
  --caretIndex_;
  updateActiveStyleFromCaret();
  resetCaretBlinkPhase();
  hidePointFrameAfterTyping();
  syncContentToDom(editor);
}

void TextTool::deleteForward(EditorApp& editor) {
  if (state_ != State::Editing) {
    return;
  }
  if (deleteSelection()) {
    resetCaretBlinkPhase();
    hidePointFrameAfterTyping();
    syncContentToDom(editor);
    return;
  }
  if (caretIndex_ >= content_.size()) {
    return;
  }
  content_.erase(content_.begin() + static_cast<std::ptrdiff_t>(caretIndex_));
  characterStyles_.erase(characterStyles_.begin() + static_cast<std::ptrdiff_t>(caretIndex_));
  resetCaretBlinkPhase();
  hidePointFrameAfterTyping();
  syncContentToDom(editor);
}

void TextTool::moveCaret(EditorApp& editor, CaretMove move, bool extendSelection) {
  if (state_ != State::Editing) {
    return;
  }

  if (extendSelection) {
    if (!selectionAnchorIndex_.has_value()) {
      selectionAnchorIndex_ = caretIndex_;
    }
  } else if (const std::optional<SelectionRange> selection = selectionRange();
             selection.has_value() && (move == CaretMove::Left || move == CaretMove::Right ||
                                       move == CaretMove::Up || move == CaretMove::Down)) {
    caretIndex_ =
        (move == CaretMove::Left || move == CaretMove::Up) ? selection->start : selection->end;
    selectionAnchorIndex_.reset();
    updateActiveStyleFromCaret();
    resetCaretBlinkPhase();
    return;
  } else {
    selectionAnchorIndex_.reset();
  }

  const std::vector<std::u32string> lines = displayLines(editor);
  const auto [line, column] = caretLineColumn(lines);

  switch (move) {
    case CaretMove::Left:
      if (caretIndex_ > 0) {
        --caretIndex_;
      }
      break;
    case CaretMove::Right:
      if (caretIndex_ < content_.size()) {
        ++caretIndex_;
      }
      break;
    case CaretMove::LineStart: caretIndex_ -= column; break;
    case CaretMove::LineEnd: {
      caretIndex_ += VisibleLength(lines[line]) - column;
      break;
    }
    case CaretMove::Up:
    case CaretMove::Down: {
      const std::size_t targetLine = move == CaretMove::Up ? (line > 0 ? line - 1u : 0u)
                                                           : std::min(line + 1u, lines.size() - 1u);
      if (targetLine == line) {
        break;
      }
      std::size_t index = 0;
      for (std::size_t i = 0; i < targetLine; ++i) {
        index += lines[i].size();
      }
      caretIndex_ = index + std::min(column, VisibleLength(lines[targetLine]));
      break;
    }
  }
  if (selectionAnchorIndex_ == caretIndex_) {
    selectionAnchorIndex_.reset();
  }
  updateActiveStyleFromCaret();
  resetCaretBlinkPhase();
}

void TextTool::selectAll() {
  if (state_ != State::Editing) {
    return;
  }
  selectionAnchorIndex_ = 0u;
  caretIndex_ = content_.size();
  selectingText_ = false;
  if (content_.empty()) {
    selectionAnchorIndex_.reset();
  }
  resetCaretBlinkPhase();
}

std::optional<TextTool::SelectionRange> TextTool::selectionRange() const {
  if (!selectionAnchorIndex_.has_value() || *selectionAnchorIndex_ == caretIndex_) {
    return std::nullopt;
  }
  return SelectionRange{
      .start = std::min(*selectionAnchorIndex_, caretIndex_),
      .end = std::max(*selectionAnchorIndex_, caretIndex_),
  };
}

bool TextTool::deleteSelection() {
  const std::optional<SelectionRange> selection = selectionRange();
  if (!selection.has_value()) {
    return false;
  }
  content_.erase(content_.begin() + static_cast<std::ptrdiff_t>(selection->start),
                 content_.begin() + static_cast<std::ptrdiff_t>(selection->end));
  characterStyles_.erase(characterStyles_.begin() + static_cast<std::ptrdiff_t>(selection->start),
                         characterStyles_.begin() + static_cast<std::ptrdiff_t>(selection->end));
  caretIndex_ = selection->start;
  selectionAnchorIndex_.reset();
  selectingText_ = false;
  return true;
}

void TextTool::toggleBold(EditorApp& editor) {
  toggleStyle(editor, kBold);
}

void TextTool::toggleItalic(EditorApp& editor) {
  toggleStyle(editor, kItalic);
}

void TextTool::toggleUnderline(EditorApp& editor) {
  toggleStyle(editor, kUnderline);
}

TextTool::ActiveStyle TextTool::activeStyle() const {
  return {.bold = (activeStyle_ & kBold) != 0,
          .italic = (activeStyle_ & kItalic) != 0,
          .underline = (activeStyle_ & kUnderline) != 0};
}

void TextTool::updateActiveStyleFromCaret() {
  if (caretIndex_ > 0 && caretIndex_ - 1u < characterStyles_.size()) {
    activeStyle_ = characterStyles_[caretIndex_ - 1u];
  } else if (!characterStyles_.empty()) {
    activeStyle_ = characterStyles_.front();
  } else {
    activeStyle_ = baseStyle_;
  }
}

void TextTool::clearInheritedUnderline(EditorApp& editor) {
  applyWaitingEdits(editor);
  const svg::TextDecoration decoration =
      sessionText_->getComputedStyle().textDecoration.get().value();
  std::string remaining;
  if (svg::hasFlag(decoration, svg::TextDecoration::Overline)) {
    remaining = "overline";
  }
  if (svg::hasFlag(decoration, svg::TextDecoration::LineThrough)) {
    if (!remaining.empty()) {
      remaining += ' ';
    }
    remaining += "line-through";
  }
  if (remaining.empty()) {
    remaining = "none";
  }
  const auto existingStyle = sessionText_->getAttribute("style");
  std::string inlineStyle =
      existingStyle.has_value() ? std::string(std::string_view(*existingStyle)) : std::string();
  if (!inlineStyle.empty() && inlineStyle.back() != ';') {
    inlineStyle += ';';
  }
  inlineStyle += "text-decoration: " + remaining + " !important";
  editor.applyMutation(EditorCommand::SetAttributeCommand(*sessionText_, "style", inlineStyle));
  editor.flushFrame();
  baseStyle_ &= ~kUnderline;
}

void TextTool::toggleStyle(EditorApp& editor, unsigned char bit) {
  if (state_ != State::Editing || !sessionText_.has_value()) {
    return;
  }
  if (const std::optional<SelectionRange> range = selectionRange()) {
    const bool allEnabled =
        std::all_of(characterStyles_.begin() + range->start, characterStyles_.begin() + range->end,
                    [bit](unsigned char style) { return (style & bit) != 0; });
    if (bit == kUnderline && allEnabled && (baseStyle_ & kUnderline) != 0) {
      clearInheritedUnderline(editor);
    }
    for (std::size_t i = range->start; i < range->end; ++i) {
      characterStyles_[i] = allEnabled ? characterStyles_[i] & ~bit : characterStyles_[i] | bit;
    }
    activeStyle_ = characterStyles_[range->start];
    syncContentToDom(editor);
  } else {
    activeStyle_ ^= bit;
  }
}

bool TextTool::commit(EditorApp& editor) {
  if (state_ != State::Editing) {
    if (state_ == State::DraggingBox) {
      state_ = State::Idle;
      dragBoxDoc_.reset();
    }
    return false;
  }

  finishSession(editor);
  cancel();
  return true;
}

void TextTool::finishSession(EditorApp& editor) {
  if (!sessionText_.has_value()) {
    return;
  }
  if (!content_.empty()) {
    if (sessionStart_.has_value()) {
      editor.recordUndoStep(createdBySession_ ? "Insert text" : "Edit text", *sessionStart_);
      editor.flushFrame();
    }
    return;
  }

  applyWaitingEdits(editor);
  editor.applyMutation(EditorCommand::DeleteElementCommand(*sessionText_));
  if (!createdBySession_) {
    editor.clearSelection();
    if (sessionStart_.has_value()) {
      editor.recordUndoStep("Delete text", *sessionStart_);
    }
  } else {
    editor.recordRestOfDividedUndoStep("Delete text", sessionStart_);
    if (previousSelection_.empty()) {
      editor.clearSelection();
    } else {
      editor.setSelection(previousSelection_);
    }
  }
  editor.flushFrame();
}

void TextTool::cancel() {
  state_ = State::Idle;
  frameGesture_ = FrameGesture::None;
  sessionText_.reset();
  sessionEditor_ = nullptr;
  createdBySession_ = true;
  documentFromText_ = Transform2d();
  boxText_.reset();
  dragBoxDoc_.reset();
  pendingDoubleClick_ = false;
  content_.clear();
  characterStyles_.clear();
  baseStyle_ = 0;
  activeStyle_ = 0;
  cachedCharWidths_.clear();
  caretIndex_ = 0;
  selectionAnchorIndex_.reset();
  selectingText_ = false;
  sessionStart_.reset();
  previousSelection_.clear();
  pointFrameVisible_ = false;
  pointFrameFadeStart_.reset();
  pointFramePointerAnchorDoc_.reset();
}

void TextTool::applyStyleRunAttributes(svg::SVGTSpanElement& tspan, unsigned char style) const {
  std::string inlineStyle;
  if ((style & kBold) != (baseStyle_ & kBold)) {
    const std::string_view value = style & kBold ? "bold" : "normal";
    tspan.setAttribute("font-weight", value);
    inlineStyle += "font-weight: " + std::string(value) + ";";
  }
  if ((style & kItalic) != (baseStyle_ & kItalic)) {
    const std::string_view value = style & kItalic ? "italic" : "normal";
    tspan.setAttribute("font-style", value);
    inlineStyle += "font-style: " + std::string(value) + ";";
  }
  if ((style & kUnderline) != (baseStyle_ & kUnderline)) {
    const std::string_view value = style & kUnderline ? "underline" : "none";
    tspan.setAttribute("text-decoration", value);
    inlineStyle += "text-decoration: " + std::string(value) + ";";
  }
  if (!inlineStyle.empty()) {
    tspan.setAttribute("style", inlineStyle);
  }
}

void TextTool::appendStyleRun(EditorApp& editor, svg::SVGDocument& document,
                              const std::vector<std::u32string>& lines, std::size_t lineIndex,
                              const std::u32string& visible, std::size_t runStart,
                              std::size_t runEnd, unsigned char style, double lineHeight) {
  svg::SVGTSpanElement tspan = svg::SVGTSpanElement::Create(document);
  if (runStart == 0u) {
    if (lines.size() > 1u) {
      tspan.setAttribute("x", donner::detail::FormatNumberForSVG(originText_.x));
    }
    if (lineIndex > 0u) {
      tspan.setAttribute("dy", donner::detail::FormatNumberForSVG(lineHeight));
      if (!EndsWithHardBreak(lines[lineIndex - 1u])) {
        tspan.setAttribute("data-donner-soft-wrap", "true");
      }
    }
  } else {
    tspan.setAttribute("data-donner-same-line", "true");
  }
  applyStyleRunAttributes(tspan, style);
  editor.applyMutation(EditorCommand::InsertTextCommand(
      *sessionText_, tspan, Utf8FromCodepoints(visible.substr(runStart, runEnd - runStart))));
}

void TextTool::appendStyledLine(EditorApp& editor, svg::SVGDocument& document,
                                const std::vector<std::u32string>& lines, std::size_t lineIndex,
                                std::size_t logicalOffset, double lineHeight) {
  const std::u32string& line = lines[lineIndex];
  const std::u32string visible = StripHardBreak(line);
  std::size_t runStart = 0;
  do {
    const unsigned char style = logicalOffset + runStart < characterStyles_.size()
                                    ? characterStyles_[logicalOffset + runStart]
                                    : baseStyle_;
    std::size_t runEnd = runStart + 1u;
    while (runEnd < visible.size() && characterStyles_[logicalOffset + runEnd] == style) {
      ++runEnd;
    }
    appendStyleRun(editor, document, lines, lineIndex, visible, runStart, runEnd, style,
                   lineHeight);
    runStart = runEnd;
  } while (runStart < visible.size());
}

void TextTool::rebuildDomFromLines(EditorApp& editor, const std::vector<std::u32string>& lines) {
  // Remove existing children; SetTextContent handles bare text.
  std::vector<svg::SVGElement> children;
  sessionText_->withReadAccess([this, &children](svg::DocumentReadAccess&, EntityHandle) {
    for (std::optional<svg::SVGElement> child = sessionText_->firstChild(); child.has_value();
         child = child->nextSibling()) {
      children.push_back(*child);
    }
  });
  for (const svg::SVGElement& child : children) {
    editor.applyMutation(EditorCommand::DeleteElementCommand(child));
  }

  const bool hasStyleRuns =
      std::any_of(characterStyles_.begin(), characterStyles_.end(),
                  [this](unsigned char style) { return style != baseStyle_; });
  if (lines.size() <= 1u && !hasStyleRuns) {
    const std::u32string visible = lines.empty() ? std::u32string() : StripHardBreak(lines[0]);
    editor.applyMutation(
        EditorCommand::SetTextContentCommand(*sessionText_, Utf8FromCodepoints(visible)));
  } else {
    editor.applyMutation(EditorCommand::SetTextContentCommand(*sessionText_, ""));
    svg::SVGDocument& document = editor.document().document();
    const double lineHeight = fontSize_ * kLineHeightFactor;
    std::size_t logicalOffset = 0;
    for (std::size_t index = 0; index < lines.size(); ++index) {
      appendStyledLine(editor, document, lines, index, logicalOffset, lineHeight);
      logicalOffset += lines[index].size();
    }
  }
  editor.flushFrame();
}

void TextTool::syncContentToDom(EditorApp& editor) {
  if (!sessionText_.has_value()) {
    return;
  }
  applyWaitingEdits(editor);
  // INVARIANT: The DOM gets each line as an element of its own, without the character that ends it.
  // So the content must hold a '\n' there, which counts as no character of the DOM.
  std::replace_if(content_.begin(), content_.end(), IsHardBreak, U'\n');
  const std::vector<std::u32string> lines = displayLines(editor);
  rebuildDomFromLines(editor, lines);
  if (!boxText_.has_value()) {
    cachedCharWidths_.clear();
    return;
  }
  cachedCharWidths_ = measureCharacterWidths(editor);
  const std::vector<std::u32string> rewrapped = displayLines(editor);
  if (rewrapped != lines) {
    rebuildDomFromLines(editor, rewrapped);
    cachedCharWidths_ = measureCharacterWidths(editor);
  }
}

std::vector<std::u32string> TextTool::displayLines(EditorApp& editor) const {
  (void)editor;
  return BuildDisplayLines(content_, boxText_, cachedCharWidths_);
}

std::vector<double> TextTool::measureCharacterWidths(EditorApp& editor) const {
  (void)editor;
  if (!sessionText_.has_value()) {
    return {};
  }

  return sessionText_->withWriteAccess([this](svg::DocumentWriteAccess&,
                                              EntityHandle) -> std::vector<double> {
    std::vector<double> widths;
    const long count = sessionText_->getNumberOfChars();
    widths.reserve(static_cast<std::size_t>(std::max(0L, count)));
    for (long i = 0; i < count; ++i) {
      const Vector2d start =
          sessionText_->getStartPositionOfChar(static_cast<std::size_t>(i)).value_or(Vector2d());
      const Vector2d end =
          sessionText_->getEndPositionOfChar(static_cast<std::size_t>(i)).value_or(Vector2d());
      widths.push_back(std::abs(end.x - start.x));
    }
    return widths;
  });
}

std::pair<std::size_t, std::size_t> TextTool::caretLineColumn(
    const std::vector<std::u32string>& lines) const {
  return CaretLineColumnForIndex(lines, caretIndex_);
}

void TextTool::applyWaitingEdits(EditorApp& editor) {
  if (editor.hasWaitingUndoSteps()) {
    editor.flushFrame();
  }
}

void TextTool::beginSessionUndo(EditorApp& editor) {
  if (sessionStart_.has_value()) {
    return;
  }
  if (editor.document().hasSourceView()) {
    sessionStart_ = editor.startUndoStep();
  }
}

std::optional<TextTool::DragPreviewChrome> TextTool::dragPreviewChrome() const {
  if (state_ != State::DraggingBox || !dragBoxDoc_.has_value()) {
    return std::nullopt;
  }

  const Box2d& box = *dragBoxDoc_;
  // Mirror the creation rule from onMouseUp: the first baseline sits one
  // default font size below the box top. While the drag is still shallower
  // than that, clamp the baseline (and the I-beam that hangs off it) into
  // the box so the preview never pokes outside the frame.
  const double baselineY = std::min(box.topLeft.y + kDefaultFontSize, box.bottomRight.y);
  // Inset the baseline and I-beam slightly so they read as content guides,
  // not part of the frame.
  const double inset = std::min(kDefaultFontSize * 0.15, box.size().x * 0.25);

  DragPreviewChrome preview;
  preview.boxDoc = box;
  preview.baselineStartDoc = Vector2d(box.topLeft.x + inset, baselineY);
  preview.baselineEndDoc = Vector2d(box.bottomRight.x - inset, baselineY);

  const double ibeamX = box.topLeft.x + inset;
  const double ibeamTop = std::max(baselineY - kDefaultFontSize * 0.9, box.topLeft.y);
  const double ibeamBottom = std::min(baselineY + kDefaultFontSize * 0.25, box.bottomRight.y);
  preview.ibeamTopDoc = Vector2d(ibeamX, ibeamTop);
  preview.ibeamBottomDoc = Vector2d(ibeamX, ibeamBottom);
  return preview;
}

bool TextTool::CaretBlinkVisibleAtPhase(double secondsSincePhaseReset) {
  if (secondsSincePhaseReset <= 0.0) {
    return true;
  }
  const double phase = std::fmod(secondsSincePhaseReset, 2.0 * kCaretBlinkHalfPeriodSeconds);
  return phase < kCaretBlinkHalfPeriodSeconds;
}

double TextTool::SecondsUntilCaretBlinkFlip(double secondsSincePhaseReset) {
  if (secondsSincePhaseReset <= 0.0) {
    return kCaretBlinkHalfPeriodSeconds;
  }
  const double phase = std::fmod(secondsSincePhaseReset, kCaretBlinkHalfPeriodSeconds);
  const double untilFlip = kCaretBlinkHalfPeriodSeconds - phase;
  return untilFlip > 0.0 ? untilFlip : kCaretBlinkHalfPeriodSeconds;
}

bool TextTool::caretBlinkVisible() const {
  if (state_ != State::Editing) {
    return true;
  }
  const double elapsed =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - caretBlinkPhaseStart_)
          .count();
  return CaretBlinkVisibleAtPhase(elapsed);
}

std::optional<float> TextTool::nextCaretBlinkWakeSeconds() const {
  if (state_ != State::Editing) {
    return std::nullopt;
  }
  const double elapsed =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - caretBlinkPhaseStart_)
          .count();
  return static_cast<float>(SecondsUntilCaretBlinkFlip(elapsed));
}

void TextTool::notifyPointerMoved(const Vector2d& documentPoint) {
  if (state_ != State::Editing || boxText_.has_value()) {
    return;
  }
  if (pointFramePointerAnchorDoc_.has_value() &&
      (documentPoint - *pointFramePointerAnchorDoc_).lengthSquared() <= 1e-12) {
    return;
  }
  pointFramePointerAnchorDoc_ = documentPoint;
  pointFrameVisible_ = true;
  pointFrameFadeStart_.reset();
}

void TextTool::hidePointFrameAfterTyping() {
  if (boxText_.has_value() || !pointFrameVisible_) {
    return;
  }
  pointFrameVisible_ = false;
  pointFrameFadeStart_ = std::chrono::steady_clock::now();
}

float TextTool::pointFrameOpacity() const {
  if (boxText_.has_value() || pointFrameVisible_) {
    return 1.0f;
  }
  if (!pointFrameFadeStart_.has_value()) {
    return 0.0f;
  }
  const double elapsed =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - *pointFrameFadeStart_)
          .count();
  return static_cast<float>(std::clamp(1.0 - elapsed / kPointFrameFadeSeconds, 0.0, 1.0));
}

std::optional<float> TextTool::nextPointFrameFadeWakeSeconds() const {
  if (state_ != State::Editing || !pointFrameFadeStart_.has_value()) {
    return std::nullopt;
  }
  const double elapsed =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - *pointFrameFadeStart_)
          .count();
  const double remaining = kPointFrameFadeSeconds - elapsed;
  if (remaining <= 0.0) {
    return std::nullopt;
  }
  constexpr float kAnimationFrameSeconds = 1.0f / 60.0f;
  return std::min(kAnimationFrameSeconds, static_cast<float>(remaining));
}

std::optional<svg::DocumentWriteAccess> TextTool::tryEditingAccess(EditorApp& editor) const {
  if (state_ != State::Editing || !sessionText_.has_value()) {
    return std::nullopt;
  }
  return editor.document().document().tryWriteAccess();
}

std::optional<TextTool::EditingChrome> TextTool::editingChrome(EditorApp& editor) const {
  const auto access = tryEditingAccess(editor);
  if (!access.has_value()) {
    return std::nullopt;
  }
  const std::vector<std::u32string> lines =
      BuildDisplayLines(content_, boxText_, cachedCharWidths_);
  const auto occurrence = textOccurrenceGeometry();
  const TextCaretLayout layout =
      MakeTextCaretLayout(occurrence, *sessionText_, content_, lines, originText_, fontSize_);
  const CaretPlacement caret = CaretPlacementAtIndex(layout, caretIndex_);

  EditingChrome chrome;
  chrome.caretTopDoc = documentFromText_.transformPosition(Vector2d(caret.x, caret.top));
  chrome.caretBottomDoc = documentFromText_.transformPosition(Vector2d(caret.x, caret.bottom));
  const float frameOpacity = pointFrameOpacity();
  const std::optional<Box2d> frameLocal = visibleSessionFrameLocal(occurrence);
  if (frameLocal.has_value()) {
    chrome.frameCornersDoc = FrameCornersDoc(documentFromText_, *frameLocal);
    chrome.frameOpacity = frameOpacity;
  }
  if (const std::optional<SelectionRange> selection = selectionRange(); selection.has_value()) {
    const std::vector<Box2d> selectedLineExtents = BuildSelectedLineExtents(layout, *selection);
    chrome.selectionQuadsDoc.reserve(selectedLineExtents.size());
    for (const Box2d& extent : selectedLineExtents) {
      chrome.selectionQuadsDoc.push_back(FrameCornersDoc(documentFromText_, extent));
    }
  }
  chrome.sourceIdentity =
      PresentationIdentity{.documentGeneration = editor.document().documentGeneration(),
                           .documentRevision = editor.document().document().handle()->revision(),
                           .version = editor.document().currentFrameVersion(),
                           .geometryRevision = editor.document().nonTransformRevision(),
                           .fontResourceRevision = editor.document().fontResourceRevision()};
  chrome.canvasSize = editor.document().document().canvasSize();
  chrome.subject = sessionText_->entity();
  return chrome;
}

}  // namespace donner::editor
