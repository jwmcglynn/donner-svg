#include "donner/script/DomElementClasses.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <span>
#include <string_view>

#include "donner/script/DomAnimatedValues.h"
#include "donner/script/DomGeometry.h"
#include "donner/script/DomLengths.h"
#include "donner/script/DomLists.h"
#include "donner/script/DomObjects.h"
#include "donner/script/DomPathData.h"
#include "donner/script/DomStyleSheets.h"
#include "donner/script/DomText.h"
#include "donner/svg/ElementType.h"

namespace donner::script {

namespace {

using svg::ElementType;

/// A class of the objects of elements.
struct ElementClass {
  const char* name;
  std::string_view parent;                  ///< Name of the parent class.
  ElementType type = ElementType::Unknown;  ///< Element with this class, or `Unknown` for a class
                                            ///< that only other classes use.
  std::span<const Member> members = {};     ///< Functions and properties of the class.
};

using Attribute = LengthAttribute;

constexpr std::array kReferenceMembers = {
    Property<&GetAnimatedString<StringAttribute::Href>>("href"),
};

/// Members of `a`. \ref AddLinkFunctions adds those that are not animated.
constexpr std::array kLinkMembers = {
    Property<&GetAnimatedString<StringAttribute::Href>>("href"),
    Property<&GetAnimatedString<StringAttribute::Target>>("target"),
};

constexpr std::array kBoxMembers = {
    Property<&GetAnimatedLength<Attribute::X>>("x"),
    Property<&GetAnimatedLength<Attribute::Y>>("y"),
    Property<&GetAnimatedLength<Attribute::Width>>("width"),
    Property<&GetAnimatedLength<Attribute::Height>>("height"),
};

constexpr std::array kBoxWithReferenceMembers = {
    Property<&GetAnimatedLength<Attribute::X>>("x"),
    Property<&GetAnimatedLength<Attribute::Y>>("y"),
    Property<&GetAnimatedLength<Attribute::Width>>("width"),
    Property<&GetAnimatedLength<Attribute::Height>>("height"),
    Property<&GetAnimatedString<StringAttribute::Href>>("href"),
};

constexpr std::array kRectMembers = {
    Property<&GetAnimatedLength<Attribute::X>>("x"),
    Property<&GetAnimatedLength<Attribute::Y>>("y"),
    Property<&GetAnimatedLength<Attribute::Width>>("width"),
    Property<&GetAnimatedLength<Attribute::Height>>("height"),
    Property<&GetAnimatedLength<Attribute::Rx>>("rx"),
    Property<&GetAnimatedLength<Attribute::Ry>>("ry"),
};

constexpr std::array kRootMembers = {
    Property<&GetAnimatedLength<Attribute::X>>("x"),
    Property<&GetAnimatedLength<Attribute::Y>>("y"),
    Property<&GetAnimatedLength<Attribute::RootWidth>>("width"),
    Property<&GetAnimatedLength<Attribute::RootHeight>>("height"),
    Property<&GetViewBox>("viewBox"),
    Method<&CheckEnclosure, 2>("checkEnclosure"),
    Method<&CheckIntersection, 2>("checkIntersection"),
    Method<&CreateSvgPoint, 0>("createSVGPoint"),
    Method<&CreateSvgRect, 0>("createSVGRect"),
    Method<&GetEnclosureList, 2>("getEnclosureList"),
    Method<&GetIntersectionList, 2>("getIntersectionList"),
};

constexpr std::array kRegionMembers = {
    Property<&GetAnimatedLength<Attribute::RegionX>>("x"),
    Property<&GetAnimatedLength<Attribute::RegionY>>("y"),
    Property<&GetAnimatedLength<Attribute::RegionWidth>>("width"),
    Property<&GetAnimatedLength<Attribute::RegionHeight>>("height"),
};

constexpr std::array kFilterMembers = {
    Property<&GetAnimatedLength<Attribute::RegionX>>("x"),
    Property<&GetAnimatedLength<Attribute::RegionY>>("y"),
    Property<&GetAnimatedLength<Attribute::RegionWidth>>("width"),
    Property<&GetAnimatedLength<Attribute::RegionHeight>>("height"),
    Property<&GetAnimatedString<StringAttribute::Href>>("href"),
};

constexpr std::array kPrimitiveMembers = {
    Property<&GetAnimatedLength<Attribute::PrimitiveX>>("x"),
    Property<&GetAnimatedLength<Attribute::PrimitiveY>>("y"),
    Property<&GetAnimatedLength<Attribute::PrimitiveWidth>>("width"),
    Property<&GetAnimatedLength<Attribute::PrimitiveHeight>>("height"),
};

constexpr std::array kPrimitiveWithReferenceMembers = {
    Property<&GetAnimatedLength<Attribute::PrimitiveX>>("x"),
    Property<&GetAnimatedLength<Attribute::PrimitiveY>>("y"),
    Property<&GetAnimatedLength<Attribute::PrimitiveWidth>>("width"),
    Property<&GetAnimatedLength<Attribute::PrimitiveHeight>>("height"),
    Property<&GetAnimatedString<StringAttribute::Href>>("href"),
};

constexpr std::array kCircleMembers = {
    Property<&GetAnimatedLength<Attribute::Cx>>("cx"),
    Property<&GetAnimatedLength<Attribute::Cy>>("cy"),
    Property<&GetAnimatedLength<Attribute::R>>("r"),
};

constexpr std::array kEllipseMembers = {
    Property<&GetAnimatedLength<Attribute::Cx>>("cx"),
    Property<&GetAnimatedLength<Attribute::Cy>>("cy"),
    Property<&GetAnimatedLength<Attribute::Rx>>("rx"),
    Property<&GetAnimatedLength<Attribute::Ry>>("ry"),
};

constexpr std::array kLineMembers = {
    Property<&GetAnimatedLength<Attribute::X1>>("x1"),
    Property<&GetAnimatedLength<Attribute::Y1>>("y1"),
    Property<&GetAnimatedLength<Attribute::X2>>("x2"),
    Property<&GetAnimatedLength<Attribute::Y2>>("y2"),
};

constexpr std::array kLinearGradientMembers = {
    Property<&GetAnimatedLength<Attribute::LinearX1>>("x1"),
    Property<&GetAnimatedLength<Attribute::LinearY1>>("y1"),
    Property<&GetAnimatedLength<Attribute::LinearX2>>("x2"),
    Property<&GetAnimatedLength<Attribute::LinearY2>>("y2"),
};

constexpr std::array kRadialGradientMembers = {
    Property<&GetAnimatedLength<Attribute::RadialCx>>("cx"),
    Property<&GetAnimatedLength<Attribute::RadialCy>>("cy"),
    Property<&GetAnimatedLength<Attribute::RadialR>>("r"),
    Property<&GetAnimatedLength<Attribute::RadialFx>>("fx"),
    Property<&GetAnimatedLength<Attribute::RadialFy>>("fy"),
    Property<&GetAnimatedLength<Attribute::RadialFr>>("fr"),
};

constexpr std::array kMarkerMembers = {
    Property<&GetAnimatedLength<Attribute::RefX>>("refX"),
    Property<&GetAnimatedLength<Attribute::RefY>>("refY"),
    Property<&GetAnimatedLength<Attribute::MarkerWidth>>("markerWidth"),
    Property<&GetAnimatedLength<Attribute::MarkerHeight>>("markerHeight"),
    Property<&GetViewBox>("viewBox"),
};

constexpr std::array kTextMembers = {
    Property<&GetAnimatedLength<Attribute::TextLength>>("textLength"),
    Method<&GetCharNumAtPosition, 0>("getCharNumAtPosition"),
    Method<&GetComputedTextLength, 0>("getComputedTextLength"),
    Method<&GetEndPositionOfChar, 1>("getEndPositionOfChar"),
    Method<&GetExtentOfChar, 1>("getExtentOfChar"),
    Method<&GetNumberOfChars, 0>("getNumberOfChars"),
    Method<&GetRotationOfChar, 1>("getRotationOfChar"),
    Method<&GetStartPositionOfChar, 1>("getStartPositionOfChar"),
    Method<&GetSubStringLength, 2>("getSubStringLength"),
};

constexpr std::array kTextPositioningMembers = {
    Property<&GetAnimatedList<ListAttribute::X>>("x"),
    Property<&GetAnimatedList<ListAttribute::Y>>("y"),
    Property<&GetAnimatedList<ListAttribute::Dx>>("dx"),
    Property<&GetAnimatedList<ListAttribute::Dy>>("dy"),
    Property<&GetAnimatedList<ListAttribute::Rotate>>("rotate"),
};

constexpr std::array kTextPathMembers = {
    Property<&GetAnimatedLength<Attribute::StartOffset>>("startOffset"),
    Property<&GetAnimatedString<StringAttribute::Href>>("href"),
};

constexpr std::array kPatternMembers = {
    Property<&GetAnimatedLength<Attribute::X>>("x"),
    Property<&GetAnimatedLength<Attribute::Y>>("y"),
    Property<&GetAnimatedLength<Attribute::Width>>("width"),
    Property<&GetAnimatedLength<Attribute::Height>>("height"),
    Property<&GetAnimatedString<StringAttribute::Href>>("href"),
    Property<&GetViewBox>("viewBox"),
};

constexpr std::array kStyleElementMembers = {
    Property<&GetSheet>("sheet"),
};

constexpr std::array kViewBoxMembers = {
    Property<&GetViewBox>("viewBox"),
};

constexpr std::array kGeometryMembers = {
    Property<&GetPathLength>("pathLength"),
    Method<&GetPointAtLength, 1>("getPointAtLength"),
    Method<&GetTotalLength, 0>("getTotalLength"),
    Method<&IsPointInFill, 0>("isPointInFill"),
    Method<&IsPointInStroke, 0>("isPointInStroke"),
};

constexpr std::array kPathMembers = {
    Method<&GetPathData, 0>("getPathData"),
    Method<&SetPathData, 1>("setPathData"),
};

constexpr std::array kGraphicsMembers = {
    Method<&GetBBox, 0>("getBBox"),
    Method<&GetCtm, 0>("getCTM"),
    Method<&GetScreenCtm, 0>("getScreenCTM"),
};

// SPEC: The IDL of SVG 2 (appendix IDL), SVG Animations, Filter Effects 1 and CSS Masking 1.
// INVARIANT: A class is below its parent class.
constexpr std::array kElementClasses = std::to_array<ElementClass>({
    {"SVGGraphicsElement", "SVGElement", ElementType::Unknown, kGraphicsMembers},
    {"SVGGeometryElement", "SVGGraphicsElement", ElementType::Unknown, kGeometryMembers},
    {"SVGTextContentElement", "SVGGraphicsElement", ElementType::Unknown, kTextMembers},
    {"SVGTextPositioningElement", "SVGTextContentElement", ElementType::Unknown,
     kTextPositioningMembers},
    {"SVGGradientElement", "SVGElement", ElementType::Unknown, kReferenceMembers},
    {"SVGAnimationElement", "SVGElement"},
    {"SVGComponentTransferFunctionElement", "SVGElement"},
    {"SVGAElement", "SVGGraphicsElement", ElementType::A, kLinkMembers},
    {"SVGAnimateElement", "SVGAnimationElement", ElementType::Animate},
    {"SVGAnimateMotionElement", "SVGAnimationElement", ElementType::AnimateMotion},
    {"SVGAnimateTransformElement", "SVGAnimationElement", ElementType::AnimateTransform},
    {"SVGCircleElement", "SVGGeometryElement", ElementType::Circle, kCircleMembers},
    {"SVGClipPathElement", "SVGElement", ElementType::ClipPath},
    {"SVGDefsElement", "SVGGraphicsElement", ElementType::Defs},
    {"SVGDescElement", "SVGElement", ElementType::Desc},
    {"SVGEllipseElement", "SVGGeometryElement", ElementType::Ellipse, kEllipseMembers},
    {"SVGFEBlendElement", "SVGElement", ElementType::FeBlend, kPrimitiveMembers},
    {"SVGFEColorMatrixElement", "SVGElement", ElementType::FeColorMatrix, kPrimitiveMembers},
    {"SVGFEComponentTransferElement", "SVGElement", ElementType::FeComponentTransfer,
     kPrimitiveMembers},
    {"SVGFECompositeElement", "SVGElement", ElementType::FeComposite, kPrimitiveMembers},
    {"SVGFEConvolveMatrixElement", "SVGElement", ElementType::FeConvolveMatrix, kPrimitiveMembers},
    {"SVGFEDiffuseLightingElement", "SVGElement", ElementType::FeDiffuseLighting,
     kPrimitiveMembers},
    {"SVGFEDisplacementMapElement", "SVGElement", ElementType::FeDisplacementMap,
     kPrimitiveMembers},
    {"SVGFEDistantLightElement", "SVGElement", ElementType::FeDistantLight},
    {"SVGFEDropShadowElement", "SVGElement", ElementType::FeDropShadow, kPrimitiveMembers},
    {"SVGFEFloodElement", "SVGElement", ElementType::FeFlood, kPrimitiveMembers},
    {"SVGFEFuncAElement", "SVGComponentTransferFunctionElement", ElementType::FeFuncA},
    {"SVGFEFuncBElement", "SVGComponentTransferFunctionElement", ElementType::FeFuncB},
    {"SVGFEFuncGElement", "SVGComponentTransferFunctionElement", ElementType::FeFuncG},
    {"SVGFEFuncRElement", "SVGComponentTransferFunctionElement", ElementType::FeFuncR},
    {"SVGFEGaussianBlurElement", "SVGElement", ElementType::FeGaussianBlur, kPrimitiveMembers},
    {"SVGFEImageElement", "SVGElement", ElementType::FeImage, kPrimitiveWithReferenceMembers},
    {"SVGFEMergeElement", "SVGElement", ElementType::FeMerge, kPrimitiveMembers},
    {"SVGFEMergeNodeElement", "SVGElement", ElementType::FeMergeNode},
    {"SVGFEMorphologyElement", "SVGElement", ElementType::FeMorphology, kPrimitiveMembers},
    {"SVGFEOffsetElement", "SVGElement", ElementType::FeOffset, kPrimitiveMembers},
    {"SVGFEPointLightElement", "SVGElement", ElementType::FePointLight},
    {"SVGFESpecularLightingElement", "SVGElement", ElementType::FeSpecularLighting,
     kPrimitiveMembers},
    {"SVGFESpotLightElement", "SVGElement", ElementType::FeSpotLight},
    {"SVGFETileElement", "SVGElement", ElementType::FeTile, kPrimitiveMembers},
    {"SVGFETurbulenceElement", "SVGElement", ElementType::FeTurbulence, kPrimitiveMembers},
    {"SVGFilterElement", "SVGElement", ElementType::Filter, kFilterMembers},
    {"SVGForeignObjectElement", "SVGGraphicsElement", ElementType::ForeignObject, kBoxMembers},
    {"SVGGElement", "SVGGraphicsElement", ElementType::G},
    {"SVGImageElement", "SVGGraphicsElement", ElementType::Image, kBoxWithReferenceMembers},
    {"SVGLineElement", "SVGGeometryElement", ElementType::Line, kLineMembers},
    {"SVGLinearGradientElement", "SVGGradientElement", ElementType::LinearGradient,
     kLinearGradientMembers},
    {"SVGMPathElement", "SVGElement", ElementType::MPath, kReferenceMembers},
    {"SVGMarkerElement", "SVGElement", ElementType::Marker, kMarkerMembers},
    {"SVGMaskElement", "SVGElement", ElementType::Mask, kRegionMembers},
    {"SVGMetadataElement", "SVGElement", ElementType::Metadata},
    {"SVGPathElement", "SVGGeometryElement", ElementType::Path, kPathMembers},
    {"SVGPatternElement", "SVGElement", ElementType::Pattern, kPatternMembers},
    {"SVGPolygonElement", "SVGGeometryElement", ElementType::Polygon},
    {"SVGPolylineElement", "SVGGeometryElement", ElementType::Polyline},
    {"SVGRadialGradientElement", "SVGGradientElement", ElementType::RadialGradient,
     kRadialGradientMembers},
    {"SVGRectElement", "SVGGeometryElement", ElementType::Rect, kRectMembers},
    {"SVGSVGElement", "SVGGraphicsElement", ElementType::SVG, kRootMembers},
    {"SVGScriptElement", "SVGElement", ElementType::Script, kReferenceMembers},
    {"SVGSetElement", "SVGAnimationElement", ElementType::Set},
    {"SVGStopElement", "SVGElement", ElementType::Stop},
    {"SVGStyleElement", "SVGElement", ElementType::Style, kStyleElementMembers},
    {"SVGSwitchElement", "SVGGraphicsElement", ElementType::Switch},
    {"SVGSymbolElement", "SVGGraphicsElement", ElementType::Symbol, kViewBoxMembers},
    {"SVGTSpanElement", "SVGTextPositioningElement", ElementType::TSpan},
    {"SVGTextElement", "SVGTextPositioningElement", ElementType::Text},
    {"SVGTextPathElement", "SVGTextContentElement", ElementType::TextPath, kTextPathMembers},
    {"SVGTitleElement", "SVGElement", ElementType::Title},
    {"SVGUseElement", "SVGGraphicsElement", ElementType::Use, kBoxWithReferenceMembers},
    {"SVGViewElement", "SVGElement", ElementType::View, kViewBoxMembers},
});

/// Get the class of an element type, or null if it has none.
constexpr const ElementClass* ClassOf(ElementType type) {
  const auto it = std::ranges::find(kElementClasses, type, &ElementClass::type);
  return type != ElementType::Unknown && it != kElementClasses.end() ? &*it : nullptr;
}

/// Whether each element type except `Unknown` has a class.
constexpr bool EveryTypeHasAClass() {
  for (std::size_t i = 0; i < svg::kElementTypeCount; ++i) {
    const auto type = static_cast<ElementType>(i);
    if (type != ElementType::Unknown && ClassOf(type) == nullptr) {
      return false;
    }
  }
  return true;
}
static_assert(EveryTypeHasAClass());

/// Whether the parent of each class is `SVGElement` or a class above it.
constexpr bool ParentsComeFirst() {
  for (auto it = kElementClasses.begin(); it != kElementClasses.end(); ++it) {
    if (it->parent != "SVGElement" &&
        std::find_if(kElementClasses.begin(), it,
                     [&](const ElementClass& other) { return other.name == it->parent; }) == it) {
      return false;
    }
  }
  return true;
}
static_assert(ParentsComeFirst());

}  // namespace

void AddElementClasses(ClassBuilder& builder, JSValueConst svgElement) {
  JSContext* const context = builder.context();
  DomObjects& objects = DomObjects::Of(context);
  objects.setElementPrototype(ElementType::Unknown, JS_DupValue(context, svgElement));

  std::array<JSValue, kElementClasses.size()> prototypes;
  for (std::size_t i = 0; i < kElementClasses.size(); ++i) {
    const ElementClass& elementClass = kElementClasses[i];
    const auto parent = static_cast<std::size_t>(
        std::ranges::find(kElementClasses, elementClass.parent, &ElementClass::name) -
        kElementClasses.begin());
    prototypes[i] =
        builder.addClass(elementClass.name, parent < i ? prototypes[parent] : svgElement);
    builder.addMembers(prototypes[i], elementClass.members);
    if (elementClass.type != ElementType::Unknown) {
      objects.setElementPrototype(elementClass.type, JS_DupValue(context, prototypes[i]));
    }
  }
  for (const JSValue prototype : prototypes) {
    JS_FreeValue(context, prototype);
  }
}

}  // namespace donner::script
