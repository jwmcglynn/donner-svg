#include <utility>

#include "donner/svg/components/filter/FilterSupport.h"

namespace donner::svg::components {
namespace {

/// Whether a drawn element of the document has a filter, and whether that was reported.
struct OmittedFilterState {
  bool used = false;      //!< An element that is drawn has a `filter` property.
  bool reported = false;  //!< The document has warned about it.
};

}  // namespace

std::optional<ResolvedFilterEffect> ResolveFilterEffects(
    EntityHandle element, const std::vector<FilterEffect>& /*effects*/) {
  auto& context = element.registry()->ctx();
  if (!context.contains<OmittedFilterState>()) {
    context.emplace<OmittedFilterState>();
  }
  context.get<OmittedFilterState>().used = true;
  return std::nullopt;
}

bool FilterMakesLayer(const Registry& /*registry*/, const ResolvedFilterEffect& /*filter*/) {
  return false;
}

void InstantiateComputedFilters(Registry& /*registry*/, ParseWarningSink& /*warningSink*/) {}

void ReportOmittedFilters(Registry& registry, ParseWarningSink& warningSink) {
  auto* state = registry.ctx().find<OmittedFilterState>();
  if (state == nullptr || !state->used || state->reported || !warningSink.isEnabled()) {
    return;
  }
  state->reported = true;
  warningSink.add(ParseDiagnostic::Warning(
      "The document uses filters, which this build does not include. Elements are drawn without "
      "them",
      FileOffset::Offset(0)));
}

void ClearComputedFilters(Registry& /*registry*/) {}

bool AnyFilterReadsBackdrop(const Registry& /*registry*/,
                            const std::function<bool(Entity)>& /*include*/) {
  return false;
}

const Property<css::Color>* FilterFloodColor(const Registry& /*registry*/, Entity /*source*/) {
  return nullptr;
}

const Property<double>* FilterFloodOpacity(const Registry& /*registry*/, Entity /*source*/) {
  return nullptr;
}

const Property<css::Color>* FilterLightingColor(const Registry& /*registry*/, Entity /*source*/) {
  return nullptr;
}

void WarmFilterStyleTypes() {}

ParseResult<bool> ParseFilterPresentationAttribute(
    ElementType /*type*/, EntityHandle /*handle*/, std::string_view /*name*/,
    const parser::PropertyParseFnParams& /*params*/) {
  return false;
}

bool HasFilterImages(const Registry& /*registry*/) {
  return false;
}

bool AnyFilterImage(const Registry& /*registry*/,
                    const std::function<bool(const RcString&)>& /*visit*/) {
  return false;
}

bool VisitFilterImageDocuments(const Registry& /*registry*/, const std::function<bool()>& /*step*/,
                               const std::function<bool(const SVGDocumentHandle&)>& /*visit*/) {
  return true;
}

bool FilterDrawsUnpreparedImage(const Registry& /*registry*/, Entity /*filter*/,
                                bool /*fragmentsPrepared*/,
                                const std::function<bool(const SVGDocumentHandle&)>& /*prepared*/) {
  return false;
}

FilterImageScan ScanFiltersForImages(const Registry& /*registry*/,
                                     const std::function<bool(std::size_t)>& /*admit*/) {
  return FilterImageScan::None;
}

std::function<bool()> FilterImageInvalidator(Registry& /*registry*/,
                                             std::function<bool(Entity)> /*drawnWithChange*/,
                                             std::function<void(Entity)> /*markHost*/) {
  return {};
}

std::vector<Entity> FilterHostsReferencingIds(Registry& /*registry*/,
                                              const std::unordered_set<RcString>& /*changedIds*/) {
  return {};
}

}  // namespace donner::svg::components
