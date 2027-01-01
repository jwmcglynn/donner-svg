#pragma once
/// @file

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "donner/css/Declaration.h"

namespace donner::script {

/**
 * The declarations in the `style` attribute of an element, as scripts see them in `element.style`.
 *
 * In contrast to CSSOM, shorthand properties such as `font` stay one declaration.
 */
class InlineStyle {
public:
  /// Where declarations come from.
  enum class Origin : std::uint8_t {
    Attribute,   ///< A `style` attribute, where a length does not need a unit.
    StyleSheet,  ///< A rule of a style sheet.
  };

  /// Read a list of declarations. If a property occurs more than once, the declaration that applies
  /// stays.
  explicit InlineStyle(std::string_view text, Origin origin = Origin::Attribute);

  /// Find the declaration of a property, or null if there is none.
  const css::Declaration* find(std::string_view name) const;

  /// Get the text of the value of a property without `!important`, or an empty text if there is no
  /// declaration.
  std::string valueOf(std::string_view name) const;

  /**
   * Set a property. An empty value removes it. A shorthand such as `font` replaces the declarations
   * of its longhands, for example `font-size`.
   *
   * @param name Name of the property.
   * @param value Value without `!important`.
   * @param isImportant Whether the declaration is important.
   * @return False if nothing changes, because the property or its value is not valid.
   */
  bool set(std::string_view name, std::string_view value, bool isImportant);

  /**
   * Remove a property. A shorthand also removes its longhands.
   *
   * @param name Name of the property.
   * @return Whether it was there.
   */
  bool remove(std::string_view name);

  /// All declarations in their order.
  const std::vector<css::Declaration>& declarations() const { return declarations_; }

  /// Get the text for the `style` attribute.
  std::string toText() const;

  /// Number of names that this thread compared while it read attributes, or whose longhands it
  /// looked up, for tests of the cost.
  static std::uint64_t NameComparisonsForTesting();

private:
  std::vector<css::Declaration> declarations_;
};

/**
 * Whether Donner supports a property with a value, as `CSS.supports()` tells scripts.
 *
 * @param name Name of the property in any case, or of a custom property. It is not parsed, so
 *   spaces and escapes are part of the name.
 * @param value Value without `!important`.
 */
bool SupportsProperty(std::string_view name, std::string_view value);

/**
 * Whether a condition is true, as `CSS.supports()` tells scripts.
 *
 * @param condition Condition of an `@supports` rule, or a declaration without parentheses.
 */
bool SupportsCondition(std::string_view condition);

/// Get the name that a CSS property has in scripts. For example, `stroke-width` becomes
/// `strokeWidth`.
std::string ScriptNameOfProperty(std::string_view name);

}  // namespace donner::script
