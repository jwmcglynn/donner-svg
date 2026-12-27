/// @file
/// Rectangular overflow clips and clip paths whose edges lie between device pixels, or cross them
/// at an angle. Such a clip covers part of the pixels on its edges, so what it clips must fade
/// there as the edge of a rectangle does.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <ostream>
#include <string>
#include <string_view>

#include "donner/editor/tests/BitmapGoldenCompare.h"
#include "donner/svg/renderer/tests/ImageComparisonTestFixture.h"
#include "donner/svg/renderer/tests/RendererTestBackend.h"
#include "donner/svg/tests/ParserTestUtils.h"

namespace donner::svg {
namespace {

using testing::AllOf;
using testing::Eq;
using testing::Ge;
using testing::Le;

/// Alpha byte of pixel (x, y) in \p bitmap.
uint8_t PixelAlpha(const RendererBitmap& bitmap, int x, int y) {
  return bitmap.pixels[static_cast<size_t>(y) * bitmap.rowBytes + static_cast<size_t>(x) * 4u + 3u];
}

constexpr std::string_view kBlue2x2PngDataUri =
    "data:image/png;base64,"
    "iVBORw0KGgoAAAANSUhEUgAAAAIAAAACCAIAAAD91JpzAAAAD0lEQVR42mNgYPgPRmAKABf2A/3HkIu0AAAAAElFTkSuQm"
    "CC";

RendererBitmap Render(std::string_view body, RendererBackend backend) {
  SVGDocument document = instantiateSubtree(body, {}, Vector2i(64, 64));
  return RenderDocumentWithBackend(document, backend);
}

/// A clipped scene and the same picture drawn without the clip. All views refer to string
/// literals.
struct ClipScene {
  std::string_view name;
  std::string_view clipped;
  std::string_view reference;
  /// Whether the clip leaves nothing to draw.
  bool isBlank = false;

  friend void PrintTo(const ClipScene& scene, std::ostream* os) { *os << scene.name; }
};

std::string SceneName(const testing::TestParamInfo<ClipScene>& info) {
  return std::string(info.param.name);
}

class FractionalClip : public testing::TestWithParam<ClipScene> {
protected:
  void SetUp() override {
    if (!IsRendererBackendAvailable(RendererBackend::Geode)) {
      GTEST_SKIP() << "Requires the Geode backend";
    }
  }
};

constexpr ClipScene kScenes[] = {
    {"RightAndBottomEdges",
     R"svg(<svg x="10" y="10" width="30.5" height="30.25">
             <rect x="-20" y="-20" width="90" height="90" fill="blue"/></svg>)svg",
     R"svg(<rect x="10" y="10" width="30.5" height="30.25" fill="blue"/>)svg"},
    {"AllEdges",
     R"svg(<svg x="10.25" y="9.5" width="30.5" height="30.25">
             <rect x="-20" y="-20" width="90" height="90" fill="blue"/></svg>)svg",
     R"svg(<rect x="10.25" y="9.5" width="30.5" height="30.25" fill="blue"/>)svg"},
    {"BothEdgesInOnePixel",
     R"svg(<svg x="20.25" y="9" width="0.5" height="30">
             <rect x="-20" y="-20" width="90" height="90" fill="blue"/></svg>)svg",
     R"svg(<rect x="20.25" y="9" width="0.5" height="30" fill="blue"/>)svg"},
    {"UnderScale",
     R"svg(<g transform="scale(1.5)"><svg x="7" y="7" width="15" height="20">
             <rect x="-20" y="-20" width="90" height="90" fill="blue"/></svg></g>)svg",
     R"svg(<rect x="10.5" y="10.5" width="22.5" height="30" fill="blue"/>)svg"},
    {"QuarterTurn",
     R"svg(<g transform="translate(50 0) rotate(90)">
             <svg x="10.25" y="9.5" width="30.5" height="30.25">
             <rect x="-20" y="-20" width="90" height="90" fill="blue"/></svg></g>)svg",
     R"svg(<rect x="10.25" y="10.25" width="30.25" height="30.5" fill="blue"/>)svg"},
    {"NestedInside",
     R"svg(<svg x="5.5" y="5.5" width="50" height="50">
             <svg x="5" y="5.25" width="20" height="20.5">
             <rect x="-20" y="-20" width="90" height="90" fill="blue"/></svg></svg>)svg",
     R"svg(<rect x="10.5" y="10.75" width="20" height="20.5" fill="blue"/>)svg"},
    {"NestedSharedEdgeCountsOnce",
     R"svg(<svg x="5.5" y="5.5" width="30" height="30">
             <svg width="30" height="12.75">
             <rect x="-20" y="-20" width="90" height="90" fill="blue"/></svg></svg>)svg",
     R"svg(<rect x="5.5" y="5.5" width="30" height="12.75" fill="blue"/>)svg"},
    {"NestedPartlyOutside",
     R"svg(<svg x="5.5" y="5.5" width="30" height="30">
             <svg x="10.25" y="10" width="40" height="40">
             <rect x="-20" y="-20" width="90" height="90" fill="blue"/></svg></svg>)svg",
     R"svg(<rect x="15.75" y="15.5" width="19.75" height="20" fill="blue"/>)svg"},
    {"HalfPixelInsideDeviceEdges",
     R"svg(<svg x="0.5" y="0.5" width="63" height="63">
             <rect x="-20" y="-20" width="120" height="120" fill="blue"/></svg>)svg",
     R"svg(<rect x="0.5" y="0.5" width="63" height="63" fill="blue"/>)svg"},
    {"BeyondDeviceEdges",
     R"svg(<svg x="-5.5" y="20.5" width="80" height="80">
             <rect x="-20" y="-20" width="120" height="120" fill="blue"/></svg>)svg",
     R"svg(<rect x="-5.5" y="20.5" width="80" height="80" fill="blue"/>)svg"},
    {"FillOnTheSameEdges",
     R"svg(<svg x="10.25" y="9.5" width="30.5" height="30.25">
             <rect width="100%" height="100%" fill="blue"/></svg>)svg",
     R"svg(<rect x="10.25" y="9.5" width="30.5" height="30.25" fill="blue"/>)svg"},
    {"FillEdgeInTheSamePixel",
     R"svg(<svg x="10.25" y="10" width="30.5" height="30">
             <rect x="0.25" width="60" height="60" fill="blue"/></svg>)svg",
     R"svg(<rect x="10.5" y="10" width="30.25" height="30" fill="blue"/>)svg"},
    {"StrokeAcrossTheEdgeWhereTheFillEnds",
     R"svg(<svg x="10.25" y="9.5" width="30.5" height="30.25">
             <path d="M0 -20 H30.5 V70 H0 Z" fill="blue" stroke="red" stroke-width="10"/>
             </svg>)svg",
     R"svg(<rect x="10.25" y="9.5" width="30.5" height="30.25" fill="blue"/>
             <path d="M10.25 9.5 h5 v30.25 h-5 Z M35.75 9.5 h5 v30.25 h-5 Z" fill="red"/>)svg"},
    {"Gradient",
     R"svg(<linearGradient id="g"><stop stop-color="blue"/><stop offset="1" stop-color="blue"/>
             </linearGradient><svg x="10.25" y="9.5" width="30.5" height="30.25">
             <rect x="-20" y="-20" width="90" height="90" fill="url(#g)"/></svg>)svg",
     R"svg(<rect x="10.25" y="9.5" width="30.5" height="30.25" fill="blue"/>)svg"},
    {"GradientStroke",
     R"svg(<linearGradient id="g" gradientUnits="userSpaceOnUse" x2="90">
             <stop stop-color="blue"/><stop offset="1" stop-color="blue"/></linearGradient>
             <svg x="10.25" y="9.5" width="30.5" height="30.25">
             <path d="M-20 15 H70" fill="none" stroke="url(#g)" stroke-width="90"/></svg>)svg",
     R"svg(<rect x="10.25" y="9.5" width="30.5" height="30.25" fill="blue"/>)svg"},
    {"Pattern",
     R"svg(<pattern id="p" patternUnits="userSpaceOnUse" width="8" height="8">
             <rect width="8" height="8" fill="blue"/></pattern>
             <svg x="10.25" y="9.5" width="30.5" height="30.25">
             <rect x="-20" y="-20" width="90" height="90" fill="url(#p)"/></svg>)svg",
     R"svg(<rect x="10.25" y="9.5" width="30.5" height="30.25" fill="blue"/>)svg"},
    {"OpacityLayer",
     R"svg(<svg x="10.25" y="9.5" width="30.5" height="30.25"><g opacity="0.5">
             <rect x="-20" y="-20" width="90" height="90" fill="blue"/>
             <rect x="-20" y="-20" width="1" height="1" fill="blue"/></g></svg>)svg",
     R"svg(<g opacity="0.5"><rect x="10.25" y="9.5" width="30.5" height="30.25" fill="blue"/>
             <rect x="-20" y="-20" width="1" height="1" fill="blue"/></g>)svg"},
    {"BlendLayer",
     R"svg(<rect width="64" height="64" fill="yellow"/>
             <svg x="10.25" y="9.5" width="30.5" height="30.25">
             <rect x="-20" y="-20" width="90" height="90" fill="red"
                   style="mix-blend-mode: multiply"/></svg>)svg",
     R"svg(<rect width="64" height="64" fill="yellow"/>
             <rect x="10.25" y="9.5" width="30.5" height="30.25" fill="red"
                   style="mix-blend-mode: multiply"/>)svg"},
    {"Mask",
     R"svg(<mask id="m" maskUnits="userSpaceOnUse" x="-20" y="-20" width="90" height="90">
             <rect x="-20" y="-20" width="90" height="90" fill="white"/></mask>
             <svg x="10.25" y="9.5" width="30.5" height="30.25">
             <rect x="-20" y="-20" width="90" height="90" fill="blue" mask="url(#m)"/></svg>)svg",
     R"svg(<rect x="10.25" y="9.5" width="30.5" height="30.25" fill="blue"/>)svg"},
    {"Filter",
     R"svg(<filter id="f" filterUnits="userSpaceOnUse" x="-20" y="-20" width="90" height="90">
             <feOffset/></filter><svg x="10.25" y="9.5" width="30.5" height="30.25">
             <rect x="-20" y="-20" width="90" height="90" fill="blue" filter="url(#f)"/></svg>)svg",
     R"svg(<rect x="10.25" y="9.5" width="30.5" height="30.25" fill="blue"/>)svg"},
    {"Marker",
     R"svg(<marker id="m" markerUnits="userSpaceOnUse" markerWidth="30.5" markerHeight="30.25">
             <rect x="-20" y="-20" width="90" height="90" fill="blue"/></marker>
             <path d="M10.25 9.5 L60 9.5" fill="none" marker-start="url(#m)"/>)svg",
     R"svg(<rect x="10.25" y="9.5" width="30.5" height="30.25" fill="blue"/>)svg"},
    // A tile is drawn at twice the scale and averaged, and drivers round an average halfway between
    // two levels differently. No average of these edges in patterns is such a half.
    {"ViewportInPattern",
     R"svg(<pattern id="p" patternUnits="userSpaceOnUse"
             width="64" height="64">
             <svg x="10.125" y="9.125" width="30.75" height="30.75">
             <rect x="-20" y="-20" width="90" height="90" fill="blue"/></svg></pattern>
             <rect width="64" height="64" fill="url(#p)"/>)svg",
     R"svg(<pattern id="p" patternUnits="userSpaceOnUse"
             width="64" height="64">
             <rect x="10.125" y="9.125" width="30.75" height="30.75" fill="blue"/></pattern>
             <rect width="64" height="64" fill="url(#p)"/>)svg"},
    {"ViewportInScaledPattern",
     R"svg(<pattern id="p" patternUnits="userSpaceOnUse"
             width="20" height="20" patternTransform="scale(1.25)">
             <svg x="2.5" y="2.5" width="11" height="7">
             <rect x="-20" y="-20" width="90" height="90" fill="blue"/></svg></pattern>
             <rect width="64" height="64" fill="url(#p)"/>)svg",
     R"svg(<pattern id="p" patternUnits="userSpaceOnUse"
             width="20" height="20" patternTransform="scale(1.25)">
             <rect x="2.5" y="2.5" width="11" height="7" fill="blue"/></pattern>
             <rect width="64" height="64" fill="url(#p)"/>)svg"},
    {"ViewportInMarker",
     R"svg(<marker id="m" markerUnits="userSpaceOnUse"
             markerWidth="64" markerHeight="64">
             <svg x="10.25" y="9.5" width="30.5" height="30.25">
             <rect x="-20" y="-20" width="90" height="90" fill="blue"/></svg></marker>
             <path d="M0 0H1" fill="none" marker-start="url(#m)"/>)svg",
     R"svg(<marker id="m" markerUnits="userSpaceOnUse"
             markerWidth="64" markerHeight="64">
             <rect x="10.25" y="9.5" width="30.5" height="30.25" fill="blue"/></marker>
             <path d="M0 0H1" fill="none" marker-start="url(#m)"/>)svg"},
    {"ViewportSharesMarkerEdges",
     R"svg(<marker id="m" markerUnits="userSpaceOnUse"
             markerWidth="30.5" markerHeight="30.25">
             <svg width="30.5" height="20.75">
             <rect x="-20" y="-20" width="90" height="90" fill="blue"/></svg></marker>
             <path d="M0 0H1" fill="none" marker-start="url(#m)"/>)svg",
     R"svg(<rect width="30.5" height="20.75" fill="blue"/>)svg"},
    {"ViewportInMask",
     R"svg(<mask id="k" maskUnits="userSpaceOnUse" x="0" y="0" width="64" height="64">
             <svg x="10.25" y="9.5" width="30.5" height="30.25">
             <rect x="-20" y="-20" width="90" height="90" fill="white"/></svg></mask>
             <rect width="64" height="64" fill="blue" mask="url(#k)"/>)svg",
     R"svg(<mask id="k" maskUnits="userSpaceOnUse" x="0" y="0" width="64" height="64">
             <rect x="10.25" y="9.5" width="30.5" height="30.25" fill="white"/></mask>
             <rect width="64" height="64" fill="blue" mask="url(#k)"/>)svg"},
    {"ViewportWithOwnOpacityInPattern",
     R"svg(<pattern id="p" patternUnits="userSpaceOnUse"
             width="64" height="64">
             <svg x="10.25" y="9.5" width="30.5" height="30.25"
             opacity="0.5">
             <rect x="-20" y="-20" width="90" height="90" fill="blue"/>
             <rect x="-20" y="-20" width="1" height="1" fill="blue"/></svg></pattern>
             <rect width="64" height="64" fill="url(#p)"/>)svg",
     R"svg(<pattern id="p" patternUnits="userSpaceOnUse"
             width="64" height="64">
             <g opacity="0.5">
             <rect x="10.25" y="9.5" width="30.5" height="30.25" fill="blue"/></g></pattern>
             <rect width="64" height="64" fill="url(#p)"/>)svg"},
    {"ViewportWithOwnOpacityInMarker",
     R"svg(<marker id="m" markerUnits="userSpaceOnUse"
             markerWidth="64" markerHeight="64">
             <svg x="10.25" y="9.5" width="30.5" height="30.25"
             opacity="0.5">
             <rect x="-20" y="-20" width="90" height="90" fill="blue"/>
             <rect x="-20" y="-20" width="1" height="1" fill="blue"/></svg></marker>
             <path d="M0 0H1" fill="none" marker-start="url(#m)"/>)svg",
     R"svg(<marker id="m" markerUnits="userSpaceOnUse"
             markerWidth="64" markerHeight="64">
             <g opacity="0.5">
             <rect x="10.25" y="9.5" width="30.5" height="30.25" fill="blue"/></g></marker>
             <path d="M0 0H1" fill="none" marker-start="url(#m)"/>)svg"},
    {"ViewportWithOwnOpacityInMask",
     R"svg(<mask id="k" maskUnits="userSpaceOnUse" x="0" y="0" width="64" height="64">
             <svg x="10.25" y="9.5" width="30.5" height="30.25"
             opacity="0.5">
             <rect x="-20" y="-20" width="90" height="90" fill="white"/>
             <rect x="-20" y="-20" width="1" height="1" fill="white"/></svg></mask>
             <rect width="64" height="64" fill="blue" mask="url(#k)"/>)svg",
     R"svg(<mask id="k" maskUnits="userSpaceOnUse" x="0" y="0" width="64" height="64">
             <g opacity="0.5">
             <rect x="10.25" y="9.5" width="30.5" height="30.25" fill="white"/></g></mask>
             <rect width="64" height="64" fill="blue" mask="url(#k)"/>)svg"},
    {"ViewportWithOwnMaskInPattern",
     R"svg(<mask id="n" maskUnits="userSpaceOnUse" x="-20" y="-20" width="90" height="90">
             <rect x="-20" y="-20" width="90" height="90" fill="white"/></mask>
             <pattern id="p" patternUnits="userSpaceOnUse"
             width="64" height="64">
             <svg x="10.125" y="9.125" width="30.75" height="30.75"
             mask="url(#n)">
             <rect x="-20" y="-20" width="90" height="90" fill="blue"/>
             <rect x="-20" y="-20" width="1" height="1" fill="blue"/></svg></pattern>
             <rect width="64" height="64" fill="url(#p)"/>)svg",
     R"svg(<mask id="n" maskUnits="userSpaceOnUse" x="-20" y="-20" width="90" height="90">
             <rect x="-20" y="-20" width="90" height="90" fill="white"/></mask>
             <pattern id="p" patternUnits="userSpaceOnUse"
             width="64" height="64">
             <g mask="url(#n)">
             <rect x="10.125" y="9.125" width="30.75" height="30.75" fill="blue"/></g></pattern>
             <rect width="64" height="64" fill="url(#p)"/>)svg"},
    {"ViewportWithOwnMaskInMarker",
     R"svg(<mask id="n" maskUnits="userSpaceOnUse" x="-20" y="-20" width="90" height="90">
             <rect x="-20" y="-20" width="90" height="90" fill="white"/></mask>
             <marker id="m" markerUnits="userSpaceOnUse"
             markerWidth="64" markerHeight="64">
             <svg x="10.25" y="9.5" width="30.5" height="30.25"
             mask="url(#n)">
             <rect x="-20" y="-20" width="90" height="90" fill="blue"/>
             <rect x="-20" y="-20" width="1" height="1" fill="blue"/></svg></marker>
             <path d="M0 0H1" fill="none" marker-start="url(#m)"/>)svg",
     R"svg(<mask id="n" maskUnits="userSpaceOnUse" x="-20" y="-20" width="90" height="90">
             <rect x="-20" y="-20" width="90" height="90" fill="white"/></mask>
             <marker id="m" markerUnits="userSpaceOnUse"
             markerWidth="64" markerHeight="64">
             <g mask="url(#n)">
             <rect x="10.25" y="9.5" width="30.5" height="30.25" fill="blue"/></g></marker>
             <path d="M0 0H1" fill="none" marker-start="url(#m)"/>)svg"},
    {"ViewportWithOwnMaskInMask",
     R"svg(<mask id="n" maskUnits="userSpaceOnUse" x="-20" y="-20" width="90" height="90">
             <rect x="-20" y="-20" width="90" height="90" fill="white"/></mask>
             <mask id="k" maskUnits="userSpaceOnUse" x="0" y="0" width="64" height="64">
             <svg x="10.25" y="9.5" width="30.5" height="30.25"
             mask="url(#n)">
             <rect x="-20" y="-20" width="90" height="90" fill="white"/>
             <rect x="-20" y="-20" width="1" height="1" fill="white"/></svg></mask>
             <rect width="64" height="64" fill="blue" mask="url(#k)"/>)svg",
     R"svg(<mask id="n" maskUnits="userSpaceOnUse" x="-20" y="-20" width="90" height="90">
             <rect x="-20" y="-20" width="90" height="90" fill="white"/></mask>
             <mask id="k" maskUnits="userSpaceOnUse" x="0" y="0" width="64" height="64">
             <g mask="url(#n)">
             <rect x="10.25" y="9.5" width="30.5" height="30.25" fill="white"/></g></mask>
             <rect width="64" height="64" fill="blue" mask="url(#k)"/>)svg"},
    {"ViewportWithOwnFilterInPattern",
     R"svg(<filter id="f" filterUnits="userSpaceOnUse" x="-20" y="-20" width="90" height="90">
             <feOffset/></filter>
             <pattern id="p" patternUnits="userSpaceOnUse"
             width="64" height="64">
             <svg x="10.125" y="9.125" width="30.75" height="30.75"
             filter="url(#f)">
             <rect x="-20" y="-20" width="90" height="90" fill="blue"/>
             <rect x="-20" y="-20" width="1" height="1" fill="blue"/></svg></pattern>
             <rect width="64" height="64" fill="url(#p)"/>)svg",
     R"svg(<filter id="f" filterUnits="userSpaceOnUse" x="-20" y="-20" width="90" height="90">
             <feOffset/></filter>
             <pattern id="p" patternUnits="userSpaceOnUse"
             width="64" height="64">
             <g filter="url(#f)">
             <rect x="10.125" y="9.125" width="30.75" height="30.75" fill="blue"/></g></pattern>
             <rect width="64" height="64" fill="url(#p)"/>)svg"},
    {"ViewportWithOwnFilterInMarker",
     R"svg(<filter id="f" filterUnits="userSpaceOnUse" x="-20" y="-20" width="90" height="90">
             <feOffset/></filter>
             <marker id="m" markerUnits="userSpaceOnUse"
             markerWidth="64" markerHeight="64">
             <svg x="10.25" y="9.5" width="30.5" height="30.25"
             filter="url(#f)">
             <rect x="-20" y="-20" width="90" height="90" fill="blue"/>
             <rect x="-20" y="-20" width="1" height="1" fill="blue"/></svg></marker>
             <path d="M0 0H1" fill="none" marker-start="url(#m)"/>)svg",
     R"svg(<filter id="f" filterUnits="userSpaceOnUse" x="-20" y="-20" width="90" height="90">
             <feOffset/></filter>
             <marker id="m" markerUnits="userSpaceOnUse"
             markerWidth="64" markerHeight="64">
             <g filter="url(#f)">
             <rect x="10.25" y="9.5" width="30.5" height="30.25" fill="blue"/></g></marker>
             <path d="M0 0H1" fill="none" marker-start="url(#m)"/>)svg"},
    {"ViewportWithOwnFilterInMask",
     R"svg(<filter id="f" filterUnits="userSpaceOnUse" x="-20" y="-20" width="90" height="90">
             <feOffset/></filter>
             <mask id="k" maskUnits="userSpaceOnUse" x="0" y="0" width="64" height="64">
             <svg x="10.25" y="9.5" width="30.5" height="30.25"
             filter="url(#f)">
             <rect x="-20" y="-20" width="90" height="90" fill="white"/>
             <rect x="-20" y="-20" width="1" height="1" fill="white"/></svg></mask>
             <rect width="64" height="64" fill="blue" mask="url(#k)"/>)svg",
     R"svg(<filter id="f" filterUnits="userSpaceOnUse" x="-20" y="-20" width="90" height="90">
             <feOffset/></filter>
             <mask id="k" maskUnits="userSpaceOnUse" x="0" y="0" width="64" height="64">
             <g filter="url(#f)">
             <rect x="10.25" y="9.5" width="30.5" height="30.25" fill="white"/></g></mask>
             <rect width="64" height="64" fill="blue" mask="url(#k)"/>)svg"},
    {"ViewportWithOwnOpacity",
     R"svg(<svg x="10.25" y="9.5" width="30.5" height="30.25"
             opacity="0.5">
             <rect x="-20" y="-20" width="90" height="90" fill="blue"/>
             <rect x="-20" y="-20" width="1" height="1" fill="blue"/></svg>)svg",
     R"svg(<g opacity="0.5">
             <rect x="10.25" y="9.5" width="30.5" height="30.25" fill="blue"/></g>)svg"},
    {"ViewportWithOwnMask",
     R"svg(<mask id="n" maskUnits="userSpaceOnUse" x="-20" y="-20" width="90" height="90">
             <rect x="-20" y="-20" width="90" height="90" fill="white"/></mask>
             <svg x="10.25" y="9.5" width="30.5" height="30.25"
             mask="url(#n)">
             <rect x="-20" y="-20" width="90" height="90" fill="blue"/>
             <rect x="-20" y="-20" width="1" height="1" fill="blue"/></svg>)svg",
     R"svg(<mask id="n" maskUnits="userSpaceOnUse" x="-20" y="-20" width="90" height="90">
             <rect x="-20" y="-20" width="90" height="90" fill="white"/></mask>
             <g mask="url(#n)">
             <rect x="10.25" y="9.5" width="30.5" height="30.25" fill="blue"/></g>)svg"},
    {"ViewportWithOwnFilter",
     R"svg(<filter id="f" filterUnits="userSpaceOnUse" x="-20" y="-20" width="90" height="90">
             <feOffset/></filter>
             <svg x="10.25" y="9.5" width="30.5" height="30.25"
             filter="url(#f)">
             <rect x="-20" y="-20" width="90" height="90" fill="blue"/>
             <rect x="-20" y="-20" width="1" height="1" fill="blue"/></svg>)svg",
     R"svg(<filter id="f" filterUnits="userSpaceOnUse" x="-20" y="-20" width="90" height="90">
             <feOffset/></filter>
             <g filter="url(#f)">
             <rect x="10.25" y="9.5" width="30.5" height="30.25" fill="blue"/></g>)svg"},
    {"ClipPathOnTheEdgesOfTheShape",
     R"svg(<clipPath id="c"><rect x="10.25" y="9.5" width="30.5" height="30.25"/></clipPath>
             <rect x="10.25" y="9.5" width="30.5" height="30.25" fill="blue"
             clip-path="url(#c)"/>)svg",
     R"svg(<rect x="10.25" y="9.5" width="30.5" height="30.25" fill="blue"/>)svg"},
    {"ClipPathInsideTheShape",
     R"svg(<clipPath id="c"><rect x="10.25" y="9.5" width="30.5" height="30.25"/></clipPath>
             <rect width="64" height="64" fill="blue" clip-path="url(#c)"/>)svg",
     R"svg(<rect x="10.25" y="9.5" width="30.5" height="30.25" fill="blue"/>)svg"},
    {"ClipPathFromAPath",
     R"svg(<clipPath id="c"><path d="M10.25 39.75 V9.5 H40.75 V39.75"/></clipPath>
             <rect width="64" height="64" fill="blue" clip-path="url(#c)"/>)svg",
     R"svg(<rect x="10.25" y="9.5" width="30.5" height="30.25" fill="blue"/>)svg"},
    {"ClipPathInBoundingBoxUnits",
     R"svg(<clipPath id="c" clipPathUnits="objectBoundingBox">
             <rect x="0.25" y="0.25" width="0.5" height="0.5"/></clipPath>
             <rect x="3" y="4" width="50" height="50" fill="blue" clip-path="url(#c)"/>)svg",
     R"svg(<rect x="15.5" y="16.5" width="25" height="25" fill="blue"/>)svg"},
    {"ClipPathWithTransforms",
     R"svg(<clipPath id="c" transform="translate(5 5)"><rect transform="scale(0.5)"
             x="10.5" y="9" width="61" height="60.5"/></clipPath>
             <rect width="64" height="64" fill="blue" clip-path="url(#c)"/>)svg",
     R"svg(<rect x="10.25" y="9.5" width="30.5" height="30.25" fill="blue"/>)svg"},
    {"ClipPathWithAMirroredChild",
     R"svg(<clipPath id="c"><rect transform="matrix(-1 0 0 1 51 0)"
             x="10.25" y="9.5" width="30.5" height="30.25"/></clipPath>
             <rect x="10.25" y="9.5" width="30.5" height="30.25" fill="blue"
             clip-path="url(#c)"/>)svg",
     R"svg(<rect x="10.25" y="9.5" width="30.5" height="30.25" fill="blue"/>)svg"},
    {"ClipPathWithAUsedChild",
     R"svg(<defs><rect id="r" x="5.25" y="6.5" width="30.5" height="30.25"/></defs>
             <clipPath id="c"><use href="#r" x="5" y="3"/></clipPath>
             <rect x="10.25" y="9.5" width="30.5" height="30.25" fill="blue"
             clip-path="url(#c)"/>)svg",
     R"svg(<rect x="10.25" y="9.5" width="30.5" height="30.25" fill="blue"/>)svg"},
    {"ClipPathWithAnUnfilledChild",
     R"svg(<clipPath id="c"><rect x="10.25" y="9.5" width="30.5" height="30.25"
             fill="none" stroke="red" stroke-width="9"/></clipPath>
             <rect width="64" height="64" fill="blue" clip-path="url(#c)"/>)svg",
     R"svg(<rect x="10.25" y="9.5" width="30.5" height="30.25" fill="blue"/>)svg"},
    {"ClipPathWithAHiddenChild",
     R"svg(<clipPath id="c"><rect width="30" height="30" visibility="hidden"/></clipPath>
             <rect width="64" height="64" fill="blue" clip-path="url(#c)"/>)svg",
     R"svg(<g/>)svg", /*isBlank=*/true},
    {"ClipPathWithoutWidth",
     R"svg(<clipPath id="c"><rect x="10.25" y="9.5" width="0" height="30"/></clipPath>
             <rect width="64" height="64" fill="blue" clip-path="url(#c)"/>)svg",
     R"svg(<g/>)svg", /*isBlank=*/true},
    {"ClipPathWithoutArea",
     R"svg(<clipPath id="c"><path d="M10.25 9.5 H40 V9.5 H10.25 Z"/></clipPath>
             <rect width="64" height="64" fill="blue" clip-path="url(#c)"/>)svg",
     R"svg(<g/>)svg", /*isBlank=*/true},
    {"StackedClipPaths",
     R"svg(<clipPath id="a"><rect x="5.5" y="5.5" width="30" height="30"/></clipPath>
             <clipPath id="c"><rect x="15.75" y="15.5" width="40" height="40"/></clipPath>
             <g clip-path="url(#a)">
             <rect width="64" height="64" fill="blue" clip-path="url(#c)"/></g>)svg",
     R"svg(<rect x="15.75" y="15.5" width="19.75" height="20" fill="blue"/>)svg"},
    {"ClipPathInsideAnOverflowClip",
     R"svg(<clipPath id="c"><rect x="10.25" y="10" width="40" height="40"/></clipPath>
             <svg x="5.5" y="5.5" width="30" height="30">
             <rect width="64" height="64" fill="blue" clip-path="url(#c)"/></svg>)svg",
     R"svg(<rect x="15.75" y="15.5" width="19.75" height="20" fill="blue"/>)svg"},
    {"StackedClipPathsSharedEdgeCountsOnce",
     R"svg(<clipPath id="a"><rect x="10.25" y="9.5" width="30.5" height="30.25"/></clipPath>
             <clipPath id="c"><rect x="10.25" y="9.5" width="40" height="30.25"/></clipPath>
             <g clip-path="url(#a)">
             <rect width="64" height="64" fill="blue" clip-path="url(#c)"/></g>)svg",
     R"svg(<rect x="10.25" y="9.5" width="30.5" height="30.25" fill="blue"/>)svg"},
    {"ClipPathOnTheEdgesOfAnOverflowClip",
     R"svg(<clipPath id="c"><rect width="30.5" height="30.25"/></clipPath>
             <svg x="10.25" y="9.5" width="30.5" height="30.25">
             <rect width="64" height="64" fill="blue" clip-path="url(#c)"/></svg>)svg",
     R"svg(<rect x="10.25" y="9.5" width="30.5" height="30.25" fill="blue"/>)svg"},
    // A mask multiplies, and so does a clip over a masked layer whose content ends on its edges.
    {"ClipPathOnTheSidesOfMaskedContent",
     R"svg(<mask id="m" maskUnits="userSpaceOnUse" x="-9" y="-9" width="90" height="90">
             <rect x="-9" y="-9" width="90" height="90" fill="white"/></mask>
             <clipPath id="c"><rect x="10.25" y="9.5" width="30.5" height="30.25"/></clipPath>
             <g clip-path="url(#c)"><g mask="url(#m)">
             <rect x="10.25" y="-9" width="30.5" height="90" fill="blue"/></g></g>)svg",
     R"svg(<mask id="m" maskUnits="userSpaceOnUse" x="-9" y="-9" width="90" height="90">
             <rect x="10.25" y="9.5" width="30.5" height="30.25" fill="white"/></mask>
             <g mask="url(#m)">
             <rect x="10.25" y="-9" width="30.5" height="90" fill="blue"/></g>)svg"},
    {"ClipPathOnALayer",
     R"svg(<clipPath id="c"><rect x="10.25" y="9.5" width="30.5" height="30.25"/></clipPath>
             <g clip-path="url(#c)" opacity="0.5"><rect width="64" height="64" fill="blue"/>
             <rect width="1" height="1" fill="blue"/></g>)svg",
     R"svg(<g opacity="0.5">
             <rect x="10.25" y="9.5" width="30.5" height="30.25" fill="blue"/></g>)svg"},
    {"ClipPathAroundALayer",
     R"svg(<clipPath id="c"><rect x="10.25" y="9.5" width="30.5" height="30.25"/></clipPath>
             <g clip-path="url(#c)"><g opacity="0.5"><rect width="64" height="64" fill="blue"/>
             <rect width="1" height="1" fill="blue"/></g></g>)svg",
     R"svg(<g opacity="0.5">
             <rect x="10.25" y="9.5" width="30.5" height="30.25" fill="blue"/></g>)svg"},
    {"RasterImage",
     R"svg(<image x="10.25" y="9.25" width="30.5" height="30.5" preserveAspectRatio="none"
             href="data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAIAAAACCAIAAAD91JpzAAAAD0lEQVR4
             2mNgYPgPRmAKABf2A/3HkIu0AAAAAElFTkSuQmCC"/>)svg",
     R"svg(<rect x="10.25" y="9.25" width="30.5" height="30.5" fill="blue"/>)svg"},
    {"HalfTransparentMaskInsideNestedSvg",
     R"svg(<mask id="m" maskUnits="userSpaceOnUse" x="-20" y="-20" width="90" height="90">
             <rect x="-20" y="-20" width="90" height="90" fill="white" opacity="0.5"/></mask>
             <svg x="10.5" y="8" width="20" height="20">
             <g mask="url(#m)"><rect x="-20" y="-20" width="90" height="90" fill="blue"/></g>
             </svg>)svg",
     R"svg(<rect x="10.5" y="8" width="20" height="20" fill="blue" opacity="0.5"/>)svg"},
    {"HalfTransparentMaskInsideClipPath",
     R"svg(<defs><clipPath id="c"><rect x="10.5" y="8" width="20" height="20"/></clipPath>
             <mask id="m" maskUnits="userSpaceOnUse" x="-20" y="-20" width="90" height="90">
             <rect x="-20" y="-20" width="90" height="90" fill="white" opacity="0.5"/></mask>
             </defs><g clip-path="url(#c)"><g mask="url(#m)">
             <rect x="-20" y="-20" width="90" height="90" fill="blue"/></g></g>)svg",
     R"svg(<rect x="10.5" y="8" width="20" height="20" fill="blue" opacity="0.5"/>)svg"},
};

TEST(FractionalClipTinySkia, HalfTransparentMaskAndSharedClipEdgeMatchReference) {
  constexpr ClipScene kTinySkiaMaskScenes[] = {
      {"HalfTransparentMaskInsideNestedSvg",
       R"svg(<mask id="m" maskUnits="userSpaceOnUse" x="-20" y="-20" width="90" height="90">
               <rect x="-20" y="-20" width="90" height="90" fill="white" opacity="0.5"/></mask>
               <svg x="10.5" y="8" width="20" height="20">
               <g mask="url(#m)"><rect x="-20" y="-20" width="90" height="90" fill="blue"/></g>
               </svg>)svg",
       R"svg(<rect x="10.5" y="8" width="20" height="20" fill="blue" opacity="0.5"/>)svg"},
      {"HalfTransparentMaskInsideClipPath",
       R"svg(<defs><clipPath id="c"><rect x="10.5" y="8" width="20" height="20"/></clipPath>
               <mask id="m" maskUnits="userSpaceOnUse" x="-20" y="-20" width="90" height="90">
               <rect x="-20" y="-20" width="90" height="90" fill="white" opacity="0.5"/></mask>
               </defs><g clip-path="url(#c)"><g mask="url(#m)">
               <rect x="-20" y="-20" width="90" height="90" fill="blue"/></g></g>)svg",
       R"svg(<rect x="10.5" y="8" width="20" height="20" fill="blue" opacity="0.5"/>)svg"},
      {"OpaqueMaskSharedEdgeWithClip",
       R"svg(<mask id="m" maskUnits="userSpaceOnUse" x="0" y="0" width="20" height="20">
               <rect x="-20" y="-20" width="90" height="90" fill="white"/></mask>
               <svg x="10.5" y="8" width="20" height="20">
               <g mask="url(#m)"><rect x="-20" y="-20" width="90" height="90" fill="blue"/></g>
               </svg>)svg",
       R"svg(<rect x="10.5" y="8" width="20" height="20" fill="blue"/>)svg"},
      {"OpaqueMaskArtworkSharedEdgeWithMaskRegion",
       R"svg(<mask id="m" maskUnits="userSpaceOnUse" x="10.5" y="8" width="20" height="20">
               <rect x="10.5" y="8" width="20" height="20" fill="white"/></mask>
               <g mask="url(#m)"><rect x="-20" y="-20" width="90" height="90" fill="blue"/></g>)svg",
       R"svg(<rect x="10.5" y="8" width="20" height="20" fill="blue"/>)svg"},
      {"OpaqueMaskArtworkSharedEdgeWithMaskRegionInsideOuterSvg",
       R"svg(<mask id="m" maskUnits="userSpaceOnUse" x="10.5" y="8" width="20" height="20">
               <rect x="10.5" y="8" width="20" height="20" fill="white"/></mask>
               <svg x="0" y="0" width="64" height="64">
               <g mask="url(#m)"><rect x="-20" y="-20" width="90" height="90" fill="blue"/></g>
               </svg>)svg",
       R"svg(<rect x="10.5" y="8" width="20" height="20" fill="blue"/>)svg"},
  };

  for (const ClipScene& scene : kTinySkiaMaskScenes) {
    editor::tests::CompareBitmapToBitmap(Render(scene.clipped, RendererBackend::TinySkia),
                                         Render(scene.reference, RendererBackend::TinySkia),
                                         std::string("tinyskia_mask_") + std::string(scene.name),
                                         editor::tests::PixelmatchIdentityParams());
  }
}

/// Checks that \p reference has something in it, or nothing if \p isBlank.
void ExpectDrawn(const RendererBitmap& reference, bool isBlank = false) {
  if (isBlank) {
    EXPECT_THAT(reference.pixels, testing::Each(testing::Eq(0))) << "The reference is not blank";
  } else {
    EXPECT_THAT(reference.pixels, testing::Contains(testing::Gt(0))) << "The reference is blank";
  }
}

// TinySkia draws the shape, since Geode does not cover the corner pixels of a shape by their area.
TEST_P(FractionalClip, GeodeMatchesTheSameShapeWithoutAClip) {
  const ClipScene& scene = GetParam();
  const RendererBitmap expected = Render(scene.reference, RendererBackend::TinySkia);
  ExpectDrawn(expected, scene.isBlank);
  editor::tests::CompareBitmapToBitmap(Render(scene.clipped, RendererBackend::Geode), expected,
                                       std::string("clip_reference_") + std::string(scene.name),
                                       editor::tests::PixelmatchIdentityParams());
}

TEST_P(FractionalClip, GeodeMatchesTinySkia) {
  const ClipScene& scene = GetParam();
  const RendererBitmap expected = Render(scene.clipped, RendererBackend::TinySkia);
  ExpectDrawn(expected, scene.isBlank);
  editor::tests::CompareBitmapToBitmap(Render(scene.clipped, RendererBackend::Geode), expected,
                                       std::string("clip_backends_") + std::string(scene.name),
                                       editor::tests::PixelmatchIdentityParams());
}

// TinySkia takes the smaller of a mask and a clip, so it is no reference where their edges meet.
TEST(FractionalClipCoverage, ClipPathOnTheSidesOfTheMaskShapeMultiplies) {
  if (!IsRendererBackendAvailable(RendererBackend::Geode)) {
    GTEST_SKIP() << "Requires the Geode backend";
  }
  constexpr std::string_view kClipped =
      R"svg(<mask id="m" maskUnits="userSpaceOnUse" x="-9" y="-9" width="90" height="90">
             <rect x="10.25" y="-9" width="30.5" height="90" fill="white"/></mask>
             <clipPath id="c"><rect x="10.25" y="9.5" width="30.5" height="30.25"/></clipPath>
             <g clip-path="url(#c)"><g mask="url(#m)">
             <rect width="64" height="64" fill="blue"/></g></g>)svg";
  constexpr std::string_view kReference =
      R"svg(<mask id="m" maskUnits="userSpaceOnUse" x="-9" y="-9" width="90" height="90">
             <rect x="10.25" y="-9" width="30.5" height="90" fill="white"/></mask>
             <g mask="url(#m)">
             <rect x="10.25" y="9.5" width="30.5" height="30.25" fill="blue"/></g>)svg";
  const RendererBitmap expected = Render(kReference, RendererBackend::TinySkia);
  ExpectDrawn(expected);
  editor::tests::CompareBitmapToBitmap(Render(kClipped, RendererBackend::Geode), expected,
                                       "clip_path_on_mask_shape",
                                       editor::tests::PixelmatchIdentityParams());
}

/// Content that is drawn as a textured rectangle, in a clip that is turned or skewed against the
/// pixel grid. The clips have slopes and corners that binary fractions hold exactly, so both
/// renderers round the same area. All views refer to string literals.
struct TurnedClipScene {
  std::string_view name;
  std::string_view body;
  /// The same picture without a clip inside another clip or a mask, where TinySkia keeps the
  /// smaller of the two coverages. Empty if \ref body has no such pair.
  std::string_view reference;

  friend void PrintTo(const TurnedClipScene& scene, std::ostream* os) { *os << scene.name; }
};

constexpr TurnedClipScene kTurnedClipScenes[] = {
    {"Image",
     R"svg(<g transform="matrix(1 0.5 -0.5 1 20 4)"><svg width="30.5" height="28">
             <image x="-20" y="-20" width="90" height="90" preserveAspectRatio="none"
             href="data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAIAAAACCAIAAAD91JpzAAAAD0lEQVR4
             2mNgYPgPRmAKABf2A/3HkIu0AAAAAElFTkSuQmCC"/></svg></g>)svg"},
    {"ImageInSkewedClip",
     R"svg(<g transform="matrix(1 0 0.5 1 8 8)"><svg width="30.5" height="28">
             <image x="-20" y="-20" width="90" height="90" preserveAspectRatio="none"
             href="data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAIAAAACCAIAAAD91JpzAAAAD0lEQVR4
             2mNgYPgPRmAKABf2A/3HkIu0AAAAAElFTkSuQmCC"/></svg></g>)svg"},
    {"ImageOnALayer",
     R"svg(<g transform="matrix(1 0.5 -0.5 1 20 4)"><svg width="30.5" height="28">
             <g opacity="0.5">
             <image x="-20" y="-20" width="90" height="90" preserveAspectRatio="none"
             href="data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAIAAAACCAIAAAD91JpzAAAAD0lEQVR4
             2mNgYPgPRmAKABf2A/3HkIu0AAAAAElFTkSuQmCC"/>
             <rect x="9" y="9" width="1" height="1" fill="blue"/></g></svg></g>)svg"},
    {"BlendLayer",
     R"svg(<rect width="64" height="64" fill="yellow"/>
             <g transform="matrix(1 0.5 -0.5 1 20 4)"><svg width="30.5" height="28">
             <g style="mix-blend-mode: multiply">
             <image x="-20" y="-20" width="90" height="90" preserveAspectRatio="none"
             href="data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAIAAAACCAIAAAD91JpzAAAAD0lEQVR4
             2mNgYPgPRmAKABf2A/3HkIu0AAAAAElFTkSuQmCC"/></g></svg></g>)svg"},
    {"FilterReachingOutsideTheClip",
     R"svg(<filter id="f" filterUnits="userSpaceOnUse" x="-20" y="-20" width="90"
             height="90"><feFlood flood-color="blue"/></filter>
             <g transform="matrix(1 0.5 -0.5 1 20 4)"><svg width="30.5" height="28">
             <g filter="url(#f)"><rect width="9" height="9"/></g></svg></g>)svg"},
    {"Mask",
     R"svg(<mask id="n" maskUnits="userSpaceOnUse" x="-20" y="-20" width="90" height="90">
             <rect x="-20" y="-20" width="90" height="90" fill="white"/></mask>
             <g transform="matrix(1 0.5 -0.5 1 20 4)"><svg width="30.5" height="28">
             <g mask="url(#n)"><rect x="-20" y="-20" width="90" height="90" fill="blue"/></g>
             </svg></g>)svg"},
    {"ImageInTwoClips",
     R"svg(<svg x="9.25" y="6.5" width="40.5" height="22.25">
             <g transform="matrix(1 0.5 -0.5 1 20 4)"><svg width="30.5" height="28">
             <image x="-20" y="-20" width="90" height="90" preserveAspectRatio="none"
             href="data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAIAAAACCAIAAAD91JpzAAAAD0lEQVR4
             2mNgYPgPRmAKABf2A/3HkIu0AAAAAElFTkSuQmCC"/></svg></g></svg>)svg",
     R"svg(<path d="M29.25 10.5 L49.75 20.75 V28.75 H20.125 Z" fill="blue"/>)svg"},
    {"ImageInTurnedClipInsideAClipPath",
     R"svg(<clipPath id="c"><rect x="9.25" y="6.5" width="40.5" height="22.25"/></clipPath>
             <g clip-path="url(#c)">
             <g transform="matrix(1 0.5 -0.5 1 29.25 10.5)"><svg width="30.5" height="28">
             <image x="-20" y="-20" width="90" height="90" preserveAspectRatio="none"
             href="data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAIAAAACCAIAAAD91JpzAAAAD0lEQVR4
             2mNgYPgPRmAKABf2A/3HkIu0AAAAAElFTkSuQmCC"/></svg></g></g>)svg",
     R"svg(<path d="M29.25 10.5 L49.75 20.75 V28.75 H20.125 Z" fill="blue"/>)svg"},
    {"ImageInTwoClipsWithTheSameTurn",
     R"svg(<g transform="matrix(1 0.5 -0.5 1 20 4)"><svg width="30.5" height="28">
             <svg x="6" y="-5" width="40" height="20.5">
             <image x="-20" y="-20" width="90" height="90" preserveAspectRatio="none"
             href="data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAIAAAACCAIAAAD91JpzAAAAD0lEQVR4
             2mNgYPgPRmAKABf2A/3HkIu0AAAAAElFTkSuQmCC"/></svg></svg></g>)svg",
     R"svg(<rect transform="matrix(1 0.5 -0.5 1 20 4)" x="6" width="24.5" height="15.5"
             fill="blue"/>)svg"},
    {"ImageInTwoClipsOnTheSameEdges",
     R"svg(<g transform="matrix(1 0.5 -0.5 1 20 4)"><svg width="30.5" height="28">
             <svg width="30.5" height="28">
             <image x="-20" y="-20" width="90" height="90" preserveAspectRatio="none"
             href="data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAIAAAACCAIAAAD91JpzAAAAD0lEQVR4
             2mNgYPgPRmAKABf2A/3HkIu0AAAAAElFTkSuQmCC"/></svg></svg></g>)svg",
     R"svg(<rect transform="matrix(1 0.5 -0.5 1 20 4)" width="30.5" height="28"
             fill="blue"/>)svg"},
    {"MaskOnTheClippedElement",
     R"svg(<mask id="n" maskUnits="userSpaceOnUse" x="-20" y="-20" width="90" height="90">
             <rect x="-20" y="-20" width="90" height="90" fill="white" opacity="0.5"/></mask>
             <g transform="matrix(1 0.5 -0.5 1 20 4)"><svg width="30.5" height="28" mask="url(#n)">
             <image x="-20" y="-20" width="90" height="90" preserveAspectRatio="none"
             href="data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAIAAAACCAIAAAD91JpzAAAAD0lEQVR4
             2mNgYPgPRmAKABf2A/3HkIu0AAAAAElFTkSuQmCC"/></svg></g>)svg",
     R"svg(<g transform="matrix(1 0.5 -0.5 1 20 4)" opacity="0.5"><svg width="30.5" height="28">
             <image x="-20" y="-20" width="90" height="90" preserveAspectRatio="none"
             href="data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAIAAAACCAIAAAD91JpzAAAAD0lEQVR4
             2mNgYPgPRmAKABf2A/3HkIu0AAAAAElFTkSuQmCC"/></svg></g>)svg"},
    {"MaskAroundAndInsideTheClip",
     R"svg(<mask id="n" maskUnits="userSpaceOnUse" x="-20" y="-20" width="90" height="90">
             <rect x="-20" y="-20" width="90" height="90" fill="white" opacity="0.5"/></mask>
             <g transform="matrix(1 0.5 -0.5 1 20 4)" mask="url(#n)"><svg width="30.5" height="28">
             <g mask="url(#n)"><rect x="-20" y="-20" width="90" height="90" fill="blue"/></g>
             </svg></g>)svg",
     R"svg(<g transform="matrix(1 0.5 -0.5 1 20 4)" opacity="0.25"><svg width="30.5" height="28">
             <image x="-20" y="-20" width="90" height="90" preserveAspectRatio="none"
             href="data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAIAAAACCAIAAAD91JpzAAAAD0lEQVR4
             2mNgYPgPRmAKABf2A/3HkIu0AAAAAElFTkSuQmCC"/></svg></g>)svg"},
};

class TurnedClip : public testing::TestWithParam<TurnedClipScene> {};

TEST_P(TurnedClip, GeodeCoversTheAreaInsideTheClip) {
  if (!IsRendererBackendAvailable(RendererBackend::Geode)) {
    GTEST_SKIP() << "Requires the Geode backend";
  }
  const TurnedClipScene& scene = GetParam();
  const std::string_view reference = scene.reference.empty() ? scene.body : scene.reference;
  const RendererBitmap expected = Render(reference, RendererBackend::TinySkia);
  ExpectDrawn(expected);
  editor::tests::CompareBitmapToBitmap(Render(scene.body, RendererBackend::Geode), expected,
                                       "turned_clip_" + std::string(scene.name),
                                       editor::tests::PixelmatchIdentityParams());
}

INSTANTIATE_TEST_SUITE_P(Scenes, TurnedClip, testing::ValuesIn(kTurnedClipScenes),
                         [](const testing::TestParamInfo<TurnedClipScene>& info) {
                           return std::string(info.param.name);
                         });

INSTANTIATE_TEST_SUITE_P(Scenes, FractionalClip, testing::ValuesIn(kScenes), SceneName);

// ---------------------------------------------------------------------------
// Issue #3520: Turned and skewed overflow clips are antialiased on Geode
// ---------------------------------------------------------------------------

TEST(TurnedOverflowClipGeode, RotatedFiveDegreesFadesEdgePixels) {
  if (!IsRendererBackendAvailable(RendererBackend::Geode)) {
    GTEST_SKIP() << "Requires the Geode backend";
  }
  constexpr std::string_view kClipped =
      R"svg(<g transform="translate(10 10) rotate(5)">
              <svg width="30" height="30">
                <rect x="-20" y="-20" width="90" height="90" fill="blue"/>
              </svg>
            </g>)svg";
  const RendererBitmap geode = Render(kClipped, RendererBackend::Geode);
  const RendererBitmap tiny = Render(kClipped, RendererBackend::TinySkia);

  // Row 11 crosses the top rotated edge across multiple pixels; verify Geode fades smoothly
  // like TinySkia rather than emitting a 0/255 staircase.
  for (const int x : {9, 21, 23, 25, 26, 27, 29, 31, 32}) {
    const int tinyAlpha = PixelAlpha(tiny, x, 11);
    const int geodeAlpha = PixelAlpha(geode, x, 11);
    EXPECT_THAT(geodeAlpha, AllOf(Ge(tinyAlpha - 10), Le(tinyAlpha + 10)))
        << "at pixel (" << x << ", 11)";
  }
}

TEST(TurnedOverflowClipGeode, RotatedFortyFiveDegreesHalfPixels) {
  if (!IsRendererBackendAvailable(RendererBackend::Geode)) {
    GTEST_SKIP() << "Requires the Geode backend";
  }
  constexpr std::string_view kClipped =
      R"svg(<g transform="translate(32 4) rotate(45)">
              <svg width="30" height="30">
                <rect x="-20" y="-20" width="90" height="90" fill="blue"/>
              </svg>
            </g>)svg";
  const RendererBitmap geode = Render(kClipped, RendererBackend::Geode);
  const RendererBitmap tiny = Render(kClipped, RendererBackend::TinySkia);

  for (const int x : {24, 39}) {
    const int tinyAlpha = PixelAlpha(tiny, x, 11);
    const int geodeAlpha = PixelAlpha(geode, x, 11);
    EXPECT_THAT(geodeAlpha, AllOf(Ge(tinyAlpha - 4), Le(tinyAlpha + 4)))
        << "at pixel (" << x << ", 11)";
  }
}

TEST(TurnedOverflowClipGeode, SkewedOverflowClipAntialiased) {
  if (!IsRendererBackendAvailable(RendererBackend::Geode)) {
    GTEST_SKIP() << "Requires the Geode backend";
  }
  constexpr std::string_view kClipped =
      R"svg(<g transform="translate(10 10) skewX(20)">
              <svg width="30" height="30">
                <rect x="-20" y="-20" width="90" height="90" fill="blue"/>
              </svg>
            </g>)svg";
  const RendererBitmap geode = Render(kClipped, RendererBackend::Geode);
  const RendererBitmap tiny = Render(kClipped, RendererBackend::TinySkia);

  int partialEdgePixels = 0;
  for (int y = 10; y < 40; ++y) {
    for (int x = 0; x < 64; ++x) {
      const int tinyAlpha = PixelAlpha(tiny, x, y);
      const int geodeAlpha = PixelAlpha(geode, x, y);
      if (tinyAlpha > 16 && tinyAlpha < 240) {
        ++partialEdgePixels;
        EXPECT_THAT(geodeAlpha, AllOf(Ge(tinyAlpha - 10), Le(tinyAlpha + 10)))
            << "at pixel (" << x << ", " << y << ")";
      }
    }
  }
  EXPECT_THAT(partialEdgePixels, Ge(10));
}

TEST(TurnedOverflowClipGeode, ContentEdgeOnClipEdgeCountedOnce) {
  if (!IsRendererBackendAvailable(RendererBackend::Geode)) {
    GTEST_SKIP() << "Requires the Geode backend";
  }
  constexpr std::string_view kClipped =
      R"svg(<g transform="translate(10 10) rotate(5)">
              <svg width="30" height="30">
                <rect width="30" height="30" fill="blue"/>
              </svg>
            </g>)svg";
  constexpr std::string_view kUnclipped =
      R"svg(<g transform="translate(10 10) rotate(5)">
              <rect width="30" height="30" fill="blue"/>
            </g>)svg";
  const RendererBitmap geodeClipped = Render(kClipped, RendererBackend::Geode);
  const RendererBitmap tinyUnclipped = Render(kUnclipped, RendererBackend::TinySkia);

  // If the shared edge were counted twice, ~50% pixels would drop from ~128 to ~64.
  for (const int x : {25, 26, 27}) {
    const int expectedAlpha = PixelAlpha(tinyUnclipped, x, 11);
    const int actualAlpha = PixelAlpha(geodeClipped, x, 11);
    EXPECT_THAT(actualAlpha, AllOf(Ge(expectedAlpha - 10), Le(expectedAlpha + 10)))
        << "at pixel (" << x << ", 11)";
  }
}

TEST(TurnedOverflowClipGeode, TwoStackedTurnedClipsAntialiased) {
  if (!IsRendererBackendAvailable(RendererBackend::Geode)) {
    GTEST_SKIP() << "Requires the Geode backend";
  }
  // Two stacked rotated clips whose intersection is a convex 4-gon (parallel-rotated inner clip)
  // and a second case whose intersection has > 4 edges (differently rotated inner clip).
  constexpr std::string_view kStackedParallel =
      R"svg(<g transform="translate(10 10) rotate(5)">
              <svg width="34" height="34">
                <svg x="4" y="4" width="26" height="26">
                  <rect x="-20" y="-20" width="90" height="90" fill="blue"/>
                </svg>
              </svg>
            </g>)svg";
  constexpr std::string_view kStackedCrossed =
      R"svg(<g transform="translate(10 10) rotate(10)">
              <svg width="34" height="34">
                <g transform="translate(17 17) rotate(35) translate(-15 -15)">
                  <svg width="30" height="30">
                    <rect x="-20" y="-20" width="90" height="90" fill="blue"/>
                  </svg>
                </g>
              </svg>
            </g>)svg";

  const auto expectAntialiasedEdges = [](std::string_view scene, int tolerance) {
    const RendererBitmap geode = Render(scene, RendererBackend::Geode);
    const RendererBitmap tiny = Render(scene, RendererBackend::TinySkia);
    int partialEdgePixels = 0;
    for (int y = 0; y < 64; ++y) {
      for (int x = 0; x < 64; ++x) {
        const int tinyAlpha = PixelAlpha(tiny, x, y);
        const int geodeAlpha = PixelAlpha(geode, x, y);
        if (tinyAlpha > 20 && tinyAlpha < 235) {
          ++partialEdgePixels;
          EXPECT_THAT(geodeAlpha, AllOf(Ge(tinyAlpha - tolerance), Le(tinyAlpha + tolerance)))
              << "at pixel (" << x << ", " << y << ")";
        }
      }
    }
    EXPECT_THAT(partialEdgePixels, Ge(10));
  };
  expectAntialiasedEdges(kStackedParallel, 10);
  // Two differently rotated clips overflow 4 edges into the Slug clip mask, which matches
  // TinySkia's exact polygon area within Slug's dual-ray tolerance.
  expectAntialiasedEdges(kStackedCrossed, 24);
}

// ---------------------------------------------------------------------------
// Issue #3522: Axis-aligned rectangle corner pixels match exact area on Geode
// ---------------------------------------------------------------------------

TEST(RectCornerCoverageGeode, AllFourCornersAndBelowHalfCornerMatchArea) {
  if (!IsRendererBackendAvailable(RendererBackend::Geode)) {
    GTEST_SKIP() << "Requires the Geode backend";
  }

  constexpr std::string_view kAllFourCorners =
      R"svg(<rect x="10.25" y="9.5" width="30.5" height="30.25" fill="blue"/>)svg";
  const RendererBitmap geodeFour = Render(kAllFourCorners, RendererBackend::Geode);
  const RendererBitmap tinyFour = Render(kAllFourCorners, RendererBackend::TinySkia);
  EXPECT_THAT(PixelAlpha(geodeFour, 10, 9), Eq(96));
  EXPECT_THAT(PixelAlpha(geodeFour, 40, 9), Eq(96));
  EXPECT_THAT(PixelAlpha(geodeFour, 10, 39), Eq(143));
  EXPECT_THAT(PixelAlpha(geodeFour, 40, 39), Eq(143));
  editor::tests::CompareBitmapToBitmap(geodeFour, tinyFour, "rect_corners_all_four",
                                       editor::tests::PixelmatchIdentityParams());

  constexpr std::string_view kBelowHalfCorner =
      R"svg(<rect x="10" y="10" width="30.5" height="30.25" fill="blue"/>)svg";
  const RendererBitmap geodeBelowHalf = Render(kBelowHalfCorner, RendererBackend::Geode);
  const RendererBitmap tinyBelowHalf = Render(kBelowHalfCorner, RendererBackend::TinySkia);
  EXPECT_THAT(PixelAlpha(geodeBelowHalf, 40, 40), Eq(32));
  editor::tests::CompareBitmapToBitmap(geodeBelowHalf, tinyBelowHalf, "rect_corner_below_half",
                                       editor::tests::PixelmatchIdentityParams());

  constexpr std::string_view kRectangularClipPath =
      R"svg(<defs>
              <clipPath id="c">
                <rect x="10.25" y="9.5" width="30.5" height="30.25"/>
              </clipPath>
            </defs>
            <rect x="0" y="0" width="64" height="64" fill="blue" clip-path="url(#c)"/>)svg";
  const RendererBitmap geodeClipPath = Render(kRectangularClipPath, RendererBackend::Geode);
  const RendererBitmap tinyClipPath = Render(kRectangularClipPath, RendererBackend::TinySkia);
  EXPECT_THAT(PixelAlpha(geodeClipPath, 10, 9), Eq(96));
  EXPECT_THAT(PixelAlpha(geodeClipPath, 40, 9), Eq(96));
  EXPECT_THAT(PixelAlpha(geodeClipPath, 10, 39), Eq(143));
  EXPECT_THAT(PixelAlpha(geodeClipPath, 40, 39), Eq(143));
  editor::tests::CompareBitmapToBitmap(geodeClipPath, tinyClipPath, "rect_clip_path_corners",
                                       editor::tests::PixelmatchIdentityParams());

  constexpr std::string_view kGradientRect =
      R"svg(<defs>
              <linearGradient id="g">
                <stop stop-color="blue"/>
                <stop offset="1" stop-color="blue"/>
              </linearGradient>
            </defs>
            <rect x="10.25" y="9.5" width="30.5" height="30.25" fill="url(#g)"/>)svg";
  editor::tests::CompareBitmapToBitmap(Render(kGradientRect, RendererBackend::Geode),
                                       Render(kGradientRect, RendererBackend::TinySkia),
                                       "rect_gradient_corners",
                                       editor::tests::PixelmatchIdentityParams());
}

// ---------------------------------------------------------------------------
// Issue #3524: Images cover edge pixels past pixel centers on both renderers
// ---------------------------------------------------------------------------

void ExpectFractionalImageEdgesMatchArea(RendererBackend backend, std::string_view tag) {
  const std::string imageSvg =
      std::string(R"svg(<image x="10.75" y="9.75" width="29.5" height="29.5" )svg") +
      R"svg(preserveAspectRatio="none" href=")svg" + std::string(kBlue2x2PngDataUri) +
      R"svg("/>)svg";
  constexpr std::string_view kRectRef =
      R"svg(<rect x="10.75" y="9.75" width="29.5" height="29.5" fill="blue"/>)svg";

  const RendererBitmap actual = Render(imageSvg, backend);
  const RendererBitmap reference = Render(kRectRef, RendererBackend::TinySkia);
  EXPECT_THAT(PixelAlpha(actual, 10, 20), Eq(64));
  EXPECT_THAT(PixelAlpha(actual, 20, 9), Eq(64));
  EXPECT_THAT(PixelAlpha(actual, 40, 20), Eq(64));
  EXPECT_THAT(PixelAlpha(actual, 20, 39), Eq(64));
  EXPECT_THAT(PixelAlpha(actual, 10, 9), Eq(16));
  editor::tests::CompareBitmapToBitmap(actual, reference,
                                       std::string("image_edges_past_center_") + std::string(tag),
                                       editor::tests::PixelmatchIdentityParams());

  // Image smaller than its viewport due to preserveAspectRatio: a 2x2 square image inside a
  // 40x29.5 viewport with xMidYMid meet occupies x=[15.25, 44.75], y=[10.75, 40.25] (width 29.5).
  const std::string smallerThanViewportSvg =
      std::string(R"svg(<image x="10" y="10.75" width="40" height="29.5" )svg") +
      R"svg(preserveAspectRatio="xMidYMid meet" href=")svg" + std::string(kBlue2x2PngDataUri) +
      R"svg("/>)svg";
  constexpr std::string_view kSmallerRef =
      R"svg(<rect x="15.25" y="10.75" width="29.5" height="29.5" fill="blue"/>)svg";
  editor::tests::CompareBitmapToBitmap(
      Render(smallerThanViewportSvg, backend), Render(kSmallerRef, RendererBackend::TinySkia),
      std::string("image_smaller_than_viewport_") + std::string(tag),
      editor::tests::PixelmatchIdentityParams());

  // Whole-pixel images placed edge to edge must match a single solid rect with no seam.
  const std::string adjacentWholePixelSvg =
      std::string(
          R"svg(<image x="10" y="10" width="20" height="20" preserveAspectRatio="none" )svg") +
      R"svg(href=")svg" + std::string(kBlue2x2PngDataUri) + R"svg("/>)svg" +
      R"svg(<image x="30" y="10" width="20" height="20" preserveAspectRatio="none" href=")svg" +
      std::string(kBlue2x2PngDataUri) + R"svg("/>)svg";
  constexpr std::string_view kAdjacentRef =
      R"svg(<rect x="10" y="10" width="40" height="20" fill="blue"/>)svg";
  editor::tests::CompareBitmapToBitmap(
      Render(adjacentWholePixelSvg, backend), Render(kAdjacentRef, RendererBackend::TinySkia),
      std::string("image_whole_pixels_no_seam_") + std::string(tag),
      editor::tests::PixelmatchIdentityParams());
}

TEST(FractionalImageEdges, TinySkiaMatchesArea) {
  ExpectFractionalImageEdgesMatchArea(RendererBackend::TinySkia, "tinyskia");
}

TEST(FractionalImageEdges, GeodeMatchesArea) {
  if (!IsRendererBackendAvailable(RendererBackend::Geode)) {
    GTEST_SKIP() << "Requires the Geode backend";
  }
  ExpectFractionalImageEdgesMatchArea(RendererBackend::Geode, "geode");
}

}  // namespace
}  // namespace donner::svg
