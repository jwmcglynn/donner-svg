#pragma once
/// @file

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "donner/base/RcString.h"

namespace donner::script {

/**
 * The declarations in the `style` attribute of an element, as scripts see them in `element.style`.
 *
 * In contrast to CSSOM, shorthand properties such as `font` stay one declaration.
 */
class InlineStyle {
public:
  /// One declaration, such as `fill: red`.
  struct Declaration {
    RcString name;     ///< Name in lowercase, except for custom properties.
    std::string text;  ///< Value without `!important`.
    bool isImportant = false;
  };

  /// Read the value of a `style` attribute. If a property occurs more than once, the declaration
  /// that applies stays.
  explicit InlineStyle(std::string_view attribute);

  /// Find the declaration of a property, or null if there is none.
  const Declaration* find(std::string_view name) const;

  /**
   * Set a property. An empty value removes it.
   *
   * @param name Name of the property.
   * @param value Value without `!important`.
   * @param isImportant Whether the declaration is important.
   * @return False if nothing changes, because the property or its value is not valid.
   */
  bool set(std::string_view name, std::string_view value, bool isImportant);

  /**
   * Remove a property.
   *
   * @param name Name of the property.
   * @return Whether it was there.
   */
  bool remove(std::string_view name);

  /// All declarations in their order.
  const std::vector<Declaration>& declarations() const { return declarations_; }

  /// Get the text for the `style` attribute.
  std::string toText() const;

  /// Number of names that this thread compared while it read attributes, for tests of the cost.
  static std::uint64_t NameComparisonsForTesting();

private:
  std::vector<Declaration> declarations_;
};

/// Get the name that a CSS property has in scripts. For example, `stroke-width` becomes
/// `strokeWidth`.
std::string ScriptNameOfProperty(std::string_view name);

}  // namespace donner::script
