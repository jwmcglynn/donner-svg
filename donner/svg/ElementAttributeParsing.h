#pragma once
/// @file

#include <limits>
#include <optional>
#include <string_view>

#include "donner/base/Length.h"
#include "donner/base/ParseDiagnostic.h"
#include "donner/base/xml/XMLQualifiedName.h"
#include "donner/svg/ElementAttributeApply.h"
#include "donner/svg/SVGElement.h"

/// Helpers that the attribute parsers of \ref donner::svg::ApplyLoadedElementAttribute share.
namespace donner::svg::details {

/// Whether \p name is `href`, with or without the XLink namespace.
bool IsPlainOrXLinkHref(const SVGElement& element, const xml::XMLQualifiedNameRef& name);

/// Per SVG 2 section 16.1.3, when both `href` and XLink `href` are specified on an element,
/// `href` takes precedence and XLink `href` is ignored.
bool IsOverriddenXLinkHref(const SVGElement& element, const xml::XMLQualifiedNameRef& name);

/// Parses a length attribute, or adds a warning and returns \c std::nullopt. See
/// \ref parser::ParseLengthAttributeValue for \p minClamp.
std::optional<Lengthd> ParseLengthAttribute(
    AttributeParseContext& context, std::string_view value,
    double minClamp = -std::numeric_limits<double>::infinity());

/// Applies an attribute that has no meaning of its own on the type of \p element.
std::optional<ParseDiagnostic> ParseCommonAttribute(AttributeParseContext& context,
                                                    SVGElement& element,
                                                    const xml::XMLQualifiedNameRef& name,
                                                    std::string_view value);

}  // namespace donner::svg::details
