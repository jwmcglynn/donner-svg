#pragma once
/// @file

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "donner/base/EcsRegistry.h"
#include "donner/base/RcString.h"
#include "donner/base/Utils.h"
#include "donner/svg/components/accessibility/AriaTraits.h"

namespace donner::svg::components {

/// What the `tabindex` attribute of an element says.
enum class TabIndex : std::uint8_t {
  None,         //!< It is missing or not an integer.
  Negative,     //!< The element can take focus, but not with the keyboard.
  NonNegative,  //!< The element can take focus with the keyboard.
};

/// Semantics that the attributes and child elements of one element give it. They are the same for
/// each instance of the element.
struct ElementSemantics {
  /// WAI-ARIA attributes that are not blank, in alphabetical order.
  std::vector<std::pair<AriaAttribute, RcString>> aria;
  /// Role from the `role` attribute, if it names one that WAI-ARIA defines.
  std::optional<AccessibilityRole> role;
  /// A `form` or `region` role before \ref role, which applies only to an element with a name.
  std::optional<AccessibilityRole> roleIfNamed;
  /// Whether the `role` attribute has `none` or `presentation` instead of \ref role.
  bool presentational = false;
  /// Whether the element is a hyperlink.
  bool link = false;
  TabIndex tabIndex = TabIndex::None;  ///< Parsed `tabindex` attribute.
  Entity titleElement = entt::null;    ///< Child \ref xml_title for the language of the user.
  RcString title;                      ///< Text of \ref titleElement.
  RcString description;  ///< Text of the child \ref xml_desc for the language of the user.
  RcString linkTitle;    ///< The `xlink:title` attribute of a hyperlink.

  /**
   * Get the value of an attribute.
   *
   * @param attribute Attribute to look up.
   * @return The value, or null if it is missing or blank.
   */
  const RcString* find(AriaAttribute attribute) const UTILS_LIFETIME_BOUND;

  /// Whether the element can take focus, with the keyboard or otherwise.
  bool isFocusable() const { return link || tabIndex != TabIndex::None; }

  /// Whether the element can take focus with the keyboard.
  bool isKeyboardFocusable() const {
    return tabIndex == TabIndex::NonNegative || (link && tabIndex == TabIndex::None);
  }

  /// Whether focus or a global attribute overrides a presentational role, see
  /// https://www.w3.org/TR/wai-aria-1.3/#conflict_resolution_presentation_none
  bool overridesPresentationalRole() const;
};

/**
 * Whether an element can take the focus, the same as \ref ElementSemantics::isFocusable but without
 * reading the other semantics.
 *
 * @param element Element, not an instance in a shadow tree.
 */
bool IsFocusable(EntityHandle element);

/**
 * Reads the semantics of the elements of one document. Languages are inherited, so the reader keeps
 * those of the ancestors that it has visited: each is visited once, whatever the order of the
 * elements is.
 */
class ElementSemanticsReader {
public:
  /**
   * Create a reader.
   *
   * @param userLanguages Preferred languages of the user, best first.
   */
  explicit ElementSemanticsReader(std::span<const RcString> userLanguages);

  /**
   * Read the semantics of an element.
   *
   * @param element Element, not an instance in a shadow tree.
   */
  ElementSemantics read(EntityHandle element);

  /// False if titles or descriptions are missing, because titles inside of titles have too much
  /// text in total.
  bool isComplete() const { return remainingTextWork_ > 0; }

private:
  /// Order of preference between elements in different languages; the lowest rank is the best.
  using LanguageRank = std::pair<std::size_t, std::size_t>;

  /// The best of several sibling `title` or `desc` elements so far.
  struct Selection {
    Entity element = entt::null;
    RcString text;
    LanguageRank rank;
  };

  void select(EntityHandle candidate, Selection& selection);
  LanguageRank languageRankOf(EntityHandle element);
  LanguageRank rankLanguage(std::string_view language) const;

  std::vector<std::string> userLanguages_;                  ///< In lower case.
  std::unordered_map<Entity, LanguageRank> languageRanks_;  ///< By the element that has it.
  std::size_t remainingTextWork_;
};

/**
 * Append \p text with each run of white space replaced by one space, and without white space at the
 * start of \p out. A space at the end remains, so that calls can be chained.
 *
 * @param out String that ends as a previous call left it.
 * @param text Text to append.
 */
void AppendCollapsed(std::string& out, std::string_view text);

/**
 * Get \p text with white space collapsed and trimmed.
 *
 * @param text Text to convert.
 */
std::string FlatString(std::string_view text);

}  // namespace donner::svg::components
