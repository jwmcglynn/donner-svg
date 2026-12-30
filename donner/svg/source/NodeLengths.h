#pragma once
/// @file

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "donner/base/EcsRegistry.h"
#include "donner/base/FileOffset.h"
#include "donner/base/RcString.h"
#include "donner/svg/source/NamespaceScope.h"

namespace donner::svg::source {

/**
 * Source byte lengths stored per attached tree node.
 *
 * Byte positions are never stored; they are computed on demand by summing prolog bytes, ancestor
 * opening-tag lengths, and preceding sibling total lengths.
 */
struct SourceNodeLengths {
  /// Full serialized byte length of this node (tags plus descendants, or raw node bytes).
  std::size_t totalBytes = 0;
  /// Byte length of the opening tag (`<tag ...>` or `<tag .../>`), or `0` for non-elements.
  std::size_t openingTagBytes = 0;
  /// Byte length of the closing tag (`</tag>`), or `0` for self-closing or non-elements.
  std::size_t closingTagBytes = 0;
  /// True when this node came from entity expansion and has no range of its own in the source.
  bool fromEntityExpansion = false;
  /// True when this node is the head of a block in its parent's \ref ChildByteBlocks index.
  bool isBlockHead = false;

  /// Whether this element is currently serialized in self-closing form (`<tag .../>`).
  [[nodiscard]] bool isSelfClosing() const { return openingTagBytes > 0 && closingTagBytes == 0; }

  /// Whether the tags fit into \ref totalBytes.
  [[nodiscard]] bool tagsFit() const {
    return openingTagBytes <= totalBytes && closingTagBytes <= totalBytes - openingTagBytes;
  }

  /// Byte length of the inner content between opening and closing tags.
  [[nodiscard]] std::size_t contentBytes() const {
    if (totalBytes <= openingTagBytes + closingTagBytes) {
      return 0;
    }
    return totalBytes - openingTagBytes - closingTagBytes;
  }
};

/**
 * Raw bytes cached on a detached node removed from a source-backed document, together with the
 * effective XML namespace prefix bindings active where it was removed.
 *
 * Dropped immediately if any node inside the detached subtree is mutated, or ignored if the
 * re-insertion site binds any referenced prefix to a different URI.
 */
struct RemovedNodeSourceCache {
  /// Verbatim source bytes captured when the node was removed.
  RcString rawBytes;
  /// Opening-tag byte length of the root node in \ref rawBytes.
  std::size_t openingTagBytes = 0;
  /// Closing-tag byte length of the root node in \ref rawBytes.
  std::size_t closingTagBytes = 0;
  /// Namespaces in scope for the node where it was removed.
  std::shared_ptr<const NamespaceScope> namespaces;
};

/// Summary of one contiguous block of direct XML-source children on a wide parent element.
struct ChildByteBlock {
  /// First XML-source child entity in this block.
  Entity head = entt::null;
  /// Sum of \ref SourceNodeLengths::totalBytes across the children in this block.
  std::size_t sumBytes = 0;
  /// Number of XML-source children in this block.
  std::uint32_t count = 0;
};

/// Chunked sibling byte-sum index attached lazily to parents with many children.
struct ChildByteBlocks {
  std::vector<ChildByteBlock> blocks;
};

/// Return `true` when \p entity is an XML-backed document node (excluding generated shadow
/// entities such as `<use>` shadow subtrees).
[[nodiscard]] bool IsXmlSourceEntity(const Registry& registry, Entity entity);

/// Compute the byte offset of direct child \p current relative to the start of \p parent.
[[nodiscard]] std::optional<std::size_t> ComputeOffsetWithinParent(
    const Registry& registry, Entity parent, const SourceNodeLengths& parentLengths,
    Entity current);

/// Remove all \ref ChildByteBlocks components from \p registry (for full document re-init).
void ClearAllChildByteBlocks(Registry& registry);

/// Remove \ref ChildByteBlocks from \p parent and clear `isBlockHead` on its heads.
void InvalidateChildByteBlocks(Registry& registry, Entity parent);

/// Build \ref ChildByteBlocks on \p parent if it has enough direct children and no index yet.
void EnsureChildByteBlocksForWideParent(Registry& registry, Entity parent);

/// Return the block index in \p parent's \ref ChildByteBlocks containing \p childInParent, if any.
[[nodiscard]] std::optional<std::size_t> FindChildBlockIndex(const Registry& registry,
                                                             Entity parent, Entity childInParent);

/// Re-chunk blocks `[bMin, bMax]` of \p parent's \ref ChildByteBlocks after tree/length updates.
void RechunkDirtyChildBlocks(Registry& registry, Entity parent, std::size_t bMin, std::size_t bMax);

/// Compute the byte range of \p node inside the accepted document text.
/// Returns `std::nullopt` if \p node is invalid, detached from \p rootEntity, or missing lengths,
/// or if it does not fit into its parent. So the range is inside of the range of \p rootEntity.
[[nodiscard]] std::optional<SourceRange> ComputeNodeRange(const Registry& registry,
                                                          Entity rootEntity, Entity node,
                                                          std::size_t prologBytes);

/// Compute the opening-tag byte range of \p node.
[[nodiscard]] std::optional<SourceRange> ComputeOpeningTagRange(const Registry& registry,
                                                                Entity rootEntity, Entity node,
                                                                std::size_t prologBytes);

/// Compute the closing-tag byte range of \p node, or `std::nullopt` when self-closing/non-element.
[[nodiscard]] std::optional<SourceRange> ComputeClosingTagRange(const Registry& registry,
                                                                Entity rootEntity, Entity node,
                                                                std::size_t prologBytes);

/// Compute the content/value byte range of \p node (inner content for elements, full bytes for
/// nodes without tags, with their delimiters).
[[nodiscard]] std::optional<SourceRange> ComputeValueRange(const Registry& registry,
                                                           Entity rootEntity, Entity node,
                                                           std::size_t prologBytes);

/// Adjust `totalBytes` on \p node and all attached ancestors up through \p rootEntity.
void AddTotalBytesDelta(Registry& registry, Entity rootEntity, Entity node, std::ptrdiff_t delta);

/// Verify that every attached node's `totalBytes` equals its own tag bytes plus the sum of its
/// children's `totalBytes` (debug/test invariant).
[[nodiscard]] bool VerifyNodeLengthSums(const Registry& registry, Entity rootEntity);

/// Verify that \p parent's `totalBytes` equals its own tag bytes plus the sum of its direct
/// XML-source children's `totalBytes`.
[[nodiscard]] bool VerifyDirectChildLengthSum(const Registry& registry, Entity parent);

/// Collect all effective XML namespace prefix -> URI bindings visible at \p node.
[[nodiscard]] std::unordered_map<std::string, std::string> CollectNamespaceBindings(
    const Registry& registry, Entity node);

}  // namespace donner::svg::source
