#pragma once
/// @file

#include <cstddef>
#include <optional>
#include <string_view>

#include "donner/base/EcsRegistry.h"
#include "donner/base/ParseDiagnostic.h"
#include "donner/base/xml/XMLQualifiedName.h"

namespace donner::svg {

class SVGElement;

/**
 * Re-apply a type-specific attribute on \p element after its stored value was set or removed,
 * restoring default state on removal and invalidating dependent geometry, filter, and style state.
 *
 * Kept in its own translation unit separate from \ref ApplyLoadedElementAttribute so load-only
 * binaries do not link default-restoration or live-edit invalidation code.
 *
 * @param element Edited element whose attribute storage has already been updated.
 * @param name Qualified name of the attribute that was set or removed.
 * @return Parse error or warning diagnostic for the edited value, if any.
 */
std::optional<ParseDiagnostic> ApplyEditedTypedAttribute(const SVGElement& element,
                                                         const xml::XMLQualifiedNameRef& name);

/**
 * Estimate retained parsed-payload bytes for \p element if \p editedName is set to \p newValue
 * (or removed when \c std::nullopt). Returns \c std::nullopt on size overflow or missing attribute
 * storage.
 *
 * @param element Element whose attributes are measured.
 * @param editedName Qualified name of the attribute being added, replaced, or removed.
 * @param newValue Replacement attribute value, or \c std::nullopt for removal.
 */
std::optional<std::size_t> ProspectiveAttributePayloadBytes(
    const SVGElement& element, const xml::XMLQualifiedNameRef& editedName,
    std::optional<std::string_view> newValue);

/**
 * Estimate retained parsed-payload bytes for the attributes that \p handle has now, with the same
 * weights as \ref ProspectiveAttributePayloadBytes. Returns \c std::nullopt on size overflow.
 *
 * @param handle Element whose attributes are measured.
 */
std::optional<std::size_t> AttributePayloadBytes(EntityHandle handle);

}  // namespace donner::svg
