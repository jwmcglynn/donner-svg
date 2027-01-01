#pragma once
/// @file
/// Everything that systems outside this directory read from the elements of a filter.
///
/// The `:filter_support` target links one of two implementations: FilterSupport.cc, or, in a build
/// with `//donner/svg/renderer:filters=false`, NoFilterSupport.cc, which reports that no element is
/// a filter or filter primitive. Such a build creates no filter elements, so a system that reads
/// filters only through these functions links none of the filter code and behaves the same.

#include <cstddef>
#include <functional>
#include <optional>
#include <string_view>
#include <unordered_set>
#include <vector>

#include "donner/base/EcsRegistry.h"
#include "donner/base/ParseResult.h"
#include "donner/base/ParseWarningSink.h"
#include "donner/base/RcString.h"
#include "donner/css/Color.h"
#include "donner/svg/ElementType.h"
#include "donner/svg/SVGDocumentHandle.h"
#include "donner/svg/components/RenderingInstanceComponent.h"
#include "donner/svg/components/filter/FilterEffect.h"
#include "donner/svg/properties/Property.h"
#include "donner/svg/properties/PropertyParsing.h"

namespace donner::svg::components {

/// @name Rendering
/// @{

/**
 * Resolve the value of an element's `filter` property for drawing.
 *
 * @param element Element that has the property.
 * @param effects Its value, which is not empty.
 * @return The filter to draw with. An empty effect list means that the only effect is a reference
 *   that does not name a \ref xml_filter element, unless a limit refused the id of that element.
 *   `std::nullopt` in a build without filters, which draws the element as if it had no filter;
 *   \ref InstantiateComputedFilters reports it.
 */
std::optional<ResolvedFilterEffect> ResolveFilterEffects(EntityHandle element,
                                                         const std::vector<FilterEffect>& effects);

/**
 * Whether an element with \p filter is surely drawn into a layer of its own, or hidden. A filter
 * that names a missing element, or that has too many primitives, leaves the element as if it had
 * none. False also for a list with a reference in it, which can be either. That includes a single
 * reference to a filter that lost its id to a limit.
 *
 * @param registry Registry with the computed filters.
 * @param filter Result of \ref ResolveFilterEffects.
 */
bool FilterMakesLayer(const Registry& registry, const ResolvedFilterEffect& filter);

/**
 * Compute every \ref xml_filter element of the document.
 *
 * @param registry Registry to operate on.
 * @param warningSink Receives the warnings of the filters.
 */
void InstantiateComputedFilters(Registry& registry, ParseWarningSink& warningSink);

/**
 * In a build without filters, warn if \ref ResolveFilterEffects left out a filter since the
 * document was created. The document reports it once, to the first enabled sink.
 *
 * @param registry Registry of the document.
 * @param warningSink Receives the warning.
 */
void ReportOmittedFilters(Registry& registry, ParseWarningSink& warningSink);

/// Drop the computed state of every \ref xml_filter element, so the next frame computes it again.
/// @param registry Registry to operate on.
void ClearComputedFilters(Registry& registry);

/**
 * Whether the graph of a computed filter that \p include accepts reads the backdrop, through
 * `BackgroundImage` or `BackgroundAlpha`.
 *
 * @param registry Document registry.
 * @param include Called with a \ref xml_filter element whose graph reads the backdrop.
 */
bool AnyFilterReadsBackdrop(const Registry& registry, const std::function<bool(Entity)>& include);

/// @}
/// @name Style
/// @{

/// The `flood-color` that \p source holds as a filter primitive, or null for another element.
/// @param registry Document registry.
/// @param source Element to read.
const Property<css::Color>* FilterFloodColor(const Registry& registry, Entity source);

/// The `flood-opacity` that \p source holds as a filter primitive, or null for another element.
/// @param registry Document registry.
/// @param source Element to read.
const Property<double>* FilterFloodOpacity(const Registry& registry, Entity source);

/// The `lighting-color` that \p source holds as a filter primitive, or null for another element.
/// @param registry Document registry.
/// @param source Element to read.
const Property<css::Color>* FilterLightingColor(const Registry& registry, Entity source);

/// Number the component types that the style functions above read, so that they can run on several
/// threads at once.
void WarmFilterStyleTypes();

/**
 * Parse an attribute that a filter primitive stores as a presentation attribute.
 *
 * @param type Type of the element.
 * @param handle Element to store the value on.
 * @param name Attribute name.
 * @param params Value to parse.
 * @return True if the attribute was parsed, false if the element type has no such attribute, or the
 *   parse error.
 */
ParseResult<bool> ParseFilterPresentationAttribute(ElementType type, EntityHandle handle,
                                                   std::string_view name,
                                                   const parser::PropertyParseFnParams& params);

/// @}
/// @name References
/// @{

/// Whether the document has an \ref xml_feImage element.
/// @param registry Document registry.
bool HasFilterImages(const Registry& registry);

/// Call \p visit with the `href` of each \ref xml_feImage element until it returns true.
/// @param registry Document registry.
/// @param visit Called with an `href`.
/// @return Whether \p visit returned true.
bool AnyFilterImage(const Registry& registry, const std::function<bool(const RcString&)>& visit);

/**
 * Visit the documents that computed \ref xml_feImage primitives have loaded.
 *
 * @param registry Document registry.
 * @param step Called for each filter and each of its primitives. Returning false stops the visit.
 * @param visit Called with each document, which can be null. Returning false stops the visit.
 * @return False if the visit was stopped.
 */
bool VisitFilterImageDocuments(const Registry& registry, const std::function<bool()>& step,
                               const std::function<bool(const SVGDocumentHandle&)>& visit);

/**
 * Whether the graph of \p filter draws an \ref xml_feImage whose content is not prepared.
 *
 * @param registry Document registry.
 * @param filter The \ref xml_filter element.
 * @param fragmentsPrepared Whether elements that the images draw by fragment are prepared.
 * @param prepared Whether a document that an image draws is prepared. Called with a null document
 *   for an image that has none.
 */
bool FilterDrawsUnpreparedImage(const Registry& registry, Entity filter, bool fragmentsPrepared,
                                const std::function<bool(const SVGDocumentHandle&)>& prepared);

/// What \ref ScanFiltersForImages found.
enum class FilterImageScan {
  None,        ///< No computed filter draws an image.
  Found,       ///< A computed filter draws an image.
  OverBudget,  ///< The scan stopped before it was complete.
};

/**
 * Look for a computed filter that draws an \ref xml_feImage.
 *
 * @param registry Document registry.
 * @param admit Called with the work of each filter. Returning false stops the scan.
 */
FilterImageScan ScanFiltersForImages(const Registry& registry,
                                     const std::function<bool(std::size_t)>& admit);

/**
 * Carries changed content to the elements whose filter draws it through \ref xml_feImage.
 *
 * @param registry Document registry, which must outlive the returned function.
 * @param drawnWithChange Whether an element is drawn with a change of this frame.
 * @param markHost Called with each element whose filter draws a changed element. The mark can make
 *   \p drawnWithChange true for more elements.
 * @return A function that marks the hosts not marked before, following the marks it adds, and
 *   returns whether it reached another filter. Empty if the document has no \ref xml_feImage.
 */
std::function<bool()> FilterImageInvalidator(Registry& registry,
                                             std::function<bool(Entity)> drawnWithChange,
                                             std::function<void(Entity)> markHost);

/**
 * The drawn elements whose filter changes because an id now names another element, either through
 * the `href` of a \ref xml_filter or that of an \ref xml_feImage.
 *
 * @param registry Document registry.
 * @param changedIds Ids that name another element than before.
 */
std::vector<Entity> FilterHostsReferencingIds(Registry& registry,
                                              const std::unordered_set<RcString>& changedIds);

/// @}

}  // namespace donner::svg::components
