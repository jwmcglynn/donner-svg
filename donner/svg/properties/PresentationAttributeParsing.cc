#include "donner/svg/properties/PresentationAttributeParsing.h"

#include <algorithm>
#include <array>

#include "donner/svg/components/filter/FilterSupport.h"
#include "donner/svg/components/layout/LayoutSystem.h"
#include "donner/svg/components/paint/StopComponent.h"
#include "donner/svg/components/shape/CircleComponent.h"
#include "donner/svg/components/shape/EllipseComponent.h"
#include "donner/svg/components/shape/RectComponent.h"
#include "donner/svg/components/shape/ShapeSystem.h"
#include "donner/svg/components/text/TextPositioningPresentation.h"

namespace donner::svg::parser {

namespace {

/// Element types whose `x`, `y`, `width` and `height` are sized-element geometry.
bool IsSizedElementType(ElementType type) {
  constexpr std::array kSizedElementTypes = {ElementType::SVG, ElementType::Use, ElementType::Image,
                                             ElementType::ForeignObject};
  return std::ranges::find(kSizedElementTypes, type) != kSizedElementTypes.end();
}

}  // namespace

ParseResult<bool> ParsePresentationAttribute(ElementType type, EntityHandle handle,
                                             std::string_view name,
                                             const PropertyParseFnParams& params) {
  if (IsSizedElementType(type)) {
    return components::ParseSizedElementPresentationAttribute(handle, name, params);
  }

  switch (type) {
    case ElementType::Rect: return components::ParseRectPresentationAttribute(handle, name, params);
    case ElementType::Circle:
      return components::ParseCirclePresentationAttribute(handle, name, params);
    case ElementType::Ellipse:
      return components::ParseEllipsePresentationAttribute(handle, name, params);
    case ElementType::Path: return components::ParsePathPresentationAttribute(handle, name, params);

    case ElementType::Stop: return components::ParseStopPresentationAttribute(handle, name, params);

    case ElementType::Text:
    case ElementType::TSpan:
    case ElementType::TextPath:
      return components::ParseTextPositioningPresentationAttribute(handle, name, params);

    default: return components::ParseFilterPresentationAttribute(type, handle, name, params);
  }
}

}  // namespace donner::svg::parser
