#include "donner/svg/source/SourceView.h"

#include <algorithm>
#include <limits>
#include <ostream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "donner/base/encoding/Decompress.h"
#include "donner/base/xml/XMLEscape.h"
#include "donner/base/xml/XMLNode.h"
#include "donner/base/xml/XMLNodeTypeComponent.h"
#include "donner/base/xml/XMLParser.h"
#include "donner/base/xml/XMLTokenizer.h"
#include "donner/base/xml/components/TreeComponent.h"
#include "donner/base/xml/components/TreeMutationContext.h"
#include "donner/base/xml/components/XMLDocumentContext.h"
#include "donner/base/xml/components/XMLValueComponent.h"
#include "donner/base/xml/internal/XMLWriterEntity.h"
#include "donner/svg/InsertedSvgNames.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/SVGStyleElement.h"
#include "donner/svg/SVGWriter.h"
#include "donner/svg/components/ElementTypeComponent.h"
#include "donner/svg/components/SVGDocumentContext.h"
#include "donner/svg/components/TreeMutation.h"
#include "donner/svg/source/SourceViewInternal.h"

namespace donner::svg::source {
namespace {

using donner::components::TreeComponent;
using donner::components::TreeMutationContext;
using xml::XMLToken;
using xml::XMLTokenType;

bool IsCharRefEntity(std::string_view tokenText) {
  return tokenText.starts_with("&#");
}

bool IsPredefinedEntity(std::string_view tokenText) {
  return tokenText == "&amp;" || tokenText == "&lt;" || tokenText == "&gt;" ||
         tokenText == "&quot;" || tokenText == "&apos;";
}

bool IsContentToken(XMLTokenType type) {
  return type == XMLTokenType::TextContent || type == XMLTokenType::EntityRef ||
         type == XMLTokenType::CData || type == XMLTokenType::Comment ||
         type == XMLTokenType::ProcessingInstruction || type == XMLTokenType::Doctype;
}

struct LengthAssigner {
  Registry& registry;
  Entity rootEntity;
  std::string_view source;
  std::vector<Entity> stack;
  std::vector<std::size_t> startOffsets;
  Entity cursorParent = entt::null;
  Entity cursorNext = entt::null;
  Entity emptyText = entt::null;
  bool inOpeningTag = false;
  bool checkOpeningTagName = false;
  bool inClosingTag = false;
  bool inDataNode = false;
  bool inEntityExpandedRun = false;
  bool allowEntityExpanded = false;
  bool hasEntityExpandedElements = false;
  std::size_t tagStart = 0;
  std::optional<std::size_t> rootStart;
  std::optional<std::size_t> rootEnd;
  bool ok = true;

  Entity firstXmlChild(Entity parent) const {
    for (Entity cur = registry.get<TreeComponent>(parent).firstChild(); cur != entt::null;
         cur = registry.get<TreeComponent>(cur).nextSibling()) {
      if (IsXmlSourceEntity(registry, cur)) {
        return cur;
      }
    }
    return entt::null;
  }

  Entity nextXmlSibling(Entity entity) const {
    for (Entity cur = registry.get<TreeComponent>(entity).nextSibling(); cur != entt::null;
         cur = registry.get<TreeComponent>(cur).nextSibling()) {
      if (IsXmlSourceEntity(registry, cur)) {
        return cur;
      }
    }
    return entt::null;
  }

  bool isDataNode(Entity entity) const {
    if (entity == entt::null) {
      return false;
    }
    const auto node = xml::XMLNode::TryCast(EntityHandle(registry, entity));
    return node.has_value() && node->type() == xml::XMLNode::Type::Data;
  }

  /// Whether \p entity is a text node without characters.
  bool isEmptyDataNode(Entity entity) const {
    if (!isDataNode(entity)) {
      return false;
    }
    const auto node = xml::XMLNode::TryCast(EntityHandle(registry, entity));
    return node->value().value_or(RcString()).empty();
  }

  bool isEntityExpandedNode(Entity entity) const {
    if (!allowEntityExpanded || entity == entt::null) {
      return false;
    }
    if (const auto* len = registry.try_get<SourceNodeLengths>(entity); len != nullptr) {
      return len->fromEntityExpansion;
    }
    const auto node = xml::XMLNode::TryCast(EntityHandle(registry, entity));
    return node.has_value() && StartsInsideEntity(*node);
  }

  /// The next node if it is in the innermost open element. Behind the last child of that element,
  /// the cursor is already at a node of an outer element.
  Entity nextInOpenElement() const {
    return cursorNext != entt::null &&
                   registry.get<TreeComponent>(cursorNext).parent() == stack.back()
               ? cursorNext
               : Entity(entt::null);
  }

  void zeroLengthsRecursive(Entity root, bool fromEntityExpansion = false) {
    std::vector<Entity> pending{root};
    while (!pending.empty()) {
      const Entity entity = pending.back();
      pending.pop_back();
      registry.emplace_or_replace<SourceNodeLengths>(
          entity, SourceNodeLengths{.fromEntityExpansion = fromEntityExpansion});
      for (Entity child = firstXmlChild(entity); child != entt::null;
           child = nextXmlSibling(child)) {
        pending.push_back(child);
      }
    }
  }

  /// Give the nodes from references at the cursor no bytes, and go behind them.
  void passEntityExpandedNodes() {
    while (cursorNext != entt::null && isEntityExpandedNode(cursorNext)) {
      hasEntityExpandedElements = true;
      zeroLengthsRecursive(cursorNext, /*fromEntityExpansion=*/true);
      cursorNext = nextXmlSibling(cursorNext);
    }
  }

  /// Give \p runBytes, the bytes of references, to the nodes from them. If \p textFollows, text of
  /// the source continues the last node, which then belongs to that text.
  void assignEntityExpandedRunBytes(std::size_t runBytes, bool textFollows) {
    const Entity first = cursorNext;
    if (first == entt::null) {
      return;
    }
    Entity last = first;
    for (Entity cur = nextXmlSibling(first); isEntityExpandedNode(cur); cur = nextXmlSibling(cur)) {
      last = cur;
    }
    passEntityExpandedNodes();
    registry.emplace_or_replace<SourceNodeLengths>(
        first, SourceNodeLengths{.totalBytes = runBytes, .fromEntityExpansion = true});
    if (textFollows && last != first && isDataNode(last)) {
      cursorNext = last;
    }
    popToNextSibling();
  }

  /// Give \p bytes, those of a reference to an empty entity or of a document type declaration, to a
  /// text without characters, because the document has no node for them. Those next to each other
  /// share one.
  void addEmptyText(std::size_t bytes) {
    const Entity parent = stack.back();
    const Entity next = nextInOpenElement();
    const Entity previous = next != entt::null ? registry.get<TreeComponent>(next).previousSibling()
                                               : registry.get<TreeComponent>(parent).lastChild();
    if (previous == entt::null || previous != emptyText) {
      emptyText = registry.create();
      registry.emplace<TreeComponent>(emptyText, xml::XMLQualifiedNameRef(""));
      registry.emplace<xml::components::XMLNodeTypeComponent>(emptyText, xml::XMLNode::Type::Data);
      registry.emplace<xml::components::XMLValueComponent>(emptyText);
      registry.emplace<SourceNodeLengths>(emptyText);
      InvalidateChildByteBlocks(registry, parent);
      components::ScopedSuppressProjectedContentRefresh suppressRefresh(registry);
      const EntityHandle place = next != entt::null ? EntityHandle(registry, next) : EntityHandle();
      const EntityHandle target(registry, parent);
      const EntityHandle node(registry, emptyText);
      registry.ctx().get<TreeMutationContext>().insertBefore(target, node, place);
    }
    registry.get<SourceNodeLengths>(emptyText).totalBytes += bytes;
  }

  /// The text nodes at the cursor that belong to the text in front of the current token.
  std::vector<Entity> collectDataRun() const {
    std::vector<Entity> dataRun;
    for (Entity cur = cursorNext; cur != entt::null && isDataNode(cur); cur = nextXmlSibling(cur)) {
      dataRun.push_back(cur);
      if (inFrontOfDoctype) {
        // INVARIANT: The document has no node for the declaration, so the next text node can be the
        // text behind it. The parser makes one node for the text in front of it.
        break;
      }
    }
    return dataRun;
  }

  void assignDataRunBytes(std::size_t runBytes) {
    const std::vector<Entity> dataRun = collectDataRun();
    if (dataRun.empty()) {
      return;
    }
    std::size_t remaining = runBytes;
    for (std::size_t i = 0; i + 1 < dataRun.size(); ++i) {
      std::size_t pieceBytes = 0;
      const auto node = xml::XMLNode::TryCast(EntityHandle(registry, dataRun[i]));
      if (node.has_value()) {
        if (const std::optional<RcString> val = node->value(); val.has_value() && !val->empty()) {
          const std::optional<RcString> escaped = xml::EscapeTextContent(*val);
          pieceBytes = std::min(remaining, escaped.has_value() ? escaped->size() : val->size());
        }
      }
      registry.emplace_or_replace<SourceNodeLengths>(dataRun[i],
                                                     SourceNodeLengths{.totalBytes = pieceBytes});
      remaining -= pieceBytes;
    }
    registry.emplace_or_replace<SourceNodeLengths>(dataRun.back(),
                                                   SourceNodeLengths{.totalBytes = remaining});
    cursorNext = nextXmlSibling(dataRun.back());
    const Entity behindText = cursorNext;
    // INVARIANT: References next to text belong to the text, so the nodes from them have no bytes.
    passEntityExpandedNodes();
    const bool canBeBehindDoctype = inFrontOfDoctype && cursorNext == behindText;
    if (allowEntityExpanded && !textBehindReference && !canBeBehindDoctype) {
      passRemainingText();
    }
    popToNextSibling();
  }

  /// Give the text nodes that are left in front of the next markup no bytes, and go behind them.
  /// Otherwise they would be taken for the next element. Their text belongs to the bytes of the
  /// reference, so they count as nodes from it and cannot be edited on the canvas.
  void passRemainingText() {
    while (isDataNode(nextInOpenElement())) {
      zeroLengthsRecursive(cursorNext, /*fromEntityExpansion=*/true);
      cursorNext = nextXmlSibling(cursorNext);
      passEntityExpandedNodes();
    }
  }

  /// Whether \p token, text of the source behind a reference, starts another text node than the
  /// reference: the entity has text and ends with an element.
  bool startsTextBehindEntity(std::string_view token) {
    if (!textBehindEntity.has_value()) {
      textBehindEntity = findTextBehindEntity();
    }
    if (*textBehindEntity == entt::null) {
      return false;
    }
    const auto node = xml::XMLNode::TryCast(EntityHandle(registry, *textBehindEntity));
    if (!node.has_value()) {
      return false;
    }
    // INVARIANT: The parser keeps line breaks as they are in the source, also those with a carriage
    // return, so the text of the source and the value have the same bytes.
    const RcString value = node->value().value_or(RcString());
    return std::string_view(value).starts_with(token);
  }

  /// The text node behind the nodes from references that follow the text at the cursor, or null.
  Entity findTextBehindEntity() const {
    Entity next = cursorNext;
    while (next != entt::null && isDataNode(next)) {
      next = nextXmlSibling(next);
    }
    const Entity firstExpanded = next;
    while (next != entt::null && isEntityExpandedNode(next)) {
      next = nextXmlSibling(next);
    }
    return next != firstExpanded && isDataNode(next) ? next : Entity(entt::null);
  }

  void skipEmptyDataNodes() {
    while (isEmptyDataNode(cursorNext)) {
      registry.emplace_or_replace<SourceNodeLengths>(cursorNext,
                                                     SourceNodeLengths{.totalBytes = 0});
      cursorNext = nextXmlSibling(cursorNext);
    }
  }

  /// Give the bytes read since the last markup to their nodes. \p textFollows says whether the next
  /// token is text.
  void flushDataNode(bool textFollows = false) {
    if (inEntityExpandedRun) {
      inEntityExpandedRun = false;
      const std::size_t runBytes = pendingDataBytes;
      pendingDataBytes = 0;
      assignEntityExpandedRunBytes(runBytes, textFollows);
      return;
    }
    if (!inDataNode) {
      skipEmptyDataNodes();
      return;
    }
    inDataNode = false;
    textBehindEntity.reset();
    const std::size_t runBytes = pendingDataBytes;
    pendingDataBytes = 0;
    assignDataRunBytes(runBytes);
  }

  std::size_t pendingDataBytes = 0;
  /// Type of the last text or reference. Only valid if \ref inDataNode is true.
  XMLTokenType lastTextToken = XMLTokenType::TextContent;
  /// Whether the text in front of the current token ends at a reference, and more text follows.
  bool textBehindReference = false;
  /// Whether the current token is a document type declaration.
  bool inFrontOfDoctype = false;
  /// Result of \ref findTextBehindEntity for the current text.
  std::optional<Entity> textBehindEntity;

  void popToNextSibling() {
    while (cursorNext == entt::null && cursorParent != entt::null && cursorParent != rootEntity) {
      const auto& pTree = registry.get<TreeComponent>(cursorParent);
      cursorNext = nextXmlSibling(cursorParent);
      cursorParent = pTree.parent();
    }
  }

  void finishElement(Entity el, std::size_t elEnd) {
    if (stack.empty()) {
      rootEnd = elEnd;
      return;
    }
    cursorParent = registry.get<TreeComponent>(el).parent();
    cursorNext = nextXmlSibling(el);
    popToNextSibling();
  }

  void onTagOpen(std::size_t start, std::string_view text) {
    flushDataNode();
    if (text == "</") {
      inClosingTag = true;
      tagStart = start;
      return;
    }
    if (stack.empty()) {
      if (rootStart.has_value()) {
        return;
      }
      rootStart = start;
      cursorNext = rootEntity;
      cursorParent = entt::null;
    } else if (cursorNext == entt::null) {
      ok = false;
      return;
    }
    inOpeningTag = true;
    checkOpeningTagName = true;
    tagStart = start;
    stack.push_back(cursorNext);
    startOffsets.push_back(start);
  }

  void onOpeningTagToken(XMLTokenType type, std::size_t start, std::size_t end) {
    if (checkOpeningTagName && type == XMLTokenType::TagName) {
      checkOpeningTagName = false;
      const Entity el = stack.back();
      const std::string expectedTag = registry.get<TreeComponent>(el).tagName().toString();
      if (source.substr(start, end - start) != expectedTag) {
        ok = false;
      }
      return;
    }
    if (type == XMLTokenType::TagSelfClose) {
      const Entity el = stack.back();
      stack.pop_back();
      startOffsets.pop_back();
      if (firstXmlChild(el) != entt::null) {
        ok = false;
        return;
      }
      const std::size_t len = end - tagStart;
      registry.emplace_or_replace<SourceNodeLengths>(
          el, SourceNodeLengths{.totalBytes = len, .openingTagBytes = len, .closingTagBytes = 0});
      inOpeningTag = false;
      finishElement(el, end);
      return;
    }
    if (type == XMLTokenType::TagClose) {
      const Entity el = stack.back();
      registry.emplace_or_replace<SourceNodeLengths>(
          el, SourceNodeLengths{.openingTagBytes = end - tagStart});
      inOpeningTag = false;
      cursorParent = el;
      cursorNext = firstXmlChild(el);
    }
  }

  void onClosingTagToken(XMLTokenType type, std::size_t end) {
    if (type != XMLTokenType::TagClose) {
      return;
    }
    inClosingTag = false;
    if (stack.empty()) {
      ok = false;
      return;
    }
    const Entity el = stack.back();
    const std::size_t elStart = startOffsets.back();
    flushDataNode();
    if (cursorParent == el && cursorNext != entt::null) {
      ok = false;
      return;
    }
    stack.pop_back();
    startOffsets.pop_back();
    auto& lengths = registry.get_or_emplace<SourceNodeLengths>(el);
    lengths.closingTagBytes = end - tagStart;
    lengths.totalBytes = end - elStart;
    EnsureChildByteBlocksForWideParent(registry, el);
    finishElement(el, end);
  }

  void recordTokenLength(std::size_t start, std::size_t end) {
    registry.emplace_or_replace<SourceNodeLengths>(cursorNext,
                                                   SourceNodeLengths{.totalBytes = end - start});
    cursorNext = nextXmlSibling(cursorNext);
    popToNextSibling();
  }

  bool tryAccumulateEntityOrData(XMLTokenType type, std::size_t start, std::size_t end) {
    if (type == XMLTokenType::EntityRef && !inDataNode &&
        (inEntityExpandedRun || isEntityExpandedNode(nextInOpenElement()))) {
      inEntityExpandedRun = true;
      hasEntityExpandedElements = true;
      pendingDataBytes += (end - start);
      return true;
    }
    if (inEntityExpandedRun) {
      flushDataNode(/*textFollows=*/type == XMLTokenType::TextContent);
    }
    return false;
  }

  void onTextToken(XMLTokenType type, std::size_t start, std::size_t end) {
    const std::size_t bytes = end - start;
    if (inDataNode && lastTextToken == XMLTokenType::EntityRef &&
        type == XMLTokenType::TextContent && startsTextBehindEntity(source.substr(start, bytes))) {
      textBehindReference = true;
      flushDataNode();
      textBehindReference = false;
    }
    lastTextToken = type;
    if (isDataNode(nextInOpenElement())) {
      inDataNode = true;
      pendingDataBytes += bytes;
    } else if (type == XMLTokenType::EntityRef && allowEntityExpanded) {
      addEmptyText(bytes);
    }
  }

  /// Give the \p bytes of a document type declaration in the content of an element to a text
  /// without characters: the next node, if the lengths of this element are assigned again, or a new
  /// one.
  void onDoctypeToken(std::size_t bytes) {
    if (inDataNode) {
      inFrontOfDoctype = true;
      flushDataNode();
      inFrontOfDoctype = false;
    }
    if (!isEmptyDataNode(nextInOpenElement())) {
      addEmptyText(bytes);
      return;
    }
    registry.emplace_or_replace<SourceNodeLengths>(cursorNext,
                                                   SourceNodeLengths{.totalBytes = bytes});
    cursorNext = nextXmlSibling(cursorNext);
    popToNextSibling();
  }

  void onContentToken(XMLTokenType type, std::size_t start, std::size_t end) {
    if (stack.empty() || tryAccumulateEntityOrData(type, start, end)) {
      return;
    }
    if (type == XMLTokenType::TextContent || type == XMLTokenType::EntityRef) {
      onTextToken(type, start, end);
      return;
    }
    if (type == XMLTokenType::Doctype) {
      onDoctypeToken(end - start);
      return;
    }
    if (cursorNext == entt::null) {
      return;
    }
    const auto node = xml::XMLNode::TryCast(EntityHandle(registry, cursorNext));
    if (!node.has_value() || node->type() == xml::XMLNode::Type::Element) {
      return;
    }
    flushDataNode();
    if (cursorNext != entt::null) {
      recordTokenLength(start, end);
    }
  }

  void onToken(const XMLToken& token) {
    if (!ok || !token.range.start.offset.has_value() || !token.range.end.offset.has_value()) {
      return;
    }
    const std::size_t start = *token.range.start.offset;
    const std::size_t end = *token.range.end.offset;
    if (token.type == XMLTokenType::TagOpen) {
      onTagOpen(start, token.text(source));
    } else if (inOpeningTag) {
      onOpeningTagToken(token.type, start, end);
    } else if (inClosingTag) {
      onClosingTagToken(token.type, end);
    } else if (IsContentToken(token.type)) {
      onContentToken(token.type, start, end);
    }
  }
};

/// Start and end of a part of a text.
using ByteRange = std::pair<std::size_t, std::size_t>;

/// The first document type declaration that the parser found, if it is in a text of \p size bytes.
std::optional<ByteRange> ParsedDoctypeRange(const Registry& registry, std::size_t size) {
  const auto* context = registry.ctx().find<xml::components::XMLDocumentContext>();
  if (context == nullptr || context->doctypeRanges.empty()) {
    return std::nullopt;
  }
  const SourceRange& range = context->doctypeRanges.front();
  if (!range.start.offset.has_value() || !range.end.offset.has_value() ||
      *range.start.offset > *range.end.offset || *range.end.offset > size) {
    return std::nullopt;
  }
  return ByteRange(*range.start.offset, *range.end.offset);
}

/// The place of the first document type declaration in the \p size bytes that start at \p base.
std::optional<ByteRange> ParsedDoctypeRangeInPart(const Registry& registry, std::size_t base,
                                                  std::size_t size) {
  const std::optional<ByteRange> range = ParsedDoctypeRange(registry, base + size);
  if (!range.has_value() || range->first < base) {
    return std::nullopt;
  }
  return ByteRange(range->first - base, range->second - base);
}

/// Call \p sink for each token of \p source between \p start and \p end. A document type
/// declaration in it is not the first one of the document, so its entities are not read.
template <typename Sink>
void TokenizePart(std::string_view source, std::size_t start, std::size_t end, const Sink& sink) {
  xml::detail::XMLTokenizerImpl tokenizer(source.substr(start, end - start),
                                          /*readEntityDeclarations=*/false);
  tokenizer.run([&](const XMLToken& token) {
    const SourceRange& range = token.range;
    if (range.start.offset.has_value() && range.end.offset.has_value()) {
      sink(XMLToken{token.type, SourceRange{FileOffset::Offset(start + *range.start.offset),
                                            FileOffset::Offset(start + *range.end.offset)}});
    }
  });
}

/// Call \p sink for each token of \p source, which has a document type declaration at \p doctype.
template <typename Sink>
void TokenizeDocument(std::string_view source, const std::optional<ByteRange>& doctype,
                      const Sink& sink) {
  if (!doctype.has_value()) {
    TokenizePart(source, 0, source.size(), sink);
    return;
  }
  // INVARIANT: Use the end that the parser found. The tokenizer accepts text that is not valid, and
  // can find another end.
  TokenizePart(source, 0, doctype->first, sink);
  sink(XMLToken{XMLTokenType::Doctype, SourceRange{FileOffset::Offset(doctype->first),
                                                   FileOffset::Offset(doctype->second)}});
  TokenizePart(source, doctype->second, source.size(), sink);
}

bool AssignLengthsFromTokens(Registry& registry, Entity rootEntity, std::string_view source,
                             std::size_t& outPrologBytes, std::size_t& outEpilogBytes,
                             bool allowEntityExpanded, bool* outHasEntityExpanded,
                             const std::optional<ByteRange>& doctype) {
  LengthAssigner assigner{registry, rootEntity, source};
  assigner.allowEntityExpanded = allowEntityExpanded;
  TokenizeDocument(source, doctype, [&](const XMLToken& token) { assigner.onToken(token); });
  if (!assigner.ok || !assigner.rootStart.has_value() || !assigner.rootEnd.has_value() ||
      !assigner.stack.empty()) {
    return false;
  }
  outPrologBytes = *assigner.rootStart;
  outEpilogBytes = source.size() - *assigner.rootEnd;
  if (outHasEntityExpanded != nullptr) {
    *outHasEntityExpanded = assigner.hasEntityExpandedElements;
  }
  return true;
}

struct AttrScanner {
  std::string_view fullSource;
  std::string_view tag;
  std::size_t tagStart;
  std::string_view targetName;
  std::vector<LocatedAttribute> found;
  std::size_t wsStart = 0;
  std::optional<std::size_t> pendingAttrStart;
  bool matched = false;

  void onToken(const XMLToken& token) {
    if (!token.range.start.offset.has_value() || !token.range.end.offset.has_value()) {
      return;
    }
    const std::size_t s = tagStart + *token.range.start.offset;
    const std::size_t e = tagStart + *token.range.end.offset;
    if (token.type == XMLTokenType::Whitespace && !pendingAttrStart.has_value()) {
      wsStart = s;
    } else if (token.type == XMLTokenType::AttributeName) {
      pendingAttrStart = s;
      matched = (token.text(tag) == targetName);
      wsStart = wsStart == 0 ? s : wsStart;
    } else if (token.type == XMLTokenType::AttributeValue && pendingAttrStart.has_value()) {
      finishValue(s, e);
    }
  }

  void finishValue(std::size_t s, std::size_t e) {
    if (matched && e >= s + 2) {
      found.push_back(LocatedAttribute{
          .fullRange = SourceRange{FileOffset::Offset(*pendingAttrStart), FileOffset::Offset(e)},
          .valueRange = SourceRange{FileOffset::Offset(s + 1), FileOffset::Offset(e - 1)},
          .quote = fullSource[s],
          .leadingWhitespaceStart = wsStart,
      });
    }
    pendingAttrStart.reset();
    matched = false;
    wsStart = 0;
  }
};

/// All attributes with \p name in an opening tag, in order.
std::vector<LocatedAttribute> FindAttributesInOpeningTag(std::string_view source,
                                                         std::size_t tagStart, std::size_t tagEnd,
                                                         const xml::XMLQualifiedNameRef& name) {
  if (tagStart >= tagEnd || tagEnd > source.size()) {
    return {};
  }
  const std::string targetName = name.toString();
  const std::string_view tag = source.substr(tagStart, tagEnd - tagStart);
  AttrScanner scanner{source, tag, tagStart, targetName};
  xml::detail::XMLTokenizerImpl tokenizer(tag);
  tokenizer.run([&](const XMLToken& token) { scanner.onToken(token); });
  return std::move(scanner.found);
}

}  // namespace

std::optional<LocatedAttribute> FindAttributeInOpeningTag(std::string_view source,
                                                          std::size_t tagStart, std::size_t tagEnd,
                                                          const xml::XMLQualifiedNameRef& name) {
  const std::vector<LocatedAttribute> found =
      FindAttributesInOpeningTag(source, tagStart, tagEnd, name);
  return found.empty() ? std::nullopt : std::optional(found.back());
}

std::optional<SourceByteDelta> PlanAttributeRemoval(std::string_view source, std::size_t tagStart,
                                                    std::size_t tagEnd,
                                                    const xml::XMLQualifiedNameRef& name) {
  const std::vector<LocatedAttribute> found =
      FindAttributesInOpeningTag(source, tagStart, tagEnd, name);
  if (found.empty()) {
    return std::nullopt;
  }
  const std::size_t start = found.front().leadingWhitespaceStart;
  std::string kept;
  std::size_t cursor = start;
  for (const LocatedAttribute& attribute : found) {
    kept.append(source.substr(cursor, attribute.leadingWhitespaceStart - cursor));
    cursor = *attribute.fullRange.end.offset;
  }
  return SourceByteDelta{
      .start = start,
      .oldLength = cursor - start,
      .newText = std::move(kept),
      .oldText = std::string(source.substr(start, cursor - start)),
  };
}

std::optional<std::size_t> FindOpeningTagInsertOffset(std::string_view source, std::size_t tagStart,
                                                      std::size_t tagEnd) {
  if (tagStart >= tagEnd || tagEnd > source.size()) {
    return std::nullopt;
  }
  const std::string_view tag = source.substr(tagStart, tagEnd - tagStart);
  std::optional<std::size_t> insertOffset;
  xml::detail::XMLTokenizerImpl tokenizer(tag);
  tokenizer.run([&](const XMLToken& token) {
    if (!token.range.start.offset.has_value()) {
      return;
    }
    if (token.type == XMLTokenType::TagClose || token.type == XMLTokenType::TagSelfClose) {
      insertOffset = tagStart + *token.range.start.offset;
    }
  });
  return insertOffset;
}

void AppendCustomReferences(std::string_view text, std::vector<std::string_view>& out) {
  std::size_t begin = 0;
  for (std::size_t semi = text.find(';'); semi != std::string_view::npos;
       semi = text.find(';', begin)) {
    const std::string_view part = text.substr(begin, semi - begin + 1);
    begin = semi + 1;
    const std::size_t amp = part.rfind('&');
    if (amp == std::string_view::npos) {
      continue;
    }
    const std::string_view candidate = part.substr(amp);
    if (!IsCharRefEntity(candidate) && !IsPredefinedEntity(candidate)) {
      out.push_back(candidate);
    }
  }
}

std::vector<std::string_view> CustomReferencesInMarkup(std::string_view fragment) {
  std::vector<std::string_view> references;
  xml::detail::XMLTokenizerImpl tokenizer(fragment);
  tokenizer.run([&](const XMLToken& token) {
    if (token.type == XMLTokenType::EntityRef || token.type == XMLTokenType::AttributeValue) {
      AppendCustomReferences(token.text(fragment), references);
    }
  });
  return references;
}

bool ContainsEntityReference(std::string_view fragment) {
  return !CustomReferencesInMarkup(fragment).empty();
}

bool StartsInsideEntity(const xml::XMLNode& node) {
  const std::optional<FileOffset> start = node.sourceStartOffset();
  return start.has_value() ? !start->offset.has_value() : node.type() != xml::XMLNode::Type::Data;
}

std::string ExtractParsedDoctypeDeclarations(const Registry& reg, std::string_view source) {
  const std::optional<ByteRange> range = ParsedDoctypeRange(reg, source.size());
  return range.has_value() ? std::string(source.substr(range->first, range->second - range->first))
                           : std::string();
}

void CopyDoctypeContext(const Registry& from, Registry& to) {
  const auto* source = from.ctx().find<xml::components::XMLDocumentContext>();
  auto* target = to.ctx().find<xml::components::XMLDocumentContext>();
  if (source != nullptr && target != nullptr) {
    target->doctypeRanges = source->doctypeRanges;
    target->declaredDoctypeInternalSubset = source->declaredDoctypeInternalSubset;
  }
}

std::string ExtractDoctypeDeclaration(std::string_view prolog) {
  if (!MightMentionDoctype(prolog)) {
    return {};
  }
  xml::XMLParser::Options opts = xml::XMLParser::Options::ParseAll();
  opts.maximumInputSize = std::max<std::size_t>(opts.maximumInputSize, prolog.size());
  auto parsed = xml::XMLParser::Parse(prolog, opts);
  if (parsed.hasError()) {
    return {};
  }
  return ExtractParsedDoctypeDeclarations(parsed.result().registry(), prolog);
}

bool ContainsDoctype(std::string_view source) {
  return !ExtractDoctypeDeclaration(source).empty();
}

bool HasMisplacedDoctype(const SourceViewImpl& impl) {
  if (impl.doctypeDeclaration.empty() || !impl.lengthsValid) {
    return false;
  }
  const std::optional<ByteRange> range =
      ParsedDoctypeRange(impl.registry(), impl.sourceText.size());
  return !range.has_value() || range->first >= impl.prologBytes;
}

bool MightMentionDoctype(std::string_view fragment) {
  return fragment.find("DOCTYPE") != std::string_view::npos;
}

bool AssignSubtreeLengthsFromSource(Registry& registry, Entity rootEntity, std::string_view source,
                                    bool* outHasEntityExpanded, bool allowEntityExpanded) {
  bool rootWasBlockHead = false;
  if (const auto* existing = registry.try_get<SourceNodeLengths>(rootEntity)) {
    rootWasBlockHead = existing->isBlockHead;
  }
  InvalidateChildByteBlocks(registry, rootEntity);
  std::size_t prolog = 0;
  std::size_t epilog = 0;
  const bool ok = AssignLengthsFromTokens(registry, rootEntity, source, prolog, epilog,
                                          allowEntityExpanded, outHasEntityExpanded,
                                          /*doctype=*/std::nullopt);
  if (ok && rootWasBlockHead) {
    registry.get<SourceNodeLengths>(rootEntity).isBlockHead = true;
  }
  return ok;
}

bool IsEntityAttachedToRoot(const Registry& registry, Entity rootEntity, Entity entity) {
  for (Entity cur = entity; cur != entt::null && registry.valid(cur);
       cur = registry.get<TreeComponent>(cur).parent()) {
    if (cur == rootEntity) {
      return true;
    }
  }
  return false;
}

bool RegistryHasEntityExpandedNodes(const Registry& registry, Entity rootEntity) {
  for (const auto entity : registry.view<SourceNodeLengths>()) {
    if (registry.get<SourceNodeLengths>(entity).fromEntityExpansion &&
        IsEntityAttachedToRoot(registry, rootEntity, entity)) {
      return true;
    }
  }
  return false;
}

SourceViewImpl::SourceViewImpl(SVGDocument doc, std::string text, std::size_t prolog,
                               std::size_t epilog, const SourceView::Options& opts)
    : document(std::move(doc)),
      publicDocument(document),
      sourceText(std::move(text)),
      prologBytes(prolog),
      epilogBytes(epilog),
      options(opts),
      doctypeDeclaration(ExtractParsedDoctypeDeclarations(document.registry(), sourceText)),
      hasDoctypeOrEntities(!doctypeDeclaration.empty()),
      observer(*this) {}

Registry& SourceViewImpl::registry() {
  return document.handle()->registry();
}

const Registry& SourceViewImpl::registry() const {
  return document.handle()->registry();
}

Entity SourceViewImpl::rootEntity() const {
  return document.svgElement().unsafeEntityHandle().entity();
}

void SourceViewImpl::appendPendingByteDelta(SourceByteDelta delta, std::size_t coalesceFrom) {
  constexpr std::size_t kMaxPendingByteDeltas = 16384;
  constexpr std::size_t kMaxPendingByteDeltasBytes = 16u * 1024u * 1024u;
  if (pendingByteDeltasOverflowed) {
    return;
  }
  delta.changesPane = delta.changesPane && !retryingDrafts;
  const std::size_t deltaBytes = delta.newText.size() + delta.oldText.size();
  if (pendingByteDeltas.size() >= kMaxPendingByteDeltas ||
      pendingByteDeltasBytes + deltaBytes > kMaxPendingByteDeltasBytes) {
    pendingByteDeltas.clear();
    pendingByteDeltasBytes = 0;
    pendingByteDeltasOverflowed = true;
    return;
  }
  if (pendingByteDeltas.size() > coalesceFrom && pendingByteDeltas.back().oldLength == 0 &&
      delta.oldLength == 0 && delta.changesPane == pendingByteDeltas.back().changesPane &&
      delta.start == pendingByteDeltas.back().start + pendingByteDeltas.back().newText.size()) {
    pendingByteDeltas.back().newText.append(delta.newText);
    pendingByteDeltasBytes += delta.newText.size();
    return;
  }
  pendingByteDeltasBytes += deltaBytes;
  pendingByteDeltas.push_back(std::move(delta));
}

void SourceViewImpl::attachObserver() {
  Registry& reg = registry();
  if (!reg.ctx().contains<TreeMutationContext>()) {
    reg.ctx().emplace<TreeMutationContext>();
  }
  internal::UpgradeSvgTreeModelHooksForLiveEditing(reg);
  if (auto* xmlContext = reg.ctx().find<xml::components::XMLDocumentContext>()) {
    // INVARIANT: Changes that were made without an observer are not in the counts.
    xmlContext->attachedCountsValid = false;
  }
  reg.ctx().get<TreeMutationContext>().observer =
      std::shared_ptr<donner::components::TreeObserver>(shared_from_this(), &observer);
}

void SourceViewImpl::updateDoctypeDeclaration() {
  std::string declaration = ExtractParsedDoctypeDeclarations(registry(), sourceText);
  if (declaration == doctypeDeclaration) {
    return;
  }
  doctypeDeclaration = std::move(declaration);
  hasDoctypeOrEntities = !doctypeDeclaration.empty();
  // INVARIANT: The text of a removed node can have references. With other declarations they stand
  // for other values than those of the node, so the node has to be written from its values.
  registry().clear<RemovedNodeSourceCache>();
}

bool SourceViewImpl::initializeLengthsFromSource(bool allowEntityExpanded) {
  ClearAllChildByteBlocks(registry());
  lengthsValid = false;
  hasEntityExpandedElements = false;
  const bool ok = AssignLengthsFromTokens(
      registry(), rootEntity(), sourceText, prologBytes, epilogBytes, allowEntityExpanded,
      &hasEntityExpandedElements, ParsedDoctypeRange(registry(), sourceText.size()));
  lengthsValid = ok && VerifyNodeLengthSums(registry(), rootEntity());
  if (ok) {
    updateDoctypeDeclaration();
  }
  return lengthsValid;
}

bool SourceViewImpl::hasLengthsInsideSource() const {
  const auto* lengths = registry().try_get<SourceNodeLengths>(rootEntity());
  if (!lengthsValid || lengths == nullptr || !lengths->tagsFit()) {
    return false;
  }
  const std::size_t size = sourceText.size();
  return prologBytes <= size && epilogBytes <= size - prologBytes &&
         lengths->totalBytes <= size - prologBytes - epilogBytes;
}

std::optional<SourceRange> FindNthTokenRange(std::string_view slice, std::size_t baseOffset,
                                             XMLTokenType wantedType, std::size_t targetIndex,
                                             const std::optional<ByteRange>& doctype) {
  std::size_t seen = 0;
  std::optional<SourceRange> found;
  TokenizeDocument(slice, doctype, [&](const XMLToken& token) {
    if (found.has_value() || token.type != wantedType) {
      return;
    }
    if (seen == targetIndex) {
      found = SourceRange{FileOffset::Offset(baseOffset + *token.range.start.offset),
                          FileOffset::Offset(baseOffset + *token.range.end.offset)};
    }
    ++seen;
  });
  return found;
}

std::optional<XMLTokenType> TokenTypeForOutsideRootNode(xml::XMLNode::Type type) {
  switch (type) {
    case xml::XMLNode::Type::XMLDeclaration: return XMLTokenType::XmlDeclaration;
    case xml::XMLNode::Type::DocType: return XMLTokenType::Doctype;
    case xml::XMLNode::Type::Comment: return XMLTokenType::Comment;
    case xml::XMLNode::Type::ProcessingInstruction: return XMLTokenType::ProcessingInstruction;
    default: return std::nullopt;
  }
}

struct OutsideRootSlot {
  bool inEpilog = false;
  std::size_t index = 0;
};

std::optional<OutsideRootSlot> LocateOutsideRootSlot(const Registry& reg, Entity docRoot,
                                                     Entity svgRoot, Entity target,
                                                     xml::XMLNode::Type targetType) {
  OutsideRootSlot slot;
  for (Entity cur = reg.get<TreeComponent>(docRoot).firstChild(); cur != entt::null;
       cur = reg.get<TreeComponent>(cur).nextSibling()) {
    if (cur == svgRoot) {
      slot.inEpilog = true;
      slot.index = 0;
      continue;
    }
    if (cur == target) {
      return slot;
    }
    const auto sibNode = xml::XMLNode::TryCast(EntityHandle(const_cast<Registry&>(reg), cur));
    if (sibNode.has_value() && sibNode->type() == targetType) {
      ++slot.index;
    }
  }
  return std::nullopt;
}

std::optional<SourceRange> ComputeOutsideRootNodeRange(const SourceViewImpl& impl, Entity entity) {
  const Registry& reg = impl.registry();
  const auto* tree = reg.try_get<TreeComponent>(entity);
  const auto* xmlCtx = reg.ctx().find<xml::components::XMLDocumentContext>();
  if (tree == nullptr || xmlCtx == nullptr || tree->parent() != xmlCtx->rootEntity) {
    return std::nullopt;
  }
  const auto xmlNode = xml::XMLNode::TryCast(EntityHandle(const_cast<Registry&>(reg), entity));
  if (!xmlNode.has_value()) {
    return std::nullopt;
  }
  const std::optional<XMLTokenType> wantedType = TokenTypeForOutsideRootNode(xmlNode->type());
  const std::optional<OutsideRootSlot> slot =
      wantedType.has_value() ? LocateOutsideRootSlot(reg, xmlCtx->rootEntity, impl.rootEntity(),
                                                     entity, xmlNode->type())
                             : std::nullopt;
  if (!slot.has_value()) {
    return std::nullopt;
  }
  const std::size_t base = slot->inEpilog ? (impl.sourceText.size() - impl.epilogBytes) : 0;
  const std::size_t len = slot->inEpilog ? impl.epilogBytes : impl.prologBytes;
  return FindNthTokenRange(std::string_view(impl.sourceText).substr(base, len), base, *wantedType,
                           slot->index, ParsedDoctypeRangeInPart(reg, base, len));
}

std::optional<SourceRange> SourceViewImpl::nodeRange(Entity entity) const {
  if (!hasLengthsInsideSource()) {
    return std::nullopt;
  }
  if (const auto* lengths = registry().try_get<SourceNodeLengths>(entity);
      lengths != nullptr && lengths->fromEntityExpansion) {
    return std::nullopt;
  }
  if (const auto range = ComputeNodeRange(registry(), rootEntity(), entity, prologBytes)) {
    return range;
  }
  return ComputeOutsideRootNodeRange(*this, entity);
}

std::optional<SourceRange> SourceViewImpl::openingTagRange(Entity entity) const {
  if (!hasLengthsInsideSource()) {
    return std::nullopt;
  }
  if (const auto* lengths = registry().try_get<SourceNodeLengths>(entity);
      lengths != nullptr && lengths->fromEntityExpansion) {
    return std::nullopt;
  }
  return ComputeOpeningTagRange(registry(), rootEntity(), entity, prologBytes);
}

std::optional<SourceRange> SourceViewImpl::closingTagRange(Entity entity) const {
  if (!hasLengthsInsideSource()) {
    return std::nullopt;
  }
  if (const auto* lengths = registry().try_get<SourceNodeLengths>(entity);
      lengths != nullptr && lengths->fromEntityExpansion) {
    return std::nullopt;
  }
  return ComputeClosingTagRange(registry(), rootEntity(), entity, prologBytes);
}

namespace {

/// The part of \p range, the bytes of a node in \p source, between the first \p open and the last
/// \p close bytes. White space at its start is left out if \p skipSpace is set.
SourceRange WithoutDelimiters(const SourceRange& range, std::size_t open, std::size_t close,
                              std::string_view source, bool skipSpace) {
  const std::size_t start = range.start.offset.value();
  const std::size_t size = range.end.offset.value() - start;
  const std::size_t valueEnd = start + size - std::min(close, size);
  std::size_t valueStart = std::min(start + open, valueEnd);
  if (skipSpace) {
    valueStart = std::min(source.find_first_not_of(" \t\r\n", valueStart), valueEnd);
  }
  return SourceRange{FileOffset::Offset(valueStart), FileOffset::Offset(valueEnd)};
}

}  // namespace

std::optional<SourceRange> SourceViewImpl::valueRange(Entity entity) const {
  if (!hasLengthsInsideSource()) {
    return std::nullopt;
  }
  if (const auto* lengths = registry().try_get<SourceNodeLengths>(entity);
      lengths != nullptr && lengths->fromEntityExpansion) {
    return std::nullopt;
  }
  const auto* nodeType = registry().try_get<xml::components::XMLNodeTypeComponent>(entity);
  const auto withoutDelimiters = [&](std::size_t open, std::size_t close, bool skipSpace) {
    const std::optional<SourceRange> range = nodeRange(entity);
    return range ? std::make_optional(WithoutDelimiters(*range, open, close, sourceText, skipSpace))
                 : std::nullopt;
  };
  switch (nodeType != nullptr ? nodeType->type() : xml::XMLNode::Type::Element) {
    case xml::XMLNode::Type::CData:
      return withoutDelimiters(std::string_view("<![CDATA[").size(), std::string_view("]]>").size(),
                               /*skipSpace=*/false);
    case xml::XMLNode::Type::Comment:
      return withoutDelimiters(std::string_view("<!--").size(), std::string_view("-->").size(),
                               /*skipSpace=*/false);
    case xml::XMLNode::Type::ProcessingInstruction: {
      const std::size_t nameBytes =
          registry().get<TreeComponent>(entity).tagName().toString().size();
      return withoutDelimiters(std::string_view("<?").size() + nameBytes,
                               std::string_view("?>").size(), /*skipSpace=*/true);
    }
    default: return ComputeValueRange(registry(), rootEntity(), entity, prologBytes);
  }
}

std::optional<SourceRange> SourceViewImpl::attributeRange(
    Entity entity, const xml::XMLQualifiedNameRef& name) const {
  const std::optional<SourceRange> open = openingTagRange(entity);
  if (!open.has_value() || !open->start.offset.has_value() || !open->end.offset.has_value()) {
    return std::nullopt;
  }
  const std::optional<LocatedAttribute> attr =
      FindAttributeInOpeningTag(sourceText, *open->start.offset, *open->end.offset, name);
  return attr.has_value() ? std::optional<SourceRange>(attr->fullRange) : std::nullopt;
}

std::optional<SourceRange> SourceViewImpl::attributeValueRange(
    Entity entity, const xml::XMLQualifiedNameRef& name) const {
  const std::optional<SourceRange> open = openingTagRange(entity);
  if (!open.has_value() || !open->start.offset.has_value() || !open->end.offset.has_value()) {
    return std::nullopt;
  }
  const std::optional<LocatedAttribute> attr =
      FindAttributeInOpeningTag(sourceText, *open->start.offset, *open->end.offset, name);
  return attr.has_value() ? std::optional<SourceRange>(attr->valueRange) : std::nullopt;
}

std::optional<SourceRange> SourceViewImpl::Observer::nodeRange(EntityHandle node) const {
  return node.valid() ? owner_.nodeRange(node.entity()) : std::nullopt;
}

std::optional<SourceRange> SourceViewImpl::Observer::openingTagRange(EntityHandle node) const {
  return node.valid() ? owner_.openingTagRange(node.entity()) : std::nullopt;
}

std::optional<SourceRange> SourceViewImpl::Observer::closingTagRange(EntityHandle node) const {
  return node.valid() ? owner_.closingTagRange(node.entity()) : std::nullopt;
}

std::optional<SourceRange> SourceViewImpl::Observer::valueRange(EntityHandle node) const {
  return node.valid() ? owner_.valueRange(node.entity()) : std::nullopt;
}

std::optional<SourceRange> SourceViewImpl::Observer::attributeRange(
    EntityHandle node, const xml::XMLQualifiedNameRef& name) const {
  return node.valid() ? owner_.attributeRange(node.entity(), name) : std::nullopt;
}

std::optional<SourceRange> SourceViewImpl::Observer::attributeValueRange(
    EntityHandle node, const xml::XMLQualifiedNameRef& name) const {
  return node.valid() ? owner_.attributeValueRange(node.entity(), name) : std::nullopt;
}

SourceView::SourceView(std::shared_ptr<SourceViewImpl> impl) : impl_(std::move(impl)) {}
SourceView::~SourceView() = default;
SourceView::SourceView(SourceView&& other) noexcept = default;
SourceView& SourceView::operator=(SourceView&& other) noexcept = default;

namespace {

bool IsGzipHeader(std::string_view text) {
  return text.size() >= 2 && static_cast<unsigned char>(text[0]) == 0x1F &&
         static_cast<unsigned char>(text[1]) == 0x8B;
}

}  // namespace

xml::XMLParser::Options BuildSourceXmlOptions(const SourceView::Options& options,
                                              xml::XMLSourceEncoding encoding) {
  xml::XMLParser::Options xmlOptions;
  xmlOptions.parseComments = true;
  xmlOptions.parseProcessingInstructions = true;
  xmlOptions.parseDoctype = true;
  xmlOptions.parseCustomEntities = options.parseCustomEntities;
  xmlOptions.disableEntityTranslation = options.disableEntityTranslation;
  xmlOptions.maxEntityDepth = options.maxEntityDepth;
  xmlOptions.trackSourceOffsets = true;
  xmlOptions.maximumInputSize = options.maximumSourceSize;
  xmlOptions.decodedFrom = encoding;
  xmlOptions.maxElements = options.parseOptions.maximumTreeNodes;
  xmlOptions.maxEntitySubstitutions = options.maxEntitySubstitutions;
  xmlOptions.maxAttributesPerElement = options.maxAttributesPerElement;
  xmlOptions.maxTotalAttributes = options.maxTotalAttributes;
  xmlOptions.maxNestingDepth =
      static_cast<int>(std::min(options.parseOptions.maximumTreeDepth,
                                static_cast<std::size_t>(std::numeric_limits<int>::max())));
  return xmlOptions;
}

xml::XMLParser::Options BuildFragmentXmlOptions(const SourceViewImpl& impl) {
  xml::XMLParser::Options xmlOptions = BuildSourceXmlOptions(impl.options, impl.sourceEncoding);
  xmlOptions.maximumInputSize = std::numeric_limits<std::size_t>::max();
  return xmlOptions;
}

ParseResult<SourceView> SourceView::Open(std::string_view text, ParseWarningSink& warningSink,
                                         const Options& options, SVGDocument::Settings settings) {
  if (text.size() > options.maximumSourceSize) {
    return SourceSizeError(SourceRange{FileOffset::Offset(0), FileOffset::Offset(0)});
  }
  std::vector<std::uint8_t> decompressed;
  std::string_view effectiveText = text;
  if (IsGzipHeader(text)) {
    auto inflated = Decompress::Gzip(text, options.maximumSourceSize);
    if (inflated.hasError()) {
      return std::move(inflated.error());
    }
    decompressed = std::move(inflated.result());
    effectiveText =
        std::string_view(reinterpret_cast<const char*>(decompressed.data()), decompressed.size());
  }
  const xml::XMLSourceEncoding encoding = xml::XMLParser::DetectEncoding(effectiveText);
  auto transcoded = xml::XMLParser::TranscodeToUtf8(effectiveText, options.maximumSourceSize);
  if (transcoded.hasError()) {
    return std::move(transcoded.error());
  }
  std::string ownedSource = transcoded.result().has_value() ? std::move(*transcoded.result())
                                                            : std::string(effectiveText);
  auto xmlParsed =
      xml::XMLParser::Parse(ownedSource, warningSink, BuildSourceXmlOptions(options, encoding));
  if (xmlParsed.hasError()) {
    return std::move(xmlParsed.error());
  }
  xml::XMLDocument xmlDoc = std::move(xmlParsed.result());
  xmlDoc.setSourceEditTreeLimits(options.parseOptions.maximumTreeNodes,
                                 options.parseOptions.maximumTreeDepth);
  parser::SVGParser::Options parseOpts = options.parseOptions;
  parseOpts.maximumInputSize = options.maximumSourceSize;
  // INVARIANT: Scripts must not run here. The view does not see changes until it is attached below,
  // so the document would no longer match its text.
  parseOpts.runScripts = false;
  ParseResult<SVGDocument> parsed = parser::SVGParser::ParseXMLDocument(
      std::move(xmlDoc), warningSink, parseOpts, std::move(settings));
  if (parsed.hasError()) {
    return std::move(parsed.error());
  }
  auto impl = std::make_shared<SourceViewImpl>(std::move(parsed.result()), std::move(ownedSource),
                                               0, 0, options);
  impl->attachObserver();
  impl->sourceEncoding = encoding;
  if (!impl->initializeLengthsFromSource()) {
    impl->lengthsValid = false;
  }
  return SourceView(std::move(impl));
}

ParseDiagnostic SourceSizeError(SourceRange range) {
  return ParseDiagnostic::Error("Source text exceeds maximum configured size", range,
                                DiagnosticKind::SourceSizeLimit);
}

bool SourceViewImpl::isPaneTooLarge() const {
  return drafts.paneSize(sourceText.size()) > options.maximumSourceSize;
}

bool SourceViewImpl::exceedsSizeLimit(std::size_t newSourceSize,
                                      const SourceDraftList& newDrafts) const {
  const std::size_t newPaneSize = newDrafts.paneSize(newSourceSize);
  return newSourceSize > options.maximumSourceSize ||
         (newPaneSize > options.maximumSourceSize &&
          newPaneSize > drafts.paneSize(sourceText.size()));
}

std::optional<DocumentWriteAccess> WriteAccessUnlessReading(DocumentState& state) {
  return state.currentThreadHasReadAccess() ? state.tryWrite()
                                            : std::optional<DocumentWriteAccess>(state.write());
}

/// Set where \p text, which \ref WriteSvg wrote, has a document type declaration. The place in the
/// file that the document was opened from is another one, and mostly the text has no declaration.
static void FindDoctypeInWrittenText(Registry& registry, std::string_view text,
                                     const SourceView::Options& options) {
  auto* context = registry.ctx().find<xml::components::XMLDocumentContext>();
  if (context == nullptr) {
    return;
  }
  context->doctypeRanges.clear();
  context->declaredDoctypeInternalSubset = false;
  if (!MightMentionDoctype(text)) {
    return;
  }
  auto parsed =
      xml::XMLParser::Parse(text, BuildSourceXmlOptions(options, xml::XMLSourceEncoding::Utf8));
  if (!parsed.hasError()) {
    CopyDoctypeContext(parsed.result().registry(), registry);
  }
}

/// Make the elements of \p document XML nodes and the root element a child of the document node, as
/// the parser does. The nodes next to the root element have no order without that.
static void EnsureXmlTree(const SVGDocument& document) {
  xml::XMLDocument xmlDocument = document.xmlDocument();
  const EntityHandle root = document.svgElement().unsafeEntityHandle();
  EnsureXmlElementSubtree(xmlDocument, *root.registry(), root.entity());
  if (root.get<TreeComponent>().parent() == entt::null) {
    components::TreeMutation::AppendChild(xmlDocument.root().entityHandle(), root);
  }
}

Expected<SourceView, DomError> SourceView::Attach(SVGDocument document, const Options& options) {
  // INVARIANT: The check for another view and the registration of this one share one access.
  const SVGDocumentHandle state = document.handle();
  const std::optional<DocumentWriteAccess> access = WriteAccessUnlessReading(*state);
  if (!access.has_value()) {
    return Unexpected(DomError{DomErrorType::InvalidStateError, RcString(kLockedForReading)});
  }
  if (const auto* treeCtx = document.handle()->registry().ctx().find<TreeMutationContext>();
      treeCtx != nullptr && treeCtx->hasObserver()) {
    return Unexpected(
        DomError{DomErrorType::InvalidStateError, RcString("Document already has a SourceView")});
  }
  EnsureXmlTree(document);
  Expected<std::string, xml::WriteError> written = WriteSvg(document);
  if (!written.has_value()) {
    return Unexpected(DomError{DomErrorType::OperationError, written.error().message});
  }
  if (options.disableEntityTranslation && written->find('&') != std::string::npos) {
    return Unexpected(
        DomError{DomErrorType::OperationError,
                 RcString("The text needs a reference, and references are disabled")});
  }
  if (written->size() > options.maximumSourceSize) {
    return Unexpected(DomError{DomErrorType::OperationError,
                               RcString("Serialized SVG exceeds maximum configured source size")});
  }
  if (Expected<void, DomError> declared = DeclareWrittenNamespaces(
          document.handle()->registry(), document.svgElement().unsafeEntityHandle().entity());
      !declared.has_value()) {
    return Unexpected(std::move(declared.error()));
  }
  FindDoctypeInWrittenText(document.handle()->registry(), *written, options);
  auto impl =
      std::make_shared<SourceViewImpl>(std::move(document), std::move(*written), 0, 0, options);
  impl->attachObserver();
  // INVARIANT: The written text has no references to entities, also not for nodes that came from
  // one in the file.
  if (!impl->initializeLengthsFromSource(/*allowEntityExpanded=*/false)) {
    impl->lengthsValid = false;
  }
  return SourceView(std::move(impl));
}

SVGDocument& SourceView::document() {
  if (impl_->publicDocument.handle() != impl_->document.handle()) {
    impl_->publicDocument = impl_->document;
  }
  return impl_->publicDocument;
}

const SVGDocument& SourceView::document() const {
  return impl_->document;
}

std::string_view SourceView::sourceText() const {
  return impl_->sourceText;
}

std::string SourceView::paneText() const {
  return impl_->drafts.buildPaneText(impl_->sourceText);
}

std::size_t SourceView::paneSize() const {
  return impl_->drafts.paneSize(impl_->sourceText.size());
}

std::uint64_t SourceView::sourceVersion() const {
  return impl_->sourceVersion;
}

xml::XMLSourceEncoding SourceView::sourceEncoding() const {
  return impl_->sourceEncoding;
}

std::size_t SourceView::maximumSourceSize() const {
  return impl_->options.maximumSourceSize;
}

bool SourceView::hasCleanSourceProjection() const {
  return impl_->drafts.empty();
}

bool SourceView::hasDrafts() const {
  return !impl_->drafts.empty();
}

bool SourceView::hasDeferredDraftRetry() const {
  return impl_->hasDeferredDraftRetry && !impl_->drafts.empty() && !impl_->isPaneTooLarge();
}

bool SourceView::hasLimitError() const {
  return impl_->isPaneTooLarge() || impl_->drafts.hasLimitError();
}

const SourceDraftList& SourceView::drafts() const {
  return impl_->drafts;
}

std::optional<ParseDiagnostic> SourceView::latestDiagnostic() const {
  if (impl_->drafts.empty()) {
    return std::nullopt;
  }
  const ParseDiagnostic& latest = impl_->drafts.entries().back().diagnostic;
  return impl_->isPaneTooLarge() ? SourceSizeError(latest.range) : latest;
}

void SourceView::clearLimitDrafts() {
  impl_->drafts.eraseLimitDrafts();
  std::vector<SourceDraft>& drafts = impl_->drafts.mutableEntries();
  while (impl_->isPaneTooLarge()) {
    // INVARIANT: The accepted text fits, so there is a draft that adds text.
    drafts.erase(std::ranges::max_element(drafts, {}, [](const SourceDraft& draft) {
      const std::ptrdiff_t added = static_cast<std::ptrdiff_t>(draft.text.size()) -
                                   static_cast<std::ptrdiff_t>(draft.end - draft.start);
      return std::pair(added > 0 && draft.state == SourceDraftState::WaitsForRoom, added);
    }));
  }
  impl_->hasDeferredDraftRetry = true;
}

std::size_t SourceView::documentToPaneOffset(std::size_t docOffset) const {
  return impl_->drafts.documentToPaneOffset(docOffset);
}

std::size_t SourceView::paneToDocumentOffset(std::size_t paneOffset) const {
  return impl_->drafts.paneToDocumentOffset(paneOffset);
}

namespace {

Entity DescendChildAtOffset(const Registry& registry, Entity parent, std::size_t& curStart,
                            std::size_t openingTagBytes, std::size_t docOffset) {
  std::size_t childStart = curStart + openingTagBytes;
  for (Entity child = registry.get<TreeComponent>(parent).firstChild(); child != entt::null;
       child = registry.get<TreeComponent>(child).nextSibling()) {
    if (!IsXmlSourceEntity(registry, child)) {
      continue;
    }
    const auto* childLengths = registry.try_get<SourceNodeLengths>(child);
    if (childLengths == nullptr) {
      return entt::null;
    }
    if (docOffset >= childStart && docOffset < childStart + childLengths->totalBytes) {
      curStart = childStart;
      return child;
    }
    childStart += childLengths->totalBytes;
  }
  return entt::null;
}

std::optional<SourceByteDelta> PlanReplaceOrInsertAttribute(
    std::string_view sourceText, std::size_t tagStart, std::size_t tagEnd,
    const xml::XMLQualifiedNameRef& name, std::string_view newValue,
    const std::optional<LocatedAttribute>& existing) {
  if (existing.has_value()) {
    const std::size_t vStart = *existing->valueRange.start.offset;
    const std::size_t vEnd = *existing->valueRange.end.offset;
    const std::optional<RcString> escaped = xml::EscapeAttributeValue(newValue, existing->quote);
    if (!escaped.has_value()) {
      return std::nullopt;
    }
    return SourceByteDelta{
        .start = vStart,
        .oldLength = vEnd - vStart,
        .newText = std::string(*escaped),
        .oldText = std::string(sourceText.substr(vStart, vEnd - vStart)),
    };
  }
  const std::optional<RcString> escaped = xml::EscapeAttributeValue(newValue, '"');
  const std::optional<std::size_t> insertPos =
      FindOpeningTagInsertOffset(sourceText, tagStart, tagEnd);
  if (!escaped.has_value() || !insertPos.has_value()) {
    return std::nullopt;
  }
  std::size_t trimPos = *insertPos;
  while (trimPos > tagStart &&
         (sourceText[trimPos - 1] == ' ' || sourceText[trimPos - 1] == '\t' ||
          sourceText[trimPos - 1] == '\r' || sourceText[trimPos - 1] == '\n')) {
    --trimPos;
  }
  const std::size_t trimmedBytes = *insertPos - trimPos;
  std::string addition = " ";
  addition.append(name.toString());
  addition.append("=\"");
  addition.append(*escaped);
  addition.push_back('"');
  return SourceByteDelta{
      .start = trimPos,
      .oldLength = trimmedBytes,
      .newText = std::move(addition),
      .oldText = std::string(sourceText.substr(trimPos, trimmedBytes)),
  };
}

}  // namespace

std::optional<SVGElement> SourceView::elementAtOpeningOffset(std::size_t docOffset) const {
  Registry& registry = impl_->registry();
  Entity cur = impl_->rootEntity();
  std::size_t curStart = impl_->prologBytes;
  while (cur != entt::null && registry.valid(cur)) {
    const auto* lengths = registry.try_get<SourceNodeLengths>(cur);
    if (lengths == nullptr || docOffset < curStart || docOffset >= curStart + lengths->totalBytes) {
      return std::nullopt;
    }
    if (docOffset == curStart && lengths->openingTagBytes > 0) {
      return registry.all_of<components::ElementTypeComponent>(cur)
                 ? std::optional<SVGElement>(
                       SVGElement::CreateFromEntityHandle(EntityHandle(registry, cur)))
                 : std::nullopt;
    }
    cur = DescendChildAtOffset(registry, cur, curStart, lengths->openingTagBytes, docOffset);
  }
  return std::nullopt;
}

std::optional<SVGElement> SourceView::elementAtPaneOpeningOffset(std::size_t paneOffset) const {
  const std::size_t docOffset = impl_->drafts.paneToDocumentOffset(paneOffset);
  if (impl_->drafts.overlaps(docOffset, docOffset + 1)) {
    return std::nullopt;
  }
  return elementAtOpeningOffset(docOffset);
}

std::optional<SourceByteDelta> SourceView::PlanOpeningTagAttributeChange(
    std::string_view openingTagBytes, std::size_t baseOffset, const xml::XMLQualifiedNameRef& name,
    std::optional<std::string_view> newValue) {
  if (openingTagBytes.empty() || !xml::internal::IsValidXmlNCName(name.name) ||
      (!name.namespacePrefix.empty() && !xml::internal::IsValidXmlNCName(name.namespacePrefix))) {
    return std::nullopt;
  }
  std::optional<SourceByteDelta> delta =
      newValue.has_value()
          ? PlanReplaceOrInsertAttribute(
                openingTagBytes, 0, openingTagBytes.size(), name, *newValue,
                FindAttributeInOpeningTag(openingTagBytes, 0, openingTagBytes.size(), name))
          : PlanAttributeRemoval(openingTagBytes, 0, openingTagBytes.size(), name);
  if (delta.has_value()) {
    delta->start += baseOffset;
  }
  return delta;
}

std::optional<SourceByteDelta> SourceView::planAttributeChange(
    const SVGElement& element, const xml::XMLQualifiedNameRef& name,
    std::optional<std::string_view> newValue) const {
  const std::optional<SourceRange> open = openingTagRange(element);
  if (!open.has_value() || !open->start.offset.has_value() || !open->end.offset.has_value()) {
    return std::nullopt;
  }
  const std::size_t tagStart = *open->start.offset;
  const std::size_t tagEnd = *open->end.offset;
  if (tagStart >= tagEnd || tagEnd > impl_->sourceText.size()) {
    return std::nullopt;
  }
  return PlanOpeningTagAttributeChange(
      std::string_view(impl_->sourceText).substr(tagStart, tagEnd - tagStart), tagStart, name,
      newValue);
}

namespace {

/// The first sibling behind \p entity that is not in \p excluded, or an empty handle.
/// \p found has the results of earlier calls with the same \p excluded.
EntityHandle NextSiblingOutside(Registry& reg, Entity entity,
                                const std::unordered_set<Entity>& excluded,
                                std::unordered_map<Entity, Entity>& found,
                                std::uint64_t& siblingsVisited) {
  std::vector<Entity> passed{entity};
  Entity next = reg.get<TreeComponent>(entity).nextSibling();
  while (next != entt::null && excluded.contains(next)) {
    ++siblingsVisited;
    if (const auto it = found.find(next); it != found.end()) {
      next = it->second;
      break;
    }
    passed.push_back(next);
    next = reg.get<TreeComponent>(next).nextSibling();
  }
  for (const Entity sibling : passed) {
    found.insert_or_assign(sibling, next);
  }
  return next == entt::null ? EntityHandle() : EntityHandle(reg, next);
}

/// Refuse \p replacements if one is not a new element, is given twice, or contains the place of
/// another one.
Expected<void, DomError> CheckReplacements(
    const SourceViewImpl& impl, std::span<const SourceView::ElementReplacement> replacements) {
  const auto refuse = [](std::string_view message) {
    return Unexpected(DomError{DomErrorType::HierarchyRequestError, RcString(message)});
  };
  // INVARIANT: Compare the documents first. An entity means nothing in another document.
  const Registry* registry = &impl.registry();
  for (const SourceView::ElementReplacement& entry : replacements) {
    for (const SVGElement* element : {&entry.parent, &entry.original, &entry.replacement}) {
      if (element->unsafeEntityHandle().registry() != registry) {
        return Unexpected(
            DomError{DomErrorType::WrongDocumentError,
                     RcString("An element of a replacement belongs to another document")});
      }
    }
  }
  const Entity documentElement = impl.rootEntity();
  std::unordered_set<Entity> inserted;
  for (const SourceView::ElementReplacement& entry : replacements) {
    const Entity entity = entry.replacement.unsafeEntityHandle().entity();
    if (entity == documentElement || entry.replacement.parentElement().has_value() ||
        !inserted.insert(entity).second) {
      return refuse("A replacement must be a new element");
    }
  }
  // INVARIANT: The source ranges of a group have no place for changes in a node that the same group
  // inserts.
  for (const SourceView::ElementReplacement& entry : replacements) {
    const EntityHandle parent = entry.parent.unsafeEntityHandle();
    for (Entity node = parent.entity(); node != entt::null;
         node = parent.registry()->get<TreeComponent>(node).parent()) {
      if (inserted.contains(node)) {
        return refuse("The parent of a replaced element cannot be in a replacement");
      }
    }
  }
  return {};
}

}  // namespace

Expected<void, DomError> SourceView::replaceElements(
    std::span<const ElementReplacement> replacements) {
  std::optional<DocumentWriteAccess> access = WriteAccessUnlessReading(*impl_->document.handle());
  if (!access.has_value()) {
    return Unexpected(DomError{DomErrorType::InvalidStateError, RcString(kLockedForReading)});
  }
  if (Expected<void, DomError> checked = CheckReplacements(*impl_, replacements);
      !checked.has_value()) {
    return checked;
  }
  DocumentMutationBatch batch(access->documentState(), /*commitOnScopeExit=*/true);
  const std::uint64_t prevDomMutationCount = impl_->domMutationCount;
  struct CancelUnchangedBatch {
    DocumentMutationBatch& batch;
    const SourceViewImpl& impl;
    std::uint64_t prevCount;
    ~CancelUnchangedBatch() {
      if (impl.domMutationCount == prevCount) {
        batch.cancel();
      }
    }
  } cancelGuard{batch, *impl_, prevDomMutationCount};
  xml::XMLDocument xmlDoc = impl_->document.xmlDocument();
  Registry& reg = impl_->registry();
  std::unordered_set<Entity> originalEntities;
  originalEntities.reserve(replacements.size());
  for (const ElementReplacement& entry : replacements) {
    originalEntities.insert(entry.original.entityHandle().entity());
  }
  std::vector<internal::SvgInsertion> insertions;
  insertions.reserve(replacements.size());
  std::vector<donner::components::TreeChange> group;
  group.reserve(replacements.size() * 2u);
  for (const ElementReplacement& entry : replacements) {
    group.push_back(donner::components::TreeChange::RemoveNode(entry.parent.entityHandle(),
                                                               entry.original.entityHandle()));
  }
  std::unordered_map<Entity, Entity> nextOutside;
  for (const ElementReplacement& entry : replacements) {
    EnsureXmlElementSubtree(xmlDoc, reg, entry.replacement.entityHandle().entity());
    const EntityHandle nextRef =
        NextSiblingOutside(reg, entry.original.entityHandle().entity(), originalEntities,
                           nextOutside, impl_->siblingsVisited);
    group.push_back(donner::components::TreeChange::InsertNode(
        entry.parent.entityHandle(), entry.replacement.entityHandle(), nextRef));
    insertions.push_back(
        {.parent = entry.parent.entityHandle(), .root = entry.replacement.entityHandle()});
  }
  if (Expected<void, DomError> ok = internal::InsertAllWithSvgNames(
          insertions,
          [&]() { return donner::components::ExecuteTreeChanges(impl_->registry(), group); });
      !ok.has_value()) {
    return ok;
  }
  for (const ElementReplacement& entry : replacements) {
    if (const std::optional<xml::XMLNode> node =
            xml::XMLNode::TryCast(entry.replacement.entityHandle())) {
      (void)internal::ProjectXMLSubtree(impl_->document, *node, /*contentsReparsed=*/true);
    }
  }
  return {};
}

std::size_t SourceView::prologBytes() const {
  return impl_->prologBytes;
}

std::size_t SourceView::epilogBytes() const {
  return impl_->epilogBytes;
}

std::optional<SourceRange> SourceView::nodeRange(const xml::XMLNode& node) const {
  return impl_->nodeRange(node.entityHandle().entity());
}

std::optional<SourceRange> SourceView::nodeRange(const SVGElement& element) const {
  return impl_->nodeRange(element.unsafeEntityHandle().entity());
}

std::optional<SourceRange> SourceView::openingTagRange(const xml::XMLNode& node) const {
  return impl_->openingTagRange(node.entityHandle().entity());
}

std::optional<SourceRange> SourceView::openingTagRange(const SVGElement& element) const {
  return impl_->openingTagRange(element.unsafeEntityHandle().entity());
}

std::optional<SourceRange> SourceView::closingTagRange(const xml::XMLNode& node) const {
  return impl_->closingTagRange(node.entityHandle().entity());
}

std::optional<SourceRange> SourceView::closingTagRange(const SVGElement& element) const {
  return impl_->closingTagRange(element.unsafeEntityHandle().entity());
}

std::optional<SourceRange> SourceView::valueRange(const xml::XMLNode& node) const {
  return impl_->valueRange(node.entityHandle().entity());
}

std::optional<SourceRange> SourceView::valueRange(const SVGElement& element) const {
  return impl_->valueRange(element.unsafeEntityHandle().entity());
}

std::optional<SourceRange> SourceView::attributeRange(const SVGElement& element,
                                                      const xml::XMLQualifiedNameRef& name) const {
  return impl_->attributeRange(element.unsafeEntityHandle().entity(), name);
}

std::optional<SourceRange> SourceView::attributeValueRange(
    const SVGElement& element, const xml::XMLQualifiedNameRef& name) const {
  return impl_->attributeValueRange(element.unsafeEntityHandle().entity(), name);
}

std::ostream& operator<<(std::ostream& os, SourceEditFailureReason reason) {
  switch (reason) {
    case SourceEditFailureReason::None: return os << "None";
    case SourceEditFailureReason::LockedByCurrentThreadReader:
      return os << "LockedByCurrentThreadReader";
    case SourceEditFailureReason::StaleVersion: return os << "StaleVersion";
    case SourceEditFailureReason::InvalidRange: return os << "InvalidRange";
    case SourceEditFailureReason::OverlapsDraft: return os << "OverlapsDraft";
    case SourceEditFailureReason::IncrementalBudgetExhausted:
      return os << "IncrementalBudgetExhausted";
    case SourceEditFailureReason::NeedsWholeText: return os << "NeedsWholeText";
    case SourceEditFailureReason::SourceSizeLimit: return os << "SourceSizeLimit";
    case SourceEditFailureReason::TreeNodeLimit: return os << "TreeNodeLimit";
    case SourceEditFailureReason::TreeDepthLimit: return os << "TreeDepthLimit";
    case SourceEditFailureReason::EntitySubstitutionLimit: return os << "EntitySubstitutionLimit";
    case SourceEditFailureReason::ParsedPayloadLimit: return os << "ParsedPayloadLimit";
    case SourceEditFailureReason::ParseError: return os << "ParseError";
  }
  return os << "Unknown";
}

std::vector<SourceByteDelta> SourceView::takePendingByteDeltas(bool* overflowed) {
  if (overflowed != nullptr) {
    *overflowed = impl_->pendingByteDeltasOverflowed;
  }
  std::vector<SourceByteDelta> out;
  out.swap(impl_->pendingByteDeltas);
  impl_->pendingByteDeltasBytes = 0;
  impl_->pendingByteDeltasOverflowed = false;
  return out;
}

std::uint64_t SourceView::bytesReadForTesting() const {
  return impl_->bytesRead;
}

void SourceView::resetBytesReadForTesting() {
  impl_->bytesRead = 0;
}

std::uint64_t SourceView::siblingsVisitedForTesting() const {
  return impl_->siblingsVisited;
}

std::uint64_t SourceView::textBytesVisitedForTesting() const {
  return impl_->textBytesVisited;
}

std::uint64_t SourceView::nodesComparedForTesting() const {
  return impl_->nodesCompared;
}

bool SourceView::verifyLengthSumsForTesting() const {
  return VerifyNodeLengthSums(impl_->registry(), impl_->rootEntity());
}

}  // namespace donner::svg::source
