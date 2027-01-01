#include <optional>
#include <string>
#include <string_view>

#include "donner/base/xml/XMLNode.h"
#include "donner/svg/SVGStyleElement.h"
#include "donner/svg/components/StylesheetComponent.h"
#include "donner/svg/source/SourceView.h"
#include "donner/svg/source/SourceViewInternal.h"

namespace donner::svg::source {
namespace {

bool IsValidRange(const SourceRange& range) {
  return range.start.offset.has_value() && range.end.offset.has_value() &&
         *range.end.offset >= *range.start.offset;
}

std::string CollectTextContent(const xml::XMLNode& node) {
  std::string decoded;
  for (std::optional<xml::XMLNode> child = node.firstChild(); child.has_value();
       child = child->nextSibling()) {
    if (child->type() != xml::XMLNode::Type::Data && child->type() != xml::XMLNode::Type::CData) {
      continue;
    }
    if (const std::optional<RcString> value = child->value()) {
      decoded.append(value->data(), value->size());
    }
  }
  return decoded;
}

}  // namespace

std::optional<SourceRange> SourceView::mapStylesheetRange(const SVGStyleElement& styleElement,
                                                          const SourceRange& cssRange) const {
  const auto* stylesheet =
      styleElement.unsafeEntityHandle().try_get<components::StylesheetComponent>();
  if (!IsValidRange(cssRange) || (stylesheet != nullptr && stylesheet->ownRules())) {
    return std::nullopt;
  }
  const std::optional<SourceRange> content =
      impl_->valueRange(styleElement.unsafeEntityHandle().entity());
  const std::optional<xml::XMLNode> node = xml::XMLNode::TryCast(styleElement.unsafeEntityHandle());
  if (!content.has_value() || !IsValidRange(*content) || !node.has_value()) {
    return std::nullopt;
  }
  const std::string decoded = CollectTextContent(*node);
  if (const std::optional<xml::XMLDecodedTextSourceMap> map = node->decodedTextSourceMap(decoded)) {
    return map->mapRange(cssRange);
  }
  const std::size_t contentLen = *content->end.offset - *content->start.offset;
  if (*cssRange.end.offset <= contentLen && decoded.size() == contentLen) {
    return SourceRange{
        FileOffset::Offset(*content->start.offset + *cssRange.start.offset),
        FileOffset::Offset(*content->start.offset + *cssRange.end.offset),
    };
  }
  return std::nullopt;
}

}  // namespace donner::svg::source
