#pragma once
/// @file

#include <optional>
#include <string_view>

#include "donner/base/EcsRegistry.h"
#include "donner/base/Length.h"
#include "donner/base/Path.h"
#include "donner/base/RcString.h"
#include "donner/base/Utils.h"
#include "donner/svg/core/TextPath.h"
#include "donner/svg/parser/CssAttributeValue.h"

namespace donner::svg::components {

using svg::TextPathMethod;
using svg::TextPathSide;
using svg::TextPathSpacing;

/**
 * Stores attributes specific to \ref xml_textPath elements.
 *
 * The `<textPath>` element renders text along a path given either inline with the `path`
 * attribute or by reference through `href`.
 */
struct TextPathComponent {
  /// Reference to a shape element (IRI fragment, e.g., "#myPath").
  RcString href;

  /// Geometry parsed from the `path` attribute, in the textPath element's own user space. Set only
  /// when the attribute parsed to at least one subpath; an unparsable value leaves this empty so
  /// that \ref href supplies the geometry instead.
  std::optional<Path> inlinePath;

  /// Offset along the path where text begins. Percentages are relative to path length.
  std::optional<Lengthd> startOffset;

  /// How glyphs are placed on the path.
  TextPathMethod method = TextPathMethod::Default;

  /// Which side of the path to render text.
  TextPathSide side = TextPathSide::Default;

  /// Spacing control.
  TextPathSpacing spacing = TextPathSpacing::Default;

  /**
   * Parse a `method` attribute value.
   *
   * @param value Attribute value.
   * @return The parsed value, or the initial value `align` if \p value is not one of the keywords.
   */
  static TextPathMethod MethodFromAttribute(std::string_view value) {
    return parser::IsKeyword(value, "stretch") ? TextPathMethod::Stretch : TextPathMethod::Default;
  }

  /**
   * Parse a `side` attribute value.
   *
   * @param value Attribute value.
   * @return The parsed value, or the initial value `left` if \p value is not one of the keywords.
   */
  static TextPathSide SideFromAttribute(std::string_view value) {
    return parser::IsKeyword(value, "right") ? TextPathSide::Right : TextPathSide::Default;
  }

  /**
   * Parse a `spacing` attribute value.
   *
   * @param value Attribute value.
   * @return The parsed value, or the initial value `exact` if \p value is not one of the keywords.
   */
  static TextPathSpacing SpacingFromAttribute(std::string_view value) {
    return parser::IsKeyword(value, "auto") ? TextPathSpacing::Auto : TextPathSpacing::Default;
  }
};

/**
 * The element a \ref xml_textPath's `href` resolved to when its glyphs were last placed along it,
 * or `entt::null` when it resolved to nothing. An `id` edit can change what the `href` resolves to
 * without touching either element's geometry, so reference invalidation compares this with the
 * current resolution to re-lay out the text, and records the new resolution when it does.
 */
struct TextPathLaidOutTargetComponent {
  Entity target = entt::null;  //!< The resolved element at layout, or `entt::null`.
};

/**
 * Active SMIL animation overrides for a \ref xml_textPath element's `side`, `method`, `spacing`,
 * and `path` attributes. Kept separate from \ref TextPathComponent so authored state and edits stay
 * untouched while an animation is active.
 */
struct AnimatedTextPathComponent {
  std::optional<TextPathSide> side;        ///< Animated `side` override, if active.
  std::optional<TextPathMethod> method;    ///< Animated `method` override, if active.
  std::optional<TextPathSpacing> spacing;  ///< Animated `spacing` override, if active.
  std::optional<Path> inlinePath;          ///< Animated `path` override, if active.
};

/**
 * Return the presented `side` for \p entity, overlaying any active \ref AnimatedTextPathComponent
 * override onto \p base.
 */
inline TextPathSide PresentedTextPathSide(const Registry& registry, Entity entity,
                                          const TextPathComponent& base) {
  if (const auto* animated = registry.try_get<AnimatedTextPathComponent>(entity);
      animated && animated->side.has_value()) {
    return *animated->side;
  }
  return base.side;
}

/**
 * Return the presented `method` for \p entity, overlaying any active
 * \ref AnimatedTextPathComponent override onto \p base.
 */
inline TextPathMethod PresentedTextPathMethod(const Registry& registry, Entity entity,
                                              const TextPathComponent& base) {
  if (const auto* animated = registry.try_get<AnimatedTextPathComponent>(entity);
      animated && animated->method.has_value()) {
    return *animated->method;
  }
  return base.method;
}

/**
 * Return the presented `spacing` for \p entity, overlaying any active
 * \ref AnimatedTextPathComponent override onto \p base.
 */
inline TextPathSpacing PresentedTextPathSpacing(const Registry& registry, Entity entity,
                                                const TextPathComponent& base) {
  if (const auto* animated = registry.try_get<AnimatedTextPathComponent>(entity);
      animated && animated->spacing.has_value()) {
    return *animated->spacing;
  }
  return base.spacing;
}

/**
 * Return the presented non-empty inline `path` for \p entity, overlaying any active
 * \ref AnimatedTextPathComponent override onto \p base, or `nullptr` if none applies.
 */
inline const Path* PresentedTextPathInlinePath(const Registry& registry UTILS_LIFETIME_BOUND,
                                               Entity entity,
                                               const TextPathComponent& base UTILS_LIFETIME_BOUND) {
  if (const auto* animated = registry.try_get<AnimatedTextPathComponent>(entity);
      animated && animated->inlinePath.has_value()) {
    return animated->inlinePath->empty() ? nullptr : &*animated->inlinePath;
  }
  return base.inlinePath.has_value() && !base.inlinePath->empty() ? &*base.inlinePath : nullptr;
}

}  // namespace donner::svg::components
