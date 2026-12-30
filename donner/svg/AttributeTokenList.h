#pragma once
/// @file

#include <optional>
#include <string_view>
#include <vector>

#include "donner/base/DomError.h"
#include "donner/base/Expected.h"
#include "donner/base/RcString.h"
#include "donner/svg/SVGElement.h"

namespace donner::svg {

/**
 * The value of an attribute as a list of names with whitespace between them, such as `class` or
 * `rel`. This matches the DOM's
 * [DOMTokenList](https://dom.spec.whatwg.org/#interface-domtokenlist).
 *
 * It stores no names, so it always shows the current value of the attribute.
 */
class AttributeTokenList {
public:
  /**
   * Constructor.
   *
   * @param element Element with the attribute. The attribute can be missing.
   * @param attribute Name of the attribute. The text must exist as long as this object.
   */
  AttributeTokenList(const SVGElement& element, std::string_view attribute)
      : element_(element), attribute_(attribute) {}

  /// Get the value of the attribute, or an empty string if there is none.
  RcString text() const;

  /**
   * Get the names, in order and without duplicates.
   *
   * @return The names. `OperationError` if the value alone exceeds the document's limit for parsed
   *   values, because the list would take many times the memory of the text.
   */
  [[nodiscard]] Expected<std::vector<RcString>, DomError> tokens() const;

  /// Whether the list contains \p token. This also handles values over the limit of \ref tokens.
  bool contains(std::string_view token) const;

  /**
   * Check that a text can be a name in a list.
   *
   * @param token Text to check.
   * @return `SyntaxError` if it is empty, `InvalidCharacterError` if it contains whitespace.
   */
  static Expected<void, DomError> CheckToken(std::string_view token);

  /**
   * Add a name at the end, unless the list contains it. This writes the attribute as \ref tokens
   * with single spaces between them.
   *
   * @param token Name to add.
   * @return The errors of \ref CheckToken, `OperationError` if the old or the new value exceeds the
   *   limit of \ref tokens, or an error from \ref SVGElement::setAttribute. After an error, nothing
   *   is changed.
   */
  Expected<void, DomError> add(std::string_view token);

  /**
   * Remove a name. If the attribute exists, this writes it in the same way as \ref add.
   *
   * @param token Name to remove. It is not an error if the list does not contain it.
   * @return The same errors as \ref add.
   */
  Expected<void, DomError> remove(std::string_view token);

  /**
   * Add a name if the list does not contain it, or remove it if it does.
   *
   * @param token Name to toggle.
   * @param force If set, only add the name (true) or only remove it (false).
   * @return Whether the list contains the name afterwards, or the same errors as \ref add.
   */
  Expected<bool, DomError> toggle(std::string_view token, std::optional<bool> force = std::nullopt);

  /**
   * Replace a name with another one, which stays in the list only once.
   *
   * @param token Name to replace.
   * @param newToken New name.
   * @return Whether the list contained \p token, or the same errors as \ref add. If it did not,
   *   nothing is changed.
   */
  Expected<bool, DomError> replace(std::string_view token, std::string_view newToken);

private:
  SVGElement element_;
  std::string_view attribute_;
};

}  // namespace donner::svg
