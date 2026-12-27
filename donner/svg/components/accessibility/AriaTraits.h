#pragma once
/// @file

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string_view>

#include "donner/svg/core/AccessibilityRole.h"

namespace donner::svg::components {

/// WAI-ARIA 1.2 states and properties and `aria-description`, in alphabetical order. Each is named
/// after its attribute, without the "aria-" prefix.
enum class AriaAttribute : std::uint8_t {
  Activedescendant,
  Atomic,
  Autocomplete,
  Busy,
  Checked,
  Colcount,
  Colindex,
  Colspan,
  Controls,
  Current,
  Describedby,
  Description,
  Details,
  Disabled,
  Dropeffect,
  Errormessage,
  Expanded,
  Flowto,
  Grabbed,
  Haspopup,
  Hidden,
  Invalid,
  Keyshortcuts,
  Label,
  Labelledby,
  Level,
  Live,
  Modal,
  Multiline,
  Multiselectable,
  Orientation,
  Owns,
  Placeholder,
  Posinset,
  Pressed,
  Readonly,
  Relevant,
  Required,
  Roledescription,
  Rowcount,
  Rowindex,
  Rowspan,
  Selected,
  Setsize,
  Sort,
  Valuemax,
  Valuemin,
  Valuenow,
  Valuetext,
};

/// Set of \ref AriaAttribute values.
class AriaAttributeSet {
public:
  /**
   * Create a set.
   *
   * @param attributes Members.
   */
  constexpr AriaAttributeSet(std::initializer_list<AriaAttribute> attributes) {
    for (const AriaAttribute attribute : attributes) {
      bits_ |= Bit(attribute);
    }
  }

  /**
   * Whether the set has a member.
   *
   * @param attribute Attribute to look for.
   */
  constexpr bool contains(AriaAttribute attribute) const { return (bits_ & Bit(attribute)) != 0; }

private:
  static constexpr std::uint64_t Bit(AriaAttribute attribute) {
    return std::uint64_t{1} << static_cast<unsigned>(attribute);
  }

  std::uint64_t bits_ = 0;
};

/// Attributes that every role supports.
inline constexpr AriaAttributeSet kGlobalAriaAttributes = {
    AriaAttribute::Atomic,      AriaAttribute::Busy,
    AriaAttribute::Controls,    AriaAttribute::Current,
    AriaAttribute::Describedby, AriaAttribute::Description,
    AriaAttribute::Details,     AriaAttribute::Disabled,
    AriaAttribute::Dropeffect,  AriaAttribute::Errormessage,
    AriaAttribute::Flowto,      AriaAttribute::Grabbed,
    AriaAttribute::Haspopup,    AriaAttribute::Hidden,
    AriaAttribute::Invalid,     AriaAttribute::Keyshortcuts,
    AriaAttribute::Label,       AriaAttribute::Labelledby,
    AriaAttribute::Live,        AriaAttribute::Owns,
    AriaAttribute::Relevant,    AriaAttribute::Roledescription,
};

/// Attributes whose value is a list of element IDs.
inline constexpr AriaAttributeSet kIdReferenceAriaAttributes = {
    AriaAttribute::Activedescendant, AriaAttribute::Controls,     AriaAttribute::Describedby,
    AriaAttribute::Details,          AriaAttribute::Errormessage, AriaAttribute::Flowto,
    AriaAttribute::Labelledby,       AriaAttribute::Owns,
};

/// Where the accessible name of a role comes from.
enum class NameFrom : std::uint8_t {
  Author,      //!< Only from attributes and elements that provide a name.
  Contents,    //!< From those, or else from the content.
  Prohibited,  //!< The role has no name.
};

/// Characteristics that WAI-ARIA defines for a role.
struct RoleTraits {
  AccessibilityRole role;                         ///< The role.
  NameFrom nameFrom;                              ///< Source of the name.
  bool childrenPresentational;                    ///< Whether descendants are not exposed.
  AriaAttributeSet supportedNonGlobalAttributes;  ///< Own, required and inherited attributes.
};

/**
 * Get the characteristics of a role.
 *
 * @param role WAI-ARIA role, so not \ref AccessibilityRole::StaticText.
 */
const RoleTraits& TraitsOf(AccessibilityRole role);

/**
 * Get the name of an attribute, including the "aria-" prefix.
 *
 * @param attribute Attribute to name.
 */
std::string_view NameOf(AriaAttribute attribute);

/**
 * Get the state or property with an attribute name.
 *
 * @param name Attribute name, such as "aria-checked".
 * @return The attribute, or \c std::nullopt if WAI-ARIA does not define it.
 */
std::optional<AriaAttribute> ParseAriaAttribute(std::string_view name);

}  // namespace donner::svg::components
