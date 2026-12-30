#include "donner/script/DomElementClasses.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <span>
#include <string_view>

#include "donner/script/DomAnimatedValues.h"
#include "donner/script/DomObjects.h"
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

constexpr std::array kReferenceMembers = {
    Property<&GetAnimatedString<StringAttribute::Href>>("href"),
};

constexpr std::array kLinkMembers = {
    Property<&GetAnimatedString<StringAttribute::Href>>("href"),
    Property<&GetAnimatedString<StringAttribute::Target>>("target"),
};

// SPEC: The IDL of SVG 2 (appendix IDL), SVG Animations, Filter Effects 1 and CSS Masking 1.
// INVARIANT: A class is below its parent class.
constexpr std::array kElementClasses = std::to_array<ElementClass>({
    {"SVGGraphicsElement", "SVGElement"},
    {"SVGGeometryElement", "SVGGraphicsElement"},
    {"SVGTextContentElement", "SVGGraphicsElement"},
    {"SVGTextPositioningElement", "SVGTextContentElement"},
    {"SVGGradientElement", "SVGElement", ElementType::Unknown, kReferenceMembers},
    {"SVGAnimationElement", "SVGElement"},
    {"SVGComponentTransferFunctionElement", "SVGElement"},
    {"SVGAElement", "SVGGraphicsElement", ElementType::A, kLinkMembers},
    {"SVGAnimateElement", "SVGAnimationElement", ElementType::Animate},
    {"SVGAnimateMotionElement", "SVGAnimationElement", ElementType::AnimateMotion},
    {"SVGAnimateTransformElement", "SVGAnimationElement", ElementType::AnimateTransform},
    {"SVGCircleElement", "SVGGeometryElement", ElementType::Circle},
    {"SVGClipPathElement", "SVGElement", ElementType::ClipPath},
    {"SVGDefsElement", "SVGGraphicsElement", ElementType::Defs},
    {"SVGDescElement", "SVGElement", ElementType::Desc},
    {"SVGEllipseElement", "SVGGeometryElement", ElementType::Ellipse},
    {"SVGFEBlendElement", "SVGElement", ElementType::FeBlend},
    {"SVGFEColorMatrixElement", "SVGElement", ElementType::FeColorMatrix},
    {"SVGFEComponentTransferElement", "SVGElement", ElementType::FeComponentTransfer},
    {"SVGFECompositeElement", "SVGElement", ElementType::FeComposite},
    {"SVGFEConvolveMatrixElement", "SVGElement", ElementType::FeConvolveMatrix},
    {"SVGFEDiffuseLightingElement", "SVGElement", ElementType::FeDiffuseLighting},
    {"SVGFEDisplacementMapElement", "SVGElement", ElementType::FeDisplacementMap},
    {"SVGFEDistantLightElement", "SVGElement", ElementType::FeDistantLight},
    {"SVGFEDropShadowElement", "SVGElement", ElementType::FeDropShadow},
    {"SVGFEFloodElement", "SVGElement", ElementType::FeFlood},
    {"SVGFEFuncAElement", "SVGComponentTransferFunctionElement", ElementType::FeFuncA},
    {"SVGFEFuncBElement", "SVGComponentTransferFunctionElement", ElementType::FeFuncB},
    {"SVGFEFuncGElement", "SVGComponentTransferFunctionElement", ElementType::FeFuncG},
    {"SVGFEFuncRElement", "SVGComponentTransferFunctionElement", ElementType::FeFuncR},
    {"SVGFEGaussianBlurElement", "SVGElement", ElementType::FeGaussianBlur},
    {"SVGFEImageElement", "SVGElement", ElementType::FeImage, kReferenceMembers},
    {"SVGFEMergeElement", "SVGElement", ElementType::FeMerge},
    {"SVGFEMergeNodeElement", "SVGElement", ElementType::FeMergeNode},
    {"SVGFEMorphologyElement", "SVGElement", ElementType::FeMorphology},
    {"SVGFEOffsetElement", "SVGElement", ElementType::FeOffset},
    {"SVGFEPointLightElement", "SVGElement", ElementType::FePointLight},
    {"SVGFESpecularLightingElement", "SVGElement", ElementType::FeSpecularLighting},
    {"SVGFESpotLightElement", "SVGElement", ElementType::FeSpotLight},
    {"SVGFETileElement", "SVGElement", ElementType::FeTile},
    {"SVGFETurbulenceElement", "SVGElement", ElementType::FeTurbulence},
    {"SVGFilterElement", "SVGElement", ElementType::Filter},
    {"SVGForeignObjectElement", "SVGGraphicsElement", ElementType::ForeignObject},
    {"SVGGElement", "SVGGraphicsElement", ElementType::G},
    {"SVGImageElement", "SVGGraphicsElement", ElementType::Image, kReferenceMembers},
    {"SVGLineElement", "SVGGeometryElement", ElementType::Line},
    {"SVGLinearGradientElement", "SVGGradientElement", ElementType::LinearGradient},
    {"SVGMPathElement", "SVGElement", ElementType::MPath, kReferenceMembers},
    {"SVGMarkerElement", "SVGElement", ElementType::Marker},
    {"SVGMaskElement", "SVGElement", ElementType::Mask},
    {"SVGMetadataElement", "SVGElement", ElementType::Metadata},
    {"SVGPathElement", "SVGGeometryElement", ElementType::Path},
    {"SVGPatternElement", "SVGElement", ElementType::Pattern, kReferenceMembers},
    {"SVGPolygonElement", "SVGGeometryElement", ElementType::Polygon},
    {"SVGPolylineElement", "SVGGeometryElement", ElementType::Polyline},
    {"SVGRadialGradientElement", "SVGGradientElement", ElementType::RadialGradient},
    {"SVGRectElement", "SVGGeometryElement", ElementType::Rect},
    {"SVGSVGElement", "SVGGraphicsElement", ElementType::SVG},
    {"SVGScriptElement", "SVGElement", ElementType::Script, kReferenceMembers},
    {"SVGSetElement", "SVGAnimationElement", ElementType::Set},
    {"SVGStopElement", "SVGElement", ElementType::Stop},
    {"SVGStyleElement", "SVGElement", ElementType::Style},
    {"SVGSwitchElement", "SVGGraphicsElement", ElementType::Switch},
    {"SVGSymbolElement", "SVGGraphicsElement", ElementType::Symbol},
    {"SVGTSpanElement", "SVGTextPositioningElement", ElementType::TSpan},
    {"SVGTextElement", "SVGTextPositioningElement", ElementType::Text},
    {"SVGTextPathElement", "SVGTextContentElement", ElementType::TextPath, kReferenceMembers},
    {"SVGTitleElement", "SVGElement", ElementType::Title},
    {"SVGUseElement", "SVGGraphicsElement", ElementType::Use, kReferenceMembers},
    {"SVGViewElement", "SVGElement", ElementType::View},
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
