#pragma once
/// @file
/// Estimates of the memory that a copy of laid-out text input needs, for limits on such copies.

#include <cstddef>
#include <limits>
#include <memory>
#include <optional>

#include "donner/base/EcsRegistry.h"
#include "donner/base/Length.h"
#include "donner/svg/components/text/ComputedTextComponent.h"

namespace donner::svg::components {

/// \p lhs + \p rhs, or the largest value if that overflows.
inline std::size_t SaturatingAddCopyBytes(std::size_t lhs, std::size_t rhs) {
  return lhs > std::numeric_limits<std::size_t>::max() - rhs
             ? std::numeric_limits<std::size_t>::max()
             : lhs + rhs;
}

/// \p count * \p elemSize, or the largest value if that overflows.
inline std::size_t SaturatingMulCopyBytes(std::size_t count, std::size_t elemSize) {
  if (elemSize == 0 || count <= std::numeric_limits<std::size_t>::max() / elemSize) {
    return count * elemSize;
  }
  return std::numeric_limits<std::size_t>::max();
}

/// Bytes of the per-character lists of \p span.
inline std::size_t EstimateTextSpanPositionBytes(const ComputedTextComponent::TextSpan& span) {
  const std::size_t lengthCount =
      SaturatingAddCopyBytes(SaturatingAddCopyBytes(span.xList.size(), span.yList.size()),
                             SaturatingAddCopyBytes(span.dxList.size(), span.dyList.size()));
  const std::size_t ownerCount = SaturatingAddCopyBytes(
      SaturatingAddCopyBytes(span.xListOwners.size(), span.yListOwners.size()),
      SaturatingAddCopyBytes(span.dxListOwners.size(), span.dyListOwners.size()));
  std::size_t bytes = SaturatingMulCopyBytes(lengthCount, sizeof(std::optional<Lengthd>));
  bytes = SaturatingAddCopyBytes(bytes, SaturatingMulCopyBytes(ownerCount, sizeof(Entity)));
  return SaturatingAddCopyBytes(bytes,
                                SaturatingMulCopyBytes(span.rotateList.size(), sizeof(double)));
}

/// Bytes that a copy of \p span allocates outside the span itself.
inline std::size_t EstimateTextSpanCopyBytes(const ComputedTextComponent::TextSpan& span) {
  using TextSpan = ComputedTextComponent::TextSpan;
  std::size_t bytes = EstimateTextSpanPositionBytes(span);
  if (span.pathSpline) {
    bytes = SaturatingAddCopyBytes(
        bytes, span.pathSpline->retainedBytes().value_or(std::numeric_limits<std::size_t>::max()));
  }
  bytes = SaturatingAddCopyBytes(bytes, span.fontVariationSettings.dynamicBytes());
  bytes = SaturatingAddCopyBytes(bytes, SaturatingMulCopyBytes(span.ancestorBaselineShifts.size(),
                                                               sizeof(TextSpan::AncestorShift)));
  return SaturatingAddCopyBytes(
      bytes, SaturatingMulCopyBytes(span.bidiEmbeddings.size(), sizeof(TextSpan::BidiEmbedding)));
}

/// Bytes that a copy of \p text needs, with everything that its spans own. Data behind a shared
/// pointer is not copied and does not count, except \ref ComputedTextComponent::firstLineRootBox,
/// which each copy resolves for itself.
inline std::size_t EstimateComputedTextCopyBytes(const ComputedTextComponent& text) {
  std::size_t bytes = sizeof(ComputedTextComponent);
  bytes = SaturatingAddCopyBytes(
      bytes, SaturatingMulCopyBytes(text.spans.size(), sizeof(ComputedTextComponent::TextSpan)));
  for (const auto& span : text.spans) {
    bytes = SaturatingAddCopyBytes(bytes, EstimateTextSpanCopyBytes(span));
  }
  if (text.firstLineRootBox) {
    bytes = SaturatingAddCopyBytes(bytes, sizeof(ComputedTextComponent::TextSpan));
    bytes = SaturatingAddCopyBytes(bytes, EstimateTextSpanCopyBytes(*text.firstLineRootBox));
  }
  bytes = SaturatingAddCopyBytes(
      bytes,
      SaturatingMulCopyBytes(text.ownerSpanRanges.size(),
                             sizeof(Entity) + sizeof(ComputedTextComponent::OwnerSpanRange)));
  bytes = SaturatingAddCopyBytes(bytes, SaturatingMulCopyBytes(text.textLengthOwnerFontSizes.size(),
                                                               sizeof(Entity) + sizeof(Lengthd)));
  return SaturatingAddCopyBytes(
      bytes, SaturatingMulCopyBytes(text.textLengthOwnerFontMetrics.size(),
                                    sizeof(Entity) + sizeof(std::shared_ptr<const FontMetrics>)));
}

}  // namespace donner::svg::components
