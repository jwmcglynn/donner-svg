#pragma once

#include <optional>
#include <string_view>

#include "donner/base/EcsRegistry.h"
#include "donner/base/ParseDiagnostic.h"
#include "donner/base/RcString.h"
#include "donner/base/xml/XMLQualifiedName.h"
#include "donner/svg/ElementType.h"
#include "donner/svg/SVGElement.h"

/**
 * @file
 * What the DOM needs from the filter elements, the ones for which \ref IsFilterElementFamily holds.
 *
 * A program links one of two implementations, which `//donner/svg/renderer:filters` selects. A
 * build without filters has no filter element types: a `<filter>` in a document is an \ref
 * donner::svg::SVGUnknownElement, and code that uses a class such as \ref
 * donner::svg::SVGFilterElement fails to link.
 */
namespace donner::svg {

struct AttributeParseContext;

}  // namespace donner::svg

namespace donner::svg::details {

/// Creates an element of one type on an entity.
using ElementCreator = SVGElement (*)(EntityHandle handle);

/// Creator for the filter element \p type, or null when the build has no filter elements.
ElementCreator FindFilterElementCreator(ElementType type);

/// \ref ApplyLoadedElementAttribute for an element of the filter family.
std::optional<ParseDiagnostic> ApplyFilterElementAttribute(AttributeParseContext& context,
                                                           SVGElement& element,
                                                           const xml::XMLQualifiedNameRef& name,
                                                           std::string_view value);

/// Copies the parsed attributes of a filter element from \p source to \p target.
void CopyFilterElementState(EntityHandle source, EntityHandle target);

/// Whether \p name is an attribute that the filter element \p handle keeps in parsed form, apart
/// from its animated value.
bool IsSeparatedFilterAttribute(EntityHandle handle, std::string_view name);

/// Gives a filter element the reference \p href, or none. Returns whether the reference changed.
bool ReconcileFilterElementHref(EntityHandle handle, const std::optional<RcString>& href);

/// Restores the default of a parsed filter attribute that was removed. Returns false if the
/// attribute has none to restore.
bool ResetRemovedFilterAttribute(EntityHandle handle, const xml::XMLQualifiedNameRef& name);

}  // namespace donner::svg::details
