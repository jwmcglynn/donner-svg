#include "donner/base/xml/XMLNode.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <functional>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "donner/base/FileOffset.h"
#include "donner/base/MathUtils.h"
#include "donner/base/Utf8.h"
#include "donner/base/xml/XMLDocument.h"
#include "donner/base/xml/XMLEscape.h"
#include "donner/base/xml/XMLNodeTypeComponent.h"
#include "donner/base/xml/XMLParser.h"
#include "donner/base/xml/XMLQualifiedName.h"
#include "donner/base/xml/components/AttributesComponent.h"
#include "donner/base/xml/components/TreeComponent.h"
#include "donner/base/xml/components/TreeMutationContext.h"
#include "donner/base/xml/components/TreeObserver.h"
#include "donner/base/xml/components/XMLDocumentContext.h"
#include "donner/base/xml/components/XMLNamespaceContext.h"
#include "donner/base/xml/components/XMLValueComponent.h"
#include "donner/base/xml/internal/XMLWriterEntity.h"

namespace donner::xml {

using components::XMLDocumentContext;
using components::XMLNamespaceContext;
using components::XMLNodeTypeComponent;
using donner::components::AttributesComponent;
using donner::components::TreeComponent;

namespace {

/// Where the parser found a node and its parts. A \ref donner::components::TreeObserver gives the
/// position in a source that can change.
struct ParsedNodeLocation {
  std::optional<FileOffset> startOffset;
  std::optional<FileOffset> endOffset;
  std::optional<SourceRange> openingTagRange;
  std::optional<SourceRange> closingTagRange;
  std::optional<SourceRange> valueRange;
  /// Whether the source has the bytes of the value at \ref valueRange, without references.
  bool valueIsLiteral = false;
};

struct ResolvedSourceSpan {
  std::size_t start = 0;
  std::size_t end = 0;
};

}  // namespace

namespace internal {

std::uint64_t ProjectedTextSpanResolutionCountForTesting(const XMLNode& /*parent*/) {
  return 0;
}

}  // namespace internal

XMLNode::XMLNode(EntityHandle handle) : handle_(handle) {}

XMLNode XMLNode::CreateDocumentNode(XMLDocument& document) {
  const Entity entity = CreateEntity(document.registry(), Type::Document);
  return XMLNode(EntityHandle(document.registry(), entity));
}

namespace {

/**
 * Returns true if \p entity holds XML node data, i.e. it is part of the authored XML document.
 *
 * @param registry Registry holding the tree.
 * @param entity Entity to test, which may be \c entt::null.
 * @return Whether \p entity is an XML node.
 */
bool IsXmlNodeEntity(const Registry& registry, Entity entity) {
  return entity != entt::null && registry.all_of<TreeComponent, XMLNodeTypeComponent>(entity);
}

std::optional<ResolvedSourceSpan> ResolvedNodeSpan(EntityHandle node) {
  const auto* loc = node.try_get<ParsedNodeLocation>();
  if (loc == nullptr || !loc->startOffset || !loc->endOffset || !loc->startOffset->offset ||
      !loc->endOffset->offset || *loc->startOffset->offset >= *loc->endOffset->offset) {
    return std::nullopt;
  }
  return ResolvedSourceSpan{*loc->startOffset->offset, *loc->endOffset->offset};
}

bool ContainsSpan(const ResolvedSourceSpan& outer, const ResolvedSourceSpan& inner) {
  return outer.start <= inner.start && inner.end <= outer.end;
}

/// Source range of the nearest sibling after or before \p text that is not text, if it lies in
/// \p span, the range of \p text. Ranges of text nodes can overlap, so they do not count.
std::optional<ResolvedSourceSpan> SiblingInTextSpan(EntityHandle text,
                                                    const ResolvedSourceSpan& span, bool forward) {
  Registry& registry = *text.registry();
  const auto next = [&registry, forward](Entity entity) {
    const TreeComponent& tree = registry.get<TreeComponent>(entity);
    return forward ? tree.nextSibling() : tree.previousSibling();
  };
  for (Entity entity = next(text.entity()); entity != entt::null; entity = next(entity)) {
    if (!IsXmlNodeEntity(registry, entity)) {
      continue;
    }
    const EntityHandle sibling(registry, entity);
    const auto siblingSpan = ResolvedNodeSpan(sibling);
    if (!siblingSpan) {
      continue;
    }
    if (sibling.get<XMLNodeTypeComponent>().type() != XMLNode::Type::Data) {
      return ContainsSpan(span, *siblingSpan) ? siblingSpan : std::nullopt;
    }
    if (forward ? siblingSpan->start >= span.end : siblingSpan->end <= span.start) {
      break;
    }
  }
  return std::nullopt;
}

/// Characters inserted at an edge of a text node belong to it, so its anchors move outwards. Leave
/// a sibling that was inserted there out of \p range. A position that changes has no line number.
SourceRange TextRangeWithoutSiblings(EntityHandle text, const SourceRange& range) {
  if (!range.start.offset || !range.end.offset || *range.start.offset >= *range.end.offset) {
    return range;
  }
  const ResolvedSourceSpan span{*range.start.offset, *range.end.offset};
  const auto before = SiblingInTextSpan(text, span, false);
  const auto after = SiblingInTextSpan(text, span, true);
  // INVARIANT: Siblings that were reordered only in the tree can be on the wrong side. Keep the
  // range then, or it would be reversed.
  if (before && after && before->end > after->start) {
    return range;
  }
  return SourceRange{before ? FileOffset::Offset(before->end) : range.start,
                     after ? FileOffset::Offset(after->start) : range.end};
}

/// Source ranges of the children of \p parent that are not text, in document order, without those
/// before \p start.
std::vector<ResolvedSourceSpan> NonTextChildSpans(EntityHandle parent, std::size_t start) {
  std::vector<ResolvedSourceSpan> result;
  Registry& registry = *parent.registry();
  for (Entity child = parent.get<TreeComponent>().lastChild(); child != entt::null;
       child = registry.get<TreeComponent>(child).previousSibling()) {
    if (!IsXmlNodeEntity(registry, child)) {
      continue;
    }
    const EntityHandle handle(registry, child);
    if (handle.get<XMLNodeTypeComponent>().type() == XMLNode::Type::Data) {
      continue;
    }
    if (const auto span = ResolvedNodeSpan(handle)) {
      if (span->start < start) {
        break;
      }
      result.push_back(*span);
    }
  }
  std::ranges::reverse(result);
  return result;
}

/// Like \ref TextRangeWithoutSiblings, for text whose range only its parent has.
ResolvedSourceSpan TextSpanWithoutChildren(ResolvedSourceSpan text,
                                           std::span<const ResolvedSourceSpan> children) {
  auto child = std::lower_bound(
      children.begin(), children.end(), text.start,
      [](const ResolvedSourceSpan& span, std::size_t start) { return span.start < start; });
  for (; child != children.end() && ContainsSpan(text, *child); ++child) {
    if (child->start != text.start) {
      text.end = child->start;
      break;
    }
    text.start = child->end;
  }
  return text;
}

/// \ref TextSpanWithoutChildren for one text of \p parent. Both ends of \p text must have an
/// offset.
SourceRange TextRangeWithoutChildren(EntityHandle parent, const SourceRange& text) {
  const ResolvedSourceSpan span{*text.start.offset, *text.end.offset};
  const ResolvedSourceSpan result =
      TextSpanWithoutChildren(span, NonTextChildSpans(parent, span.start));
  return SourceRange{FileOffset::Offset(result.start), FileOffset::Offset(result.end)};
}

}  // namespace

XMLNode XMLNode::CreateElementNode(XMLDocument& document, const XMLQualifiedNameRef& tagName) {
  const Entity entity = CreateEntity(document.registry(), Type::Element, tagName);
  return XMLNode(EntityHandle(document.registry(), entity));
}

XMLNode XMLNode::CreateElementNodeOn(XMLDocument& document, EntityHandle handle,
                                     const XMLQualifiedNameRef& tagName) {
  UTILS_RELEASE_ASSERT_MSG(handle.registry() == &document.registry(),
                           "Cannot create XMLNode on an entity from another document");
  UTILS_RELEASE_ASSERT_MSG(handle.valid(), "Cannot create XMLNode on an entity that was freed");

  if (handle.all_of<TreeComponent>()) {
    UTILS_RELEASE_ASSERT(handle.get<TreeComponent>().tagName() == tagName);
  } else {
    handle.emplace<TreeComponent>(tagName);
  }

  if (handle.all_of<XMLNodeTypeComponent>()) {
    UTILS_RELEASE_ASSERT(handle.get<XMLNodeTypeComponent>().type() == Type::Element);
  } else {
    handle.emplace<XMLNodeTypeComponent>(Type::Element);
  }

  return XMLNode(handle);
}

XMLNode XMLNode::CreateDataNode(XMLDocument& document, const RcStringOrRef& value) {
  const Entity entity = CreateEntity(document.registry(), Type::Data);
  auto& xmlValue = document.registry().emplace<components::XMLValueComponent>(entity);
  xmlValue.value = RcString(value);
  return XMLNode(EntityHandle(document.registry(), entity));
}

XMLNode XMLNode::CreateCDataNode(XMLDocument& document, const RcStringOrRef& value) {
  const Entity entity = CreateEntity(document.registry(), Type::CData);
  auto& xmlValue = document.registry().emplace<components::XMLValueComponent>(entity);
  xmlValue.value = RcString(value);
  return XMLNode(EntityHandle(document.registry(), entity));
}

XMLNode XMLNode::CreateCommentNode(XMLDocument& document, const RcStringOrRef& value) {
  const Entity entity = CreateEntity(document.registry(), Type::Comment);
  auto& xmlValue = document.registry().emplace<components::XMLValueComponent>(entity);
  xmlValue.value = RcString(value);
  return XMLNode(EntityHandle(document.registry(), entity));
}

XMLNode XMLNode::CreateDocTypeNode(XMLDocument& document, const RcStringOrRef& value) {
  const Entity entity = CreateEntity(document.registry(), Type::DocType);
  auto& xmlValue = document.registry().emplace<components::XMLValueComponent>(entity);
  xmlValue.value = RcString(value);
  return XMLNode(EntityHandle(document.registry(), entity));
}

XMLNode XMLNode::CreateProcessingInstructionNode(XMLDocument& document, const RcStringOrRef& target,
                                                 const RcStringOrRef& value) {
  const Entity entity = CreateEntity(document.registry(), Type::ProcessingInstruction, target);
  auto& xmlValue = document.registry().emplace<components::XMLValueComponent>(entity);
  xmlValue.value = RcString(value);
  return XMLNode(EntityHandle(document.registry(), entity));
}

XMLNode XMLNode::CreateXMLDeclarationNode(XMLDocument& document) {
  const Entity entity = CreateEntity(document.registry(), Type::XMLDeclaration);
  return XMLNode(EntityHandle(document.registry(), entity));
}

std::optional<XMLNode> XMLNode::TryCast(EntityHandle handle) {
  if (handle.all_of<TreeComponent, XMLNodeTypeComponent>()) {
    return std::make_optional(XMLNode(handle));
  } else {
    return std::nullopt;
  }
}

XMLNode::XMLNode(const XMLNode& other) = default;
XMLNode::XMLNode(XMLNode&& other) noexcept {
  *this = std::move(other);
}

XMLNode& XMLNode::operator=(const XMLNode& other) = default;
XMLNode& XMLNode::operator=(XMLNode&& other) noexcept {
  handle_ = other.handle_;
  other.handle_ = EntityHandle();
  return *this;
}

EntityHandle XMLNode::liveHandle() const {
  UTILS_RELEASE_ASSERT_MSG(handle_.valid(),
                           "XMLNode used after its node was freed. An XMLNode does not keep its "
                           "node alive; hold a handle of the document model that owns the node");
  return handle_;
}

XMLNode::Type XMLNode::type() const {
  return liveHandle().get<XMLNodeTypeComponent>().type();
}

const XMLQualifiedName& XMLNode::tagName() const {
  return liveHandle().get<TreeComponent>().tagName();
}

std::optional<RcString> XMLNode::value() const {
  if (const auto* xmlValue = liveHandle().try_get<components::XMLValueComponent>()) {
    return xmlValue->value;
  } else {
    return std::nullopt;
  }
}

void XMLNode::setValue(const RcStringOrRef& value) {
  const EntityHandle handle = liveHandle();
  auto& ctx = handle.registry()->ctx().get<donner::components::TreeMutationContext>();
  if (ctx.hasObserver()) {
    std::vector<donner::components::TreeChange> group{
        donner::components::TreeChange::ReplaceText(handle, RcString(value))};
    (void)ExecuteTreeChanges(*handle.registry(), group);
    return;
  }
  std::shared_ptr<void> writeBatch =
      ctx.modelHooks.acquireWriteBatch ? ctx.modelHooks.acquireWriteBatch() : nullptr;
  ctx.setValue(handle, value);
  if (auto* loc = handle.valid() ? handle.try_get<ParsedNodeLocation>() : nullptr) {
    loc->valueIsLiteral = false;
  }
  if (auto* xmlCtx = handle.registry()->ctx().find<XMLDocumentContext>()) {
    xmlCtx->attachedCountsValid = false;
  }
  if (ctx.modelHooks.applyContents && handle.valid()) {
    ctx.modelHooks.applyContents(handle);
  }
  if (ctx.modelHooks.bumpRevision && handle.valid()) {
    ctx.modelHooks.bumpRevision(handle);
  }
}

bool XMLNode::hasAttribute(const XMLQualifiedNameRef& name) const {
  const auto* attributes = liveHandle().try_get<AttributesComponent>();
  return attributes != nullptr && attributes->hasAttribute(name);
}

std::optional<RcString> XMLNode::getAttribute(const XMLQualifiedNameRef& name) const {
  const auto* attributes = liveHandle().try_get<AttributesComponent>();
  return attributes != nullptr ? attributes->getAttribute(name) : std::nullopt;
}

std::shared_ptr<const donner::components::TreeObserver> GetTreeObserver(EntityHandle handle) {
  const auto* ctx = handle.registry()->ctx().find<donner::components::TreeMutationContext>();
  return ctx != nullptr ? ctx->currentObserver() : nullptr;
}

bool HasConcreteByteOffsets(const std::optional<SourceRange>& range) {
  return range.has_value() && range->start.offset.has_value() && range->end.offset.has_value();
}

std::optional<SourceRange> XMLNode::getNodeLocation() const {
  const EntityHandle handle = liveHandle();
  if (const auto observer = GetTreeObserver(handle)) {
    return observer->nodeRange(handle);
  }
  if (const auto* loc = handle.try_get<ParsedNodeLocation>()) {
    if (loc->startOffset.has_value() && loc->endOffset.has_value() &&
        loc->startOffset->offset.has_value() && loc->endOffset->offset.has_value()) {
      const SourceRange range{*loc->startOffset, *loc->endOffset};
      return type() == Type::Data ? TextRangeWithoutSiblings(handle, range) : range;
    }
  }
  return std::nullopt;
}

std::optional<SourceRange> XMLNode::getOpeningTagLocation() const {
  const EntityHandle handle = liveHandle();
  if (const auto observer = GetTreeObserver(handle)) {
    return observer->openingTagRange(handle);
  }
  if (const auto* loc = handle.try_get<ParsedNodeLocation>()) {
    return HasConcreteByteOffsets(loc->openingTagRange) ? loc->openingTagRange : std::nullopt;
  }
  return std::nullopt;
}

std::optional<SourceRange> XMLNode::getClosingTagLocation() const {
  const EntityHandle handle = liveHandle();
  if (const auto observer = GetTreeObserver(handle)) {
    return observer->closingTagRange(handle);
  }
  if (const auto* loc = handle.try_get<ParsedNodeLocation>()) {
    return HasConcreteByteOffsets(loc->closingTagRange) ? loc->closingTagRange : std::nullopt;
  }
  return std::nullopt;
}

std::optional<SourceRange> XMLNode::getValueLocation() const {
  const EntityHandle handle = liveHandle();
  if (const auto observer = GetTreeObserver(handle)) {
    return observer->valueRange(handle);
  }
  if (const auto* loc = handle.try_get<ParsedNodeLocation>()) {
    if (!HasConcreteByteOffsets(loc->valueRange)) {
      return std::nullopt;
    }
    if (type() == Type::Data) {
      return TextRangeWithoutSiblings(handle, *loc->valueRange);
    }
    if (type() == Type::Element) {
      return TextRangeWithoutChildren(handle, *loc->valueRange);
    }
    return loc->valueRange;
  }
  return std::nullopt;
}

/// Whether \p range has offsets and contains \p size bytes.
bool HasByteLength(const std::optional<SourceRange>& range, std::size_t size) {
  return HasConcreteByteOffsets(range) && *range->start.offset <= *range->end.offset &&
         *range->end.offset - *range->start.offset == size;
}

std::optional<SourceRange> XMLNode::getLiteralValueLocation() const {
  const EntityHandle handle = liveHandle();
  const std::optional<RcString> text = value();
  std::optional<SourceRange> range = getValueLocation();
  if (!range.has_value() && type() == Type::Data) {
    range = getNodeLocation();
  }
  if (!text.has_value() || !HasByteLength(range, text->size())) {
    return std::nullopt;
  }
  if (const auto observer = GetTreeObserver(handle)) {
    const std::string_view source = observer->sourceText();
    const bool isLiteral =
        *range->end.offset <= source.size() &&
        source.substr(*range->start.offset, text->size()) == std::string_view(*text);
    return isLiteral ? range : std::nullopt;
  }
  const auto* loc = handle.try_get<ParsedNodeLocation>();
  return loc != nullptr && loc->valueIsLiteral ? range : std::nullopt;
}

std::optional<SourceRange> XMLNode::getAttributeLocation(std::string_view xmlInput,
                                                         const XMLQualifiedNameRef& name) const {
  const EntityHandle handle = liveHandle();
  if (std::optional<XMLAttributeSourceLocation> sourceLocation = getAttributeSourceLocation(name)) {
    return sourceLocation->fullRange;
  }

  if (const auto* loc = handle.try_get<ParsedNodeLocation>(); loc && loc->startOffset.has_value()) {
    if (auto maybeLocation = XMLParser::GetAttributeLocation(xmlInput, *loc->startOffset, name)) {
      return maybeLocation;
    }
  }

  return std::nullopt;
}

std::optional<XMLAttributeSourceLocation> ObserverAttributeSourceLocation(
    const donner::components::TreeObserver& observer, EntityHandle handle,
    const XMLQualifiedNameRef& name) {
  const std::optional<SourceRange> fullRange = observer.attributeRange(handle, name);
  const std::optional<SourceRange> valueRange = observer.attributeValueRange(handle, name);
  if (!fullRange.has_value() || !valueRange.has_value() || !valueRange->start.offset.has_value()) {
    return std::nullopt;
  }
  const std::string_view source = observer.sourceText();
  const std::size_t quotePos = *valueRange->start.offset;
  const char quote = (quotePos > 0 && quotePos <= source.size()) ? source[quotePos - 1] : '"';
  return XMLAttributeSourceLocation{*fullRange, *valueRange, quote};
}

std::optional<XMLAttributeSourceLocation> XMLNode::getAttributeSourceLocation(
    const XMLQualifiedNameRef& name) const {
  const EntityHandle handle = liveHandle();
  if (const auto observer = GetTreeObserver(handle)) {
    return ObserverAttributeSourceLocation(*observer, handle, name);
  }
  return std::nullopt;
}

namespace {

constexpr std::array<std::pair<std::string_view, char32_t>, 5> kXmlCharacterReferences{{
    {"&amp;", U'&'},
    {"&apos;", U'\''},
    {"&quot;", U'"'},
    {"&lt;", U'<'},
    {"&gt;", U'>'},
}};

std::optional<char32_t> DecodeSourceCharacterReference(std::string_view text) {
  const auto builtin =
      std::ranges::find(kXmlCharacterReferences, text, [](const auto& ref) { return ref.first; });
  if (builtin != kXmlCharacterReferences.end()) {
    return builtin->second;
  }
  if (!text.starts_with("&#")) {
    return std::nullopt;
  }
  text.remove_prefix(2);
  text.remove_suffix(1);
  const bool hex = text.starts_with('x');
  if (hex) {
    text.remove_prefix(1);
  }
  std::uint32_t value = 0;
  const auto result = std::from_chars(text.data(), text.data() + text.size(), value, hex ? 16 : 10);
  if (result.ec != std::errc() || result.ptr != text.data() + text.size() ||
      !Utf8::IsValidCodepoint(value)) {
    return std::nullopt;
  }
  return static_cast<char32_t>(value);
}

struct DecodedSourceUnit {
  std::size_t rawBytes;
  std::size_t decodedBytes;
};

std::optional<DecodedSourceUnit> MatchDecodedSourceUnit(std::string_view raw,
                                                        std::string_view decoded) {
  if (raw.front() != '&') {
    return !decoded.empty() && raw.front() == decoded.front()
               ? std::optional(DecodedSourceUnit{1, 1})
               : std::nullopt;
  }
  const auto semicolon = raw.find(';');
  if (semicolon == std::string_view::npos) {
    return std::nullopt;
  }
  const auto codepoint = DecodeSourceCharacterReference(raw.substr(0, semicolon + 1));
  if (!codepoint) {
    return std::nullopt;
  }
  char utf8[4];
  const auto* end = Utf8::Append(*codepoint, utf8);
  const std::string_view translated(utf8, static_cast<std::size_t>(end - utf8));
  return decoded.starts_with(translated)
             ? std::optional(DecodedSourceUnit{semicolon + 1, translated.size()})
             : std::nullopt;
}

std::optional<SourceRange> ProjectDecodedXmlRange(std::string_view raw, std::string_view decoded,
                                                  std::size_t start, std::size_t end,
                                                  std::size_t rawStart) {
  const auto makeRange = [&](std::size_t first, std::size_t last) {
    return SourceRange{FileOffset::Offset(rawStart + first), FileOffset::Offset(rawStart + last)};
  };
  if (raw == decoded) {
    return makeRange(start, end);
  }
  std::optional<std::size_t> mappedStart, mappedEnd;
  std::size_t rawOffset = 0;
  std::size_t decodedOffset = 0;
  for (;;) {
    if (decodedOffset == start) {
      mappedStart = rawOffset;
    }
    if (decodedOffset == end) {
      mappedEnd = rawOffset;
    }
    if (rawOffset == raw.size()) {
      break;
    }
    const auto unit = MatchDecodedSourceUnit(raw.substr(rawOffset), decoded.substr(decodedOffset));
    if (!unit) {
      return std::nullopt;
    }
    rawOffset += unit->rawBytes;
    decodedOffset += unit->decodedBytes;
  }
  if (decodedOffset != decoded.size() || !mappedStart || !mappedEnd) {
    return std::nullopt;
  }
  return makeRange(*mappedStart, *mappedEnd);
}

std::optional<SourceRange> MapDecodedRange(std::string_view source, const SourceRange& authored,
                                           std::string_view decoded,
                                           const SourceRange& decodedRange) {
  const auto start = decodedRange.start.offset;
  const auto end = decodedRange.end.offset;
  if (!start || !end || *start > *end || *end > decoded.size() || !authored.start.offset ||
      !authored.end.offset) {
    return std::nullopt;
  }
  const std::size_t rawStart = *authored.start.offset;
  const std::size_t rawEnd = *authored.end.offset;
  if (rawStart > rawEnd || rawEnd > source.size()) {
    return std::nullopt;
  }
  return ProjectDecodedXmlRange(source.substr(rawStart, rawEnd - rawStart), decoded, *start, *end,
                                rawStart);
}

}  // namespace

std::optional<SourceRange> XMLNode::mapDecodedAttributeRange(
    const XMLQualifiedNameRef& name, const SourceRange& decodedRange) const {
  const auto observer = GetTreeObserver(liveHandle());
  const auto decoded = getAttribute(name);
  const auto location = getAttributeSourceLocation(name);
  return observer && decoded && location
             ? MapDecodedRange(observer->sourceText(), location->valueRange, *decoded, decodedRange)
             : std::nullopt;
}

std::optional<SourceRange> XMLNode::mapDecodedTextRange(const SourceRange& decodedRange) const {
  const auto observer = GetTreeObserver(liveHandle());
  if (!observer || (type() != Type::Data && type() != Type::CData)) {
    return std::nullopt;
  }
  auto location = getValueLocation();
  if (!location && type() == Type::Data) {
    location = getNodeLocation();
  }
  const auto decoded = value();
  return decoded && location
             ? MapDecodedRange(observer->sourceText(), *location, *decoded, decodedRange)
             : std::nullopt;
}

std::optional<SourceRange> XMLNode::mapProjectedTextRange(std::string_view decodedText,
                                                          const SourceRange& decodedRange) const {
  const auto observer = GetTreeObserver(liveHandle());
  const auto start = decodedRange.start.offset;
  const auto end = decodedRange.end.offset;
  if (!observer || !start || !end || *start >= *end || *end > decodedText.size()) {
    return std::nullopt;
  }
  const auto valueRange = getValueLocation();
  if (const auto decoded = value();
      valueRange && decoded && std::string_view(*decoded) == decodedText) {
    return MapDecodedRange(observer->sourceText(), *valueRange, decodedText, decodedRange);
  }
  return std::nullopt;
}

void XMLDecodedTextSourceMap::addChunk(std::string_view source,
                                       const std::optional<SourceRange>& authored,
                                       std::string_view decoded, std::size_t start) {
  if (decoded.empty()) {
    return;
  }
  auto& chunk = chunks_.emplace_back(Chunk{start, start + decoded.size(), {}});
  if (!authored || !authored->start.offset || !authored->end.offset) {
    return;
  }
  const auto sourceStart = *authored->start.offset;
  const auto sourceEnd = *authored->end.offset;
  if (sourceStart > sourceEnd || sourceEnd > source.size()) {
    return;
  }
  const auto raw = source.substr(sourceStart, sourceEnd - sourceStart);
  if (raw == decoded) {
    chunk.runs.push_back({start, start + decoded.size(), sourceStart, sourceEnd});
    return;
  }

  addDecodedRuns(chunk, raw, decoded, sourceStart);
}

void XMLDecodedTextSourceMap::addDecodedRuns(Chunk& chunk, std::string_view raw,
                                             std::string_view decoded, std::size_t sourceStart) {
  const auto start = chunk.decodedStart;
  std::size_t rawPos = 0;
  std::size_t decodedPos = 0;
  while (rawPos < raw.size()) {
    const auto remainder = raw.substr(rawPos);
    const auto nextEntity = remainder.find('&');
    const auto literal = remainder.substr(0, nextEntity);
    const auto decodedRemainder = decoded.substr(decodedPos);
    if (!decodedRemainder.starts_with(literal)) {
      break;
    }
    const auto unit = literal.empty()
                          ? MatchDecodedSourceUnit(remainder, decodedRemainder)
                          : std::optional(DecodedSourceUnit{literal.size(), literal.size()});
    if (!unit) {
      break;
    }
    chunk.runs.push_back({start + decodedPos, start + decodedPos + unit->decodedBytes,
                          sourceStart + rawPos, sourceStart + rawPos + unit->rawBytes});
    rawPos += unit->rawBytes;
    decodedPos += unit->decodedBytes;
  }
  if (rawPos != raw.size() || decodedPos != decoded.size()) {
    chunk.runs.clear();
  }
}

std::optional<FileOffset> XMLDecodedTextSourceMap::mapBoundary(const Chunk& chunk,
                                                               std::size_t offset) {
  const auto run = std::ranges::lower_bound(chunk.runs, offset, {}, &Run::decodedEnd);
  if (run == chunk.runs.end()) {
    return std::nullopt;
  }
  if (offset == run->decodedEnd) {
    return FileOffset::Offset(run->sourceEnd);
  }
  const auto relative = offset - run->decodedStart;
  if (relative == 0 || run->sourceEnd - run->sourceStart == run->decodedEnd - run->decodedStart) {
    return FileOffset::Offset(run->sourceStart + relative);
  }
  return std::nullopt;
}

std::optional<SourceRange> XMLDecodedTextSourceMap::mapInsertion(std::size_t offset) const {
  const auto chunk = std::ranges::lower_bound(chunks_, offset, {}, &Chunk::decodedEnd);
  if (chunk == chunks_.end() || offset < chunk->decodedStart) {
    return std::nullopt;
  }
  const auto point = mapBoundary(*chunk, offset);
  if (!point) {
    return std::nullopt;
  }
  const auto next = std::next(chunk);
  if (next != chunks_.end() && next->decodedStart == offset &&
      mapBoundary(*next, offset) != point) {
    return std::nullopt;
  }
  return SourceRange{*point, *point};
}

std::size_t XMLDecodedTextSourceMap::retainedCapacityBytes() const {
  std::size_t bytes = chunks_.capacity() * sizeof(Chunk);
  for (const Chunk& chunk : chunks_) {
    if (chunk.runs.capacity() > (std::numeric_limits<std::size_t>::max() - bytes) / sizeof(Run)) {
      return std::numeric_limits<std::size_t>::max();
    }
    bytes += chunk.runs.capacity() * sizeof(Run);
  }
  return bytes;
}

std::optional<SourceRange> XMLDecodedTextSourceMap::mapRange(const SourceRange& range) const {
  const auto start = range.start.offset;
  const auto end = range.end.offset;
  if (!start || !end || *end < *start) {
    return std::nullopt;
  }
  if (*start == *end) {
    return mapInsertion(*start);
  }
  const auto chunk = std::ranges::upper_bound(chunks_, *start, {}, &Chunk::decodedEnd);
  if (chunk == chunks_.end() || *start < chunk->decodedStart || *end > chunk->decodedEnd) {
    return std::nullopt;
  }
  const auto first = mapBoundary(*chunk, *start);
  const auto last = mapBoundary(*chunk, *end);
  return first && last ? std::optional(SourceRange{*first, *last}) : std::nullopt;
}

std::optional<std::size_t> XMLNode::decodedAttributeSourceWork(
    const XMLQualifiedNameRef& name) const {
  const auto authored = getAttributeSourceLocation(name);
  const auto decoded = getAttribute(name);
  if (!authored || !decoded) {
    return std::nullopt;
  }
  const auto start = authored->valueRange.start.offset;
  const auto end = authored->valueRange.end.offset;
  if (!start || !end || *end < *start) {
    return std::nullopt;
  }
  const auto bytes = *end - *start;
  return decoded->size() <= std::numeric_limits<std::size_t>::max() - bytes
             ? std::optional(bytes + decoded->size())
             : std::nullopt;
}

std::optional<XMLDecodedTextSourceMap> XMLNode::decodedAttributeSourceMap(
    const XMLQualifiedNameRef& name) const {
  const EntityHandle handle = liveHandle();
  const auto observer = GetTreeObserver(handle);
  const auto decoded = getAttribute(name);
  const auto authored = getAttributeSourceLocation(name);
  if (!observer || !decoded || !authored) {
    return std::nullopt;
  }
  XMLDecodedTextSourceMap mapping;
  mapping.addChunk(observer->sourceText(), authored->valueRange, *decoded, 0);
  return mapping;
}

std::optional<XMLDecodedTextSourceMap> XMLNode::decodedTextSourceMap(
    std::string_view decodedText) const {
  const EntityHandle handle = liveHandle();
  const auto observer = GetTreeObserver(handle);
  if (!observer) {
    return std::nullopt;
  }
  const std::string_view source = observer->sourceText();
  if (firstChild()) {
    return attachedDecodedTextSourceMap(source, decodedText);
  }

  const auto valueRange = getValueLocation();
  if (const auto decoded = value();
      valueRange && decoded && std::string_view(*decoded) == decodedText) {
    XMLDecodedTextSourceMap mapping;
    mapping.addChunk(source, valueRange, decodedText, 0);
    return mapping;
  }
  return std::nullopt;
}

std::optional<XMLDecodedTextSourceMap> XMLNode::attachedDecodedTextSourceMap(
    std::string_view source, std::string_view decodedText) const {
  XMLDecodedTextSourceMap mapping;
  std::size_t offset = 0;
  for (auto child = firstChild(); child; child = child->nextSibling()) {
    if (child->type() != Type::Data && child->type() != Type::CData) {
      continue;
    }
    const auto decoded = child->value();
    if (!decoded) {
      continue;
    }
    if (!decodedText.substr(offset).starts_with(*decoded)) {
      return std::nullopt;
    }
    auto authored = child->getValueLocation();
    if (!authored && child->type() == Type::Data) {
      authored = child->getNodeLocation();
    }
    mapping.addChunk(source, authored, *decoded, offset);
    offset += decoded->size();
  }
  return offset == decodedText.size() ? std::optional(std::move(mapping)) : std::nullopt;
}

void XMLNode::setAttributeSourceLocation(const XMLQualifiedNameRef& /*name*/,
                                         SourceRange /*fullRange*/, SourceRange /*valueRange*/,
                                         char /*quote*/) {}

void XMLNode::clearAttributeSourceLocation(const XMLQualifiedNameRef& name) {
  if (auto* attributes = liveHandle().try_get<AttributesComponent>()) {
    attributes->clearAttributeSourceAnchors(name);
  }
}

SmallVector<XMLQualifiedNameRef, 10> XMLNode::attributes() const {
  const auto* attributes = liveHandle().try_get<AttributesComponent>();
  return attributes != nullptr ? attributes->attributes() : SmallVector<XMLQualifiedNameRef, 10>();
}

std::optional<RcString> XMLNode::getNamespaceUri(const RcString& prefix) const {
  const EntityHandle handle = liveHandle();
  return handle.registry()->ctx().get<XMLNamespaceContext>().getNamespaceUri(
      *handle.registry(), handle.entity(), prefix);
}

void XMLNode::setAttribute(const XMLQualifiedNameRef& name, std::string_view value) {
  const EntityHandle handle = liveHandle();
  auto& ctx = handle.registry()->ctx().get<donner::components::TreeMutationContext>();
  if (ctx.hasObserver()) {
    std::vector<donner::components::TreeChange> group{
        donner::components::TreeChange::SetAttribute(handle, name, RcString(value))};
    (void)donner::components::ExecuteTreeChanges(*handle.registry(), group);
    return;
  }
  if (!donner::components::IsValidXmlName(name)) {
    return;
  }
  std::shared_ptr<void> writeBatch =
      ctx.modelHooks.acquireWriteBatch ? ctx.modelHooks.acquireWriteBatch() : nullptr;
  handle.get_or_emplace<AttributesComponent>().setAttribute(*handle.registry(), name,
                                                            RcString(value));
  if (auto* xmlCtx = handle.registry()->ctx().find<XMLDocumentContext>()) {
    xmlCtx->attachedCountsValid = false;
  }
  if (ctx.modelHooks.applyAttribute) {
    ctx.modelHooks.applyAttribute(handle, name, false, true);
  }
  if (ctx.modelHooks.afterChanges) {
    ctx.modelHooks.afterChanges({});
  }
  if (ctx.modelHooks.bumpRevision && handle.valid()) {
    ctx.modelHooks.bumpRevision(handle);
  }
}

void XMLNode::removeAttribute(const XMLQualifiedNameRef& name) {
  const EntityHandle handle = liveHandle();
  auto& ctx = handle.registry()->ctx().get<donner::components::TreeMutationContext>();
  if (ctx.hasObserver()) {
    std::vector<donner::components::TreeChange> group{
        donner::components::TreeChange::RemoveAttribute(handle, name)};
    (void)donner::components::ExecuteTreeChanges(*handle.registry(), group);
    return;
  }
  if (!hasAttribute(name)) {
    return;
  }
  std::shared_ptr<void> writeBatch =
      ctx.modelHooks.acquireWriteBatch ? ctx.modelHooks.acquireWriteBatch() : nullptr;
  clearAttributeSourceLocation(name);
  handle.get<AttributesComponent>().removeAttribute(*handle.registry(), name);
  if (auto* xmlCtx = handle.registry()->ctx().find<XMLDocumentContext>()) {
    xmlCtx->attachedCountsValid = false;
  }
  if (ctx.modelHooks.applyAttribute) {
    ctx.modelHooks.applyAttribute(handle, name, true, true);
  }
  if (ctx.modelHooks.afterChanges) {
    ctx.modelHooks.afterChanges({});
  }
  if (ctx.modelHooks.bumpRevision && handle.valid()) {
    ctx.modelHooks.bumpRevision(handle);
  }
}

namespace {

/**
 * Advance from \p entity along \p step until reaching an entity that is part of the authored XML
 * document, or running off the end of the tree.
 *
 * Tree storage is shared with the layers above XML, which attach entities that hold no XML node
 * data: elements created through the SVG DOM before they are projected, and the shadow-tree
 * entities rendering attaches under their host element. Every XML accessor on those is invalid, so
 * the tree accessors below step over them instead of handing them to callers.
 *
 * @param registry Registry holding the tree.
 * @param entity Entity to start from, which may be \c entt::null.
 * @param step Tree link to follow, e.g. \ref TreeComponent::nextSibling.
 * @return The first XML node at or beyond \p entity, or \c entt::null if there is none.
 */
Entity XmlNodeAtOrBeyond(const Registry& registry, Entity entity,
                         Entity (TreeComponent::*step)() const) {
  while (entity != entt::null) {
    const auto* tree = registry.try_get<TreeComponent>(entity);
    if (tree == nullptr) {
      return entt::null;
    }
    if (registry.all_of<XMLNodeTypeComponent>(entity)) {
      return entity;
    }
    entity = (tree->*step)();
  }
  return entt::null;
}

}  // namespace

std::optional<XMLNode> XMLNode::toOptionalNode(Entity entity) const {
  return entity != entt::null ? std::make_optional(XMLNode(toHandle(entity))) : std::nullopt;
}

std::optional<XMLNode> XMLNode::parentElement() const {
  const Entity parent = liveHandle().get<TreeComponent>().parent();
  return toOptionalNode(IsXmlNodeEntity(registry(), parent) ? parent : entt::null);
}

std::optional<XMLNode> XMLNode::firstChild() const {
  const Entity entity = liveHandle().get<TreeComponent>().firstChild();
  return toOptionalNode(XmlNodeAtOrBeyond(registry(), entity, &TreeComponent::nextSibling));
}

std::optional<XMLNode> XMLNode::lastChild() const {
  const Entity entity = liveHandle().get<TreeComponent>().lastChild();
  return toOptionalNode(XmlNodeAtOrBeyond(registry(), entity, &TreeComponent::previousSibling));
}

std::optional<XMLNode> XMLNode::previousSibling() const {
  const Entity entity = liveHandle().get<TreeComponent>().previousSibling();
  return toOptionalNode(XmlNodeAtOrBeyond(registry(), entity, &TreeComponent::previousSibling));
}

std::optional<XMLNode> XMLNode::nextSibling() const {
  const Entity entity = liveHandle().get<TreeComponent>().nextSibling();
  return toOptionalNode(XmlNodeAtOrBeyond(registry(), entity, &TreeComponent::nextSibling));
}

namespace {

bool IsSameOrAncestorEntity(EntityHandle maybeAncestor, EntityHandle node) {
  if (maybeAncestor.entity() == node.entity()) {
    return true;
  }
  const Registry& registry = *node.registry();
  for (Entity cursor = node.get<TreeComponent>().parent(); cursor != entt::null;
       cursor = registry.get<TreeComponent>(cursor).parent()) {
    if (cursor == maybeAncestor.entity()) {
      return true;
    }
  }
  return false;
}

Expected<void, DomError> CheckIsXmlChild(EntityHandle parent, EntityHandle node) {
  if (node.registry() != parent.registry() ||
      node.get<TreeComponent>().parent() != parent.entity()) {
    return Unexpected(
        DomError{DomErrorType::NotFoundError, RcString("The node is not a child of this node")});
  }
  return {};
}

Expected<void, DomError> CheckCanInsertXmlChild(EntityHandle parent, EntityHandle newNode,
                                                EntityHandle referenceNode) {
  if (parent.registry() != newNode.registry()) {
    return Unexpected(DomError{DomErrorType::WrongDocumentError,
                               RcString("Cannot insert a node from another document")});
  }
  if (IsSameOrAncestorEntity(newNode, parent)) {
    return Unexpected(DomError{DomErrorType::HierarchyRequestError,
                               RcString("Cannot insert a node into itself or its descendant")});
  }
  return referenceNode ? CheckIsXmlChild(parent, referenceNode) : Expected<void, DomError>();
}

/// Check everything about an insertion that does not depend on an observer.
Expected<void, DomError> CheckInsertion(EntityHandle parent, EntityHandle newNode,
                                        EntityHandle referenceNode) {
  if (auto ok = CheckCanInsertXmlChild(parent, newNode, referenceNode); !ok) {
    return ok;
  }
  return donner::components::CheckInsertedNode(*parent.registry(), parent.entity(),
                                               newNode.entity());
}

bool IsText(const XMLNode& node) {
  return node.type() == XMLNode::Type::Data || node.type() == XMLNode::Type::CData;
}

/// Empty the value of the parent of \p node if \p node is the last text in it and is about to
/// leave. The value is a copy of the text, and a reader would take it for text that is still there.
///
/// @param node Node that is about to be removed or moved.
/// @param newParent Parent that \p node moves to, or null if it is removed.
void EmptyValueOfParentLeftByText(const XMLNode& node, Entity newParent = entt::null) {
  const std::optional<XMLNode> parent = node.parentElement();
  if (!IsText(node) || !parent || parent->entityHandle().entity() == newParent ||
      parent->value().value_or(RcString()).empty()) {
    return;
  }
  for (auto sibling = node.nextSibling(); sibling; sibling = sibling->nextSibling()) {
    if (IsText(*sibling)) {
      return;
    }
  }
  for (auto sibling = node.previousSibling(); sibling; sibling = sibling->previousSibling()) {
    if (IsText(*sibling)) {
      return;
    }
  }
  const EntityHandle handle = parent->entityHandle();
  handle.registry()->ctx().get<donner::components::TreeMutationContext>().setValue(handle, "");
}

}  // namespace

// INVARIANT: Every registry that a document facade creates has a `TreeMutationContext`. The
// constructor of XMLDocument installs the XML defaults, and a document model can replace them.
Expected<void, DomError> XMLNode::insertBeforeWithoutReport(const XMLNode& newNode,
                                                            std::optional<XMLNode> referenceNode) {
  const EntityHandle handle = liveHandle();
  const EntityHandle newHandle = newNode.liveHandle();
  const EntityHandle refHandle = referenceNode ? referenceNode->liveHandle() : EntityHandle();
  Expected<void, DomError> result = CheckCanInsertXmlChild(handle, newHandle, refHandle);
  if (!result || newHandle.entity() == refHandle.entity()) {
    return result;
  }
  auto& mutations = handle.registry()->ctx().get<donner::components::TreeMutationContext>();
  if (mutations.hasObserver()) {
    std::vector<donner::components::TreeChange> group{
        donner::components::TreeChange::InsertNode(handle, newHandle, refHandle)};
    return ExecuteTreeChanges(*handle.registry(), group);
  }
  EmptyValueOfParentLeftByText(newNode, handle.entity());
  mutations.insertBefore(handle, newHandle, refHandle);
  if (auto* xmlCtx = handle.registry()->ctx().find<XMLDocumentContext>()) {
    xmlCtx->attachedCountsValid = false;
  }
  if (mutations.modelHooks.applyContents) {
    if (handle.valid()) {
      mutations.modelHooks.applyContents(handle);
    }
    if (newHandle.valid()) {
      mutations.modelHooks.applyContents(newHandle);
    }
  }
  return result;
}

Expected<void, DomError> XMLNode::appendChildWithoutReport(const XMLNode& child) {
  const EntityHandle handle = liveHandle();
  const EntityHandle childHandle = child.liveHandle();
  Expected<void, DomError> result = CheckCanInsertXmlChild(handle, childHandle, EntityHandle());
  if (!result) {
    return result;
  }
  auto& mutations = handle.registry()->ctx().get<donner::components::TreeMutationContext>();
  if (mutations.hasObserver()) {
    std::vector<donner::components::TreeChange> group{
        donner::components::TreeChange::InsertNode(handle, childHandle)};
    return ExecuteTreeChanges(*handle.registry(), group);
  }
  EmptyValueOfParentLeftByText(child, handle.entity());
  mutations.appendChild(handle, childHandle);
  if (auto* xmlCtx = handle.registry()->ctx().find<XMLDocumentContext>()) {
    xmlCtx->attachedCountsValid = false;
  }
  if (mutations.modelHooks.applyContents) {
    if (handle.valid()) {
      mutations.modelHooks.applyContents(handle);
    }
    if (childHandle.valid()) {
      mutations.modelHooks.applyContents(childHandle);
    }
  }
  return result;
}

Expected<void, DomError> XMLNode::replaceChildWithoutReport(const XMLNode& newChild,
                                                            const XMLNode& oldChild) {
  const EntityHandle handle = liveHandle();
  const EntityHandle newHandle = newChild.liveHandle();
  const EntityHandle oldHandle = oldChild.liveHandle();
  Expected<void, DomError> result = CheckCanInsertXmlChild(handle, newHandle, oldHandle);
  if (!result || newHandle.entity() == oldHandle.entity()) {
    return result;
  }
  auto& mutations = handle.registry()->ctx().get<donner::components::TreeMutationContext>();
  if (mutations.hasObserver()) {
    Entity next = oldHandle.get<TreeComponent>().nextSibling();
    if (next == newHandle.entity()) {
      next = newHandle.get<TreeComponent>().nextSibling();
    }
    const EntityHandle nextHandle =
        next == entt::null ? EntityHandle() : EntityHandle(*handle.registry(), next);
    std::vector<donner::components::TreeChange> group{
        donner::components::TreeChange::RemoveNode(handle, oldHandle),
        donner::components::TreeChange::InsertNode(handle, newHandle, nextHandle)};
    return ExecuteTreeChanges(*handle.registry(), group);
  }
  EmptyValueOfParentLeftByText(newChild, handle.entity());
  EmptyValueOfParentLeftByText(oldChild);
  mutations.replaceChild(handle, newHandle, oldHandle);
  if (auto* xmlCtx = handle.registry()->ctx().find<XMLDocumentContext>()) {
    xmlCtx->attachedCountsValid = false;
  }
  if (mutations.modelHooks.applyContents) {
    if (handle.valid()) {
      mutations.modelHooks.applyContents(handle);
    }
    if (newHandle.valid()) {
      mutations.modelHooks.applyContents(newHandle);
    }
  }
  return result;
}

namespace {

/// Make an insertion of \p inserted, and report it through
/// \ref donner::components::TreeMutationContext::directChange. \p change checks that the nodes
/// still exist, because the callback can lock the document first.
void ReportInsertion(const XMLNode& inserted, const std::function<void()>& change) {
  const Registry* registry = inserted.entityHandle().registry();
  const auto* mutations =
      registry ? &registry->ctx().get<donner::components::TreeMutationContext>() : nullptr;
  if (mutations && mutations->directChange) {
    mutations->directChange(change, inserted.entityHandle());
  } else {
    change();
  }
}

}  // namespace

Expected<void, DomError> XMLNode::insertBefore(const XMLNode& newNode,
                                               std::optional<XMLNode> referenceNode) {
  const EntityHandle refHandle = referenceNode ? referenceNode->liveHandle() : EntityHandle();
  Expected<void, DomError> result = CheckInsertion(liveHandle(), newNode.liveHandle(), refHandle);
  if (result && newNode.liveHandle().entity() != refHandle.entity()) {
    ReportInsertion(newNode, [&] { result = insertBeforeWithoutReport(newNode, referenceNode); });
  }
  return result;
}

Expected<void, DomError> XMLNode::appendChild(const XMLNode& child) {
  Expected<void, DomError> result =
      CheckInsertion(liveHandle(), child.liveHandle(), EntityHandle());
  if (result) {
    ReportInsertion(child, [&] { result = appendChildWithoutReport(child); });
  }
  return result;
}

Expected<void, DomError> XMLNode::replaceChild(const XMLNode& newChild, const XMLNode& oldChild) {
  Expected<void, DomError> result =
      CheckInsertion(liveHandle(), newChild.liveHandle(), oldChild.liveHandle());
  if (result && newChild.liveHandle().entity() != oldChild.liveHandle().entity()) {
    ReportInsertion(newChild, [&] { result = replaceChildWithoutReport(newChild, oldChild); });
  }
  return result;
}

Expected<void, DomError> XMLNode::removeChild(const XMLNode& child) {
  const EntityHandle handle = liveHandle();
  const EntityHandle childHandle = child.liveHandle();
  Expected<void, DomError> result = CheckIsXmlChild(handle, childHandle);
  if (!result) {
    return result;
  }
  auto& mutations = handle.registry()->ctx().get<donner::components::TreeMutationContext>();
  if (mutations.hasObserver()) {
    std::vector<donner::components::TreeChange> group{
        donner::components::TreeChange::RemoveNode(handle, childHandle)};
    return ExecuteTreeChanges(*handle.registry(), group);
  }
  EmptyValueOfParentLeftByText(child);
  mutations.removeChild(handle, childHandle);
  if (auto* xmlCtx = handle.registry()->ctx().find<XMLDocumentContext>()) {
    xmlCtx->attachedCountsValid = false;
  }
  if (mutations.modelHooks.applyContents) {
    if (handle.valid()) {
      mutations.modelHooks.applyContents(handle);
    }
    if (childHandle.valid()) {
      mutations.modelHooks.applyContents(childHandle);
    }
  }
  return result;
}

void XMLNode::remove() {
  const EntityHandle handle = liveHandle();
  const Entity parent = handle.get<TreeComponent>().parent();
  auto& mutations = handle.registry()->ctx().get<donner::components::TreeMutationContext>();
  if (mutations.hasObserver() && parent != entt::null) {
    const EntityHandle parentHandle(*handle.registry(), parent);
    std::vector<donner::components::TreeChange> group{
        donner::components::TreeChange::RemoveNode(parentHandle, handle)};
    (void)ExecuteTreeChanges(*handle.registry(), group);
    return;
  }
  EmptyValueOfParentLeftByText(*this);
  mutations.remove(handle);
  if (auto* xmlCtx = handle.registry()->ctx().find<XMLDocumentContext>()) {
    xmlCtx->attachedCountsValid = false;
  }
  if (mutations.modelHooks.applyContents && parent != entt::null &&
      handle.registry()->valid(parent)) {
    mutations.modelHooks.applyContents(EntityHandle(*handle.registry(), parent));
  }
}

void XMLNode::removeForProjection() {
  const EntityHandle handle = liveHandle();
  clearSourceLocation();
  auto& mutations = handle.registry()->ctx().get<donner::components::TreeMutationContext>();
  mutations.remove(handle);
}

std::vector<XMLNode::ProjectedTextChild> XMLNode::projectedTextChildren() const {
  return {};
}

std::vector<XMLNode> XMLNode::replaceDirectText(std::span<const DirectTextPiece> pieces) {
  std::vector<XMLNode> oldText;
  std::vector<XMLNode> elements;
  for (std::optional<XMLNode> child = firstChild(); child; child = child->nextSibling()) {
    if (child->type() == Type::Element) {
      elements.push_back(*child);
    } else if (child->type() == Type::Data || child->type() == Type::CData) {
      oldText.push_back(*child);
    }
  }
  for (XMLNode& text : oldText) {
    text.remove();
  }

  Registry& registry = *liveHandle().registry();
  if (registry.view<XMLNodeTypeComponent>().size() + pieces.size() >
      registry.ctx().get<XMLDocumentContext>().maximumSourceEditTreeNodes) {
    return {};
  }
  std::vector<XMLNode> newText;
  for (const DirectTextPiece& piece : pieces) {
    const XMLNode text(EntityHandle(registry, CreateEntity(registry, Type::Data)));
    text.liveHandle().emplace<components::XMLValueComponent>().value = piece.value;
    insertBeforeWithoutReport(text, piece.elementsBefore < elements.size()
                                        ? std::make_optional(elements[piece.elementsBefore])
                                        : std::nullopt);
    newText.push_back(text);
  }
  return newText;
}

std::optional<FileOffset> XMLNode::sourceStartOffset() const {
  const EntityHandle handle = liveHandle();
  const std::optional<SourceRange> location = getNodeLocation();
  if (const auto* loc = handle.try_get<ParsedNodeLocation>();
      loc != nullptr && loc->startOffset.has_value()) {
    if (!location.has_value() ||
        (!location->start.lineInfo.has_value() && loc->startOffset->lineInfo.has_value() &&
         location->start.offset == loc->startOffset->offset)) {
      return loc->startOffset;
    }
  }
  if (location.has_value()) {
    return location->start;
  }
  return std::nullopt;
}

void XMLNode::setSourceStartOffset(FileOffset offset) {
  liveHandle().get_or_emplace<ParsedNodeLocation>().startOffset = offset;
}

std::optional<FileOffset> XMLNode::sourceEndOffset() const {
  const EntityHandle handle = liveHandle();
  if (const std::optional<SourceRange> location = getNodeLocation()) {
    return location->end;
  }
  if (const auto* loc = handle.try_get<ParsedNodeLocation>()) {
    return loc->endOffset;
  }
  return std::nullopt;
}

void XMLNode::setSourceEndOffset(FileOffset offset) {
  liveHandle().get_or_emplace<ParsedNodeLocation>().endOffset = offset;
}

void XMLNode::setOpeningTagLocation(SourceRange range) {
  liveHandle().get_or_emplace<ParsedNodeLocation>().openingTagRange = range;
}

void XMLNode::clearOpeningTagLocation() {
  if (auto* loc = liveHandle().try_get<ParsedNodeLocation>()) {
    loc->openingTagRange = std::nullopt;
  }
}

void XMLNode::setClosingTagLocation(SourceRange range) {
  liveHandle().get_or_emplace<ParsedNodeLocation>().closingTagRange = range;
}

void XMLNode::clearClosingTagLocation() {
  if (auto* loc = liveHandle().try_get<ParsedNodeLocation>()) {
    loc->closingTagRange = std::nullopt;
  }
}

void XMLNode::setValueLocation(SourceRange range) {
  auto& loc = liveHandle().get_or_emplace<ParsedNodeLocation>();
  loc.valueRange = range;
  loc.valueIsLiteral = false;
}

void XMLNode::setTextLocation(SourceRange range, std::string_view source) {
  const std::optional<RcString> text = value();
  auto& loc = liveHandle().get_or_emplace<ParsedNodeLocation>();
  loc.valueRange = range;
  loc.valueIsLiteral = text.has_value() && source == std::string_view(*text);
}

void XMLNode::clearValueLocation() {
  if (auto* loc = liveHandle().try_get<ParsedNodeLocation>()) {
    loc->valueRange = std::nullopt;
  }
}

void XMLNode::clearSourceLocation() {
  const EntityHandle handle = liveHandle();
  if (auto* attributes = handle.try_get<AttributesComponent>()) {
    SmallVector<XMLQualifiedNameRef, 10> names = attributes->attributes();
    for (const XMLQualifiedNameRef& name : names) {
      clearAttributeSourceLocation(name);
    }
  }
  handle.remove<ParsedNodeLocation>();
}

Entity XMLNode::CreateEntity(Registry& registry, Type type, const XMLQualifiedNameRef& tagName) {
  Entity entity = registry.create();
  registry.emplace<TreeComponent>(entity, tagName);
  registry.emplace<XMLNodeTypeComponent>(entity, type);
  return EntityHandle(registry, entity);
}

Expected<std::string, WriteError> WriteXmlNode(const XMLNode& node) {
  return internal::WriteXmlEntity(node.entityHandle());
}

}  // namespace donner::xml
