#include "donner/svg/text/SoftWrapOpportunities.h"

#include <algorithm>
#include <string>
#include <string_view>

#include "donner/base/Utf8.h"
#include "donner/svg/text/GraphemeBreak.h"
#include "donner/svg/text/LineBreak.h"
#include "donner/svg/text/TextTransform.h"

namespace donner::svg {

namespace {

using TextSpan = components::ComputedTextComponent::TextSpan;

/// Source position of one codepoint of a paragraph.
struct SourcePosition {
  std::size_t span = 0;
  std::uint32_t byte = 0;
};

/// The text between two paths, in logical order.
struct Paragraph {
  std::u32string text;
  std::vector<SourcePosition> positions;

  void append(const TextSpan& span, std::size_t spanIndex) {
    const std::string_view source(span.text.data() + span.start, span.end - span.start);
    const bool fullWidth = span.textTransform == TextTransform::FullWidth;
    const bool keepsSpaces = span.preservesSpaces || PreservesSpaces(span.whiteSpace);
    for (std::size_t byte = 0; byte < source.size();) {
      const auto [codepoint, length] = Utf8::NextCodepoint(source.substr(byte));
      text.push_back(fullWidth ? text_transform::FullWidthCodepoint(codepoint, keepsSpaces)
                               : codepoint);
      positions.push_back({spanIndex, static_cast<std::uint32_t>(byte)});
      byte += static_cast<std::size_t>(length);
    }
  }
};

}  // namespace

SoftWrapOpportunities::SoftWrapOpportunities(const components::ComputedTextComponent& text)
    : offsetsBySpan_(text.spans.size()) {
  Paragraph paragraph;
  const auto finishParagraph = [this, &paragraph] {
    const std::vector<bool> opportunities = LineBreakOpportunities(paragraph.text);
    GraphemeBreaker units;
    for (std::size_t index = 0; index < paragraph.text.size(); ++index) {
      const bool startsUnit = units.breakBefore(paragraph.text[index]);
      if (startsUnit && opportunities[index]) {
        const SourcePosition& position = paragraph.positions[index];
        offsetsBySpan_[position.span].push_back(position.byte);
      }
    }
    paragraph = Paragraph();
  };
  for (std::size_t index = 0; index < text.spans.size(); ++index) {
    const TextSpan& span = text.spans[index];
    if (span.hidden || span.textPathFailed) {
      continue;
    }
    if (span.pathSpline) {
      finishParagraph();
      continue;
    }
    paragraph.append(span, index);
  }
  finishParagraph();
}

bool SoftWrapOpportunities::allowsBreakBefore(std::size_t span, std::size_t byte) const {
  return span < offsetsBySpan_.size() &&
         std::binary_search(offsetsBySpan_[span].begin(), offsetsBySpan_[span].end(), byte);
}

}  // namespace donner::svg
