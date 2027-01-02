#pragma once
/// @file

#include <string_view>

#include "donner/base/Expected.h"
#include "donner/engine/particles/ParticleTypes.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"

namespace donner::engine {

/// XML namespace URI for SVG-embedded particle emitter attributes.
inline constexpr std::string_view kParticlesNamespaceUri = "https://donnersvg.com/ns/particles";

/// Default XML namespace prefix used when reading particle attributes from SVG elements.
inline constexpr std::string_view kDefaultParticlesNamespacePrefix = "particles";

/**
 * Parse a particle \ref EmitterDescription from namespaced attributes on an \ref svg::SVGElement.
 *
 * Reads attributes in \p namespacePrefix (for example `particles:duration`, `particles:rate`,
 * `particles:bursts`, `particles:shape`, `particles:start-color`, `particles:blend`, etc.) through
 * the SVG DOM without scanning raw XML text.
 *
 * @param element SVG element carrying namespaced particle attributes.
 * @param namespacePrefix XML attribute namespace prefix (default `"particles"`).
 * @return Validated \ref EmitterDescription, or a \ref ParticleError on invalid values or limits.
 */
[[nodiscard]] Expected<EmitterDescription, ParticleError> ParseEmitterFromSvgElement(
    const svg::SVGElement& element,
    std::string_view namespacePrefix = kDefaultParticlesNamespacePrefix);

/**
 * Collect all particle emitters defined via namespaced attributes in an \ref svg::SVGDocument.
 *
 * Elements carrying any attribute in \p namespacePrefix become emitters; elements with
 * `<prefix>:sub-emitter="true"` are placed in \ref ParticleEffectDescription::subEmitters.
 *
 * @param document Parsed SVG document.
 * @param namespacePrefix XML attribute namespace prefix (default `"particles"`).
 * @return Validated \ref ParticleEffectDescription, or a \ref ParticleError.
 */
[[nodiscard]] Expected<ParticleEffectDescription, ParticleError> ParseEffectFromSvgDocument(
    const svg::SVGDocument& document,
    std::string_view namespacePrefix = kDefaultParticlesNamespacePrefix);

}  // namespace donner::engine
