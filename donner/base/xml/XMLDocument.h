#pragma once
/// @file

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include "donner/base/EcsRegistry.h"
#include "donner/base/ParseDiagnostic.h"
#include "donner/base/Utils.h"
#include "donner/base/xml/XMLNode.h"

namespace donner::xml {

/// Describes one applied source byte edit.
struct XMLSourceDelta {
  std::size_t offset = 0;           ///< Start byte offset of the edit.
  std::size_t removedLength = 0;    ///< Number of bytes removed from the old source.
  std::size_t insertedLength = 0;   ///< Number of bytes inserted into the new source.
  std::uint64_t sourceVersion = 0;  ///< Source version after the edit was applied.

  /// Equality operator.
  bool operator==(const XMLSourceDelta& other) const = default;
};

/// Result from a structured document edit.
struct ApplySourceEditResult {
  /// True if the operation fully applied.
  bool applied = false;
  /// True if nothing changed because the result would exceed a document limit.
  bool limitExceeded = false;
  /// Source edits committed by this operation, in order.
  std::vector<XMLSourceDelta> sourceDeltas;
  /// Diagnostic if the edit was refused or failed.
  std::optional<ParseDiagnostic> diagnostic;
};

class XMLDocument;
namespace internal {
XMLDocument EnsureXMLDocumentFromRegistry(std::shared_ptr<Registry> registry);
std::optional<SourceRange> ParsedEntityNodeLocation(EntityHandle handle);
std::optional<SourceRange> ParsedEntityOpeningTagLocation(EntityHandle handle);
std::optional<SourceRange> ParsedEntityClosingTagLocation(EntityHandle handle);
}  // namespace internal

/**
 * Represents an XML document, which holds a collection of \ref XMLNode as the document tree.
 *
 * Each \ref XMLNode may only belong to a single document, and each document can have only one
 * root. XMLDocument is responsible for managing the lifetime of all elements in the document, by
 * storing a shared pointer to the internal Registry data-store.
 */
class XMLDocument {
public:
  /**
   * Constructor to create an empty XMLDocument.
   *
   * To load a document from an XML file, use \ref donner::xml::XMLParser.
   */
  XMLDocument();

  /**
   * Rehydrate an \ref XMLDocument facade from an internal shared registry.
   *
   * @param registry Shared XML document registry to wrap.
   */
  static XMLDocument CreateFromRegistry(std::shared_ptr<Registry> registry);

  /// Get the underlying ECS Registry, which holds all data for the document, for advanced use.
  Registry& registry() { return *registry_; }

  /// Gets the registry as a shared pointer, for advanced use.
  std::shared_ptr<Registry> sharedRegistry() const { return registry_; }

  /// Get the root XMLNode of the document.
  XMLNode root() const;

  /// Get the root ECS Entity of the document, for advanced use.
  EntityHandle rootEntityHandle() const;

  /**
   * Whether the parse that built this document resolved a DOCTYPE internal subset, i.e. a
   * `<!DOCTYPE root [ ... ]>` whose bracketed declarations the parser consumed.
   */
  bool declaresDoctypeInternalSubset() const;

  /**
   * Set document-wide tree limits enforced by structural edits.
   *
   * @param maximumTreeNodes Maximum live non-document XML nodes after an edit.
   * @param maximumTreeDepth Maximum attached element depth after an edit.
   */
  void setSourceEditTreeLimits(std::size_t maximumTreeNodes, std::size_t maximumTreeDepth);

  /// Number of additional non-document XML nodes the structural-edit budget allows.
  [[nodiscard]] std::uint64_t remainingSourceEditTreeNodeBudget() const;

private:
  friend XMLDocument internal::EnsureXMLDocumentFromRegistry(std::shared_ptr<Registry> registry);

  /// Internal constructor used to rehydrate an XMLDocument from an existing Registry.
  explicit XMLDocument(std::shared_ptr<Registry> registry);

  /// Owned reference to the registry, which contains all information about the loaded document.
  std::shared_ptr<Registry> registry_;
};

}  // namespace donner::xml
