#pragma once
/// @file

#include <cstdint>
#include <memory>
#include <optional>
#include <ostream>
#include <string_view>
#include <utility>
#include <vector>

#include "donner/base/RcString.h"
#include "donner/css/MediaEnvironment.h"

namespace donner::svg {

/**
 * Value of the inherited `color-scheme` property: the color schemes that an element supports.
 *
 * Every element of a document has this value if the root has one, so the lists that documents use
 * in practice need no allocation. Only a list with an unknown or a repeated name keeps its names.
 *
 * @see https://www.w3.org/TR/css-color-adjust-1/#color-scheme-prop
 */
struct SupportedColorSchemes {
  /// The schemes in the list that Donner supports, in order of preference.
  enum class Supported : std::uint8_t {
    None,       ///< Neither, such as for the keyword `normal`.
    Light,      ///< `light`
    Dark,       ///< `dark`
    LightDark,  ///< `light dark`
    DarkLight,  ///< `dark light`
  };

  /// The supported schemes.
  Supported supported = Supported::None;
  /// True with the keyword `only`, which forbids a color scheme that is not in the list. Donner
  /// never forces such a scheme, so it has no effect.
  bool only = false;
  /// All names as authored, or null if \ref supported describes the list completely.
  std::shared_ptr<const std::vector<RcString>> names;

  /**
   * Returns the value for a list of names.
   *
   * @param names Names in order of preference. An empty list is `normal`.
   * @param only Whether the value has the keyword `only`.
   */
  static SupportedColorSchemes FromNames(std::vector<RcString> names, bool only) {
    SupportedColorSchemes result;
    result.only = only;
    bool isComplete = true;
    for (const RcString& name : names) {
      const std::optional<Supported> next = Append(result.supported, name);
      isComplete = isComplete && next.has_value();
      result.supported = next.value_or(result.supported);
    }
    if (!isComplete) {
      result.names = std::make_shared<const std::vector<RcString>>(std::move(names));
    }
    return result;
  }

  /// Compares all values. Names are compared as authored.
  bool operator==(const SupportedColorSchemes& other) const {
    return supported == other.supported && only == other.only &&
           (names == other.names || (names && other.names && *names == *other.names));
  }

  /**
   * Returns \p preferred if it is in the list, otherwise the first of `light` and `dark` in the
   * list, and `std::nullopt` if there is none.
   *
   * @param preferred The color scheme that the user prefers.
   */
  std::optional<css::ColorScheme> supportedScheme(css::ColorScheme preferred) const {
    switch (supported) {
      case Supported::None: return std::nullopt;
      case Supported::Light: return css::ColorScheme::Light;
      case Supported::Dark: return css::ColorScheme::Dark;
      case Supported::LightDark:
      case Supported::DarkLight: return preferred;
    }
    return std::nullopt;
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
    return supported == Supported::LightDark || supported == Supported::DarkLight;
  }

private:
  /// Returns \p list with \p name at its end, or `std::nullopt` if \p name is unknown or repeated.
  static std::optional<Supported> Append(Supported list, const RcString& name) {
    if (name.equalsLowercase("light")) {
      return list == Supported::None   ? std::optional(Supported::Light)
             : list == Supported::Dark ? std::optional(Supported::DarkLight)
                                       : std::nullopt;
    }
    if (name.equalsLowercase("dark")) {
      return list == Supported::None    ? std::optional(Supported::Dark)
             : list == Supported::Light ? std::optional(Supported::LightDark)
                                        : std::nullopt;
    }
    return std::nullopt;
  }
};

/// Prints the supported schemes as CSS text, which is `normal` for none.
/// @param os Output stream.
/// @param value Value to print.
/// @return The output stream.
inline std::ostream& operator<<(std::ostream& os, SupportedColorSchemes::Supported value) {
  switch (value) {
    case SupportedColorSchemes::Supported::None: return os << "normal";
    case SupportedColorSchemes::Supported::Light: return os << "light";
    case SupportedColorSchemes::Supported::Dark: return os << "dark";
    case SupportedColorSchemes::Supported::LightDark: return os << "light dark";
    case SupportedColorSchemes::Supported::DarkLight: return os << "dark light";
  }
  return os;
}

/// Prints the value as CSS text, with `only` at the end.
/// @param os Output stream.
/// @param value Value to print.
/// @return The output stream.
inline std::ostream& operator<<(std::ostream& os, const SupportedColorSchemes& value) {
  if (value.names) {
    std::string_view separator;
    for (const RcString& name : *value.names) {
      os << std::exchange(separator, " ") << name;
    }
  } else {
    os << value.supported;
  }
  return value.only ? os << " only" : os;
}

}  // namespace donner::svg
