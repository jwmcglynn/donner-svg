#include "donner/svg/text/AutoWrapPositions.h"

#include <algorithm>
#include <cstddef>
#include <string_view>

#include "donner/base/Utf8.h"
#include "donner/svg/text/BidiControl.h"

namespace donner::svg {

namespace {

using TextSpan = components::ComputedTextComponent::TextSpan;
using PositionList = SmallVector<std::optional<Lengthd>, 1>;
using OwnerList = SmallVector<Entity, 1>;

/// Whether \p span renders a character that owns a position list index.
bool HasPositionedCharacter(const TextSpan& span) {
  if (span.hidden || span.textPathFailed) {
    return false;
  }
  std::string_view text(span.text.data() + span.start, span.end - span.start);
  while (!text.empty()) {
    const auto [codepoint, bytes] = Utf8::NextCodepointLenient(text);
    if (!IsBidiControlCodepoint(codepoint)) {
      return true;
    }
    text.remove_prefix(static_cast<std::size_t>(bytes));
  }
  return false;
}

/// Whether \p values positions a character at or after index \p kept.
bool HasPositionFrom(const PositionList& values, std::size_t kept) {
  return values.size() > kept &&
         std::any_of(values.begin() + static_cast<std::ptrdiff_t>(kept), values.end(),
                     [](const std::optional<Lengthd>& value) { return value.has_value(); });
}

void KeepPositions(PositionList& values, OwnerList& owners, std::size_t kept) {
  values.resize(std::min(values.size(), kept));
  owners.resize(std::min(owners.size(), kept));
}

/// Whether \p span carries positioning beyond the \p keptAbsolute leading `x` and `y` values.
bool HasIgnoredPositions(const TextSpan& span, std::size_t keptAbsolute) {
  return HasPositionFrom(span.xList, keptAbsolute) || HasPositionFrom(span.yList, keptAbsolute) ||
         HasPositionFrom(span.dxList, 0) || HasPositionFrom(span.dyList, 0) ||
         !span.rotateList.empty() || (keptAbsolute == 0 && span.startsNewChunk);
}

void DropIgnoredPositions(TextSpan& span, std::size_t keptAbsolute) {
  KeepPositions(span.xList, span.xListOwners, keptAbsolute);
  KeepPositions(span.yList, span.yListOwners, keptAbsolute);
  KeepPositions(span.dxList, span.dxListOwners, 0);
  KeepPositions(span.dyList, span.dyListOwners, 0);
  span.rotateList.clear();
  if (keptAbsolute == 0) {
    span.startsNewChunk = false;
  }
}

}  // namespace

std::optional<components::ComputedTextComponent> WithoutIgnoredPositions(
    const components::ComputedTextComponent& text) {
  std::optional<components::ComputedTextComponent> result;
  bool beforeInitialPosition = true;
  for (std::size_t index = 0; index < text.spans.size(); ++index) {
    const TextSpan& span = text.spans[index];
    if (beforeInitialPosition && !HasPositionedCharacter(span)) {
      continue;
    }
    const std::size_t keptAbsolute = beforeInitialPosition ? 1 : 0;
    beforeInitialPosition = false;
    if (span.pathSpline || !HasIgnoredPositions(span, keptAbsolute)) {
      continue;
    }
    if (!result) {
      result = text;
    }
    DropIgnoredPositions(result->spans[index], keptAbsolute);
  }
  return result;
}

}  // namespace donner::svg
