#pragma once
/// @file

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <ostream>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "donner/base/EcsRegistry.h"  // For EntityHandle
#include "donner/base/FillRule.h"
#include "donner/base/ParseResult.h"
#include "donner/base/ParseWarningSink.h"
#include "donner/base/SmallVector.h"
#include "donner/css/Color.h"
#include "donner/css/Declaration.h"
#include "donner/svg/components/filter/FilterEffect.h"
#include "donner/svg/core/BaselineShift.h"
#include "donner/svg/core/ClipRect.h"
#include "donner/svg/core/ClipRule.h"
#include "donner/svg/core/ColorInterpolation.h"
#include "donner/svg/core/ColorInterpolationFilters.h"
#include "donner/svg/core/ColorRendering.h"
#include "donner/svg/core/Cursor.h"
#include "donner/svg/core/Direction.h"
#include "donner/svg/core/Display.h"
#include "donner/svg/core/DominantBaseline.h"
#include "donner/svg/core/FontKerning.h"
#include "donner/svg/core/FontStretch.h"
#include "donner/svg/core/FontStyle.h"
#include "donner/svg/core/FontSynthesisSmallCaps.h"
#include "donner/svg/core/FontSynthesisStyle.h"
#include "donner/svg/core/FontVariant.h"
#include "donner/svg/core/FontVariationSettings.h"
#include "donner/svg/core/ImageRendering.h"
#include "donner/svg/core/Isolation.h"
#include "donner/svg/core/LineHeight.h"
#include "donner/svg/core/MaskType.h"
#include "donner/svg/core/MixBlendMode.h"
#include "donner/svg/core/Overflow.h"
#include "donner/svg/core/OverflowWrap.h"
#include "donner/svg/core/PaintOrder.h"
#include "donner/svg/core/PointerEvents.h"
#include "donner/svg/core/ShapeRendering.h"
#include "donner/svg/core/Stroke.h"
#include "donner/svg/core/SupportedColorSchemes.h"
#include "donner/svg/core/TextAnchor.h"
#include "donner/svg/core/TextDecoration.h"
#include "donner/svg/core/TextOrientation.h"
#include "donner/svg/core/TextRendering.h"
#include "donner/svg/core/TextTransform.h"
#include "donner/svg/core/TransformBox.h"
#include "donner/svg/core/TransformOrigin.h"
#include "donner/svg/core/UnicodeBidi.h"
#include "donner/svg/core/VectorEffect.h"
#include "donner/svg/core/Visibility.h"
#include "donner/svg/core/WhiteSpace.h"
#include "donner/svg/core/WritingMode.h"
#include "donner/svg/properties/ClipPath.h"
#include "donner/svg/properties/MaskLayers.h"
#include "donner/svg/properties/PaintServer.h"
#include "donner/svg/properties/Property.h"
#include "donner/svg/properties/PropertyParsing.h"  // IWYU pragma: keep, used for parser::UnparsedProperty

namespace donner::svg {

namespace details {

/**
 * Helper function used by \ref as_mutable to convert a tuple of const-refs to mutable-refs, given a
 * tuple and index sequence for each element.
 *
 * @tparam T Tuple type.
 * @tparam I Index sequence type.
 * @param tuple Tuple to convert.
 */
template <typename T, std::size_t... I>
auto tuple_remove_const(T tuple, std::index_sequence<I...>) {
  using TupleType = std::remove_reference_t<T>;

  // Using const_cast to transform each tuple element from 'const T&' to 'T&'
  return std::forward_as_tuple(
      // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast)
      (const_cast<
          std::remove_const_t<std::remove_reference_t<std::tuple_element_t<I, TupleType>>>&>(
          std::get<I>(tuple)))...);
}

/**
 * Converts a tuple containing const-refs to mutable-refs, e.g. `std::tuple<const T&...>` to
 * `std::tuple<T&...>`.
 *
 * @tparam Args Types of the tuple elements.
 * @param tuple Tuple to convert.
 */
template <typename... Args>
auto as_mutable(const std::tuple<Args...>& tuple) {
  auto result = tuple_remove_const(tuple, std::index_sequence_for<Args...>{});
  static_assert(!std::is_const_v<std::remove_reference_t<decltype(std::get<0>(result))>>,
                "Expected non-const reference");
  return result;
}

/**
 * Whole \ref PropertyRegistry copies and moves made on the calling thread: every copy or move
 * construction and assignment, each of which writes every property. Counts only grow; the style
 * system reports the difference across a cascade.
 */
std::uint64_t PropertyRegistryCopyCount();

/// Empty base of \ref PropertyRegistry that counts its copies and moves in
/// \ref PropertyRegistryCopyCount.
class PropertyRegistryCopyCounter {
public:
  /// Constructs without counting.
  PropertyRegistryCopyCounter() = default;
  /// Counts one copy.
  PropertyRegistryCopyCounter(const PropertyRegistryCopyCounter&) noexcept;
  /// Counts one move.
  PropertyRegistryCopyCounter(PropertyRegistryCopyCounter&&) noexcept;
  /// Counts one copy.
  PropertyRegistryCopyCounter& operator=(const PropertyRegistryCopyCounter&) noexcept;
  /// Counts one move.
  PropertyRegistryCopyCounter& operator=(PropertyRegistryCopyCounter&&) noexcept;
  ~PropertyRegistryCopyCounter() = default;
};

}  // namespace details

/**
 * Holds CSS properties for a single element. This class stores common properties which may be
 * applied to any element, plus \ref unparsedProperties which contains element-specific properties
 * which are applied if the element matches.
 *
 * For \ref unparsedProperties, presentation attributes specified in CSS such as `transform` will be
 * stored here until they can be applied to the element.
 *
 * # Supported properties
 *
 * | Property | Member | Default |
 * |----------|--------|---------|
 * | `color` | \ref color | `black` |
 * | `color-scheme` | \ref colorScheme | `normal` |
 * | `background-color` | \ref backgroundColor | `transparent` |
 * | `flood-color` | \ref floodColor | `black` |
 * | `stop-color` | \ref stopColor | `black` |
 * | `lighting-color` | \ref lightingColor | `white` |
 * | `display` | \ref display | `inline` |
 * | `opacity` | \ref opacity | `1.0` |
 * | `visibility` | \ref visibility | `visible` |
 * | `overflow`   | \ref overflow | `visible` |
 * | `transform-box` | \ref transformBox | `view-box` |
 * | `transform-origin` | \ref transformOrigin | `50% 50%` |
 * | `fill` | \ref fill | `black` |
 * | `fill-rule` | \ref fillRule | `nonzero` |
 * | `fill-opacity` | \ref fillOpacity | `1.0` |
 * | `stroke` | \ref stroke | `none` |
 * | `stroke-opacity` | \ref strokeOpacity | `1.0` |
 * | `stroke-width` | \ref strokeWidth | `1.0` |
 * | `stroke-linecap` | \ref strokeLinecap | `butt` |
 * | `stroke-linejoin` | \ref strokeLinejoin | `miter` |
 * | `stroke-miterlimit` | \ref strokeMiterlimit | `4.0` |
 * | `stroke-dasharray` | \ref strokeDasharray | `none` |
 * | `stroke-dashoffset` | \ref strokeDashoffset | `0` |
 * | `path-length` | \ref pathLength | `none` |
 * | `clip` | \ref clip | `auto` |
 * | `clip-path` | \ref clipPath | `none` |
 * | `clip-rule` | \ref clipRule | `nonzero` |
 * | `mask` | \ref mask | `none` |
 * | `mask-type` | \ref maskType | `luminance` |
 * | `pointer-events` | \ref pointerEvents | `auto` |
 * | `cursor` | \ref cursor | `auto` |
 * | `marker-start` | \ref markerStart | `none` |
 * | `marker-mid` | \ref markerMid | `none` |
 * | `marker-end` | \ref markerEnd | `none` |
 * | `font-family` | \ref fontFamily | `serif` |
 * | `font-size` | \ref fontSize | `16px` |
 * | `text-transform` | \ref textTransform | `none` |
 * | `overflow-wrap` (`word-wrap` alias) | \ref overflowWrap | `normal` |
 * | `font-synthesis-small-caps` | \ref fontSynthesisSmallCaps | `auto` |
 * | `font-synthesis-style` | \ref fontSynthesisStyle | `auto` |
 * | `white-space` | \ref whiteSpace (also sets \ref whiteSpaceCollapse) | `normal` |
 * | `white-space-collapse` | \ref whiteSpaceCollapse | `collapse` |
 * | `direction` | \ref direction | `ltr` |
 * | `unicode-bidi` | \ref unicodeBidi | `normal` |
 * | `text-anchor` | \ref textAnchor | `start` |
 * | `text-decoration` | shorthand for the four longhands below | `none` |
 * | `text-decoration-line` | \ref textDecoration | `none` |
 * | `text-decoration-style` | \ref textDecorationStyle | `solid` |
 * | `text-decoration-color` | \ref textDecorationColor | (declaring element's fill) |
 * | `text-decoration-thickness` | \ref textDecorationThickness | `auto` |
 * | `text-underline-offset` | \ref textUnderlineOffset | `auto` |
 * | `text-underline-position` | \ref textUnderlinePosition | `auto` |
 * | `text-shadow` | \ref textShadow | `none` |
 * | `text-emphasis` | shorthand for `text-emphasis-style` and `text-emphasis-color` | `none` |
 * | `text-emphasis-style` | \ref textEmphasisStyle | `none` |
 * | `text-emphasis-color` | \ref textEmphasisColor | `currentcolor` |
 * | `text-emphasis-position` | \ref textEmphasisPosition | `over right` |
 * | `dominant-baseline` | \ref dominantBaseline | `auto` |
 * | `vertical-align` | shorthand for the two longhands below | `baseline` |
 * | `alignment-baseline` | \ref alignmentBaseline | `baseline` |
 * | `baseline-shift` | \ref baselineShift | `0` |
 * | `inline-size` | \ref inlineSize | `auto` |
 * | `text-indent` | \ref textIndent | `0px` |
 * | `color-rendering` | \ref colorRendering | `auto` |
 * | `shape-rendering` | \ref shapeRendering | `auto` |
 * | `text-rendering` | \ref textRendering | `auto` |
 */
class PropertyRegistry : private details::PropertyRegistryCopyCounter {
public:
  /// `color` property, which stores the context color of the element. For painting shapes, use \ref
  /// stroke or \ref fill instead.
  Property<css::Color, PropertyCascade::Inherit> color{
      "color", []() -> std::optional<css::Color> { return css::Color(css::RGBA(0, 0, 0, 0xFF)); }};

  /// Non-inherited CSS canvas background on the document root.
  Property<css::Color> backgroundColor{"background-color", []() -> std::optional<css::Color> {
                                         return css::Color(css::RGBA(0, 0, 0, 0));
                                       }};

  /// `flood-color` property, used by filter floods and drop shadows. Only explicit inheritance
  /// propagates this color from an ancestor.
  Property<css::Color> floodColor{"flood-color", []() -> std::optional<css::Color> {
                                    return css::Color(css::RGBA(0, 0, 0, 255));
                                  }};

  /// `stop-color` property, used by gradient stops. Only explicit inheritance propagates this
  /// color from an ancestor.
  Property<css::Color> stopColor{"stop-color", []() -> std::optional<css::Color> {
                                   return css::Color(css::RGBA(0, 0, 0, 255));
                                 }};

  /// Light-source color for diffuse and specular lighting. Only explicit inheritance propagates it.
  Property<css::Color> lightingColor{"lighting-color", []() -> std::optional<css::Color> {
                                       return css::Color(css::RGBA::RGB(255, 255, 255));
                                     }};

  /// `display` property, which determines how the element is rendered. Set to \ref Display::None to
  /// hide the element.
  Property<Display> display{"display", []() -> std::optional<Display> { return Display::Inline; }};

  /// `opacity` property, which determines the opacity of the element. A value of 0.0 will make the
  /// element invisible.
  Property<double> opacity{"opacity", []() -> std::optional<double> { return 1.0; }};

  /// `visibility` property, which determines whether the element is visible. Set to \ref
  /// Visibility::Hidden to hide the element. Compared to \ref display with \ref Display::None,
  /// hiding the element will not remove it from the document, so it will still contribute to
  /// bounding boxes.
  Property<Visibility, PropertyCascade::Inherit> visibility{
      "visibility", []() -> std::optional<Visibility> { return Visibility::Visible; }};

  /// `overflow` property, which determines how content that overflows the element's box is handled.
  /// Defaults to `visible`.
  Property<Overflow> overflow{"overflow",
                              []() -> std::optional<Overflow> { return Overflow::Visible; }};

  /// `transform-box` property, which defines the reference box for `transform` and
  /// `transform-origin`.
  Property<TransformBox> transformBox{
      "transform-box", []() -> std::optional<TransformBox> { return TransformBox::ViewBox; }};

  /// `transform-origin` property, which sets the origin for transformations.
  Property<TransformOrigin> transformOrigin{
      "transform-origin", []() -> std::optional<TransformOrigin> {
        return TransformOrigin{Lengthd(50, Lengthd::Unit::Percent),
                               Lengthd(50, Lengthd::Unit::Percent)};
      }};

  //
  // Fill
  //

  /// `fill` property, which determines the color of the element's interior. Defaults to black.
  Property<PaintServer, PropertyCascade::PaintInherit> fill{
      "fill", []() -> std::optional<PaintServer> {
        return PaintServer::Solid(css::Color(css::RGBA::RGB(0, 0, 0)));
      }};

  /// `fill-rule` property, which determines how the interior of the element is filled in the case
  /// of overlapping shapes. Defaults to \ref FillRule::NonZero.
  Property<FillRule, PropertyCascade::Inherit> fillRule{
      "fill-rule", []() -> std::optional<FillRule> { return FillRule::NonZero; }};

  /// `fill-opacity` property, which determines the opacity of the element's interior. Defaults
  /// to 1.0. A value of 0.0 will make the interior invisible.
  Property<double, PropertyCascade::Inherit> fillOpacity{
      "fill-opacity", []() -> std::optional<double> { return 1.0; }};

  //
  // Stroke
  //

  /// `stroke` property, which determines the color of the element's outline stroke. Defaults to
  /// none.
  Property<PaintServer, PropertyCascade::PaintInherit> stroke{
      "stroke", []() -> std::optional<PaintServer> { return PaintServer::None(); }};

  /// `stroke-opacity` property, which determines the opacity of the element's outline stroke.
  /// Defaults to 1.0. A value of 0.0 will make the outline invisible.
  Property<double, PropertyCascade::Inherit> strokeOpacity{
      "stroke-opacity", []() -> std::optional<double> { return 1.0; }};

  /// `stroke-width` property, which determines the width of the element's outline stroke. Defaults
  /// to 1.0.
  Property<Lengthd, PropertyCascade::Inherit> strokeWidth{
      "stroke-width", []() -> std::optional<Lengthd> { return Lengthd(1, Lengthd::Unit::None); }};

  /// `stroke-linecap` property, which determines the shape of the element's outline stroke at the
  /// ends of the path. Defaults to \ref StrokeLinecap::Butt.
  Property<StrokeLinecap, PropertyCascade::Inherit> strokeLinecap{
      "stroke-linecap", []() -> std::optional<StrokeLinecap> { return StrokeLinecap::Butt; }};

  /// `stroke-linejoin` property, which determines the shape of the element's outline stroke in
  /// between line segments. Defaults to \ref StrokeLinejoin::Miter.
  Property<StrokeLinejoin, PropertyCascade::Inherit> strokeLinejoin{
      "stroke-linejoin", []() -> std::optional<StrokeLinejoin> { return StrokeLinejoin::Miter; }};

  /// `path-length` property, which calibrates non-percentage distances along a geometry element's
  /// path (`none` when unset, or a non-negative length).
  Property<Lengthd, PropertyCascade::None> pathLength{
      "path-length", []() -> std::optional<Lengthd> { return std::nullopt; }};

  /// `stroke-miterlimit` property, which determines the limit of the ratio of the miter length to
  /// the stroke width. Defaults to 4.0.
  Property<double, PropertyCascade::Inherit> strokeMiterlimit{
      "stroke-miterlimit", []() -> std::optional<double> { return 4.0; }};

  /// `stroke-dasharray` property, which determines the pattern of dashes and gaps used to stroke
  /// paths.
  Property<StrokeDasharray, PropertyCascade::Inherit> strokeDasharray{
      "stroke-dasharray", []() -> std::optional<StrokeDasharray> { return std::nullopt; }};

  /// `stroke-dashoffset` property, which determines the distance into the dash pattern to start the
  /// stroke.
  Property<Lengthd, PropertyCascade::Inherit> strokeDashoffset{
      "stroke-dashoffset",
      []() -> std::optional<Lengthd> { return Lengthd(0, Lengthd::Unit::None); }};

  /// `vector-effect` property, which modifies how the element is affected by coordinate system
  /// transformations. Not inherited per spec. Defaults to \ref VectorEffect::None. Only
  /// \ref VectorEffect::NonScalingStroke is honored during rendering; the at-risk SVG 2 CR values
  /// (`non-scaling-size`, `non-rotation`, `fixed-position`) are deliberately excluded and pinned
  /// to render identically to `none`.
  Property<VectorEffect> vectorEffect{
      "vector-effect", []() -> std::optional<VectorEffect> { return VectorEffect::None; }};

  //
  // Clipping and masking
  //

  /// Deprecated CSS `clip` property (`auto | rect(...)`). Not inherited. Defaults to `auto`.
  Property<ClipRect, PropertyCascade::None> clip{
      "clip", []() -> std::optional<ClipRect> { return ClipRect{}; }};

  /// `clip-path` property, which determines the shape of the element's clipping region. Defaults to
  /// none.
  Property<ClipPath, PropertyCascade::None> clipPath{
      "clip-path", []() -> std::optional<ClipPath> { return std::nullopt; }};
  /// Inheritance distance to the declaring ancestor of a deferred inset clip length.
  uint16_t clipPathAncestorHops = 0;

  /// `clip-rule` property, which determines how the interior of the element is filled in the case
  /// of overlapping shapes. Defaults to \ref ClipRule::NonZero.
  Property<ClipRule, PropertyCascade::Inherit> clipRule{
      "clip-rule", []() -> std::optional<ClipRule> { return ClipRule::NonZero; }};

  /// `mask-image` property, specifying one or more mask layer sources. Defaults to `none`.
  Property<std::vector<MaskImageSource>, PropertyCascade::None> maskImage{
      "mask-image", []() -> std::optional<std::vector<MaskImageSource>> { return std::nullopt; }};

  /// `mask-mode` property, selecting `match-source`, `luminance`, or `alpha` per layer.
  Property<std::vector<MaskMode>, PropertyCascade::None> maskMode{
      "mask-mode", []() -> std::optional<std::vector<MaskMode>> {
        return std::vector<MaskMode>{MaskMode::MatchSource};
      }};

  /// `mask-repeat` property, selecting tiling behavior per layer. Defaults to `repeat`.
  Property<std::vector<MaskRepeat>, PropertyCascade::None> maskRepeat{
      "mask-repeat", []() -> std::optional<std::vector<MaskRepeat>> {
        return std::vector<MaskRepeat>{MaskRepeat{}};
      }};

  /// `mask-position` property, positioning each mask image layer. Defaults to `0% 0%`.
  Property<std::vector<MaskPosition>, PropertyCascade::None> maskPosition{
      "mask-position", []() -> std::optional<std::vector<MaskPosition>> {
        return std::vector<MaskPosition>{MaskPosition{}};
      }};

  /// `mask-clip` property, selecting the mask painting area per layer. Defaults to `border-box`.
  Property<std::vector<MaskGeometryBox>, PropertyCascade::None> maskClip{
      "mask-clip", []() -> std::optional<std::vector<MaskGeometryBox>> {
        return std::vector<MaskGeometryBox>{MaskGeometryBox::BorderBox};
      }};

  /// `mask-origin` property, selecting the mask positioning area per layer. Defaults to
  /// `border-box`.
  Property<std::vector<MaskGeometryBox>, PropertyCascade::None> maskOrigin{
      "mask-origin", []() -> std::optional<std::vector<MaskGeometryBox>> {
        return std::vector<MaskGeometryBox>{MaskGeometryBox::BorderBox};
      }};

  /// `mask-size` property, sizing each mask image layer. Defaults to `auto`.
  Property<std::vector<MaskSize>, PropertyCascade::None> maskSize{
      "mask-size",
      []() -> std::optional<std::vector<MaskSize>> { return std::vector<MaskSize>{MaskSize{}}; }};

  /// `mask-composite` property, selecting the compositing operator per layer. Defaults to `add`.
  Property<std::vector<MaskComposite>, PropertyCascade::None> maskComposite{
      "mask-composite", []() -> std::optional<std::vector<MaskComposite>> {
        return std::vector<MaskComposite>{MaskComposite::Add};
      }};

  /// True when `mask-image` specifies at least one non-`none` mask layer.
  [[nodiscard]] bool hasMaskLayers() const {
    const auto* images = maskImage.getStoredValue();
    if (!images || images->empty()) {
      return false;
    }
    for (const MaskImageSource& src : *images) {
      if (!src.isNone()) {
        return true;
      }
    }
    return false;
  }

  /// `mask-type` property, which selects how rendered `<mask>` content becomes coverage.
  /// Defaults to luminance and is not inherited.
  Property<MaskType> maskType{"mask-type",
                              []() -> std::optional<MaskType> { return MaskType::Luminance; }};

  /// Inherited `color-interpolation` property. Defaults to sRGB; used by luminance masks.
  Property<ColorInterpolation, PropertyCascade::Inherit> colorInterpolation{
      "color-interpolation",
      []() -> std::optional<ColorInterpolation> { return ColorInterpolation::SRGB; }};

  //
  // Filter
  //

  /// `filter` property, which determines the filter effect(s) to apply to the element. Defaults to
  /// an empty list (no filter). Supports CSS filter function lists like `blur(5px) grayscale()`.
  Property<std::vector<FilterEffect>> filter{
      "filter",
      []() -> std::optional<std::vector<FilterEffect>> { return std::vector<FilterEffect>(); }};

  /// `color-interpolation-filters` property, which determines the color space for filter
  /// operations. Defaults to \ref ColorInterpolationFilters::LinearRGB. Inherited.
  Property<ColorInterpolationFilters, PropertyCascade::Inherit> colorInterpolationFilters{
      "color-interpolation-filters", []() -> std::optional<ColorInterpolationFilters> {
        return ColorInterpolationFilters::LinearRGB;
      }};

  //
  // Interaction
  //

  /// `pointer-events` property, which determines how the element responds to pointer events (such
  /// as clicks or hover). Defaults to \ref PointerEvents::Auto.
  Property<PointerEvents, PropertyCascade::Inherit> pointerEvents{
      "pointer-events", []() -> std::optional<PointerEvents> { return PointerEvents::Auto; }};

  /// `cursor` property, which defines the mouse cursor to display when hovering over the element.
  /// Defaults to an empty image list and \ref CursorType::Auto fallback. Inherited.
  Property<Cursor, PropertyCascade::Inherit> cursor{
      "cursor", []() -> std::optional<Cursor> { return Cursor{}; }};

  //
  // Markers
  //

  /// `marker-start` property, which determines the marker to be drawn at the start of the path.
  Property<Reference, PropertyCascade::Inherit> markerStart{
      "marker-start", []() -> std::optional<Reference> { return std::nullopt; }};

  /// `marker-mid` property, which determines the marker to be drawn at the middle of the path.
  Property<Reference, PropertyCascade::Inherit> markerMid{
      "marker-mid", []() -> std::optional<Reference> { return std::nullopt; }};

  /// `marker-end` property, which determines the marker to be drawn at the end of the path.
  Property<Reference, PropertyCascade::Inherit> markerEnd{
      "marker-end", []() -> std::optional<Reference> { return std::nullopt; }};

  /// `font-family` property, which determines the font family for text content. Inherited.
  Property<SmallVector<RcString, 1>, PropertyCascade::Inherit> fontFamily{
      "font-family", []() -> std::optional<SmallVector<RcString, 1>> {
        return SmallVector<RcString, 1>{RcString("serif")};
      }};

  /// `font-size` property, which determines the font size for text content. Inherited.
  /// Initial value is `medium`, which maps to the UA default font size (12px).
  Property<Lengthd, PropertyCascade::Inherit> fontSize{
      "font-size", []() -> std::optional<Lengthd> { return Lengthd(12, Lengthd::Unit::Px); }};

  /// `line-height` property, which determines line spacing and the `lh` / `rlh` font-relative
  /// length units. Inherited. Initial value is `normal`.
  Property<LineHeight, PropertyCascade::Inherit> lineHeight{
      "line-height", []() -> std::optional<LineHeight> { return LineHeight::Normal(); }};

  /// Sentinel value for the `bolder` relative keyword, resolved during cascade.
  static constexpr int kFontWeightBolder = -1;
  /// Sentinel value for the `lighter` relative keyword, resolved during cascade.
  static constexpr int kFontWeightLighter = -2;

  /// `font-weight` property, which determines the font weight (boldness) for text content.
  /// Inherited. Value is a numeric weight (100-900), where 400=normal and 700=bold.
  /// The relative keywords `bolder`/`lighter` are stored as sentinel values and resolved
  /// by \ref resolveFontWeight() during style cascade.
  Property<int, PropertyCascade::Inherit> fontWeight{"font-weight",
                                                     []() -> std::optional<int> { return 400; }};

  /// `font-style` property, which determines the style (normal/italic/oblique) for text content.
  /// Inherited. Defaults to \ref FontStyle::Normal.
  Property<FontStyleValue, PropertyCascade::Inherit> fontStyle{
      "font-style", []() -> std::optional<FontStyleValue> { return FontStyle::Normal; }};

  /// Sentinel value for the `narrower` relative keyword, resolved during cascade.
  static constexpr int kFontStretchNarrower = -1;
  /// Sentinel value for the `wider` relative keyword, resolved during cascade.
  static constexpr int kFontStretchWider = -2;

  /// `font-stretch` property, which determines the width (condensed/expanded) for text content.
  /// Inherited. Stored as the underlying integer of \ref FontStretch for sentinel support.
  /// Defaults to \ref FontStretch::Normal (5).
  Property<int, PropertyCascade::Inherit> fontStretch{
      "font-stretch", []() -> std::optional<int> { return static_cast<int>(FontStretch::Normal); }};

  /// Whether a variable face automatically selects its optical-size axis from used font size.
  Property<bool, PropertyCascade::Inherit> fontOpticalSizing{
      "font-optical-sizing", []() -> std::optional<bool> { return true; }};

  /// Low-level OpenType variation coordinates. Inherited. `normal` is an empty list.
  Property<FontVariationSettings, PropertyCascade::Inherit> fontVariationSettings{
      "font-variation-settings",
      []() -> std::optional<FontVariationSettings> { return FontVariationSettings{}; }};

  /// `font-variant` shorthand property (SVG 1.1 subset: normal | small-caps). `font-variant-caps`
  /// sets it too, because it is the only part of the shorthand that Donner supports.
  /// Inherited. Defaults to \ref FontVariant::Normal.
  Property<FontVariant, PropertyCascade::Inherit> fontVariant{
      "font-variant", []() -> std::optional<FontVariant> { return FontVariant::Normal; }};

  /// Inherited CSS small-caps synthesis policy; native features remain enabled.
  Property<FontSynthesisSmallCaps, PropertyCascade::Inherit> fontSynthesisSmallCaps{
      "font-synthesis-small-caps",
      []() -> std::optional<FontSynthesisSmallCaps> { return FontSynthesisSmallCaps::Auto; }};

  /// Inherited CSS permission to synthesize an oblique face; native faces remain enabled.
  Property<FontSynthesisStyle, PropertyCascade::Inherit> fontSynthesisStyle{
      "font-synthesis-style",
      []() -> std::optional<FontSynthesisStyle> { return FontSynthesisStyle::Auto; }};

  /// `font-kerning` property. Inherited. `auto` and `normal` enable kerning; `none` disables it.
  Property<FontKerning, PropertyCascade::Inherit> fontKerning{
      "font-kerning", []() -> std::optional<FontKerning> { return FontKerning::Auto; }};

  /// `font-size-adjust` property. Inherited. An empty value represents the initial `none` value.
  Property<std::optional<double>, PropertyCascade::Inherit> fontSizeAdjust{
      "font-size-adjust",
      []() -> std::optional<std::optional<double>> { return std::optional<double>(); }};

  /// Inherited emergency line-breaking policy; word-wrap is an alias of this property.
  Property<OverflowWrap, PropertyCascade::Inherit> overflowWrap{
      "overflow-wrap", []() -> std::optional<OverflowWrap> { return OverflowWrap::Normal; }};

  /// Supported inherited CSS text-transform operation; defaults to none.
  Property<TextTransform, PropertyCascade::Inherit> textTransform{
      "text-transform", []() -> std::optional<TextTransform> { return TextTransform::None; }};

  /// CSS white-space collapsing and wrapping policy, inherited by text descendants.
  Property<WhiteSpace, PropertyCascade::Inherit> whiteSpace{
      "white-space", []() -> std::optional<WhiteSpace> { return WhiteSpace::Normal; }};

  /// CSS Text 4 `white-space-collapse` longhand property. Inherited. Defaults to `collapse`.
  Property<WhiteSpaceCollapse, PropertyCascade::Inherit> whiteSpaceCollapse{
      "white-space-collapse",
      []() -> std::optional<WhiteSpaceCollapse> { return WhiteSpaceCollapse::Collapse; }};

  /// `direction` property, the base direction of text paragraphs and the edge `text-anchor`
  /// measures from. Inherited. Defaults to \ref Direction::Ltr.
  Property<Direction, PropertyCascade::Inherit> direction{
      "direction", []() -> std::optional<Direction> { return Direction::Ltr; }};

  /// `unicode-bidi` property, how this element's text takes part in bidirectional reordering.
  /// Not inherited. Defaults to \ref UnicodeBidi::Normal.
  Property<UnicodeBidi> unicodeBidi{
      "unicode-bidi", []() -> std::optional<UnicodeBidi> { return UnicodeBidi::Normal; }};

  /// `text-anchor` property, which determines the alignment of text relative to its anchor point.
  /// Inherited. Defaults to \ref TextAnchor::Start.
  Property<TextAnchor, PropertyCascade::Inherit> textAnchor{
      "text-anchor", []() -> std::optional<TextAnchor> { return TextAnchor::Start; }};

  /// `text-decoration-line`, which determines decoration lines drawn on text. The
  /// `text-decoration` shorthand also sets it, and the property keeps the shorthand's name.
  /// Not inherited. Defaults to \ref TextDecoration::None.
  Property<TextDecoration> textDecoration{
      "text-decoration", []() -> std::optional<TextDecoration> { return TextDecoration::None; }};

  /// `text-decoration-style` of decorations originating on this element; not inherited.
  Property<TextDecorationStyle> textDecorationStyle{
      "text-decoration-style", []() { return std::optional(TextDecorationStyle::Solid); }};

  /// `text-decoration-color` of decorations originating on this element; not inherited.
  ///
  /// SVG 2 (section 11.11) paints a decoration with the fill and stroke of the element that
  /// declares it. An unset value (the initial state) keeps that fill; an author-specified color,
  /// including `currentcolor`, replaces the decoration's fill paint and leaves its stroke as SVG 2
  /// defines it.
  Property<css::Color> textDecorationColor{
      "text-decoration-color", []() -> std::optional<css::Color> { return std::nullopt; }};

  /// CSS thickness of decorations originating on this element; not inherited.
  Property<TextDecorationThickness> textDecorationThickness{
      "text-decoration-thickness", []() { return std::optional(TextDecorationThickness{}); }};

  /// CSS `text-underline-offset` property. Inherited. Defaults to `auto`.
  Property<TextUnderlineOffset, PropertyCascade::Inherit> textUnderlineOffset{
      "text-underline-offset", []() { return std::optional(TextUnderlineOffset{}); }};

  /// CSS `text-underline-position` property. Inherited. Defaults to `auto`.
  Property<TextUnderlinePosition, PropertyCascade::Inherit> textUnderlinePosition{
      "text-underline-position", []() { return std::optional(TextUnderlinePosition::Auto); }};

  /// CSS `text-shadow` property. Inherited. Empty vector represents `none`.
  Property<std::vector<TextShadow>, PropertyCascade::Inherit> textShadow{
      "text-shadow",
      []() -> std::optional<std::vector<TextShadow>> { return std::vector<TextShadow>(); }};

  /// CSS `text-emphasis-style` property. Inherited. Defaults to `none`.
  Property<TextEmphasisStyle, PropertyCascade::Inherit> textEmphasisStyle{
      "text-emphasis-style", []() { return std::optional(TextEmphasisStyle{}); }};

  /// CSS `text-emphasis-color` property. Inherited. Unset resolves to `currentcolor`.
  Property<css::Color, PropertyCascade::Inherit> textEmphasisColor{
      "text-emphasis-color", []() -> std::optional<css::Color> { return std::nullopt; }};

  /// CSS `text-emphasis-position` property. Inherited. Defaults to `over right`.
  Property<TextEmphasisPosition, PropertyCascade::Inherit> textEmphasisPosition{
      "text-emphasis-position", []() { return std::optional(TextEmphasisPosition{}); }};

  /// `dominant-baseline` property, which determines the baseline alignment for text.
  /// Inherited (CSS Inline Layout 3). Defaults to \ref DominantBaseline::Auto.
  Property<DominantBaseline, PropertyCascade::Inherit> dominantBaseline{
      "dominant-baseline",
      []() -> std::optional<DominantBaseline> { return DominantBaseline::Auto; }};

  /// `letter-spacing` property, extra spacing between characters. Inherited.
  /// "normal" maps to 0. Defaults to 0 (normal).
  Property<Lengthd, PropertyCascade::Inherit> letterSpacing{
      "letter-spacing", []() -> std::optional<Lengthd> { return Lengthd(0, Lengthd::Unit::None); }};

  /// `word-spacing` property, extra spacing between words (U+0020 space characters). Inherited.
  /// "normal" maps to 0. Defaults to 0 (normal).
  Property<Lengthd, PropertyCascade::Inherit> wordSpacing{
      "word-spacing", []() -> std::optional<Lengthd> { return Lengthd(0, Lengthd::Unit::None); }};

  /// `baseline-shift` property. Shifts the dominant baseline of the element.
  /// Not inherited. Supports `baseline`, `sub`, `super`, `top`, `center`, `bottom`, lengths, and
  /// percentages. Positive = shift up (per CSS).
  Property<BaselineShift> baselineShift{
      "baseline-shift", []() -> std::optional<BaselineShift> { return BaselineShift(); }};

  /// `alignment-baseline` property. Specifies how an inline element aligns with its parent's
  /// baseline. Uses the same enum as dominant-baseline (`baseline` parses to
  /// \ref DominantBaseline::Auto - both defer to the dominant baseline). Not inherited.
  Property<DominantBaseline> alignmentBaseline{
      "alignment-baseline",
      []() -> std::optional<DominantBaseline> { return DominantBaseline::Auto; }};

  /// `writing-mode` property, controlling text flow direction. Inherited.
  Property<WritingMode, PropertyCascade::Inherit> writingMode{
      "writing-mode", []() -> std::optional<WritingMode> { return WritingMode::HorizontalTb; }};

  /// `text-orientation` property, controlling glyph orientation in vertical text. Inherited.
  Property<TextOrientation, PropertyCascade::Inherit> textOrientation{
      "text-orientation",
      []() -> std::optional<TextOrientation> { return TextOrientation::Mixed; }};

  /// `inline-size` property (SVG2). When set to a positive length on a `<text>` element it
  /// establishes an automatic wrapping area whose measure (extent in the inline axis) is the
  /// given length; text greedily wraps to that measure. Not inherited. The initial value `auto`,
  /// stored as `std::nullopt`, and the length zero both mean "no wrapping area" (the text behaves
  /// as ordinary single-line SVG text).
  ///
  /// Uses Donner's current per-line wrapping and text-anchor profile in horizontal and vertical
  /// writing modes.
  /// @see https://www.w3.org/TR/SVG2/text.html#InlineSizeProperty
  Property<Lengthd> inlineSize{"inline-size",
                               []() -> std::optional<Lengthd> { return std::nullopt; }};

  /// `mix-blend-mode` property. Controls how an element composites with its backdrop.
  /// Not inherited. Defaults to Normal (SourceOver).
  Property<MixBlendMode> mixBlendMode{
      "mix-blend-mode", []() -> std::optional<MixBlendMode> { return MixBlendMode::Normal; }};

  /// `isolation` property. Forces creation of a new stacking context.
  /// Not inherited. Defaults to Auto.
  Property<Isolation> isolation{"isolation",
                                []() -> std::optional<Isolation> { return Isolation::Auto; }};

  /// `image-rendering` property. Selects smooth, crisp, or two-stage pixelated sampling. Inherited.
  Property<ImageRendering, PropertyCascade::Inherit> imageRendering{
      "image-rendering", []() -> std::optional<ImageRendering> { return ImageRendering::Auto; }};

  /// `color-rendering` property. Hint about the speed and accuracy of color conversion. Inherited.
  Property<ColorRendering, PropertyCascade::Inherit> colorRendering{
      "color-rendering", []() -> std::optional<ColorRendering> { return ColorRendering::Auto; }};

  /// `shape-rendering` property. Selects whether shapes are antialiased. Inherited.
  Property<ShapeRendering, PropertyCascade::Inherit> shapeRendering{
      "shape-rendering", []() -> std::optional<ShapeRendering> { return ShapeRendering::Auto; }};

  /// `text-rendering` property. Hint about the speed and quality of text. Inherited.
  Property<TextRendering, PropertyCascade::Inherit> textRendering{
      "text-rendering", []() -> std::optional<TextRendering> { return TextRendering::Auto; }};

  /// `paint-order` property. Controls the order in which fill, stroke, and markers
  /// of a shape/text are painted. Inherited. Defaults to fill, stroke, markers.
  Property<PaintOrder, PropertyCascade::Inherit> paintOrder{
      "paint-order", []() -> std::optional<PaintOrder> { return PaintOrder{}; }};

  /// CSS `text-indent`: inherited first-line start margin in a fixed inline-size text area.
  /// Absolute lengths and em compute to pixels; percentages resolve against this text area's
  /// inline measure. `hanging`, `each-line` and other relative units are not supported.
  Property<Lengthd, PropertyCascade::Inherit> textIndent{
      "text-indent", []() -> std::optional<Lengthd> { return Lengthd(0, Lengthd::Unit::Px); }};

  /// `color-scheme` property. Selects the value of each system color, such as `CanvasText`, that
  /// the element declares. Inherited. It is not a presentation attribute.
  Property<SupportedColorSchemes, PropertyCascade::Inherit> colorScheme{
      "color-scheme",
      []() -> std::optional<SupportedColorSchemes> { return SupportedColorSchemes(); }};

  /// Inheritance distance to the declaring ancestor of `textIndent` (0 = declared locally).
  uint16_t textIndentAncestorHops = 0;

  /// Properties which don't have specific listings above, which are stored as raw css
  /// declarations.
  std::map<RcString, parser::UnparsedProperty> unparsedProperties;

  /// Constructor.
  PropertyRegistry();

  /// Destructor.
  ~PropertyRegistry();

  // Copy and move constructors.
  /// Copy constructor.
  PropertyRegistry(const PropertyRegistry&);
  /// Move constructor.
  PropertyRegistry(PropertyRegistry&&) noexcept;
  /// Copy assignment operator.
  PropertyRegistry& operator=(const PropertyRegistry&);
  /// Move assignment operator.
  PropertyRegistry& operator=(PropertyRegistry&&) noexcept;

  /**
   * Returns true if both registries hold identical properties: the same value, state and
   * specificity for every property, the same unparsed declarations, and the same inline
   * resource-color origins.
   *
   * @param other Registry to compare against.
   */
  bool operator==(const PropertyRegistry& other) const;

  /// Bounded process-local exact representation of local cascade inputs, or nullopt if oversize.
  [[nodiscard]] std::optional<std::string> localDeclarationKey() const;

  /// Compare stored values, source metadata and cascade priorities exactly, including large
  /// declarations that exceed the lookup key budget. Used by differential cascade checks.
  [[nodiscard]] bool exactlyEquals(const PropertyRegistry& other) const;

  /**
   * Return a tuple of all properties within the PropertyRegistry.
   *
   * To get the size of the tuple, use \ref numProperties().
   */
  auto allProperties() const {
    return std::forward_as_tuple(
        color, floodColor, stopColor, lightingColor, backgroundColor, display, opacity, visibility,
        overflow, transformBox, transformOrigin, fill, fillRule, fillOpacity, stroke, strokeOpacity,
        strokeWidth, strokeLinecap, strokeLinejoin, strokeMiterlimit, strokeDasharray,
        strokeDashoffset, pathLength, vectorEffect, clip, clipPath, clipRule, maskImage, maskMode,
        maskRepeat, maskPosition, maskClip, maskOrigin, maskSize, maskComposite, maskType,
        colorInterpolation, filter, colorInterpolationFilters, pointerEvents, cursor, markerStart,
        markerMid, markerEnd, fontFamily, fontSize, lineHeight, fontWeight, fontStyle, fontStretch,
        fontOpticalSizing, fontVariationSettings, fontVariant, fontSynthesisSmallCaps,
        fontSynthesisStyle, fontKerning, fontSizeAdjust, textTransform, overflowWrap, whiteSpace,
        whiteSpaceCollapse, direction, unicodeBidi, textAnchor, textDecoration, textDecorationStyle,
        textDecorationColor, textDecorationThickness, textUnderlineOffset, textUnderlinePosition,
        textShadow, textEmphasisStyle, textEmphasisColor, textEmphasisPosition, dominantBaseline,
        writingMode, textOrientation, inlineSize, letterSpacing, wordSpacing, baselineShift,
        alignmentBaseline, mixBlendMode, isolation, imageRendering, colorRendering, shapeRendering,
        textRendering, paintOrder, textIndent, colorScheme);
  }

  /**
   * Return a mutable tuple of all properties within the PropertyRegistry.
   *
   * @see allProperties()
   */
  auto allPropertiesMutable() { return details::as_mutable(allProperties()); }

  /**
   * Return true if the height of an inline box of text depends on a property: the ones that select
   * the face and its size, and `line-height`.
   *
   * @param property Address of a property member of this registry.
   */
  bool isInlineBoxHeightProperty(const void* property) const {
    return property == &fontFamily || property == &fontWeight || property == &fontStyle ||
           property == &fontStretch || property == &fontSize || property == &fontSizeAdjust ||
           property == &lineHeight;
  }

  /**
   * Return the size of the tuple returned by \ref allProperties().
   */
  static constexpr size_t numProperties() {
    // If this is at class scope, it fails with a compiler error: "function with deduced return type
    // cannot be used before it is defined".
    using PropertiesTuple =
        std::invoke_result_t<decltype(&PropertyRegistry::allProperties), PropertyRegistry>;
    return std::tuple_size_v<PropertiesTuple>;
  }

  /**
   * Resolve \p colorValue to RGBA for the element with these computed properties: `currentColor` is
   * the value of \ref color, and every other color is converted.
   *
   * Call it on computed style. `currentColor` on `color` itself computes to the inherited value
   * during the cascade; if it is still present here, it is the initial value, black.
   *
   * @param colorValue Color to resolve, such as the color of a solid paint. Opacity properties are
   *   not applied.
   */
  css::RGBA resolveColor(const css::Color& colorValue) const;

  /**
   * Return the number of properties set within the PropertyRegistry.
   */
  size_t numPropertiesSet() const;

  /**
   * Calls a compile time functor for each property in the registry.
   *
   * Example:
   * ```
   * auto properties = allProperties();
   * forEachProperty<0, numProperties()>([&properties](auto i) {
   *   auto& property = std::get<i>(properties);
   * }
   * ```
   *
   * @tparam Start Index of the current property to call.
   * @tparam End Total number of properties in the registry.
   * @tparam F Type of the functor object, with signature `void(std::integral_constant<size_t>)`.
   * @param f Functor instance.
   */
  template <size_t Start, size_t End, class F>
  static constexpr void forEachProperty(const F& f) {
    if constexpr (Start < End) {
      f(std::integral_constant<size_t, Start>{});
      forEachProperty<Start + 1, End>(f);
    }
  }

  /**
   * Resolve resource-color overlays and deferred diagnostics before computing inheritance.
   * Retained non-inline values preserve presentation-attribute fallbacks on inline replacement.
   *
   * @param warningSink Receives invalid color diagnostics.
   */
  void resolveElementColors(ParseWarningSink& warningSink);

  /**
   * Replace each system color, such as `CanvasText`, in the values of this element by its color in
   * \p scheme. A child inherits the color, not the name (CSS Color 4, section 15.5).
   *
   * @param scheme Used color scheme of the element.
   */
  void resolveSystemColors(css::ColorScheme scheme);

  /**
   * Inherit the value of each element in the stylesheet.
   *
   * @param parent PropertyRegistry from this element's direct parent, where properties will be
   *   inherited from.
   * @param options Options for how to inherit properties, which can be used to skip inheritance for
   *   a category of properties.
   */
  [[nodiscard]] PropertyRegistry inheritFrom(
      const PropertyRegistry& parent,
      PropertyInheritOptions options = PropertyInheritOptions::All) const;

  /**
   * Inherit the value of each property from \p parent in place, with the result of
   * \ref inheritFrom but without building a new registry.
   *
   * @param parent PropertyRegistry from this element's direct parent, where properties will be
   *   inherited from. Must not be this registry.
   * @param options Options for how to inherit properties, which can be used to skip inheritance for
   *   a category of properties.
   */
  void inherit(const PropertyRegistry& parent,
               PropertyInheritOptions options = PropertyInheritOptions::All);

  /// Dynamic bytes in inheritable complex property values that copying would retain.
  [[nodiscard]] std::size_t complexPropertyBytes() const;

  /**
   * Resolve font-size from relative units (em, %, ex) to absolute pixels. Must be called after CSS
   * cascade with the parent's computed font-size, since font-size percentages and em units resolve
   * against the parent (not the viewBox). Also canonicalizes text-indent absolute lengths and
   * computes local em lengths against this element's unadjusted computed font-size, before
   * that value can be inherited. Percentages retain their own-area dependency.
   *
   * @param parentFontSizePx The parent element's computed font-size in pixels. Use the renderer's
   *   initial 12px font-size for the root element.
   */
  void resolveFontSize(double parentFontSizePx, double rootFontSizePx = 12.0,
                       const Box2d& viewportBox = Box2d(), bool isRootElement = false,
                       std::optional<double> parentLineHeightPx = std::nullopt,
                       std::optional<double> rootLineHeightPx = std::nullopt,
                       bool rootVerticalWritingMode = false,
                       const FontMetrics* resolvedParentMetrics = nullptr,
                       bool resolveInheritedFontLengths = true);

  /// Compute font-relative decoration lengths before a descendant explicitly inherits them.
  /// @param rootFontSizePx Root computed font size for rem units.
  void resolveTextDecorationThickness(double rootFontSizePx = 16.0);

  /// Compute font-relative `text-underline-offset` lengths before inheritance.
  /// @param rootFontSizePx Root computed font size for rem units.
  void resolveTextUnderlineOffset(double rootFontSizePx = 16.0);

  /// Compute omitted `text-emphasis-style` shapes (`filled`/`open`) against writing mode before
  /// inheritance.
  /// @param verticalWritingMode Explicit writing-mode override, or nullopt to use this element's.
  void resolveTextEmphasisStyle(std::optional<bool> verticalWritingMode = std::nullopt);

  /// Compute font-relative `text-shadow` lengths before inheritance.
  /// @param rootFontSizePx Root computed font size for rem units.
  void resolveTextShadows(double rootFontSizePx = 16.0);

  /// Compute the `em` and `rem` parts of animated stroke and spacing lengths with the font size of
  /// this element, so that a child with another font size inherits the length and not its unit.
  /// Units that need the font itself, such as `ch`, are kept.
  /// Call after resolving this element's computed font size, before descendants inherit styles.
  /// @param rootFontSizePx Root element's computed font size in pixels.
  void resolveAnimatedFontSizeUnits(double rootFontSizePx);

  /// Resolve supported inset offsets to computed pixels while retaining percentages.
  /// Unrepresentable offsets keep an empty clipping region.
  /// Call after resolving this element's computed font size, before descendants inherit styles.
  /// @param rootFontSizePx Root element's computed font size in pixels.
  void resolveInsetClipLengths(double rootFontSizePx);

  /**
   * Resolve relative font-weight keywords (`bolder`/`lighter`) against the parent's
   * computed font-weight.
   *
   * @param parentFontWeight The parent element's computed font-weight (100-900). Use 400 for root.
   */
  void resolveFontWeight(int parentFontWeight);

  /**
   * Resolve relative font-stretch keywords (`narrower`/`wider`) against the parent's
   * computed font-stretch value.
   *
   * @param parentFontStretch The parent element's computed font-stretch (as int). Use
   *   static_cast<int>(FontStretch::Normal) for root.
   */
  void resolveFontStretch(int parentFontStretch);

  /**
   * Parse a single declaration, adding it to the property registry.
   *
   * A `width` or `height` without a unit is in pixels if \p specificity is that of a `style`
   * attribute. This is what Chrome and Safari do. In other CSS it is an error.
   *
   * @param declaration Declaration to parse.
   * @param specificity Specificity of the declaration.
   * @return Error if the declaration had errors parsing or the property is not supported.
   */
  std::optional<ParseDiagnostic> parseProperty(const css::Declaration& declaration,
                                               css::Specificity specificity);

  /// Whether this presentation attribute currently owns a pending substitution.
  [[nodiscard]] bool hasPendingPresentationVariable(std::string_view name) const;
  /// Remove an old pending presentation value, preserving a new concrete write.
  bool discardPendingPresentationVariable(std::string_view name);

  /// Whether any ordinary declaration is still waiting for variable substitution.
  [[nodiscard]] bool hasPendingVariableDeclarations() const;

  /// Cheap prefilter for registries whose parsers have never admitted variable declarations.
  [[nodiscard]] bool mayHaveVariableInputs() const { return mayHaveVariableInputs_; }

  /// Resolve winning variable declarations before the ordinary inheritance step.
  [[nodiscard]] std::optional<FileOffset> resolveVariableDeclarations(
      const css::VariableLookup& lookup,
      const std::function<bool(std::size_t, std::size_t)>& admit);

  /// Store a winning custom declaration for computed-style resolution after inheritance.
  /// @return True if the name belongs to a custom property.
  bool storeCustomProperty(const css::Declaration& declaration, css::Specificity specificity);

  /**
   * Parse a SVG style attribute, and set the parsed values on this PropertyRegistry. Does not
   * clear existing properties, new ones are applied additively.
   *
   * Parses the string as a CSS "<declaration-list>", ignoring any parse errors or unsupported
   * properties
   *
   * @param str Input string from a style attribute, e.g. "fill: red; stroke: blue".
   */
  bool parseStyle(std::string_view str);

  /**
   * Clear every property that was set from a `style=""` attribute, leaving presentation
   * attributes (specificity `0,0,0`) and stylesheet-origin declarations intact. Identifies
   * style-origin properties by \ref css::Specificity::isStyleAttribute(), including both normal
   * and important inline declarations.
   *
   * Use this before re-calling \ref parseStyle on the same registry to get "replace the
   * `style=""` contribution" semantics while preserving `fill="red"` and the like.
   *
   * Also clears entries from \ref unparsedProperties with either inline-origin priority.
   */
  void clearStyleAttributeProperties();

  /**
   * Make the unresolved `var()` presentation attribute \p name of \p declared the deferred winner
   * here, replacing any other declaration. Does nothing if \p declared has no such attribute.
   *
   * @param name Name of an element-specific property, such as `width`.
   * @param declared Local declarations of the element.
   */
  void restorePresentationVariable(const RcString& name, const PropertyRegistry& declared);

  /// Result of \ref clearPresentationAttribute.
  enum class PresentationAttributeClear : std::uint8_t {
    Cleared,   //!< A declaration the attribute made was removed.
    NotSet,    //!< The attribute writes properties here, but declared none of them.
    NotStored  //!< The attribute's state is not stored here, such as `transform` or `cx`.
  };

  /// Prints a \ref PresentationAttributeClear by name, for test diagnostics.
  friend std::ostream& operator<<(std::ostream& os, PresentationAttributeClear value) {
    switch (value) {
      case PresentationAttributeClear::Cleared: return os << "Cleared";
      case PresentationAttributeClear::NotSet: return os << "NotSet";
      case PresentationAttributeClear::NotStored: return os << "NotStored";
    }
    return os;
  }

  /**
   * Remove the declarations a presentation attribute contributed, so the properties it writes
   * cascade as if it were never authored: an inherited property inherits again, and a `style=""`
   * declaration stays in effect. This covers every property the attribute writes, including the
   * longhands of a shorthand and the target of an alias. A presentation attribute declares at
   * specificity `0,0,0`, which only presentation attributes use in an element's local registry.
   *
   * @param name Presentation attribute name, such as "fill".
   */
  PresentationAttributeClear clearPresentationAttribute(std::string_view name);

  /**
   * Parse a common presentation attribute (CSS properties like fill, stroke, etc.) or `transform`.
   *
   * This handles properties stored in PropertyRegistry and the `transform` attribute. For
   * element-specific presentation attributes (like `cx` on circles), use
   * \ref parser::ParsePresentationAttribute separately.
   *
   * @see https://www.w3.org/TR/SVG2/styling.html#PresentationAttributes
   *
   * @param name Name of the attribute.
   * @param value Value of the attribute, parsed as a CSS value.
   * @param handle Entity handle, needed for `transform` attribute parsing.
   * @param specificity Cascade level; defaults to a presentation attribute.
   * @return true if the attribute was parsed successfully, false if not recognized, or a \ref
   * ParseDiagnostic if parsing failed.
   */
  ParseResult<bool> parsePresentationAttribute(std::string_view name, std::string_view value,
                                               EntityHandle handle = EntityHandle(),
                                               css::Specificity specificity = {});

  /**
   * Parse a CSS property value for an animation override at animation specificity, including
   * CSS-only properties that are not SVG presentation attributes (such as `mask-image`).
   *
   * @param name CSS property name.
   * @param value Property value string.
   * @return true if \p name is a known CSS property and \p value parsed cleanly.
   */
  bool parseAnimatedCssProperty(std::string_view name, std::string_view value);

  /**
   * Returns the names of the CSS properties whose parsed values this registry stores. This leaves
   * out properties such as `cx` and `transform`, see \ref supportedPropertyNames.
   *
   * The names preserve registry insertion order and are suitable for editor tooling such as
   * autocomplete.
   *
   * @return Names of the stored CSS properties.
   */
  static std::span<const std::string_view> propertyNames();

  /**
   * Returns the names of all CSS properties that \ref supportsDeclaration can accept: those of
   * \ref propertyNames, and the properties that this registry checks but that other systems parse,
   * such as `cx`, `transform` and `stop-opacity`.
   *
   * @return Names of the supported CSS properties in alphabetical order, each of them once.
   */
  static std::span<const std::string_view> supportedPropertyNames();

  /**
   * Returns true if \p name is one of \ref supportedPropertyNames. The work does not depend on the
   * length of \p name, which can come from a script.
   *
   * @param name Property name in lower case.
   */
  static bool isSupportedPropertyName(std::string_view name);

  /**
   * Returns true if a declaration has a known property and a value that parses, which is what the
   * CSS `@supports` rule tests. Properties that are accepted without being parsed are not
   * supported.
   *
   * @param declaration Declaration to test.
   */
  static bool supportsDeclaration(const css::Declaration& declaration);

  /**
   * Like \ref supportsDeclaration, for a declaration of a `style` attribute. This also accepts a
   * `width` or `height` without a unit, see \ref parseProperty.
   *
   * @param declaration Declaration to test.
   */
  static bool supportsStyleAttributeDeclaration(const css::Declaration& declaration);

  /**
   * Returns the stable keyword spellings for a named CSS property with a keyword table.
   *
   * The caller supplies the canonical lowercase property name. The result omits CSS-wide keywords
   * and contains no suggestions for values that are not covered by a keyword table.
   *
   * @param name Canonical CSS property name.
   * @return Read-only parser keyword spellings with static lifetime.
   */
  static std::span<const std::string_view> keywordValues(std::string_view name);

  /**
   * Returns the properties that a shorthand sets, for example `marker-start`, `marker-mid` and
   * `marker-end` for `marker`. An old name such as `word-wrap` counts as a shorthand of the new
   * one.
   *
   * @param name Property name in lower case.
   * @return Names with static lifetime, or nothing if the property is not a shorthand.
   */
  static std::span<const std::string_view> longhandsOf(std::string_view name);

  /**
   * Returns true if a name is a valid SVG presentation attribute.
   *
   * @param name Attribute name.
   * @return True when \p name can be parsed as a presentation attribute.
   */
  static bool isPresentationAttributeName(std::string_view name);

  /**
   * Whether an authored stylesheet value may retain its original tokens and source offsets.
   *
   * @param name Canonical parsed declaration name. Ordinary property names are lowercase. Custom
   *   property names retain their authored case. Lookup is case-sensitive and does not normalize.
   * @return True for a presentation attribute not represented in the fixed property table.
   */
  static bool retainsDeclarationSource(std::string_view name);

  /**
   * Returns true if a presentation attribute participates in inheritance.
   *
   * This uses the underlying property cascade metadata instead of a hand-maintained list in DOM
   * mutation code.
   *
   * @param name Presentation attribute name.
   * @return True if the property inherits to descendants.
   */
  static bool isPresentationAttributeInherited(std::string_view name);

  /**
   * Ostream output operator, for debugging which outputs a human-readable representation of all of
   * the properties.
   *
   * Example output:
   * ```
   * PropertyRegistry {
   *   color: Color(rgba(0, 255, 0, 255)) (set) @ Specificity(0, 0, 0)
   * }
   * ```
   *
   * @param os Output stream.
   * @param registry PropertyRegistry to output.
   */
  friend std::ostream& operator<<(std::ostream& os, const PropertyRegistry& registry);

private:
  std::optional<ParseDiagnostic> storeDeferredProperty(const css::Declaration& written,
                                                       css::Specificity specificity);
  void discardSupersededVariableDeclarations();
  void applyResolvedVariableGroup(const parser::UnparsedProperty& original,
                                  const css::Declaration& declaration, PropertyRegistry& resolved,
                                  bool parsed);

  bool removePendingPresentationVariable(std::string_view name, bool clearMarkers);

  std::optional<ParseResult<bool>> parseVariablePresentationAttribute(std::string_view name,
                                                                      std::string_view value,
                                                                      css::Specificity specificity);

  std::optional<ParseDiagnostic> deferResourceColorVariable(std::size_t index,
                                                            const css::Declaration& declaration,
                                                            css::Specificity specificity,
                                                            bool presentation);
  std::optional<ParseDiagnostic> parseVariableDeclaration(const css::Declaration& declaration,
                                                          css::Specificity specificity);
  std::optional<ParseDiagnostic> deferVariableDeclaration(const css::Declaration& declaration,
                                                          css::Specificity specificity,
                                                          bool presentation = false);

  void writeVariableAwareDeclaration(const RcString& name, const css::Declaration& declaration,
                                     css::Specificity specificity, bool presentation, bool wins,
                                     std::shared_ptr<const css::Declaration> variable = nullptr);

  std::optional<std::string> encodeDeclarationKey(std::size_t maximumBytes) const;

  /// Retains both origins while an inline resource color overlays an attribute or stylesheet.
  struct InlineResourceColor {
    Property<css::Color> base;
    Property<css::Color> value;
  };

  static constexpr std::size_t kResourceColorCount = 3;

  /// Inline-origin state is fixed size and independent of the number of declarations.
  std::array<std::optional<InlineResourceColor>, kResourceColorCount> inlineResourceColors_;

  /// Diagnostics from invalid deferred declarations in inline `style=""` attributes, emitted during
  /// style computation without retaining the invalid declaration in `unparsedProperties`.
  std::shared_ptr<const std::vector<ParseDiagnostic>> inlineDeferredDiagnostics_;

  // Sticky across edits. Variable declarations enter through the parser; removing a declaration
  // may leave this true, which only selects the regular exact check.
  bool mayHaveVariableInputs_ = false;

  /// Returns the stable color property stored in this registry.
  Property<css::Color>& resourceColor(std::size_t index) UTILS_LIFETIME_BOUND;

  /// Discard stale origin state after a direct public-field mutation.
  void reconcileResourceColorMutation(std::size_t index);

  /// Select the effective specified value from the retained base and inline origins.
  void refreshResourceColor(std::size_t index);

  /// Parse one inline resource color, caching selection across the declaration list.
  bool parseInlineResourceColor(
      const css::Declaration& declaration,
      std::array<Property<css::Color>, kResourceColorCount>& selectedColors);

  /// Clear the resource color at \p index when a presentation attribute declared it, keeping an
  /// inline `style=""` value in effect.
  PresentationAttributeClear clearResourceColorPresentation(std::size_t index);

  /// Apply a resource-color presentation attribute and preserve its diagnostic.
  ParseResult<bool> parseResourceColorAttribute(std::size_t index,
                                                const parser::PropertyParseFnParams& params);

  /// Parse a non-inline color without losing a currently active inline overlay.
  std::optional<ParseDiagnostic> parseResourceColor(std::size_t index,
                                                    const parser::PropertyParseFnParams& params);
};

}  // namespace donner::svg
