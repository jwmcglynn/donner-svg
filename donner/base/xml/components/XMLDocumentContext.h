#pragma once
/// @file

#include <cstdint>
#include <memory>
#include <vector>

#include "donner/base/EcsRegistry.h"
#include "donner/base/FileOffset.h"
#include "donner/base/Utils.h"

namespace donner::xml {

class XMLDocument;
class XMLNode;

namespace internal {
XMLDocument EnsureXMLDocumentFromRegistry(std::shared_ptr<Registry> registry);
}  // namespace internal

}  // namespace donner::xml

namespace donner::xml::components {

/**
 * Holds global state of an XML document, such as the root element.
 *
 * One instance of this class is created per XML document.
 *
 * Access the document context via the \c Registry::ctx API:
 * ```
 * XMLDocumentContext& context = registry.ctx().get<XMLDocumentContext>();
 * ```
 */
class XMLDocumentContext {
private:
  friend class donner::xml::XMLDocument;
  friend class donner::xml::XMLNode;
  friend donner::xml::XMLDocument donner::xml::internal::EnsureXMLDocumentFromRegistry(
      std::shared_ptr<Registry> registry);

  /// Tag to allow internal construction, used by \ref XMLDocument.
  struct InternalCtorTag {};

public:
  /// Bounded incremental-edit defaults, kept in sync with XMLParser::Options.
  static constexpr std::uint64_t kDefaultMaximumSourceEditTreeNodes = 65'536;
  /// Default maximum attached element depth after an incremental source edit.
  static constexpr int kDefaultMaximumSourceEditTreeDepth = 256;
  /// Default maximum live attributes after an incremental source edit.
  static constexpr std::uint64_t kDefaultMaximumSourceEditTotalAttributes = 100'000;
  /// Default maximum attributes on a single element after an incremental source edit.
  static constexpr std::uint64_t kDefaultMaximumSourceEditAttributesPerElement = 1000;

  /**
   * Internal constructor, creates a context on the given \ref XMLDocument.
   *
   * To use this class, access it via the \c Registry::ctx API.
   * ```
   * XMLDocumentContext& context = registry.ctx().get<XMLDocumentContext>();
   * ```
   *
   * @param ctorTag Internal tag to allow construction.
   */
  explicit XMLDocumentContext(InternalCtorTag ctorTag) {}

  /// Root entity of the document.
  Entity rootEntity = entt::null;

  /// Whether the parse that built this document resolved a DOCTYPE internal subset.
  bool declaredDoctypeInternalSubset = false;

  /// Byte ranges of all `<!DOCTYPE ...>` declarations consumed by the parser, in document order.
  std::vector<SourceRange> doctypeRanges;

  /// Maximum live non-document XML nodes admitted by one incremental source edit.
  std::uint64_t maximumSourceEditTreeNodes = kDefaultMaximumSourceEditTreeNodes;

  /// Maximum attached element depth admitted by one incremental source edit.
  int maximumSourceEditTreeDepth = kDefaultMaximumSourceEditTreeDepth;

  /// Maximum live attributes admitted by one incremental source edit.
  std::uint64_t maximumSourceEditTotalAttributes = kDefaultMaximumSourceEditTotalAttributes;

  /// Maximum attributes on one element admitted by one incremental source edit.
  std::uint64_t maximumSourceEditAttributesPerElement =
      kDefaultMaximumSourceEditAttributesPerElement;

  /// Cached attached counts maintained incrementally by \ref
  /// donner::components::ExecuteTreeChanges.
  bool attachedCountsValid = false;
  /// Cached count of significant non-document nodes attached under \ref rootEntity.
  std::uint64_t attachedSignificantNodes = 0;
  /// Cached count of attributes across all nodes attached under \ref rootEntity.
  std::uint64_t attachedTotalAttributes = 0;
};

}  // namespace donner::xml::components
