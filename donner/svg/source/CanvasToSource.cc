#include <algorithm>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "donner/base/xml/XMLDocument.h"
#include "donner/base/xml/XMLEscape.h"
#include "donner/base/xml/XMLNode.h"
#include "donner/base/xml/XMLParser.h"
#include "donner/base/xml/XMLTokenizer.h"
#include "donner/base/xml/components/AttributesComponent.h"
#include "donner/base/xml/components/TreeComponent.h"
#include "donner/base/xml/components/XMLDocumentContext.h"
#include "donner/base/xml/components/XMLNamespaceContext.h"
#include "donner/base/xml/components/XMLValueComponent.h"
#include "donner/base/xml/internal/XMLDocumentRegistry.h"
#include "donner/base/xml/internal/XMLWriterEntity.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/components/ElementTypeComponent.h"
#include "donner/svg/source/ChildLengths.h"
#include "donner/svg/source/NamespaceScope.h"
#include "donner/svg/source/SourceViewInternal.h"
#include "donner/svg/source/WorkingText.h"

namespace donner::svg::source {
namespace {

using donner::components::AttributesComponent;
using donner::components::TreeChange;
using donner::components::TreeChangeKind;
using donner::components::TreeComponent;
using PaneTags = SourceViewImpl::PaneTags;
using Pending = SourceViewImpl::PendingCommit;

Unexpected<DomError> Refuse(std::string_view message) {
  return Unexpected(DomError{DomErrorType::OperationError, RcString(message)});
}

bool WorkingRangeOverlapsDraft(const SourceViewImpl& /*impl*/, const Pending& pending,
                               std::size_t workingStart, std::size_t workingEnd) {
  return !pending.workingDrafts.empty() && pending.workingDrafts.overlaps(workingStart, workingEnd);
}

std::string SliceSourceAtWorkingRange(const SourceViewImpl& impl, const Pending& pending,
                                      std::size_t start, std::size_t len) {
  if (len == 0) {
    return "";
  }
  if (!pending.useInPlaceDeltas) {
    return pending.nextSourceText.slice(start, len);
  }
  UTILS_RELEASE_ASSERT_MSG(start <= impl.sourceText.size() && len <= impl.sourceText.size() - start,
                           "Working source slice out of bounds");
  return impl.sourceText.substr(start, len);
}

/// The working text from \p start to its end.
std::string WorkingTextBehind(const SourceViewImpl& impl, const Pending& pending,
                              std::size_t start) {
  return SliceSourceAtWorkingRange(impl, pending, start, pending.projectedSourceSize - start);
}

void ApplyTextDelta(const SourceViewImpl& impl, Pending& pending, std::size_t start,
                    std::size_t oldLen, std::string_view newText) {
  std::string oldText = SliceSourceAtWorkingRange(impl, pending, start, oldLen);
  const std::size_t paneStart = pending.workingDrafts.documentToPaneOffset(start);
  pending.projectedSourceSize = pending.projectedSourceSize - oldLen + newText.size();
  if (!pending.useInPlaceDeltas) {
    pending.nextSourceText.replace(start, oldLen, newText);
  }
  pending.workingDrafts.shiftAfterDocumentEdit(start, oldLen, newText.size());
  pending.workingDrafts.shiftDiagnosticsAfterPaneEdit(paneStart, oldLen, newText.size());
  if (pending.workingDrafts.empty() && !pending.byteDeltas.empty()) {
    SourceByteDelta& back = pending.byteDeltas.back();
    if (back.newText.empty() && newText.empty() && back.start == start) {
      back.oldLength += oldLen;
      back.oldText.append(oldText);
      return;
    }
    if (back.oldLength == 0 && oldLen == 0 && start == back.start + back.newText.size()) {
      back.newText.append(newText);
      return;
    }
  }
  pending.byteDeltas.push_back(SourceByteDelta{.start = start,
                                               .paneStart = paneStart,
                                               .oldLength = oldLen,
                                               .newText = std::string(newText),
                                               .oldText = std::move(oldText)});
}

/// Length of the text in front of the root element after the changes of \p pending.
std::size_t WorkingPrologBytes(const SourceViewImpl& impl, const Pending& pending) {
  return static_cast<std::size_t>(static_cast<std::ptrdiff_t>(impl.prologBytes) +
                                  pending.prologBytesDelta);
}

/// The place of the complete node \p entity, a sibling of the root element, after the changes of
/// \p pending. The place is found in the accepted text, so each change in front of it moves it.
std::optional<SourceRange> WorkingOutsideRootRange(const SourceViewImpl& impl,
                                                   const Pending& pending, Entity entity) {
  const std::optional<SourceRange> range = impl.nodeRange(entity);
  if (!range.has_value() || !range->start.offset.has_value() || !range->end.offset.has_value()) {
    return std::nullopt;
  }
  std::size_t start = *range->start.offset;
  std::size_t end = *range->end.offset;
  for (const SourceByteDelta& delta : pending.byteDeltas) {
    const std::size_t oldEnd = delta.start + delta.oldLength;
    if (delta.start < end && oldEnd <= end) {
      end = end - delta.oldLength + delta.newText.size();
    }
    if (oldEnd <= start) {
      start = start - delta.oldLength + delta.newText.size();
    }
  }
  return SourceRange{FileOffset::Offset(start), FileOffset::Offset(end)};
}

bool IsWhitespaceOnly(std::string_view text) {
  return !text.empty() && std::ranges::all_of(text, [](char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
  });
}

/// Number of whitespace bytes at the end of \p text.
std::size_t TrailingWhitespaceBytes(std::string_view text) {
  const std::size_t last = text.find_last_not_of(" \t\r\n");
  return last == std::string_view::npos ? text.size() : text.size() - last - 1;
}

bool IsWhitespacePreservingTag(std::string_view tag) {
  return tag == "text" || tag == "tspan" || tag == "textPath" || tag == "script" ||
         tag == "style" || tag == "title" || tag == "desc" || tag == "metadata";
}

/// Whether white space directly in \p element is a part of its text. Between shapes it is not, and
/// `xml:space` does not change that.
bool DrawsWhitespace(const Registry& registry, Entity element) {
  for (Entity cur = element; cur != entt::null && registry.valid(cur);
       cur = registry.get<TreeComponent>(cur).parent()) {
    if (IsWhitespacePreservingTag(registry.get<TreeComponent>(cur).tagName().name)) {
      return true;
    }
  }
  return false;
}

bool IsFromEntity(const Registry& registry, Entity node) {
  const auto* lengths = registry.try_get<SourceNodeLengths>(node);
  return lengths != nullptr && lengths->fromEntityExpansion;
}

/// The nearest sibling of \p node in the source, in the direction of \p step.
Entity NearestSourceSibling(const Registry& registry, Entity node,
                            Entity (TreeComponent::*step)() const) {
  Entity sibling = (registry.get<TreeComponent>(node).*step)();
  while (sibling != entt::null && !IsXmlSourceEntity(registry, sibling)) {
    sibling = (registry.get<TreeComponent>(sibling).*step)();
  }
  return sibling;
}

/// Whether the reference that \p node comes from also made the node in front of it.
bool ContinuesReference(const Registry& registry, Entity node) {
  if (IsFromEntity(registry, node)) {
    return registry.get<SourceNodeLengths>(node).totalBytes == 0;
  }
  const auto xmlNode = xml::XMLNode::TryCast(EntityHandle(const_cast<Registry&>(registry), node));
  if (!xmlNode.has_value() || xmlNode->type() != xml::XMLNode::Type::Data ||
      !StartsInsideEntity(*xmlNode)) {
    return false;
  }
  const Entity previous = NearestSourceSibling(registry, node, &TreeComponent::previousSibling);
  return previous != entt::null && IsFromEntity(registry, previous);
}

/// Whether \p node comes from a reference, or has text of a reference that also made other nodes.
bool SharesReference(const Registry& registry, Entity node) {
  if (IsFromEntity(registry, node) || ContinuesReference(registry, node)) {
    return true;
  }
  const Entity next = NearestSourceSibling(registry, node, &TreeComponent::nextSibling);
  return next != entt::null && ContinuesReference(registry, next);
}

/// Whether \p change needs another text for a part of a reference. The source has the reference
/// only as a whole.
bool ChangesPartOfReference(const Registry& registry, const TreeChange& change) {
  switch (change.kind) {
    case TreeChangeKind::SetAttribute:
    case TreeChangeKind::RemoveAttribute: return IsFromEntity(registry, change.node.entity());
    case TreeChangeKind::ReplaceText: return SharesReference(registry, change.node.entity());
    case TreeChangeKind::RemoveNode: return SharesReference(registry, change.child.entity());
    case TreeChangeKind::InsertNode:
      return IsFromEntity(registry, change.node.entity()) ||
             (change.reference.valid() && ContinuesReference(registry, change.reference.entity()));
    case TreeChangeKind::ReplaceElementKeepingChildren: return false;
  }
  return false;
}

std::optional<std::string> NewlineIndentValue(const Registry& registry, Entity node) {
  if (node == entt::null || !registry.valid(node)) {
    return std::nullopt;
  }
  const auto xmlNode = xml::XMLNode::TryCast(EntityHandle(const_cast<Registry&>(registry), node));
  if (!xmlNode.has_value() || xmlNode->type() != xml::XMLNode::Type::Data) {
    return std::nullopt;
  }
  const std::optional<RcString> value = xmlNode->value();
  if (!value.has_value() || !IsWhitespaceOnly(*value) || SharesReference(registry, node)) {
    return std::nullopt;
  }
  const char first = std::string_view(*value).front();
  if (first != '\n' && first != '\r') {
    return std::nullopt;
  }
  return std::string(*value);
}

Entity WorkingParent(const Registry& registry, const Pending& pending, Entity entity) {
  if (const auto it = pending.workingParents.find(entity); it != pending.workingParents.end()) {
    return it->second;
  }
  return (entity != entt::null && registry.valid(entity))
             ? registry.get<TreeComponent>(entity).parent()
             : entt::null;
}

std::optional<SourceNodeLengths> WorkingLengths(const Registry& registry, const Pending& pending,
                                                Entity entity) {
  if (const auto it = pending.workingLengths.find(entity); it != pending.workingLengths.end()) {
    return it->second;
  }
  if (entity == entt::null || !registry.valid(entity)) {
    return std::nullopt;
  }
  const auto* lengths = registry.try_get<SourceNodeLengths>(entity);
  return lengths != nullptr ? std::optional<SourceNodeLengths>(*lengths) : std::nullopt;
}

/// The children of \p parent after the changes that were checked so far.
ChildLengths& WorkingChildren(const Registry& registry, Pending& pending, Entity parent) {
  auto [it, inserted] = pending.workingChildren.try_emplace(parent);
  if (inserted && parent != entt::null && registry.valid(parent)) {
    for (Entity child = registry.get<TreeComponent>(parent).firstChild(); child != entt::null;
         child = registry.get<TreeComponent>(child).nextSibling()) {
      if (IsXmlSourceEntity(registry, child)) {
        ++pending.siblingsVisited;
        const std::optional<SourceNodeLengths> lengths = WorkingLengths(registry, pending, child);
        it->second.append(
            child, lengths.has_value() ? std::make_optional(lengths->totalBytes) : std::nullopt);
      }
    }
  }
  return it->second;
}

/// Update the length of \p child in the list of \p parent, if there is one.
void ResizeWorkingChild(Pending& pending, Entity parent, Entity child, std::size_t delta) {
  if (const auto list = pending.workingChildren.find(parent);
      list != pending.workingChildren.end()) {
    list->second.addLength(child, delta);
  }
}

bool WorkingAttachedToRoot(const Registry& registry, const Pending& pending, Entity rootEntity,
                           Entity node) {
  Entity cur = node;
  while (cur != entt::null) {
    if (!WorkingLengths(registry, pending, cur).has_value()) {
      return false;
    }
    if (cur == rootEntity) {
      return true;
    }
    cur = WorkingParent(registry, pending, cur);
  }
  return false;
}

void MarkDirtyParentBlock(const Registry& registry, Pending& pending, Entity parent,
                          Entity childInParent) {
  if (parent == entt::null || !registry.valid(parent) ||
      !registry.all_of<ChildByteBlocks>(parent)) {
    return;
  }
  std::optional<std::size_t> blockIdx = FindChildBlockIndex(registry, parent, childInParent);
  if (!blockIdx.has_value()) {
    const auto& blocks = registry.get<ChildByteBlocks>(parent).blocks;
    blockIdx = blocks.empty() ? 0 : blocks.size() - 1;
  }
  auto [it, inserted] = pending.dirtyParentBlocks.try_emplace(parent, *blockIdx, *blockIdx);
  if (!inserted) {
    it->second.first = std::min(it->second.first, *blockIdx);
    it->second.second = std::max(it->second.second, *blockIdx);
  }
}

void WorkingAddDelta(const Registry& registry, Pending& pending, Entity rootEntity, Entity start,
                     std::ptrdiff_t delta) {
  if (delta == 0) {
    return;
  }
  for (Entity cur = start; cur != entt::null;) {
    std::size_t changedBytes = 0;
    if (auto lengths = WorkingLengths(registry, pending, cur)) {
      const std::ptrdiff_t updated = static_cast<std::ptrdiff_t>(lengths->totalBytes) + delta;
      changedBytes = std::size_t(0) - lengths->totalBytes;
      lengths->totalBytes = updated > 0 ? static_cast<std::size_t>(updated) : 0;
      changedBytes += lengths->totalBytes;
      pending.workingLengths[cur] = *lengths;
    }
    if (cur == rootEntity) {
      return;
    }
    const Entity parent = WorkingParent(registry, pending, cur);
    ResizeWorkingChild(pending, parent, cur, changedBytes);
    MarkDirtyParentBlock(registry, pending, parent, cur);
    cur = parent;
  }
}

std::optional<std::size_t> ApplyChildShifts(const Pending& pending, Entity parent,
                                            std::size_t origOffset) {
  std::ptrdiff_t offset = static_cast<std::ptrdiff_t>(origOffset);
  if (const auto it = pending.parentChildShifts.find(parent);
      it != pending.parentChildShifts.end()) {
    for (const SourceViewImpl::PendingChildShift& shift : it->second) {
      const bool affects =
          shift.isInsertion ? (shift.origOffset <= origOffset) : (shift.origOffset < origOffset);
      if (affects) {
        offset += shift.delta;
      }
    }
  }
  return offset >= 0 ? std::optional<std::size_t>(static_cast<std::size_t>(offset)) : std::nullopt;
}

std::optional<std::size_t> WalkPreviousSiblingsOffset(const Registry& registry, Pending& pending,
                                                      Entity cur, std::size_t startOffset) {
  std::size_t offset = startOffset;
  for (Entity sibling = registry.get<TreeComponent>(cur).previousSibling(); sibling != entt::null;
       sibling = registry.get<TreeComponent>(sibling).previousSibling()) {
    if (!IsXmlSourceEntity(registry, sibling)) {
      continue;
    }
    ++pending.siblingsVisited;
    const auto sibLengths = WorkingLengths(registry, pending, sibling);
    if (!sibLengths.has_value()) {
      return std::nullopt;
    }
    offset += sibLengths->totalBytes;
  }
  return offset;
}

std::optional<std::size_t> WorkingOffsetWithinParent(const Registry& registry, Pending& pending,
                                                     Entity parent,
                                                     const SourceNodeLengths& parentLengths,
                                                     Entity cur) {
  if (!pending.workingChildren.contains(parent)) {
    const auto* origParentLengths = registry.try_get<SourceNodeLengths>(parent);
    if (origParentLengths != nullptr && !pending.removedChildren.contains(cur) &&
        registry.all_of<SourceNodeLengths>(cur) &&
        (pending.useFastChildShifts || !pending.workingLengths.contains(parent))) {
      if (const auto origOffset =
              ComputeOffsetWithinParent(registry, parent, *origParentLengths, cur)) {
        return ApplyChildShifts(pending, parent, *origOffset);
      }
    }
    if (!pending.trackWorkingChildren) {
      return WalkPreviousSiblingsOffset(registry, pending, cur, parentLengths.openingTagBytes);
    }
  }
  const std::optional<std::size_t> before =
      WorkingChildren(registry, pending, parent).lengthBefore(cur);
  return before.has_value() ? std::make_optional(parentLengths.openingTagBytes + *before)
                            : std::nullopt;
}

std::optional<std::size_t> WorkingStartOffset(const Registry& registry, Pending& pending,
                                              Entity rootEntity, Entity node,
                                              std::size_t prologBytes) {
  if (!WorkingLengths(registry, pending, node).has_value()) {
    return std::nullopt;
  }
  std::size_t offset = prologBytes;
  Entity cur = node;
  while (cur != rootEntity) {
    const Entity parent = WorkingParent(registry, pending, cur);
    const auto parentLengths = WorkingLengths(registry, pending, parent);
    if (parent == entt::null || !parentLengths.has_value()) {
      return std::nullopt;
    }
    const auto relOffset =
        WorkingOffsetWithinParent(registry, pending, parent, *parentLengths, cur);
    if (!relOffset.has_value()) {
      return std::nullopt;
    }
    offset += *relOffset;
    cur = parent;
  }
  return offset;
}

std::optional<SourceRange> WorkingNodeRange(const Registry& registry, Pending& pending,
                                            Entity rootEntity, Entity node,
                                            std::size_t prologBytes) {
  const auto start = WorkingStartOffset(registry, pending, rootEntity, node, prologBytes);
  const auto lengths = WorkingLengths(registry, pending, node);
  if (!start.has_value() || !lengths.has_value() || !lengths->tagsFit() ||
      *start > pending.projectedSourceSize ||
      lengths->totalBytes > pending.projectedSourceSize - *start) {
    return std::nullopt;
  }
  return SourceRange{FileOffset::Offset(*start), FileOffset::Offset(*start + lengths->totalBytes)};
}

std::optional<SourceRange> WorkingOpeningTagRange(const Registry& registry, Pending& pending,
                                                  Entity rootEntity, Entity node,
                                                  std::size_t prologBytes) {
  const auto lengths = WorkingLengths(registry, pending, node);
  if (!lengths.has_value() || lengths->openingTagBytes == 0) {
    return std::nullopt;
  }
  const auto range = WorkingNodeRange(registry, pending, rootEntity, node, prologBytes);
  if (!range.has_value()) {
    return std::nullopt;
  }
  return SourceRange{range->start,
                     FileOffset::Offset(*range->start.offset + lengths->openingTagBytes)};
}

void QueueAncestorCacheDrops(const Registry& registry, Pending& pending, Entity entity) {
  for (Entity cur = entity; cur != entt::null && registry.valid(cur);
       cur = registry.get<TreeComponent>(cur).parent()) {
    pending.droppedRemovalCaches.push_back(cur);
  }
}

void QueueSubtreeRemovalCacheDrops(const Registry& registry, Pending& pending, Entity root) {
  std::vector<Entity> stack{root};
  while (!stack.empty()) {
    const Entity cur = stack.back();
    stack.pop_back();
    if (!registry.valid(cur)) {
      continue;
    }
    pending.removalCaches.insert_or_assign(cur, std::nullopt);
    if (const auto* tree = registry.try_get<TreeComponent>(cur)) {
      for (Entity child = tree->firstChild(); child != entt::null;
           child = registry.get<TreeComponent>(child).nextSibling()) {
        stack.push_back(child);
      }
    }
  }
}

bool IsSvgElementEntity(const Registry& registry, Entity entity) {
  return registry.all_of<components::ElementTypeComponent>(entity);
}

std::optional<bool> IsInSvgNamespace(const Registry& registry, Entity entity) {
  const auto* type = registry.try_get<components::ElementTypeComponent>(entity);
  return type != nullptr ? std::make_optional(type->inSvgNamespace()) : std::nullopt;
}

bool CacheMatchesDefaultNamespace(const Registry& registry, Entity child,
                                  const RcString& destDefaultUri) {
  const auto* tree = registry.try_get<TreeComponent>(child);
  const auto* type = registry.try_get<components::ElementTypeComponent>(child);
  if (tree == nullptr || type == nullptr || !tree->tagName().namespacePrefix.empty()) {
    return true;
  }
  const auto* attrs = registry.try_get<AttributesComponent>(child);
  if (attrs != nullptr && attrs->hasAttribute("xmlns")) {
    return true;
  }
  return type->inSvgNamespace() == (destDefaultUri == xml::components::kSvgNamespaceUri);
}

// INVARIANT: Default namespaces are passed as `RcString`, which shares its text. A namespace name
// can be as long as the document, and a moved tree can have many elements.
using DefaultNamespaces = std::unordered_map<Entity, RcString>;

RcString DefaultNamespaceAtNode(const Registry& registry, Entity node,
                                const DefaultNamespaces& defaultOverrides) {
  for (Entity cur = node; cur != entt::null && registry.valid(cur);
       cur = registry.get<TreeComponent>(cur).parent()) {
    if (const auto it = defaultOverrides.find(cur); it != defaultOverrides.end()) {
      return it->second;
    }
    const auto* attrs = registry.try_get<AttributesComponent>(cur);
    if (attrs != nullptr && attrs->hasAttribute("xmlns")) {
      return attrs->getAttribute("xmlns").value_or(RcString());
    }
  }
  return {};
}

/// What the text means for an element that is outside of the SVG namespace, at a place where the
/// default namespace is that one.
enum class ForeignElementRule : std::uint8_t {
  Declares,  ///< The element declares that it has no namespace.
  Joins,     ///< The element is in the SVG namespace from now on.
};

RcString ResolveNodeDefaultNamespace(const Registry& registry, Entity cur,
                                     const RcString& inheritedDefault, ForeignElementRule rule,
                                     DefaultNamespaces& defaultOverrides,
                                     std::vector<TreeChange>& out) {
  if (const auto it = defaultOverrides.find(cur); it != defaultOverrides.end()) {
    return it->second;
  }
  const auto* attrs = registry.try_get<AttributesComponent>(cur);
  if (attrs != nullptr && attrs->hasAttribute("xmlns")) {
    return attrs->getAttribute("xmlns").value_or(RcString());
  }
  const auto* tree = registry.try_get<TreeComponent>(cur);
  const auto* type = registry.try_get<components::ElementTypeComponent>(cur);
  if (tree == nullptr || type == nullptr || !tree->tagName().namespacePrefix.empty()) {
    return inheritedDefault;
  }
  const bool inheritsSvg = inheritedDefault == xml::components::kSvgNamespaceUri;
  if (type->inSvgNamespace() == inheritsSvg || (inheritsSvg && rule == ForeignElementRule::Joins)) {
    return inheritedDefault;
  }
  const RcString decl =
      type->inSvgNamespace() ? RcString(xml::components::kSvgNamespaceUri) : RcString();
  defaultOverrides[cur] = decl;
  out.push_back(TreeChange::SetAttribute(EntityHandle(const_cast<Registry&>(registry), cur),
                                         xml::XMLQualifiedNameRef("xmlns"), decl));
  return decl;
}

/// Append the default namespaces that the elements in \p root have to declare at a place with the
/// default namespace \p inheritedDefault.
void AppendDefaultNamespaceAttrs(Registry& registry, Entity root, RcString inheritedDefault,
                                 ForeignElementRule rule, DefaultNamespaces& defaultOverrides,
                                 std::vector<TreeChange>& out) {
  std::vector<std::pair<Entity, RcString>> stack{{root, std::move(inheritedDefault)}};
  while (!stack.empty()) {
    auto [cur, inherited] = std::move(stack.back());
    stack.pop_back();
    if (!registry.valid(cur)) {
      continue;
    }
    const RcString curDefault =
        ResolveNodeDefaultNamespace(registry, cur, inherited, rule, defaultOverrides, out);
    const auto* tree = registry.try_get<TreeComponent>(cur);
    if (tree == nullptr) {
      continue;
    }
    for (Entity next = tree->firstChild(); next != entt::null;
         next = registry.get<TreeComponent>(next).nextSibling()) {
      stack.emplace_back(next, curDefault);
    }
  }
}

void PrependDefaultNamespaceAttrs(Registry& registry, Entity parent, Entity child,
                                  DefaultNamespaces& defaultOverrides,
                                  std::vector<TreeChange>& out) {
  if (registry.valid(parent) && registry.valid(child)) {
    AppendDefaultNamespaceAttrs(registry, child,
                                DefaultNamespaceAtNode(registry, parent, defaultOverrides),
                                ForeignElementRule::Declares, defaultOverrides, out);
  }
}

void RecordXmlnsOverride(DefaultNamespaces& defaultOverrides, const TreeChange& change) {
  if (!change.node.valid() || !change.attributeName.namespacePrefix.empty() ||
      change.attributeName.name != "xmlns") {
    return;
  }
  if (change.kind == TreeChangeKind::SetAttribute) {
    defaultOverrides[change.node.entity()] = change.value;
  } else if (change.kind == TreeChangeKind::RemoveAttribute) {
    defaultOverrides.erase(change.node.entity());
  }
}

bool IsAttachedToRootInGroup(const Registry& registry, Entity rootEntity, Entity node,
                             const std::unordered_set<Entity>& attachedInGroup) {
  for (Entity cur = node; cur != entt::null && registry.valid(cur);
       cur = registry.get<TreeComponent>(cur).parent()) {
    if (cur == rootEntity || attachedInGroup.contains(cur)) {
      return true;
    }
  }
  return false;
}

void ExpandDefaultNamespaceDeclarations(SourceViewImpl& impl, std::vector<TreeChange>& group) {
  Registry& registry = impl.registry();
  DefaultNamespaces defaultOverrides;
  std::unordered_set<Entity> attachedInGroup;
  std::vector<TreeChange> expanded;
  expanded.reserve(group.size());
  for (TreeChange& change : group) {
    if (change.kind == TreeChangeKind::InsertNode && change.node.valid() && change.child.valid()) {
      if (IsAttachedToRootInGroup(registry, impl.rootEntity(), change.node.entity(),
                                  attachedInGroup)) {
        PrependDefaultNamespaceAttrs(registry, change.node.entity(), change.child.entity(),
                                     defaultOverrides, expanded);
        attachedInGroup.insert(change.child.entity());
      }
    } else {
      if (change.kind == TreeChangeKind::RemoveNode && change.child.valid()) {
        attachedInGroup.erase(change.child.entity());
      }
      RecordXmlnsOverride(defaultOverrides, change);
    }
    expanded.push_back(std::move(change));
  }
  group = std::move(expanded);
}

bool IsElementNode(const Registry& registry, Entity child) {
  const auto xmlNode = xml::XMLNode::TryCast(EntityHandle(const_cast<Registry&>(registry), child));
  return IsSvgElementEntity(registry, child) ||
         (xmlNode.has_value() && xmlNode->type() == xml::XMLNode::Type::Element);
}

/// Whether the names in the text \p cache mean the same at a place with the scope \p destination.
/// Only an element has names that depend on the scope.
bool NamesKeepTheirMeaning(const Registry& registry, Entity child,
                           const RemovedNodeSourceCache& cache, const NamespaceScope* destination) {
  return !IsElementNode(registry, child) ||
         (HasSameNamespaces(cache.namespaces.get(), destination) &&
          CacheMatchesDefaultNamespace(registry, child, DefaultNamespaceIn(destination)));
}

/// Insert \p attributes, which start with a space, at the end of the opening tag that \p text
/// starts with.
void InsertIntoOpeningTag(std::string& text, std::size_t openingTagBytes,
                          std::string_view attributes) {
  const std::optional<std::size_t> insertPos = FindOpeningTagInsertOffset(text, 0, openingTagBytes);
  if (!insertPos.has_value()) {
    return;
  }
  const std::size_t trimmedBytes =
      TrailingWhitespaceBytes(std::string_view(text).substr(0, *insertPos));
  text.replace(*insertPos - trimmedBytes, trimmedBytes, attributes);
}

/// The original text of \p child, which moves to a place with the scope \p destination, or
/// `std::nullopt` if its names would get another meaning there. A move can add namespace
/// declarations to the element, so this adds those that the text does not have.
std::optional<std::string> MovedNodeText(const Registry& registry, Entity child,
                                         const RemovedNodeSourceCache& cache,
                                         std::shared_ptr<const NamespaceScope> destination) {
  std::string text(cache.rawBytes);
  std::string missing;
  const auto* attrs = registry.try_get<AttributesComponent>(child);
  if (attrs != nullptr && attrs->hasNamespaceOverrides()) {
    for (const xml::XMLQualifiedNameRef& name : attrs->attributes()) {
      if (!xml::DeclaredNamespacePrefix(name).has_value()) {
        continue;
      }
      const RcString uri = attrs->getAttribute(name).value_or(RcString());
      if (!FindAttributeInOpeningTag(text, 0, cache.openingTagBytes, name).has_value()) {
        missing += " " + name.toString() + "=\"" +
                   xml::EscapeAttributeValue(uri, '"').value_or(RcString()).str() + "\"";
      }
    }
  }
  const std::shared_ptr<const NamespaceScope> scope =
      NamespaceScopeInside(registry, child, std::move(destination));
  if (!NamesKeepTheirMeaning(registry, child, cache, scope.get())) {
    return std::nullopt;
  }
  if (!missing.empty()) {
    InsertIntoOpeningTag(text, cache.openingTagBytes, missing);
  }
  return text;
}

const RemovedNodeSourceCache* FindPendingOrStoredRemovalCache(const Registry& registry,
                                                              const Pending& pending,
                                                              Entity child) {
  if (const auto it = pending.removalCaches.find(child); it != pending.removalCaches.end()) {
    return it->second.has_value() ? &*it->second : nullptr;
  }
  return registry.try_get<RemovedNodeSourceCache>(child);
}

Expected<std::string, DomError> SerializeNodeForInsert(Registry& registry, const Pending& pending,
                                                       Entity parent, Entity child) {
  const std::shared_ptr<const NamespaceScope> destination = NamespaceScopeOf(registry, parent);
  if (const auto* cache = FindPendingOrStoredRemovalCache(registry, pending, child)) {
    // INVARIANT: Only a node that this group moves can have declarations that its text lacks. The
    // names of a node that was removed before can have changed since then.
    if (pending.removedChildren.contains(child)) {
      if (std::optional<std::string> text = MovedNodeText(registry, child, *cache, destination)) {
        return std::move(*text);
      }
    } else if (NamesKeepTheirMeaning(registry, child, *cache, destination.get())) {
      return std::string(cache->rawBytes);
    }
  }
  xml::internal::XmlEntityWriteOptions writeOpts;
  writeOpts.isElementEntity = &IsSvgElementEntity;
  writeOpts.rootNamespaceUri = xml::components::kSvgNamespaceUri;
  writeOpts.isInRootNamespace = &IsInSvgNamespace;
  writeOpts.parentDefaultNamespaceUri = DefaultNamespaceIn(destination.get());
  Expected<std::string, xml::WriteError> written =
      xml::internal::WriteXmlEntity(EntityHandle(registry, child), writeOpts);
  if (!written.has_value()) {
    return Refuse(written.error().message);
  }
  return std::move(*written);
}

void SpliceRemoveIndent(Registry& registry, const TreeChange& change,
                        std::vector<TreeChange>& expanded,
                        std::unordered_map<Entity, std::string>& carriedIndents,
                        std::unordered_set<Entity>& alreadyRemoved) {
  if (!change.node.valid() || !change.child.valid() ||
      DrawsWhitespace(registry, change.node.entity())) {
    expanded.push_back(change);
    return;
  }
  const Entity prev = registry.get<TreeComponent>(change.child.entity()).previousSibling();
  if (!alreadyRemoved.contains(prev)) {
    if (const std::optional<std::string> indent = NewlineIndentValue(registry, prev)) {
      carriedIndents[change.child.entity()] = *indent;
      alreadyRemoved.insert(prev);
      expanded.push_back(TreeChange::RemoveNode(change.node, EntityHandle(registry, prev)));
    }
  }
  expanded.push_back(change);
}

bool HasElementChild(const Registry& registry, Entity parent) {
  for (Entity child = registry.get<TreeComponent>(parent).firstChild(); child != entt::null;
       child = registry.get<TreeComponent>(child).nextSibling()) {
    if (!IsXmlSourceEntity(registry, child)) {
      continue;
    }
    const auto xmlNode =
        xml::XMLNode::TryCast(EntityHandle(const_cast<Registry&>(registry), child));
    if (IsSvgElementEntity(registry, child) ||
        (xmlNode.has_value() && xmlNode->type() == xml::XMLNode::Type::Element)) {
      return true;
    }
  }
  return false;
}

std::optional<std::string> DestinationChildIndent(const Registry& registry, Entity parent) {
  if (!HasElementChild(registry, parent)) {
    return std::nullopt;
  }
  const Entity first = registry.get<TreeComponent>(parent).firstChild();
  return NewlineIndentValue(registry, first);
}

/// The last child of \p parent that is in the source, or `entt::null`.
Entity LastSourceChild(const Registry& registry, Entity parent) {
  Entity last = registry.get<TreeComponent>(parent).lastChild();
  while (last != entt::null && !IsXmlSourceEntity(registry, last)) {
    last = registry.get<TreeComponent>(last).previousSibling();
  }
  return last;
}

/// Create a text node for the line break and indentation \p text, which is written as it is.
EntityHandle CreateIndentNode(SourceViewImpl& impl, std::string_view text) {
  xml::XMLDocument xmlDoc =
      xml::internal::EnsureXMLDocumentFromRegistry(impl.document.handle()->sharedRegistry());
  const EntityHandle node = xml::XMLNode::CreateDataNode(xmlDoc, text).entityHandle();
  // INVARIANT: Store the bytes. The writer turns a carriage return without a line feed into a
  // character reference, to protect it in content.
  node.emplace<RemovedNodeSourceCache>(RemovedNodeSourceCache{.rawBytes = RcString(text)});
  return node;
}

void SpliceInsertIntoIndentedParent(SourceViewImpl& impl, const TreeChange& change,
                                    const std::string& indentText,
                                    std::vector<TreeChange>& expanded) {
  Registry& registry = impl.registry();
  const EntityHandle indentNode = CreateIndentNode(impl, indentText);
  if (change.reference.valid()) {
    if (NewlineIndentValue(registry, change.reference.entity()).has_value()) {
      expanded.push_back(TreeChange::InsertNode(change.node, indentNode, change.reference));
      expanded.push_back(change);
    } else {
      expanded.push_back(change);
      expanded.push_back(TreeChange::InsertNode(change.node, indentNode, change.reference));
    }
    return;
  }
  const Entity last = LastSourceChild(registry, change.node.entity());
  const EntityHandle ref = NewlineIndentValue(registry, last).has_value()
                               ? EntityHandle(registry, last)
                               : EntityHandle();
  expanded.push_back(TreeChange::InsertNode(change.node, indentNode, ref));
  TreeChange moved = change;
  moved.reference = ref;
  expanded.push_back(std::move(moved));
}

/// The spaces and tabs in front of \p element if it is the first one on its line. The root element
/// counts as not indented.
std::optional<std::string> LineIndentOf(const SourceViewImpl& impl, Entity element) {
  if (element == impl.rootEntity()) {
    return std::string();
  }
  const Registry& registry = impl.registry();
  const std::optional<std::string> text =
      NewlineIndentValue(registry, registry.get<TreeComponent>(element).previousSibling());
  if (!text.has_value()) {
    return std::nullopt;
  }
  return text->substr(text->find_last_of("\r\n") + 1);
}

/// What the line of \p child is indented more than the line of \p parent.
std::optional<std::string> AddedIndent(const SourceViewImpl& impl, Entity parent, Entity child) {
  const std::optional<std::string> parentIndent = LineIndentOf(impl, parent);
  const std::optional<std::string> childIndent = LineIndentOf(impl, child);
  if (!parentIndent.has_value() || !childIndent.has_value() ||
      childIndent->size() <= parentIndent->size() || !childIndent->starts_with(*parentIndent)) {
    return std::nullopt;
  }
  return childIndent->substr(parentIndent->size());
}

/// The indentation of one level near \p element: that of the element in its parent, or that of the
/// content of a sibling. If there is none, a tab for an element behind a tab, or else two spaces.
std::string IndentUnitNear(const SourceViewImpl& impl, Entity element) {
  const Registry& registry = impl.registry();
  const Entity parent = registry.get<TreeComponent>(element).parent();
  if (const std::optional<std::string> unit = AddedIndent(impl, parent, element)) {
    return *unit;
  }
  for (Entity sibling = registry.get<TreeComponent>(parent).firstChild(); sibling != entt::null;
       sibling = registry.get<TreeComponent>(sibling).nextSibling()) {
    const Entity text = registry.get<TreeComponent>(sibling).firstChild();
    const Entity content =
        text != entt::null ? registry.get<TreeComponent>(text).nextSibling() : Entity(entt::null);
    if (content == entt::null) {
      continue;
    }
    if (const std::optional<std::string> unit = AddedIndent(impl, sibling, content)) {
      return *unit;
    }
  }
  return LineIndentOf(impl, element).value_or("").find('\t') != std::string::npos ? "\t" : "  ";
}

void SpliceInsertIntoEmptyMultilineParent(SourceViewImpl& impl, const TreeChange& change,
                                          const std::string& parentIndent,
                                          std::vector<TreeChange>& expanded) {
  Registry& registry = impl.registry();
  const std::string childIndent = parentIndent + IndentUnitNear(impl, change.node.entity());
  const EntityHandle leadNode = CreateIndentNode(impl, childIndent);
  const Entity last = LastSourceChild(registry, change.node.entity());
  if (NewlineIndentValue(registry, last).has_value()) {
    const EntityHandle ref(registry, last);
    expanded.push_back(TreeChange::InsertNode(change.node, leadNode, ref));
    TreeChange moved = change;
    moved.reference = ref;
    expanded.push_back(std::move(moved));
    return;
  }
  const EntityHandle trailNode = CreateIndentNode(impl, parentIndent);
  expanded.push_back(TreeChange::InsertNode(change.node, leadNode));
  expanded.push_back(change);
  expanded.push_back(TreeChange::InsertNode(change.node, trailNode));
}

void SpliceInsertIndent(SourceViewImpl& impl, const TreeChange& change,
                        std::vector<TreeChange>& expanded,
                        const std::unordered_map<Entity, std::string>& carriedIndents) {
  Registry& registry = impl.registry();
  if (!change.node.valid() || !change.child.valid() ||
      DrawsWhitespace(registry, change.node.entity()) ||
      !IsElementNode(registry, change.child.entity())) {
    expanded.push_back(change);
    return;
  }
  const Entity parent = change.node.entity();
  if (const std::optional<std::string> childIndent = DestinationChildIndent(registry, parent)) {
    SpliceInsertIntoIndentedParent(impl, change, *childIndent, expanded);
    return;
  }
  const auto carried = carriedIndents.find(change.child.entity());
  if (carried != carriedIndents.end() && HasElementChild(registry, parent)) {
    SpliceInsertIntoIndentedParent(impl, change, carried->second, expanded);
    return;
  }
  if (!HasElementChild(registry, parent)) {
    const Entity prevOfParent = registry.get<TreeComponent>(parent).previousSibling();
    if (const std::optional<std::string> parentIndent =
            NewlineIndentValue(registry, prevOfParent)) {
      SpliceInsertIntoEmptyMultilineParent(impl, change, *parentIndent, expanded);
      return;
    }
  }
  expanded.push_back(change);
}

/// The first node at or behind \p reference that is in the source and that the group does not
/// remove, or an empty handle if an insertion at \p reference goes to the end of the parent.
EntityHandle ReferenceInSource(const Registry& registry,
                               const std::unordered_set<Entity>& alreadyRemoved,
                               EntityHandle reference) {
  if (!reference.valid()) {
    return reference;
  }
  Entity next = reference.entity();
  while (next != entt::null &&
         (alreadyRemoved.contains(next) || !IsXmlSourceEntity(registry, next))) {
    next = registry.get<TreeComponent>(next).nextSibling();
  }
  return next == entt::null ? EntityHandle() : EntityHandle(const_cast<Registry&>(registry), next);
}

void ExpandWhitespaceMoves(SourceViewImpl& impl, std::vector<TreeChange>& group) {
  Registry& registry = impl.registry();
  std::unordered_set<Entity> alreadyRemoved;
  for (const TreeChange& change : group) {
    if (change.kind == TreeChangeKind::RemoveNode && change.child.valid()) {
      alreadyRemoved.insert(change.child.entity());
    }
  }
  std::unordered_map<Entity, std::string> carriedIndents;
  std::vector<TreeChange> expanded;
  expanded.reserve(group.size());
  for (const TreeChange& change : group) {
    if (change.kind == TreeChangeKind::RemoveNode) {
      SpliceRemoveIndent(registry, change, expanded, carriedIndents, alreadyRemoved);
    } else if (change.kind == TreeChangeKind::InsertNode) {
      TreeChange adjusted = change;
      adjusted.reference = ReferenceInSource(registry, alreadyRemoved, adjusted.reference);
      SpliceInsertIndent(impl, adjusted, expanded, carriedIndents);
    } else {
      expanded.push_back(change);
    }
  }
  group = std::move(expanded);
}

/// Replace the value of the attribute at \p existing, which is relative to \p tagStart.
Expected<void, DomError> ReplaceExistingAttribute(SourceViewImpl& impl, Pending& pending,
                                                  Entity entity, std::size_t tagStart,
                                                  const LocatedAttribute& existing,
                                                  std::string_view newValue) {
  const std::size_t vStart = tagStart + *existing.valueRange.start.offset;
  const std::size_t vEnd = tagStart + *existing.valueRange.end.offset;
  if (WorkingRangeOverlapsDraft(impl, pending, vStart, vEnd) ||
      ContainsEntityReference(SliceSourceAtWorkingRange(impl, pending, vStart, vEnd - vStart))) {
    return Refuse("Attribute value overlaps an unaccepted draft or entity reference");
  }
  const std::optional<RcString> escaped = xml::EscapeAttributeValue(newValue, existing.quote);
  if (!escaped.has_value()) {
    return Refuse("Attribute value contains characters forbidden in XML");
  }
  const std::ptrdiff_t delta =
      static_cast<std::ptrdiff_t>(escaped->size()) - static_cast<std::ptrdiff_t>(vEnd - vStart);
  ApplyTextDelta(impl, pending, vStart, vEnd - vStart, *escaped);
  auto lengths = *WorkingLengths(impl.registry(), pending, entity);
  lengths.openingTagBytes =
      static_cast<std::size_t>(static_cast<std::ptrdiff_t>(lengths.openingTagBytes) + delta);
  pending.workingLengths[entity] = lengths;
  WorkingAddDelta(impl.registry(), pending, impl.rootEntity(), entity, delta);
  return {};
}

/// Add an attribute to the opening tag \p tag of \p entity, which is at \p tagStart.
Expected<void, DomError> InsertNewAttribute(SourceViewImpl& impl, Pending& pending, Entity entity,
                                            std::size_t tagStart, std::string_view tag,
                                            const xml::XMLQualifiedNameRef& attrName,
                                            std::string_view newValue) {
  const std::optional<RcString> escaped = xml::EscapeAttributeValue(newValue, '"');
  if (!escaped.has_value()) {
    return Refuse("Attribute value contains characters forbidden in XML");
  }
  const std::optional<std::size_t> insertPos = FindOpeningTagInsertOffset(tag, 0, tag.size());
  if (!insertPos.has_value()) {
    return Refuse("Cannot locate insertion offset in opening tag");
  }
  const std::size_t trimmedBytes = TrailingWhitespaceBytes(tag.substr(0, *insertPos));
  const std::size_t trimPos = tagStart + *insertPos - trimmedBytes;
  if (WorkingRangeOverlapsDraft(impl, pending, trimPos, trimPos + trimmedBytes)) {
    return Refuse("Attribute insertion overlaps an unaccepted draft");
  }
  std::string addition = " ";
  addition.append(attrName.toString());
  addition.append("=\"");
  addition.append(*escaped);
  addition.push_back('"');
  ApplyTextDelta(impl, pending, trimPos, trimmedBytes, addition);
  const std::ptrdiff_t delta =
      static_cast<std::ptrdiff_t>(addition.size()) - static_cast<std::ptrdiff_t>(trimmedBytes);
  auto lengths = *WorkingLengths(impl.registry(), pending, entity);
  lengths.openingTagBytes =
      static_cast<std::size_t>(static_cast<std::ptrdiff_t>(lengths.openingTagBytes) + delta);
  pending.workingLengths[entity] = lengths;
  WorkingAddDelta(impl.registry(), pending, impl.rootEntity(), entity, delta);
  return {};
}

std::string BuildPanePrefix(const SourceViewImpl& impl, std::size_t needBytes) {
  std::string prefixBuf;
  prefixBuf.reserve(needBytes);
  std::size_t docCursor = 0;
  for (const SourceDraft& draft : impl.drafts.entries()) {
    if (prefixBuf.size() >= needBytes) {
      break;
    }
    const std::size_t cleanEnd = std::min(draft.start, impl.sourceText.size());
    if (cleanEnd > docCursor) {
      prefixBuf.append(impl.sourceText, docCursor,
                       std::min(cleanEnd - docCursor, needBytes - prefixBuf.size()));
    }
    if (prefixBuf.size() < needBytes && !draft.text.empty()) {
      prefixBuf.append(draft.text, 0, std::min(draft.text.size(), needBytes - prefixBuf.size()));
    }
    docCursor = std::max(docCursor, draft.end);
  }
  if (prefixBuf.size() < needBytes && docCursor < impl.sourceText.size()) {
    prefixBuf.append(impl.sourceText, docCursor,
                     std::min(impl.sourceText.size() - docCursor, needBytes - prefixBuf.size()));
  }
  return prefixBuf;
}

/// The places in the pane where tags open, at least for the first \p needBytes bytes. The drafts of
/// the pane stay the same while a group is checked, so the places are kept in \p pending.
const PaneTags& PaneTagsUpTo(const SourceViewImpl& impl, Pending& pending, std::size_t needBytes) {
  PaneTags& tags = pending.paneTags;
  if (tags.bytesRead >= needBytes) {
    return tags;
  }
  // INVARIANT: Read at least twice as much as the last time, so that a group with many elements
  // reads the pane a few times and not once for each element.
  const std::string text = BuildPanePrefix(impl, std::max(needBytes, 2 * tags.bytesRead));
  const std::string_view prefix(text);
  pending.textBytesVisited += prefix.size();
  tags = PaneTags{.bytesRead = std::max(needBytes, prefix.size())};
  xml::detail::XMLTokenizerImpl tokenizer(prefix);
  tokenizer.run([&](const xml::XMLToken& token) {
    if (token.type == xml::XMLTokenType::TagOpen && token.text(prefix) == "<" &&
        token.range.start.offset.has_value()) {
      tags.starts.push_back(*token.range.start.offset);
    }
  });
  return tags;
}

bool IsOpeningTagIntactInPane(const SourceViewImpl& impl, Pending& pending, Entity entity) {
  if (!impl.drafts.hasSyntaxDrafts()) {
    return true;
  }
  const std::optional<SourceRange> origOpen = impl.openingTagRange(entity);
  if (!origOpen.has_value() || !origOpen->start.offset.has_value()) {
    return true;
  }
  const std::size_t docOpenStart = *origOpen->start.offset;
  if (impl.drafts.entries().front().start > docOpenStart) {
    return true;
  }
  const std::size_t paneStart = impl.drafts.documentToPaneOffset(docOpenStart);
  return std::ranges::binary_search(PaneTagsUpTo(impl, pending, paneStart + 1).starts, paneStart);
}

bool IsXmlDocRoot(const Registry& registry, Entity entity) {
  const auto* xmlCtx = registry.ctx().find<xml::components::XMLDocumentContext>();
  return xmlCtx != nullptr && entity != entt::null && entity == xmlCtx->rootEntity;
}

bool IsOutsideRootChild(const SourceViewImpl& impl, Entity entity) {
  if (entity == entt::null || entity == impl.rootEntity() || !impl.registry().valid(entity)) {
    return false;
  }
  const auto* tree = impl.registry().try_get<TreeComponent>(entity);
  return tree != nullptr && IsXmlDocRoot(impl.registry(), tree->parent());
}

void RecordOutsideRootDelta(const SourceViewImpl& impl, Pending& pending, std::size_t start,
                            std::ptrdiff_t delta) {
  if (start < WorkingPrologBytes(impl, pending)) {
    pending.prologBytesDelta += delta;
  } else {
    pending.epilogBytesDelta += delta;
  }
}

std::string MakeXmlDeclTagProbe(std::string_view declSlice) {
  std::string probe(declSlice);
  if (probe.size() >= 4 && probe[0] == '<' && probe[1] == '?' && probe[probe.size() - 2] == '?' &&
      probe[probe.size() - 1] == '>') {
    probe[1] = 'x';
    probe[probe.size() - 2] = '/';
  }
  return probe;
}

Expected<void, DomError> ReplaceOutsideRootAttribute(SourceViewImpl& impl, Pending& pending,
                                                     std::size_t start,
                                                     const LocatedAttribute& existing,
                                                     std::string_view value) {
  const std::optional<RcString> escaped = xml::EscapeAttributeValue(value, existing.quote);
  if (!escaped.has_value()) {
    return Refuse("Attribute value contains characters forbidden in XML");
  }
  const std::size_t vStart = start + *existing.valueRange.start.offset;
  const std::size_t vLen = *existing.valueRange.end.offset - *existing.valueRange.start.offset;
  ApplyTextDelta(impl, pending, vStart, vLen, *escaped);
  RecordOutsideRootDelta(
      impl, pending, start,
      static_cast<std::ptrdiff_t>(escaped->size()) - static_cast<std::ptrdiff_t>(vLen));
  return {};
}

bool IsAsciiWhitespaceByte(char ch) {
  return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n';
}

Expected<void, DomError> AppendOutsideRootAttribute(SourceViewImpl& impl, Pending& pending,
                                                    std::size_t start, std::string_view probe,
                                                    const xml::XMLQualifiedNameRef& attrName,
                                                    std::string_view value) {
  const std::optional<RcString> escaped = xml::EscapeAttributeValue(value, '"');
  const std::optional<std::size_t> relInsert = FindOpeningTagInsertOffset(probe, 0, probe.size());
  if (!escaped.has_value() || !relInsert.has_value()) {
    return Refuse("Cannot insert attribute into XML declaration");
  }
  std::size_t trimPos = *relInsert;
  while (trimPos > 0 && IsAsciiWhitespaceByte(probe[trimPos - 1])) {
    --trimPos;
  }
  const std::size_t trimmedBytes = *relInsert - trimPos;
  std::string addition = " " + attrName.toString() + "=\"" + escaped->str() + "\"";
  ApplyTextDelta(impl, pending, start + trimPos, trimmedBytes, addition);
  RecordOutsideRootDelta(
      impl, pending, start,
      static_cast<std::ptrdiff_t>(addition.size()) - static_cast<std::ptrdiff_t>(trimmedBytes));
  return {};
}

Expected<void, DomError> CheckOutsideRootSetAttribute(SourceViewImpl& impl, Pending& pending,
                                                      Entity entity, const TreeChange& change) {
  const auto range = WorkingOutsideRootRange(impl, pending, entity);
  if (!range.has_value() || !range->start.offset.has_value() || !range->end.offset.has_value()) {
    return Refuse("XML declaration has no source range");
  }
  const std::size_t start = *range->start.offset;
  const std::size_t end = *range->end.offset;
  if (WorkingRangeOverlapsDraft(impl, pending, start, end)) {
    return Refuse("XML declaration overlaps an unaccepted draft");
  }
  const std::string probe =
      MakeXmlDeclTagProbe(SliceSourceAtWorkingRange(impl, pending, start, end - start));
  if (const auto existing =
          FindAttributeInOpeningTag(probe, 0, probe.size(), change.attributeName)) {
    return ReplaceOutsideRootAttribute(impl, pending, start, *existing, change.value);
  }
  return AppendOutsideRootAttribute(impl, pending, start, probe, change.attributeName,
                                    change.value);
}

Expected<void, DomError> CheckOutsideRootRemoveAttribute(SourceViewImpl& impl, Pending& pending,
                                                         Entity entity, const TreeChange& change) {
  const auto range = WorkingOutsideRootRange(impl, pending, entity);
  if (!range.has_value() || !range->start.offset.has_value() || !range->end.offset.has_value()) {
    return {};
  }
  const std::size_t start = *range->start.offset;
  const std::size_t end = *range->end.offset;
  const std::string probe =
      MakeXmlDeclTagProbe(SliceSourceAtWorkingRange(impl, pending, start, end - start));
  const std::optional<SourceByteDelta> removal =
      PlanAttributeRemoval(probe, 0, probe.size(), change.attributeName);
  if (!removal.has_value()) {
    return {};
  }
  const std::size_t rmStart = start + removal->start;
  if (WorkingRangeOverlapsDraft(impl, pending, rmStart, rmStart + removal->oldLength)) {
    return Refuse("XML declaration overlaps an unaccepted draft");
  }
  ApplyTextDelta(impl, pending, rmStart, removal->oldLength, removal->newText);
  RecordOutsideRootDelta(impl, pending, start,
                         static_cast<std::ptrdiff_t>(removal->newText.size()) -
                             static_cast<std::ptrdiff_t>(removal->oldLength));
  return {};
}

/// Whether \p attribute declares the namespace of the root element. The source can only be opened
/// if this is the SVG namespace.
bool DeclaresRootNamespace(const SourceViewImpl& impl, Entity entity,
                           const xml::XMLQualifiedName& attribute) {
  if (entity != impl.rootEntity()) {
    return false;
  }
  const RcString prefix(impl.registry().get<TreeComponent>(entity).tagName().namespacePrefix);
  return attribute.toString() == (prefix.empty() ? "xmlns" : "xmlns:" + prefix.str());
}

Expected<void, DomError> CheckSetAttribute(SourceViewImpl& impl, Pending& pending,
                                           const TreeChange& change) {
  const Entity entity = change.node.entity();
  if (DeclaresRootNamespace(impl, entity, change.attributeName) &&
      change.value != xml::components::kSvgNamespaceUri) {
    return Refuse("Root element must be in the SVG namespace");
  }
  if (IsOutsideRootChild(impl, entity)) {
    return CheckOutsideRootSetAttribute(impl, pending, entity, change);
  }
  QueueAncestorCacheDrops(impl.registry(), pending, entity);
  if (!WorkingAttachedToRoot(impl.registry(), pending, impl.rootEntity(), entity)) {
    return {};
  }
  if (!IsOpeningTagIntactInPane(impl, pending, entity)) {
    return Refuse("Target element is inside an unclosed draft in the source pane");
  }
  const std::optional<SourceRange> open = WorkingOpeningTagRange(
      impl.registry(), pending, impl.rootEntity(), entity, WorkingPrologBytes(impl, pending));
  if (!open.has_value() || !open->start.offset.has_value() || !open->end.offset.has_value()) {
    return Refuse("Target element has no opening tag in source");
  }
  const std::size_t tagStart = *open->start.offset;
  const std::string tag =
      SliceSourceAtWorkingRange(impl, pending, tagStart, *open->end.offset - tagStart);
  if (const std::optional<LocatedAttribute> existing =
          FindAttributeInOpeningTag(tag, 0, tag.size(), change.attributeName)) {
    return ReplaceExistingAttribute(impl, pending, entity, tagStart, *existing, change.value);
  }
  return InsertNewAttribute(impl, pending, entity, tagStart, tag, change.attributeName,
                            change.value);
}

Expected<void, DomError> CheckRemoveAttribute(SourceViewImpl& impl, Pending& pending,
                                              const TreeChange& change) {
  const Entity entity = change.node.entity();
  if (DeclaresRootNamespace(impl, entity, change.attributeName)) {
    return Refuse("Root element must be in the SVG namespace");
  }
  if (IsOutsideRootChild(impl, entity)) {
    return CheckOutsideRootRemoveAttribute(impl, pending, entity, change);
  }
  QueueAncestorCacheDrops(impl.registry(), pending, entity);
  if (!WorkingAttachedToRoot(impl.registry(), pending, impl.rootEntity(), entity)) {
    return {};
  }
  if (!IsOpeningTagIntactInPane(impl, pending, entity)) {
    return Refuse("Target element is inside an unclosed draft in the source pane");
  }
  const std::optional<SourceRange> open = WorkingOpeningTagRange(
      impl.registry(), pending, impl.rootEntity(), entity, WorkingPrologBytes(impl, pending));
  if (!open.has_value()) {
    if (WorkingLengths(impl.registry(), pending, entity)->openingTagBytes == 0) {
      return {};
    }
    return Refuse("Target element has no opening tag in source");
  }
  const std::size_t tagStart = *open->start.offset;
  const std::string tag =
      SliceSourceAtWorkingRange(impl, pending, tagStart, *open->end.offset - tagStart);
  const std::optional<SourceByteDelta> removal =
      PlanAttributeRemoval(tag, 0, tag.size(), change.attributeName);
  if (!removal.has_value()) {
    return {};
  }
  const std::size_t start = tagStart + removal->start;
  if (WorkingRangeOverlapsDraft(impl, pending, start, start + removal->oldLength)) {
    return Refuse("Attribute removal overlaps an unaccepted draft");
  }
  const std::size_t removedLen = removal->oldLength - removal->newText.size();
  ApplyTextDelta(impl, pending, start, removal->oldLength, removal->newText);
  auto lengths = *WorkingLengths(impl.registry(), pending, entity);
  lengths.openingTagBytes -= removedLen;
  pending.workingLengths[entity] = lengths;
  WorkingAddDelta(impl.registry(), pending, impl.rootEntity(), entity,
                  -static_cast<std::ptrdiff_t>(removedLen));
  return {};
}

Expected<std::string, DomError> FormatDelimitedTextNode(std::string_view value,
                                                        std::string_view forbidden,
                                                        std::string_view prefix,
                                                        std::string_view suffix) {
  if (value.find(forbidden) != std::string_view::npos ||
      !xml::EscapeTextContent(value).has_value()) {
    return Refuse("Node text contains forbidden sequence or invalid XML characters");
  }
  std::string out;
  out.reserve(prefix.size() + value.size() + suffix.size());
  out.append(prefix);
  out.append(value);
  out.append(suffix);
  return out;
}

Expected<std::string, DomError> FormatReplacedTextNode(const xml::XMLNode& node,
                                                       std::string_view value) {
  switch (node.type()) {
    case xml::XMLNode::Type::Data: {
      const std::optional<RcString> escaped = xml::EscapeTextContent(value);
      if (!escaped.has_value()) {
        return Refuse("Text contains characters forbidden in XML");
      }
      return std::string(escaped->str());
    }
    case xml::XMLNode::Type::CData:
      return FormatDelimitedTextNode(value, "]]>", "<![CDATA[", "]]>");
    case xml::XMLNode::Type::Comment: return FormatDelimitedTextNode(value, "-->", "<!--", "-->");
    case xml::XMLNode::Type::ProcessingInstruction: {
      const std::string target = node.tagName().toString();
      const std::string prefix = value.empty() ? ("<?" + target) : ("<?" + target + " ");
      return FormatDelimitedTextNode(value, "?>", prefix, "?>");
    }
    default: return Refuse("Target node does not support text replacement");
  }
}

Expected<void, DomError> CheckOutsideRootReplaceText(SourceViewImpl& impl, Pending& pending,
                                                     Entity entity, const TreeChange& change) {
  const auto range = WorkingOutsideRootRange(impl, pending, entity);
  const auto xmlNode = xml::XMLNode::TryCast(change.node);
  if (!range.has_value() || !range->start.offset.has_value() || !range->end.offset.has_value() ||
      !xmlNode.has_value()) {
    return Refuse("Outside-root node has no source range");
  }
  const std::size_t start = *range->start.offset;
  const std::size_t end = *range->end.offset;
  if (WorkingRangeOverlapsDraft(impl, pending, start, end)) {
    return Refuse("Outside-root text edit overlaps an unaccepted draft");
  }
  const Expected<std::string, DomError> formatted = FormatReplacedTextNode(*xmlNode, change.value);
  if (!formatted.has_value()) {
    return Unexpected(formatted.error());
  }
  ApplyTextDelta(impl, pending, start, end - start, *formatted);
  RecordOutsideRootDelta(
      impl, pending, start,
      static_cast<std::ptrdiff_t>(formatted->size()) - static_cast<std::ptrdiff_t>(end - start));
  return {};
}

Expected<void, DomError> CheckReplaceText(SourceViewImpl& impl, Pending& pending,
                                          const TreeChange& change) {
  const Entity entity = change.node.entity();
  if (IsOutsideRootChild(impl, entity)) {
    return CheckOutsideRootReplaceText(impl, pending, entity, change);
  }
  QueueAncestorCacheDrops(impl.registry(), pending, entity);
  if (!WorkingAttachedToRoot(impl.registry(), pending, impl.rootEntity(), entity)) {
    return {};
  }
  const std::optional<SourceRange> range = WorkingNodeRange(
      impl.registry(), pending, impl.rootEntity(), entity, WorkingPrologBytes(impl, pending));
  if (!range.has_value() || !range->start.offset.has_value() || !range->end.offset.has_value()) {
    return Refuse("Target text node has no source range");
  }
  const std::size_t start = *range->start.offset;
  const std::size_t end = *range->end.offset;
  const std::string oldText = SliceSourceAtWorkingRange(impl, pending, start, end - start);
  if (WorkingRangeOverlapsDraft(impl, pending, start, end) || ContainsEntityReference(oldText)) {
    return Refuse("Text edit overlaps an unaccepted draft or entity reference");
  }
  const std::optional<xml::XMLNode> xmlNode = xml::XMLNode::TryCast(change.node);
  if (!xmlNode.has_value()) {
    return Refuse("Target text node has no XML node");
  }
  const Expected<std::string, DomError> formatted = FormatReplacedTextNode(*xmlNode, change.value);
  if (!formatted.has_value()) {
    return Unexpected(formatted.error());
  }
  const std::ptrdiff_t delta =
      static_cast<std::ptrdiff_t>(formatted->size()) - static_cast<std::ptrdiff_t>(end - start);
  ApplyTextDelta(impl, pending, start, end - start, *formatted);
  WorkingAddDelta(impl.registry(), pending, impl.rootEntity(), entity, delta);
  return {};
}

/// Whether \p text has a reference to a declared or unknown entity, or a document type declaration.
/// Its meaning would change with another declaration in front of it.
bool DependsOnDoctype(std::string_view text) {
  bool hasDoctype = false;
  if (MightMentionDoctype(text)) {
    xml::Tokenize(text, [&hasDoctype](const xml::XMLToken& token) {
      hasDoctype = hasDoctype || token.type == xml::XMLTokenType::Doctype;
    });
  }
  return hasDoctype || ContainsEntityReference(text);
}

void MaybeCacheRemovedNode(SourceViewImpl& impl, Pending& pending, Entity child, std::size_t start,
                           std::size_t end) {
  const auto lengths = WorkingLengths(impl.registry(), pending, child);
  if (!lengths.has_value()) {
    return;
  }
  RemovedNodeSourceCache cache;
  cache.rawBytes = RcString(SliceSourceAtWorkingRange(impl, pending, start, end - start));
  cache.openingTagBytes = lengths->openingTagBytes;
  cache.closingTagBytes = lengths->closingTagBytes;
  cache.namespaces = NamespaceScopeOf(impl.registry(), child);
  pending.removalCaches.insert_or_assign(child, std::move(cache));
}

void RecordFastChildShift(const Registry& registry, Pending& pending, Entity parent,
                          Entity childOrRef, std::ptrdiff_t delta, bool isInsertion) {
  if (!pending.useFastChildShifts) {
    return;
  }
  const auto* origParentLengths = registry.try_get<SourceNodeLengths>(parent);
  if (origParentLengths == nullptr) {
    return;
  }
  std::size_t origOffset = origParentLengths->totalBytes - origParentLengths->closingTagBytes;
  if (childOrRef != entt::null && registry.all_of<SourceNodeLengths>(childOrRef)) {
    if (const auto rel =
            ComputeOffsetWithinParent(registry, parent, *origParentLengths, childOrRef)) {
      origOffset = *rel;
    }
  }
  pending.parentChildShifts[parent].push_back(SourceViewImpl::PendingChildShift{
      .origOffset = origOffset, .delta = delta, .isInsertion = isInsertion});
}

/// Whether the meaning of the root element in the working text depends on the document type
/// declaration in front of it.
bool RootUsesEntities(const SourceViewImpl& impl, const Pending& pending) {
  return DependsOnDoctype(WorkingTextBehind(impl, pending, WorkingPrologBytes(impl, pending)));
}

Expected<void, DomError> CheckOutsideRootRemoveNode(SourceViewImpl& impl, Pending& pending,
                                                    Entity child) {
  const auto range = WorkingOutsideRootRange(impl, pending, child);
  if (!range.has_value() || !range->start.offset.has_value() || !range->end.offset.has_value()) {
    return {};
  }
  const std::size_t start = *range->start.offset;
  const std::size_t end = *range->end.offset;
  if (WorkingRangeOverlapsDraft(impl, pending, start, end)) {
    return Refuse("Removal overlaps an unaccepted draft");
  }
  if (const auto xmlNode = xml::XMLNode::TryCast(EntityHandle(impl.registry(), child));
      xmlNode.has_value() && xmlNode->type() == xml::XMLNode::Type::DocType) {
    if (RootUsesEntities(impl, pending)) {
      return Refuse("The entities of the document type declaration are in use");
    }
    pending.removedDoctype = true;
  }
  pending.removedChildren.insert(child);
  ApplyTextDelta(impl, pending, start, end - start, "");
  RecordOutsideRootDelta(impl, pending, start, -static_cast<std::ptrdiff_t>(end - start));
  return {};
}

Expected<void, DomError> CheckRemoveNode(SourceViewImpl& impl, Pending& pending,
                                         const TreeChange& change) {
  const Entity parent = change.node.entity();
  const Entity child = change.child.entity();
  if (child == impl.rootEntity()) {
    return Refuse("Cannot remove root element while SourceView is open");
  }
  if (IsXmlDocRoot(impl.registry(), parent)) {
    return CheckOutsideRootRemoveNode(impl, pending, child);
  }
  QueueAncestorCacheDrops(impl.registry(), pending, parent);
  if (!WorkingAttachedToRoot(impl.registry(), pending, impl.rootEntity(), parent) ||
      !WorkingAttachedToRoot(impl.registry(), pending, impl.rootEntity(), child)) {
    return {};
  }
  if (!IsOpeningTagIntactInPane(impl, pending, child)) {
    return Refuse("Target element is inside an unclosed draft in the source pane");
  }
  const std::optional<SourceRange> range = WorkingNodeRange(
      impl.registry(), pending, impl.rootEntity(), child, WorkingPrologBytes(impl, pending));
  if (!range.has_value() || !range->start.offset.has_value() || !range->end.offset.has_value()) {
    return Refuse("Removed node has no source range");
  }
  const std::size_t start = *range->start.offset;
  const std::size_t end = *range->end.offset;
  if (WorkingRangeOverlapsDraft(impl, pending, start, end)) {
    return Refuse("Removal overlaps an unaccepted draft");
  }
  const std::ptrdiff_t delta = -static_cast<std::ptrdiff_t>(end - start);
  MaybeCacheRemovedNode(impl, pending, child, start, end);
  ApplyTextDelta(impl, pending, start, end - start, "");
  MarkDirtyParentBlock(impl.registry(), pending, parent, child);
  RecordFastChildShift(impl.registry(), pending, parent, child, delta, /*isInsertion=*/false);
  WorkingAddDelta(impl.registry(), pending, impl.rootEntity(), parent, delta);
  if (pending.trackWorkingChildren) {
    WorkingChildren(impl.registry(), pending, parent).remove(child);
  }
  pending.removedChildren.insert(child);
  pending.workingParents[child] = entt::null;
  pending.workingLengths.erase(child);
  pending.erasedLengths.push_back(child);
  return {};
}

/// Whether the opening tag of a parent at \p parentRange can get a closing tag. Its `/>` is behind
/// at least `<` and a name.
bool HasRoomForClosingTag(const SourceViewImpl& impl, const Pending& pending,
                          const SourceRange& parentRange, const SourceNodeLengths& parentLengths) {
  constexpr std::size_t kMinimumBytes = std::string_view("<a/>").size();
  if (!parentLengths.isSelfClosing()) {
    return true;
  }
  const std::size_t tagEnd = *parentRange.start.offset + parentLengths.openingTagBytes;
  return parentLengths.openingTagBytes >= kMinimumBytes &&
         SliceSourceAtWorkingRange(impl, pending, tagEnd - 2, 2) == "/>";
}

Expected<std::size_t, DomError> ComputeInsertOffset(SourceViewImpl& impl, Pending& pending,
                                                    Entity parent, const SourceRange& parentRange,
                                                    SourceNodeLengths& parentLengths,
                                                    EntityHandle reference) {
  std::size_t insertPos = *parentRange.end.offset - parentLengths.closingTagBytes;
  if (reference.valid()) {
    const auto refRange = WorkingNodeRange(impl.registry(), pending, impl.rootEntity(),
                                           reference.entity(), WorkingPrologBytes(impl, pending));
    if (!refRange.has_value()) {
      return Refuse("Reference node has no source range");
    }
    insertPos = *refRange->start.offset;
  }
  if (parentLengths.isSelfClosing()) {
    const std::size_t tagStart = *parentRange.start.offset;
    const std::size_t bytesBeforeEnd = parentLengths.openingTagBytes - 2;
    const std::size_t trimmedBytes =
        TrailingWhitespaceBytes(SliceSourceAtWorkingRange(impl, pending, tagStart, bytesBeforeEnd));
    const std::size_t trimPos = tagStart + bytesBeforeEnd - trimmedBytes;
    const std::size_t removedBytes = trimmedBytes + 2;
    const std::string tag = impl.registry().get<TreeComponent>(parent).tagName().toString();
    const std::string closeTag = "</" + tag + ">";
    ApplyTextDelta(impl, pending, trimPos, removedBytes, ">" + closeTag);
    parentLengths.openingTagBytes = parentLengths.openingTagBytes - removedBytes + 1;
    parentLengths.closingTagBytes = closeTag.size();
    pending.workingLengths[parent] = parentLengths;
    WorkingAddDelta(impl.registry(), pending, impl.rootEntity(), parent,
                    static_cast<std::ptrdiff_t>(1 + closeTag.size()) -
                        static_cast<std::ptrdiff_t>(removedBytes));
    insertPos = trimPos + 1;
  }
  return insertPos;
}

void RecordInsertedChild(const Registry& registry, Pending& pending, Entity rootEntity,
                         Entity parent, Entity child, EntityHandle reference,
                         const std::string& serialized) {
  const Entity refEntity = reference.valid() ? reference.entity() : entt::null;
  if (pending.trackWorkingChildren) {
    WorkingChildren(registry, pending, parent).insertBefore(child, serialized.size(), refEntity);
  }
  MarkDirtyParentBlock(registry, pending, parent, refEntity);
  RecordFastChildShift(registry, pending, parent, refEntity,
                       static_cast<std::ptrdiff_t>(serialized.size()), /*isInsertion=*/true);
  pending.workingParents[child] = parent;
  pending.workingLengths[child] = SourceNodeLengths{.totalBytes = serialized.size()};
  pending.initSubtreeBytes[child] = serialized;
  WorkingAddDelta(registry, pending, rootEntity, parent,
                  static_cast<std::ptrdiff_t>(serialized.size()));
}

/// The siblings of the root element around a place where a node is inserted.
struct OutsideRootPlace {
  bool isFirst = false;          ///< There is no node in front of the place.
  bool isBehindRoot = false;     ///< The root element is in front of the place.
  bool isBeforeXmlDecl = false;  ///< The XML declaration is behind the place.
  bool hasOtherXmlDecl = false;  ///< There is an XML declaration, at any place.
  bool hasOtherDoctype = false;  ///< There is a document type declaration, at any place.
};

OutsideRootPlace DescribeOutsideRootPlace(const SourceViewImpl& impl, const Pending& pending,
                                          Entity docRoot, EntityHandle reference) {
  const Registry& registry = impl.registry();
  OutsideRootPlace place{.isFirst = true};
  bool isBehindPlace = false;
  for (Entity node = registry.get<TreeComponent>(docRoot).firstChild(); node != entt::null;
       node = registry.get<TreeComponent>(node).nextSibling()) {
    isBehindPlace |= reference.valid() && node == reference.entity();
    if (pending.removedChildren.contains(node)) {
      continue;
    }
    const auto xmlNode = xml::XMLNode::TryCast(EntityHandle(const_cast<Registry&>(registry), node));
    const bool isXmlDecl =
        xmlNode.has_value() && xmlNode->type() == xml::XMLNode::Type::XMLDeclaration;
    place.isFirst &= isBehindPlace;
    place.isBehindRoot |= node == impl.rootEntity() && !isBehindPlace;
    place.isBeforeXmlDecl |= isXmlDecl && isBehindPlace;
    place.hasOtherXmlDecl |= isXmlDecl;
    place.hasOtherDoctype |= xmlNode.has_value() && xmlNode->type() == xml::XMLNode::Type::DocType;
  }
  return place;
}

/// Whether \p text is one document type declaration and nothing else.
bool IsDoctypeDeclaration(std::string_view text) {
  return !text.empty() && ExtractDoctypeDeclaration(text) == text;
}

/// Refuse to insert the document type declaration \p text if it is not valid there, or if it would
/// change the content of the root element.
Expected<void, DomError> CheckDoctypePlace(const SourceViewImpl& impl, const Pending& pending,
                                           const OutsideRootPlace& place, std::string_view text) {
  if (place.hasOtherDoctype || place.isBehindRoot) {
    return Refuse("There is one document type declaration, in front of the root element");
  }
  if (!IsDoctypeDeclaration(text)) {
    return Refuse("The document type declaration is not valid");
  }
  if (RootUsesEntities(impl, pending)) {
    return Refuse("The document type declaration would change references to entities");
  }
  return {};
}

/// Refuse to insert \p text of a node of \p type if the file would not open with it there.
Expected<void, DomError> CheckOutsideRootPlace(const SourceViewImpl& impl, const Pending& pending,
                                               const OutsideRootPlace& place,
                                               xml::XMLNode::Type type, std::size_t insertPos,
                                               std::string_view text) {
  if (place.isBeforeXmlDecl) {
    return Refuse("Nothing can be in front of the XML declaration");
  }
  switch (type) {
    case xml::XMLNode::Type::Comment:
    case xml::XMLNode::Type::ProcessingInstruction: return {};
    case xml::XMLNode::Type::XMLDeclaration:
      if (place.hasOtherXmlDecl || !place.isFirst || insertPos != 0) {
        return Refuse("The XML declaration has to be at the start of the document");
      }
      return {};
    case xml::XMLNode::Type::DocType: return CheckDoctypePlace(impl, pending, place, text);
    default: return Refuse("Only comments, instructions and declarations can be next to the root");
  }
}

Expected<void, DomError> CheckOutsideRootInsertNode(SourceViewImpl& impl, Pending& pending,
                                                    const TreeChange& change) {
  const auto childXml = xml::XMLNode::TryCast(change.child);
  if (!childXml.has_value() || childXml->type() == xml::XMLNode::Type::Element ||
      impl.registry().all_of<components::ElementTypeComponent>(change.child.entity())) {
    return Refuse("Cannot insert element outside root element");
  }
  Expected<std::string, DomError> serialized =
      SerializeNodeForInsert(impl.registry(), pending, change.node.entity(), change.child.entity());
  if (!serialized.has_value()) {
    return Unexpected(serialized.error());
  }
  std::size_t insertPos = pending.projectedSourceSize;
  bool inProlog = false;
  if (change.reference.valid()) {
    if (change.reference.entity() == impl.rootEntity()) {
      insertPos = WorkingPrologBytes(impl, pending);
      inProlog = true;
    } else if (const auto refRange =
                   WorkingOutsideRootRange(impl, pending, change.reference.entity())) {
      insertPos = *refRange->start.offset;
      inProlog = insertPos <= WorkingPrologBytes(impl, pending);
    } else {
      return Refuse("Reference node has no source range");
    }
  }
  if (const auto placeOk = CheckOutsideRootPlace(
          impl, pending,
          DescribeOutsideRootPlace(impl, pending, change.node.entity(), change.reference),
          childXml->type(), insertPos, *serialized);
      !placeOk) {
    return placeOk;
  }
  if (WorkingRangeOverlapsDraft(impl, pending, insertPos, insertPos)) {
    return Refuse("Insertion overlaps an unaccepted draft");
  }
  ApplyTextDelta(impl, pending, insertPos, 0, *serialized);
  QueueSubtreeRemovalCacheDrops(impl.registry(), pending, change.child.entity());
  if (inProlog) {
    pending.prologBytesDelta += static_cast<std::ptrdiff_t>(serialized->size());
  } else {
    pending.epilogBytesDelta += static_cast<std::ptrdiff_t>(serialized->size());
  }
  return {};
}

Expected<void, DomError> CheckInsertNode(SourceViewImpl& impl, Pending& pending,
                                         const TreeChange& change) {
  const Entity parent = change.node.entity();
  if (IsXmlDocRoot(impl.registry(), parent)) {
    return CheckOutsideRootInsertNode(impl, pending, change);
  }
  QueueAncestorCacheDrops(impl.registry(), pending, parent);
  if (!WorkingAttachedToRoot(impl.registry(), pending, impl.rootEntity(), parent)) {
    return {};
  }
  if (!IsOpeningTagIntactInPane(impl, pending, parent)) {
    return Refuse("Target element is inside an unclosed draft in the source pane");
  }
  Expected<std::string, DomError> serialized =
      SerializeNodeForInsert(impl.registry(), pending, parent, change.child.entity());
  if (!serialized.has_value()) {
    return Unexpected(serialized.error());
  }
  const auto parentRange = WorkingNodeRange(impl.registry(), pending, impl.rootEntity(), parent,
                                            WorkingPrologBytes(impl, pending));
  if (!parentRange.has_value()) {
    return Refuse("Target parent has no source range");
  }
  SourceNodeLengths parentLengths = *WorkingLengths(impl.registry(), pending, parent);
  if (!HasRoomForClosingTag(impl, pending, *parentRange, parentLengths)) {
    return Refuse("Target parent has no complete opening tag in source");
  }
  const Expected<std::size_t, DomError> insertPos =
      ComputeInsertOffset(impl, pending, parent, *parentRange, parentLengths, change.reference);
  if (!insertPos.has_value()) {
    return Unexpected(insertPos.error());
  }
  if (WorkingRangeOverlapsDraft(impl, pending, *insertPos, *insertPos)) {
    return Refuse("Insertion overlaps an unaccepted draft");
  }
  ApplyTextDelta(impl, pending, *insertPos, 0, *serialized);
  QueueSubtreeRemovalCacheDrops(impl.registry(), pending, change.child.entity());
  RecordInsertedChild(impl.registry(), pending, impl.rootEntity(), parent, change.child.entity(),
                      change.reference, *serialized);
  return {};
}

Expected<void, DomError> CheckOneChange(SourceViewImpl& impl, Pending& pending,
                                        const TreeChange& change) {
  if (ChangesPartOfReference(impl.registry(), change) &&
      WorkingAttachedToRoot(impl.registry(), pending, impl.rootEntity(), change.node.entity())) {
    return Refuse("The content of an entity cannot be changed through a reference");
  }
  switch (change.kind) {
    case TreeChangeKind::SetAttribute: return CheckSetAttribute(impl, pending, change);
    case TreeChangeKind::RemoveAttribute: return CheckRemoveAttribute(impl, pending, change);
    case TreeChangeKind::ReplaceText: return CheckReplaceText(impl, pending, change);
    case TreeChangeKind::RemoveNode: return CheckRemoveNode(impl, pending, change);
    case TreeChangeKind::InsertNode: return CheckInsertNode(impl, pending, change);
    case TreeChangeKind::ReplaceElementKeepingChildren: return {};
  }
  return {};
}

void ApplyPendingDropsAndCaches(Registry& reg, Pending& pending) {
  for (const Entity entity : pending.droppedRemovalCaches) {
    if (reg.valid(entity)) {
      reg.remove<RemovedNodeSourceCache>(entity);
    }
  }
  for (auto& [entity, cache] : pending.removalCaches) {
    if (!reg.valid(entity)) {
      continue;
    }
    if (cache.has_value()) {
      reg.emplace_or_replace<RemovedNodeSourceCache>(entity, std::move(*cache));
    } else {
      reg.remove<RemovedNodeSourceCache>(entity);
    }
  }
}

void EnsureWideParentBlocksForWorkingLengths(Registry& reg, const Pending& pending) {
  for (const auto& [entity, lengths] : pending.workingLengths) {
    if (reg.valid(entity) && !pending.dirtyParentBlocks.contains(entity) &&
        lengths.openingTagBytes > 0 && !lengths.isSelfClosing()) {
      EnsureChildByteBlocksForWideParent(reg, entity);
    }
  }
}

void FlushSubtreeLengthsAndBlocks(SourceViewImpl& impl, Pending& pending) {
  Registry& reg = impl.registry();
  xml::XMLDocument xmlDoc = impl.document.xmlDocument();
  for (const auto& [entity, bytes] : pending.initSubtreeBytes) {
    if (reg.valid(entity) && bytes.has_value() && pending.workingLengths.contains(entity)) {
      EnsureXmlElementSubtree(xmlDoc, reg, entity);
      // INVARIANT: Only the original text of a node that was removed can have references to
      // declared entities. The writer writes the content of the entities.
      const bool hasReferences = impl.hasDoctypeOrEntities && ContainsEntityReference(*bytes);
      bool hasEntityExpanded = false;
      (void)AssignSubtreeLengthsFromSource(reg, entity, *bytes, &hasEntityExpanded, hasReferences);
      impl.hasEntityExpandedElements |= hasEntityExpanded;
    }
  }
  for (const auto& [parent, range] : pending.dirtyParentBlocks) {
    if (reg.valid(parent)) {
      RechunkDirtyChildBlocks(reg, parent, range.first, range.second);
    }
  }
  EnsureWideParentBlocksForWorkingLengths(reg, pending);
}

void FlushWorkingLengths(SourceViewImpl& impl, Pending& pending) {
  Registry& reg = impl.registry();
  for (const Entity entity : pending.erasedLengths) {
    if (reg.valid(entity) && !pending.workingLengths.contains(entity)) {
      reg.remove<SourceNodeLengths>(entity);
    }
  }
  for (const auto& [entity, lengths] : pending.workingLengths) {
    if (!reg.valid(entity)) {
      continue;
    }
    SourceNodeLengths updated = lengths;
    if (const auto* existing = reg.try_get<SourceNodeLengths>(entity)) {
      updated.isBlockHead = existing->isBlockHead;
    }
    reg.emplace_or_replace<SourceNodeLengths>(entity, updated);
  }
  FlushSubtreeLengthsAndBlocks(impl, pending);
}

bool AllChangesShareFastGroupTarget(const std::vector<TreeChange>& group, TreeChangeKind kind,
                                    Entity parent, Entity firstRef) {
  for (const TreeChange& change : group) {
    const Entity curParent = change.node.valid() ? change.node.entity() : entt::null;
    const Entity curRef = change.reference.valid() ? change.reference.entity() : entt::null;
    if (change.kind != kind || curParent != parent ||
        (kind == TreeChangeKind::InsertNode && curRef != firstRef)) {
      return false;
    }
  }
  return true;
}

bool IsFastInsertRemoveParent(const Registry& registry, Entity parent) {
  if (parent == entt::null || IsXmlDocRoot(registry, parent)) {
    return false;
  }
  const auto* parentLengths = registry.try_get<SourceNodeLengths>(parent);
  return parentLengths != nullptr && !parentLengths->isSelfClosing();
}

bool CanUseFastInsertRemoveGroup(const Registry& registry, const std::vector<TreeChange>& group) {
  if (group.size() <= 1 || group.size() > 3) {
    return false;
  }
  const TreeChangeKind kind = group.front().kind;
  if (kind != TreeChangeKind::InsertNode && kind != TreeChangeKind::RemoveNode) {
    return false;
  }
  const Entity parent = group.front().node.valid() ? group.front().node.entity() : entt::null;
  if (!IsFastInsertRemoveParent(registry, parent)) {
    return false;
  }
  const Entity firstRef =
      group.front().reference.valid() ? group.front().reference.entity() : entt::null;
  return AllChangesShareFastGroupTarget(group, kind, parent, firstRef);
}

bool CheckCanvasEntityBudget(const SourceViewImpl& impl, const Pending& pending) {
  if (!impl.hasDoctypeOrEntities) {
    return true;
  }
  const bool introducesEntity = std::ranges::any_of(
      pending.byteDeltas,
      [](const SourceByteDelta& d) { return ContainsEntityReference(d.newText); });
  if (!introducesEntity) {
    return true;
  }
  std::string candidate = pending.useInPlaceDeltas
                              ? impl.sourceText
                              : pending.nextSourceText.slice(0, pending.nextSourceText.size());
  if (pending.useInPlaceDeltas) {
    for (const SourceByteDelta& delta : pending.byteDeltas) {
      candidate.replace(delta.start, delta.oldLength, delta.newText);
    }
  }
  auto parsed = xml::XMLParser::Parse(candidate, BuildFragmentXmlOptions(impl));
  return !parsed.hasError() || parsed.error().kind != DiagnosticKind::EntityLimit;
}

std::optional<std::pair<std::size_t, std::size_t>> ComputeCanvasRetryScope(
    const Pending& pending, std::size_t prologBytes) {
  if (pending.removedDoctype || pending.byteDeltas.empty()) {
    return std::nullopt;
  }
  std::size_t minStart = pending.byteDeltas.front().start;
  std::size_t maxEnd = minStart + pending.byteDeltas.front().newText.size();
  for (const SourceByteDelta& delta : pending.byteDeltas) {
    minStart = std::min(minStart, delta.start);
    maxEnd = std::max(maxEnd, delta.start + delta.newText.size());
  }
  if (minStart < prologBytes) {
    return std::nullopt;
  }
  return std::make_pair(minStart, maxEnd);
}

/// Whether \p pending changes text whose meaning depends on the document type declaration, and that
/// declaration is in the content of an element. Then only the text behind it can use its entities,
/// so each place in the text can give another meaning.
bool ChangesTextNearMisplacedDoctype(const SourceViewImpl& impl, const Pending& pending) {
  return HasMisplacedDoctype(impl) &&
         std::ranges::any_of(pending.byteDeltas, [](const SourceByteDelta& delta) {
           return DependsOnDoctype(delta.oldText) || DependsOnDoctype(delta.newText);
         });
}

/// Whether \p pending writes a reference that the view would not read as the character it is for.
bool WritesDisabledReference(const SourceViewImpl& impl, const Pending& pending) {
  return impl.options.disableEntityTranslation &&
         std::ranges::any_of(pending.byteDeltas, [](const SourceByteDelta& delta) {
           return delta.newText.find('&') != std::string::npos;
         });
}

/// Check the text that \p pending gives as a whole.
Expected<void, DomError> CheckNewText(const SourceViewImpl& impl, const Pending& pending) {
  if (ChangesTextNearMisplacedDoctype(impl, pending)) {
    return Refuse("The text depends on a document type declaration in the content of an element");
  }
  if (WritesDisabledReference(impl, pending)) {
    return Refuse("The text needs a reference, and references are disabled");
  }
  if (impl.exceedsSizeLimit(pending.projectedSourceSize, pending.workingDrafts)) {
    return Refuse("Edit exceeds maximum configured source size");
  }
  if (!CheckCanvasEntityBudget(impl, pending)) {
    return Refuse("Edit exceeds entity substitution limit");
  }
  return {};
}

/// Whether \p delta inserts a document type declaration.
bool InsertsDoctype(const SourceByteDelta& delta) {
  return IsDoctypeDeclaration(delta.newText);
}

/// Move the stored ranges of the DOCTYPE declarations with \p delta, drop those that it removes,
/// and add one that it inserts.
void MoveDoctypeRanges(Registry& registry, const SourceByteDelta& delta) {
  auto* context = registry.ctx().find<xml::components::XMLDocumentContext>();
  if (context == nullptr) {
    return;
  }
  const std::size_t oldEnd = delta.start + delta.oldLength;
  std::erase_if(context->doctypeRanges, [&](const SourceRange& range) {
    return delta.oldLength > 0 && delta.start <= range.start.offset.value_or(0) &&
           range.end.offset.value_or(0) <= oldEnd;
  });
  for (SourceRange& range : context->doctypeRanges) {
    if (range.start.offset.has_value() && range.end.offset.has_value() &&
        oldEnd <= *range.start.offset) {
      range.start =
          FileOffset::Offset(*range.start.offset - delta.oldLength + delta.newText.size());
      range.end = FileOffset::Offset(*range.end.offset - delta.oldLength + delta.newText.size());
    }
  }
  if (InsertsDoctype(delta)) {
    context->doctypeRanges.push_back(SourceRange{
        FileOffset::Offset(delta.start), FileOffset::Offset(delta.start + delta.newText.size())});
  }
}

}  // namespace

void EnsureXmlElementSubtree(xml::XMLDocument& xmlDoc, Registry& reg, Entity root) {
  std::vector<Entity> stack{root};
  while (!stack.empty()) {
    const Entity cur = stack.back();
    stack.pop_back();
    if (!reg.valid(cur)) {
      continue;
    }
    if (reg.all_of<components::ElementTypeComponent, TreeComponent>(cur)) {
      EntityHandle handle(reg, cur);
      if (!xml::XMLNode::TryCast(handle).has_value()) {
        (void)xml::XMLNode::CreateElementNodeOn(xmlDoc, handle,
                                                reg.get<TreeComponent>(cur).tagName());
      }
    }
    if (const auto* tree = reg.try_get<TreeComponent>(cur)) {
      for (Entity child = tree->firstChild(); child != entt::null;
           child = reg.get<TreeComponent>(child).nextSibling()) {
        stack.push_back(child);
      }
    }
  }
}

Expected<void, DomError> DeclareWrittenNamespaces(Registry& registry, Entity root) {
  const RcString svgNamespace(xml::components::kSvgNamespaceUri);
  const RcString prefix = registry.get<TreeComponent>(root).tagName().namespacePrefix;
  const std::optional<RcString> rootNamespace =
      registry.ctx().get<xml::components::XMLNamespaceContext>().getNamespaceUri(registry, root,
                                                                                 prefix);
  DefaultNamespaces declared;
  std::vector<TreeChange> declarations;
  // INVARIANT: These are the rules of the writer. It declares the namespace of the root element if
  // nothing says what its prefix means, and foreign elements only have their own declaration if the
  // root element had one before.
  if (!rootNamespace.has_value()) {
    declarations.push_back(TreeChange::SetAttribute(EntityHandle(registry, root),
                                                    prefix.empty()
                                                        ? xml::XMLQualifiedNameRef("xmlns")
                                                        : xml::XMLQualifiedNameRef("xmlns", prefix),
                                                    svgNamespace));
    if (prefix.empty()) {
      declared[root] = svgNamespace;
    }
  }
  AppendDefaultNamespaceAttrs(
      registry, root, RcString(),
      rootNamespace == svgNamespace ? ForeignElementRule::Declares : ForeignElementRule::Joins,
      declared, declarations);
  // INVARIANT: The inner declarations come first. A new declaration changes the namespace of all
  // elements inside that do not have their own.
  std::ranges::reverse(declarations);
  return donner::components::ExecuteTreeChanges(registry, declarations);
}

Expected<void, DomError> SourceViewImpl::checkChanges(std::vector<TreeChange>& group) {
  if (suppressObserver) {
    return {};
  }
  if (!lengthsValid) {
    return Refuse("The places of the nodes in the source text are not known");
  }
  if (!hasLengthsInsideSource()) {
    return Refuse("The stored source positions do not fit the source text");
  }
  ExpandWhitespaceMoves(*this, group);
  ExpandDefaultNamespaceDeclarations(*this, group);
  const bool fastInsertRemove = CanUseFastInsertRemoveGroup(registry(), group);
  Pending pending;
  pending.workingDrafts = drafts;
  pending.trackWorkingChildren = group.size() > 1 && !fastInsertRemove;
  pending.useInPlaceDeltas = (group.size() == 1);
  pending.useFastChildShifts = fastInsertRemove;
  pending.projectedSourceSize = sourceText.size();
  if (!pending.useInPlaceDeltas) {
    pending.nextSourceText = WorkingText(sourceText);
  }
  for (const TreeChange& change : group) {
    if (Expected<void, DomError> ok = CheckOneChange(*this, pending, change); !ok) {
      return ok;
    }
  }
  siblingsVisited += pending.siblingsVisited;
  textBytesVisited += pending.textBytesVisited + pending.nextSourceText.bytesCopied();
  if (Expected<void, DomError> ok = CheckNewText(*this, pending); !ok) {
    return ok;
  }
  pendingCommit = std::move(pending);
  return {};
}

void SourceViewImpl::commitChanges() {
  if (suppressObserver || !pendingCommit.has_value()) {
    return;
  }
  Pending pending = std::move(*pendingCommit);
  pendingCommit.reset();
  Registry& reg = registry();
  ApplyPendingDropsAndCaches(reg, pending);
  FlushWorkingLengths(*this, pending);
  const std::size_t commitDeltasStart = pendingByteDeltas.size();
  for (SourceByteDelta& delta : pending.byteDeltas) {
    if (pending.useInPlaceDeltas) {
      sourceText.replace(delta.start, delta.oldLength, delta.newText);
    }
    MoveDoctypeRanges(reg, delta);
    appendPendingByteDelta(delta, commitDeltasStart);
  }
  drafts = std::move(pending.workingDrafts);
  if (!pending.useInPlaceDeltas) {
    sourceText = pending.nextSourceText.slice(0, pending.nextSourceText.size());
  }
  prologBytes =
      static_cast<std::size_t>(static_cast<std::ptrdiff_t>(prologBytes) + pending.prologBytesDelta);
  epilogBytes =
      static_cast<std::size_t>(static_cast<std::ptrdiff_t>(epilogBytes) + pending.epilogBytesDelta);
  if (pending.removedDoctype || std::ranges::any_of(pending.byteDeltas, InsertsDoctype)) {
    updateDoctypeDeclaration();
  }
  ++sourceVersion;
  if (!pending.byteDeltas.empty()) {
    ++domMutationCount;
    document.handle()->bumpMutationRevision();
  }
  if (!drafts.empty() && !retryingDrafts) {
    (void)retryDraftsImpl(/*readWholeText=*/false, ComputeCanvasRetryScope(pending, prologBytes));
  }
}

Expected<void, DomError> SourceViewImpl::Observer::check(std::vector<TreeChange>& group) {
  return owner_.checkChanges(group);
}

void SourceViewImpl::Observer::commit() {
  owner_.commitChanges();
}

}  // namespace donner::svg::source
