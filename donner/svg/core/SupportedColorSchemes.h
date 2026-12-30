#pragma once
/// @file

#include <cstddef>
#include <optional>
#include <ostream>
#include <vector>

#include "donner/base/RcString.h"
#include "donner/css/MediaEnvironment.h"

namespace donner::svg {

/**
 * Value of the inherited `color-scheme` property: the color schemes that an element supports.
 *
 * An empty list is the keyword `normal`.
 *
 * @see https://www.w3.org/TR/css-color-adjust-1/#color-scheme-prop
 */
struct SupportedColorSchemes {
  /// Names as authored, in order of preference. A name other than `light` and `dark` has no effect.
  std::vector<RcString> names;
  /// True with the keyword `only`, which forbids a color scheme that is not in the list. Donner
  /// never forces such a scheme, so it has no effect.
  bool only = false;

  /// Compares all authored values.
  bool operator==(const SupportedColorSchemes&) const = default;

  /**
   * Returns \p preferred if it is in the list, otherwise the first of `light` and `dark` in the
   * list, and `std::nullopt` if there is none.
   *
   * @param preferred The color scheme that the user prefers.
   */
  std::optional<css::ColorScheme> supportedScheme(css::ColorScheme preferred) const {
    std::optional<css::ColorScheme> first;
    for (const RcString& name : names) {
      const bool isDark = name.equalsLowercase("dark");
      if (!isDark && !name.equalsLowercase("light")) {
        continue;
      }
      const css::ColorScheme scheme = isDark ? css::ColorScheme::Dark : css::ColorScheme::Light;
      if (scheme == preferred) {
        return scheme;
      }
      first = first.value_or(scheme);
    }
    return first;
  }

  /**
   * Returns the used color scheme: \ref supportedScheme, or light if there is none.
   *
   * @param preferred The color scheme that the user prefers.
   */
  css::ColorScheme usedScheme(css::ColorScheme preferred) const {
    return supportedScheme(preferred).value_or(css::ColorScheme::Light);
  }

  /// Returns true if the list contains both `light` and `dark`, so that the preferred color scheme
  /// selects the used one.
  bool dependsOnPreference() const {
    return usedScheme(css::ColorScheme::Light) != usedScheme(css::ColorScheme::Dark);
  }
};

/// Prints the value as CSS text, with `only` at the end.
/// @param os Output stream.
/// @param value Value to print.
/// @return The output stream.
inline std::ostream& operator<<(std::ostream& os, const SupportedColorSchemes& value) {
  if (value.names.empty()) {
    return os << "normal";
  }
  for (std::size_t i = 0; i < value.names.size(); ++i) {
    os << (i == 0 ? "" : " ") << value.names[i];
  }
  return value.only ? os << " only" : os;
}

}  // namespace donner::svg
