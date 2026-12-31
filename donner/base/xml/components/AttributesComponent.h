#pragma once
/// @file

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "donner/base/EcsRegistry.h"
#include "donner/base/RcStringOrRef.h"
#include "donner/base/SmallVector.h"
#include "donner/base/xml/XMLQualifiedName.h"

namespace donner::components {

/**
 * Stores XML attribute values.
 */
struct AttributesComponent {
  /// Maximum number of attributes held in the sorted contiguous vector before promoting to a map
  /// to keep worst-case mutation cost O(log N) on elements with many declarations.
  static constexpr std::size_t kFlatStorageLimit = 64;

  /// Constructor.
  AttributesComponent() = default;

  /// Source anchors for one serialized attribute.
  struct AttributeSourceAnchors {
    std::uint32_t fullStartAnchorId = 0;   ///< Start anchor for `name="value"`.
    std::uint32_t fullEndAnchorId = 0;     ///< End anchor for `name="value"`.
    std::uint32_t valueStartAnchorId = 0;  ///< Start anchor for the unquoted value.
    std::uint32_t valueEndAnchorId = 0;    ///< End anchor for the unquoted value.
    char quote = '"';                      ///< Quote delimiter used by the attribute value.

    /// Return true when all stored anchors can refer to XML source anchors.
    bool isValid() const {
      return fullStartAnchorId != 0 && fullEndAnchorId != 0 && valueStartAnchorId != 0 &&
             valueEndAnchorId != 0;
    }
  };

  // No copy, move-only.
  AttributesComponent(const AttributesComponent&) = delete;
  AttributesComponent& operator=(const AttributesComponent&) = delete;
  /// Move constructor.
  AttributesComponent(AttributesComponent&&) = default;
  /// Move assignment operator.
  AttributesComponent& operator=(AttributesComponent&&) = default;

  /// Destructor.
  ~AttributesComponent() = default;

  /**
   * Returns true if the element has an attribute with the given name.
   *
   * @param name Name of the attribute to check.
   * @return true if the attribute exists, false otherwise.
   */
  bool hasAttribute(const xml::XMLQualifiedNameRef& name) const {
    return findData(name) != nullptr;
  }

  /**
   * Get the value of an attribute, if it exists.
   *
   * @param name Name of the attribute to get.
   * @return The value of the attribute, or std::nullopt if the attribute does not exist.
   */
  std::optional<RcString> getAttribute(const xml::XMLQualifiedNameRef& name) const {
    const AttributeData* data = findData(name);
    return data != nullptr ? std::make_optional(data->value) : std::nullopt;
  }

  /**
   * Get source-anchor metadata for an attribute, if it exists.
   *
   * @param name Name of the attribute to query.
   * @return Anchor ids for the serialized attribute, or \c std::nullopt if unavailable.
   */
  std::optional<AttributeSourceAnchors> getAttributeSourceAnchors(
      const xml::XMLQualifiedNameRef& name) const {
    const AttributeData* data = findData(name);
    if (data == nullptr || !data->sourceAnchors.has_value()) {
      return std::nullopt;
    }

    return data->sourceAnchors;
  }

  /**
   * Return a pointer to an attribute's source-anchor slot.
   *
   * For callers that check, read, and then write the anchors of one attribute, which would
   * otherwise look the same attribute up once per step. The returned pointer is invalidated by
   * anything that adds or removes an attribute on this component.
   *
   * @param name Name of the attribute to query.
   * @return Pointer to the attribute's anchor slot, or nullptr when the attribute is not set.
   */
  std::optional<AttributeSourceAnchors>* attributeSourceAnchorsSlot(
      const xml::XMLQualifiedNameRef& name) {
    AttributeData* data = findData(name);
    return data != nullptr ? &data->sourceAnchors : nullptr;
  }

  /**
   * Remove source-anchor metadata for an attribute.
   *
   * @param name Name of the attribute to clear.
   */
  void clearAttributeSourceAnchors(const xml::XMLQualifiedNameRef& name) {
    if (AttributeData* data = findData(name); data != nullptr) {
      data->sourceAnchors = std::nullopt;
    }
  }

  /**
   * Get a list of all attributes.
   *
   * @return The list of all attribute names currently set on this component.
   */
  SmallVector<xml::XMLQualifiedNameRef, 10> attributes() const {
    SmallVector<xml::XMLQualifiedNameRef, 10> result;
    forEachAttributeName(
        [&result](const xml::XMLQualifiedNameRef& name) { result.push_back(name); });
    return result;
  }

  /**
   * Call \p visit with the name of every attribute, without allocating a name list.
   *
   * @param visit Callable taking a `const xml::XMLQualifiedNameRef&`.
   */
  template <typename Visitor>
  void forEachAttributeName(Visitor&& visit) const {
    if (const auto* flat = std::get_if<FlatStorage>(&storage_)) {
      for (const Entry& entry : *flat) {
        visit(xml::XMLQualifiedNameRef(entry.name));
      }
      return;
    }
    const auto& map = *std::get<std::unique_ptr<MapStorage>>(storage_);
    for (const auto& [name, _] : map) {
      visit(xml::XMLQualifiedNameRef(name));
    }
  }

  /// Number of attributes retained by this component, without allocating a name list.
  std::size_t attributeCount() const {
    if (const auto* flat = std::get_if<FlatStorage>(&storage_)) {
      return flat->size();
    }
    return std::get<std::unique_ptr<MapStorage>>(storage_)->size();
  }

  /**
   * Find attributes matching the given name matcher.
   *
   * @param matcher Matcher to use to find attributes. If
   * \ref donner::xml::XMLQualifiedNameRef::namespacePrefix is `*`, the matcher will match any
   * namespace with the given attribute name.
   * @return A vector of attributes matching the given name matcher.
   */
  SmallVector<xml::XMLQualifiedNameRef, 1> findMatchingAttributes(
      const xml::XMLQualifiedNameRef& matcher) const;

  /**
   * Set the value of a generic XML attribute, which may be either a presentation attribute or
   * custom user-provided attribute.
   *
   * This API only stores the underlying strings for the attribute name and value, and does not
   * parse them. To parse, use the upper-layer API: \ref donner::svg::SVGElement::setAttribute.
   *
   * @param registry Registry to use for the operation.
   * @param name Name of the attribute to set.
   * @param value New value to set.
   */
  void setAttribute(Registry& registry, const xml::XMLQualifiedNameRef& name,
                    const RcString& value);

  /**
   * Remove an attribute from the element.
   *
   * @param registry Registry to use for the operation.
   * @param name Name of the attribute to remove.
   */
  void removeAttribute(Registry& registry, const xml::XMLQualifiedNameRef& name);

  /// Returns true if the element has any namespace overrides.
  bool hasNamespaceOverrides() const { return numNamespaceOverrides_ > 0; }

  /// A number that changes whenever an attribute is set or removed. Lets a caller keep something
  /// that it computed from the attributes.
  std::uint64_t version() const { return version_; }

private:
  /**
   * Returns true if the given name is a namespace override without allocating or bumping refcounts.
   *
   * @param namespacePrefix Prefix part of the qualified name.
   * @param localName Local name part of the qualified name.
   * @return true if the name is a namespace override, false otherwise.
   */
  bool isNamespaceOverride(std::string_view namespacePrefix, std::string_view localName) const {
    return namespacePrefix == "xmlns" ||
           (namespacePrefix.empty() && (localName == "xmlns" || localName.starts_with("xmlns:")));
  }

  struct TransparentNameLess {
    using is_transparent = void;

    template <typename Lhs, typename Rhs>
    bool operator()(const Lhs& lhs, const Rhs& rhs) const {
      return lhs < rhs;
    }
  };

  /// Value and source metadata stored for one attribute.
  struct AttributeData {
    RcString value;                                       ///< Value of the attribute.
    std::optional<AttributeSourceAnchors> sourceAnchors;  ///< Source metadata, if parsed.

    /// Constructor.
    explicit AttributeData(const RcString& value) : value(value) {}

    /// Move operators.
    AttributeData(AttributeData&&) = default;
    AttributeData& operator=(AttributeData&&) = default;

    /// No copy.
    AttributeData(const AttributeData&) = delete;
    AttributeData& operator=(const AttributeData&) = delete;

    /// Destructor.
    ~AttributeData() = default;
  };

  /// Single owned entry in the sorted contiguous storage.
  struct Entry {
    xml::XMLQualifiedName name;  ///< Name of the attribute.
    AttributeData data;          ///< Value and source metadata.

    /// Constructor.
    Entry(xml::XMLQualifiedName name, const RcString& value) : name(std::move(name)), data(value) {}
  };

  using FlatStorage = std::vector<Entry>;
  using MapStorage = std::map<xml::XMLQualifiedName, AttributeData, TransparentNameLess>;

  AttributeData* findData(const xml::XMLQualifiedNameRef& name);
  const AttributeData* findData(const xml::XMLQualifiedNameRef& name) const;
  void promoteToMap();
  void notifyNamespaceOverrideAdded(Registry& registry, const xml::XMLQualifiedName& name,
                                    const RcString& value);

  std::variant<FlatStorage, std::unique_ptr<MapStorage>> storage_;  ///< Sorted attribute storage.
  int numNamespaceOverrides_ = 0;  ///< Number of namespace overrides.
  std::uint64_t version_ = 0;      ///< See \ref version.
};

}  // namespace donner::components

DONNER_DECLARE_ECS_STORAGE_EXTERN(::donner::components::AttributesComponent)
