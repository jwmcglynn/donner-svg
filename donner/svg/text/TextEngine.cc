#include "donner/svg/text/TextEngine.h"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <numeric>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

#include "donner/base/FormatNumber.h"
#include "donner/base/MathUtils.h"
#include "donner/base/Utf8.h"
#include "donner/base/xml/components/TreeComponent.h"
#include "donner/svg/components/ComputedClipPathsComponent.h"
#include "donner/svg/components/DirtyFlagsComponent.h"
#include "donner/svg/components/DocumentResourceFamilyBudget.h"
#include "donner/svg/components/ElementTypeComponent.h"
#include "donner/svg/components/FontMetricDependenciesComponent.h"
#include "donner/svg/components/FontPaintDependenciesComponent.h"
#include "donner/svg/components/GeometryPreparationResourceBudget.h"
#include "donner/svg/components/SVGDocumentContext.h"
#include "donner/svg/components/StylesheetComponent.h"
#include "donner/svg/components/animation/AnimatedValuesComponent.h"
#include "donner/svg/components/animation/AnimationBaseValue.h"
#include "donner/svg/components/animation/AnimationResourceBudget.h"
#include "donner/svg/components/animation/AnimationValueSampler.h"
#include "donner/svg/components/layout/LayoutSystem.h"
#include "donner/svg/components/resources/ResourceManagerContext.h"
#include "donner/svg/components/shadow/ShadowEntityComponent.h"
#include "donner/svg/components/shape/ComputedPathComponent.h"
#include "donner/svg/components/style/ComputedStyleComponent.h"
#include "donner/svg/components/style/StyleComponent.h"
#include "donner/svg/components/style/StyleSystem.h"
#include "donner/svg/components/text/TextComponent.h"
#include "donner/svg/components/text/TextCopyBytes.h"
#include "donner/svg/components/text/TextInvalidation.h"
#include "donner/svg/components/text/TextPositioningComponent.h"
#include "donner/svg/components/text/TextRootComponent.h"
#include "donner/svg/components/text/TextSystem.h"
#include "donner/svg/core/DominantBaseline.h"
#include "donner/svg/core/FontMetricsProvider.h"
#include "donner/svg/text/AutoWrapPositions.h"
#include "donner/svg/text/BidiParagraph.h"
#include "donner/svg/text/BitmapGlyphSilhouette.h"
#include "donner/svg/text/GraphemeBreak.h"
#include "donner/svg/text/NonSpacing.h"
#include "donner/svg/text/OpenTypeVariations.h"
#include "donner/svg/text/SoftWrapOpportunities.h"
#include "donner/svg/text/VerticalOrientation.h"
#include "donner/svg/text/VisualTextLength.h"
#ifdef DONNER_TEXT_ENABLED
#include "donner/svg/text/ColrGlyph.h"
#include "donner/svg/text/OpenTypeSvgGlyph.h"
#endif
#include "donner/svg/text/TextBackendSimple.h"
#include "donner/svg/text/TextEngineHelpers.h"
#include "donner/svg/text/TextGlyphCell.h"
#include "donner/svg/text/TextPathWarp.h"
#include "donner/svg/text/TextTransform.h"
#ifdef DONNER_TEXT_FULL
#include "donner/svg/text/TextBackendFull.h"
#endif
#include "donner/svg/core/WritingMode.h"

namespace donner::svg {

namespace {

bool ConsumeShadowStyleWork(std::size_t* remainingWork) {
  if (!remainingWork) {
    return true;
  }
  if (*remainingWork == 0u) {
    return false;
  }
  --*remainingWork;
  return true;
}

bool AppendShadowStyleChildren(Registry& registry, const donner::components::TreeComponent& tree,
                               std::size_t admitted, std::size_t* remainingWork,
                               std::vector<Entity>& pending) {
  for (Entity child = tree.firstChild(); child != entt::null;) {
    if (pending.size() >= admitted || !ConsumeShadowStyleWork(remainingWork)) {
      return false;
    }
    pending.push_back(child);
    const auto* childTree = registry.try_get<donner::components::TreeComponent>(child);
    if (!childTree) {
      return false;
    }
    child = childTree->nextSibling();
  }
  return true;
}

bool PopulateShadowStyleContext(Registry& registry, Entity root, std::size_t admitted,
                                std::size_t* remainingWork, TextStyleContext& result) {
  if (!ConsumeShadowStyleWork(remainingWork)) {
    return false;
  }
  std::vector<Entity> pending{root};
  std::size_t visited = 0;
  while (!pending.empty()) {
    if (++visited > admitted) {
      return false;
    }
    const Entity entity = pending.back();
    pending.pop_back();
    const auto* shadow = registry.try_get<components::ShadowEntityComponent>(entity);
    if (!shadow) {
      return false;
    }
    if (entity != root && registry.any_of<components::TextRootComponent>(shadow->lightEntity)) {
      continue;
    }
    if (!ConsumeShadowStyleWork(remainingWork) ||
        !result.entities.emplace(shadow->lightEntity, entity).second) {
      return false;
    }
    const auto* tree = registry.try_get<donner::components::TreeComponent>(entity);
    if (!tree) {
      return false;
    }
    if (!AppendShadowStyleChildren(registry, *tree, admitted, remainingWork, pending)) {
      return false;
    }
  }
  return true;
}

bool ShadowStyleContextCoversText(const components::ComputedTextComponent& text,
                                  std::size_t* remainingWork, const TextStyleContext& result) {
  for (const auto& span : text.spans) {
    if (!ConsumeShadowStyleWork(remainingWork) ||
        (span.sourceEntity != entt::null && !result.entities.contains(span.sourceEntity))) {
      return false;
    }
  }
  return true;
}

}  // namespace

std::optional<TextStyleContext> BuildShadowTextStyleContext(
    Registry& registry, Entity root, const components::ComputedTextComponent& text,
    std::size_t* remainingWork) {
  TextStyleContext result;
  result.rootEntity = root;
  const std::size_t admitted = registry.view<components::ShadowEntityComponent>().size();
  if (!PopulateShadowStyleContext(registry, root, admitted, remainingWork, result) ||
      !ShadowStyleContextCoversText(text, remainingWork, result)) {
    return std::nullopt;
  }
  return result;
}

namespace {

/// Converts a computed font size only when the result is representable by the shaping API.
float CheckedFontSizePx(double sizePx) {
  if (!std::isfinite(sizePx) || sizePx <= 0.0 ||
      sizePx > static_cast<double>(std::numeric_limits<float>::max())) {
    return 0.0f;
  }
  const float result = static_cast<float>(sizePx);
  return std::isfinite(result) ? result : 0.0f;
}

/// Resolve a computed zero independently of the default unresolved span-size sentinel.
double ResolvedSpanFontSizePx(const components::ComputedTextComponent::TextSpan& span,
                              const TextLayoutParams& params) {
  const Lengthd& size =
      span.hasResolvedFontSize || span.fontSize.value != 0.0 ? span.fontSize : params.fontSize;
  return size.toPixels(params.viewBox, params.fontMetrics, Lengthd::Extent::Mixed);
}

/// Zero or unrepresentable used sizes consume positioning without producing glyphs.
bool HasRenderableSpanText(std::string_view text, float usedSizePx) {
  return !text.empty() && usedSizePx > 0.0f && std::isfinite(usedSizePx);
}

/// Decode a single UTF-8 codepoint, advancing \p i past the consumed bytes.
uint32_t decodeUtf8(const std::string_view str, size_t& i) {
  const auto [cp, length] = Utf8::NextCodepoint(str.substr(i));
  i += static_cast<size_t>(length);
  return static_cast<uint32_t>(cp);
}

/// Returns a glyph's positioning group without changing its source identity.
uint32_t GetPositioningCluster(const TextGlyph& glyph) {
  return glyph.positioningCluster.value_or(glyph.cluster);
}

/// Read a rendered codepoint while retaining the span's original byte addressing.
uint32_t SpanLayoutCodepoint(const components::ComputedTextComponent::TextSpan& span, size_t byte) {
  const std::string_view text(span.text.data() + span.start, span.end - span.start);
  const uint32_t codepoint = byte < text.size() ? decodeUtf8(text, byte) : 0;
  return span.textTransform == TextTransform::FullWidth
             ? text_transform::FullWidthCodepoint(
                   codepoint, span.preservesSpaces || PreservesSpaces(span.whiteSpace))
             : codepoint;
}

/// Encode a single Unicode codepoint as UTF-8.
std::string encodeUtf8(uint32_t cp) {
  std::string result;
  Utf8::Append(static_cast<char32_t>(cp), std::back_inserter(result));
  return result;
}

/// Returns true if \p font shapes \p cp to a non-.notdef glyph.
bool fontSupportsCodepoint(const TextBackend& backend, FontHandle font, float fontSizePx,
                           uint32_t cp) {
  if (!font || cp == 0) {
    return false;
  }

  const std::string utf8 = encodeUtf8(cp);
  const auto shaped =
      backend.shapeRun(font, fontSizePx, utf8, 0, utf8.size(), false, FontVariant::Normal, false);
  return !shaped.glyphs.empty() && shaped.glyphs.front().glyphIndex != 0;
}

/**
 * Returns the face for the first family in @p families that a registered `@font-face` rule or the
 * font provider actually supplies.
 *
 * The availability test is separate from the lookup because \ref FontManager::findFont answers an
 * unknown family with the embedded fallback rather than an invalid handle; without it a list like
 * `Invalid, Noto Sans` would stop at its first entry and never reach the family that exists.
 *
 * @param fontManager Font manager to query.
 * @param families Font families in cascade order, highest priority first.
 * @param weight CSS font-weight value (100-900, 400=normal, 700=bold).
 * @param style CSS font-style value (0=normal, 1=italic, 2=oblique).
 * @param stretch CSS font-stretch value (1-9, 5=normal, matching FontStretch).
 * @return The first available face, or an invalid handle when no family is available.
 */
FontHandle FindFirstAvailableFont(FontManager& fontManager, std::span<const RcString> families,
                                  int weight = 400, int style = 0, int stretch = 5) {
  // SPEC: CSS Fonts 4 #first-available-font: the first available face whose unicode-range includes
  // U+0020 (space).
  for (const RcString& family : families) {
    if (!fontManager.hasFamily(family)) {
      continue;
    }
    if (const FontHandle candidate =
            fontManager.findFontForCodepoint(family, 0x20, weight, style, stretch)) {
      return candidate;
    }
  }
  for (const RcString& family : families) {
    if (!fontManager.hasFamily(family)) {
      continue;
    }
    if (const FontHandle candidate = fontManager.findFont(family, weight, style, stretch)) {
      return candidate;
    }
  }

  return {};
}

/// Substitute the trusted embedded fallback before a backend can see unsupported font bytes.
FontHandle selectBackendSafeFont(const TextBackend& backend, FontManager& fontManager,
                                 FontHandle font) {
  if (font && backend.requiresTrustedFontData() && !fontManager.isTrustedFont(font)) {
    return fontManager.fallbackFont();
  }
  return font;
}

/// The characters of computed text that shape as blanks and keep their byte offsets: line feeds,
/// the forced breaks \ref kParagraphBreak and \ref kLineBreak, and tabs.
constexpr std::string_view kBlankShapingControls = "\n\v\f\t";

bool IsBlankShapingControl(char32_t cp) {
  return cp == U'\n' || cp == U'\v' || cp == U'\f' || cp == U'\t';
}

/// The first character of \p text at or after \p from that forces a new line under \p mode, or
/// `npos`.
size_t FindForcedLineBreak(std::string_view text, WhiteSpace mode, size_t from = 0) {
  return text.find_first_of(PreservesSegmentBreaks(mode) ? "\n\v\f" : "\v\f", from);
}

/// Identifies the same typographic interior for shaping and paragraph boundaries.
bool IsTypographicMiddle(uint32_t cp, size_t position, bool previousJoiner) {
  return position != 0 && (IsNonSpacingCodepoint(cp) || previousJoiner);
}

Path transformPath(const Path& spline, const Transform2d& transform) {
  PathBuilder builder;
  const auto& points = spline.points();

  for (const auto& command : spline.commands()) {
    switch (command.verb) {
      case Path::Verb::MoveTo:
        builder.moveTo(transform.transformPosition(points[command.pointIndex]));
        break;
      case Path::Verb::LineTo:
        builder.lineTo(transform.transformPosition(points[command.pointIndex]));
        break;
      case Path::Verb::QuadTo:
        builder.quadTo(transform.transformPosition(points[command.pointIndex]),
                       transform.transformPosition(points[command.pointIndex + 1]));
        break;
      case Path::Verb::CurveTo:
        builder.curveTo(transform.transformPosition(points[command.pointIndex]),
                        transform.transformPosition(points[command.pointIndex + 1]),
                        transform.transformPosition(points[command.pointIndex + 2]));
        break;
      case Path::Verb::ClosePath: builder.closePath(); break;
    }
  }

  return builder.build();
}

Entity findTextRootEntity(EntityHandle handle) {
  Entity current = handle.entity();
  Registry& registry = *handle.registry();

  while (current != entt::null) {
    if (registry.any_of<components::TextRootComponent>(current)) {
      return current;
    }

    const auto* tree = registry.try_get<donner::components::TreeComponent>(current);
    if (!tree) {
      break;
    }
    current = tree->parent();
  }

  return entt::null;
}

bool isDescendantOf(Registry& registry, Entity entity, Entity ancestor) {
  Entity current = entity;
  while (current != entt::null) {
    if (current == ancestor) {
      return true;
    }

    const auto* tree = registry.try_get<donner::components::TreeComponent>(current);
    if (!tree) {
      break;
    }
    current = tree->parent();
  }

  return false;
}

double ResolveTextIndentPx(Registry& registry, Entity entity, const PropertyRegistry& properties,
                           double inlineSizePx, const Box2d& viewBox,
                           const FontMetrics& elementMetrics) {
  const Lengthd indent = properties.textIndent.get().value();
  const Box2d percentBox = Box2d::FromXYWH(0, 0, inlineSizePx, inlineSizePx);
  if (properties.textIndentAncestorHops == 0 || !indent.usesFontMetricUnit()) {
    return indent.toPixels(percentBox, elementMetrics, Lengthd::Extent::X);
  }
  Entity declaring = entity;
  for (uint16_t hop = 0; hop < properties.textIndentAncestorHops; ++hop) {
    const auto* tree = registry.try_get<donner::components::TreeComponent>(declaring);
    if (!tree || tree->parent() == entt::null || !registry.valid(tree->parent())) {
      break;
    }
    declaring = tree->parent();
  }
  FontMetrics declaringMetrics =
      components::LayoutSystem::resolveFontMetrics(registry, declaring, viewBox, true);
  if (!declaringMetrics.viewportSize.has_value()) {
    declaringMetrics.viewportSize = elementMetrics.viewportSize;
  }
  return indent.toPixels(percentBox, declaringMetrics, Lengthd::Extent::X);
}

TextLayoutParams buildTextLayoutParams(Registry& registry, EntityHandle handle,
                                       const components::ComputedStyleComponent& style,
                                       const components::TextComponent& textComp) {
  TextLayoutParams params;
  const auto& properties = *style.properties();

  params.fontFamilies = properties.fontFamily.get().value();
  params.fontSize = properties.fontSize.get().value();
  params.viewBox = components::LayoutSystem().getViewBox(handle);

  const FontMetrics baseFontMetrics = FontMetrics::DefaultsWithFontSize(12.0);
  const double fontSizePx =
      params.fontSize.toPixels(params.viewBox, baseFontMetrics, Lengthd::Extent::Mixed);
  if (const auto* provider = registry.ctx().find<FontMetricsProvider>();
      provider && provider->resolve) {
    params.fontMetrics = provider->resolve(registry, handle.entity(), params.viewBox);
  } else {
    params.fontMetrics = FontMetrics::DefaultsWithFontSize(fontSizePx);
  }
  const LineHeight lh = properties.lineHeight.get().value();
  if (!lh.isNormal()) {
    params.lineHeightPx = params.fontMetrics.lhPx;
  }

  params.textAnchor = properties.textAnchor.get().value();
  params.direction =
      UsedDirection(properties.direction.get().value(), properties.writingMode.get().value(),
                    properties.textOrientation.get().value());
  params.bidiOverride = OverridesBidi(properties.unicodeBidi.get().value());
  params.bidiPlaintext = properties.unicodeBidi.get().value() == UnicodeBidi::Plaintext;
  params.writingMode = properties.writingMode.get().value();
  params.fontKerning = properties.fontKerning.get().value();
  params.fontSizeAdjust = properties.fontSizeAdjust.get().value();
  params.fontWeight = properties.fontWeight.get().value();
  params.fontStyle = properties.fontStyle.get().value();
  params.fontStretch = static_cast<FontStretch>(properties.fontStretch.get().value());
  params.letterSpacingPx = properties.letterSpacing.get().value().toPixels(
      params.viewBox, params.fontMetrics, Lengthd::Extent::X);
  params.wordSpacingPx = properties.wordSpacing.get().value().toPixels(
      params.viewBox, params.fontMetrics, Lengthd::Extent::X);
  params.textLength = textComp.textLength;
  params.lengthAdjust = components::PresentedLengthAdjust(registry, handle.entity());

  // SPEC: SVG 2 section 11.4.1: `inline-size` applies to `<text>` elements and is not inherited, so
  // only the root element's value counts. `auto` and zero set no wrapping area.
  if (const auto inlineSize = properties.inlineSize.get()) {
    params.inlineSizePx =
        inlineSize->toPixels(params.viewBox, params.fontMetrics, Lengthd::Extent::X);
  }
  params.textIndentPx =
      ResolveTextIndentPx(registry, handle.entity(), properties, params.inlineSizePx,
                          params.viewBox, params.fontMetrics);
  return params;
}

constexpr std::array<std::string_view, 4> kTextLengthListNames = {"x", "y", "dx", "dy"};

struct SampledTextPositions {
  std::array<std::optional<std::vector<Lengthd>>, kTextLengthListNames.size()> lengths;
  std::optional<std::vector<double>> rotations;
};

size_t TextSpanCodepointCount(const components::ComputedTextComponent::TextSpan& span) {
  if (span.hidden) {
    return 0;
  }
  const std::string_view text(span.text.data() + span.start, span.end - span.start);
  size_t count = 0;
  size_t offset = 0;
  while (offset < text.size()) {
    const auto [codepoint, bytes] = Utf8::NextCodepoint(text.substr(offset));
    offset += static_cast<size_t>(bytes);
    count += !BidiParagraph::IsControl(codepoint);
  }
  return count;
}

void AppendGeneral6(std::string& out, double value) {
  char buffer[64];
  const auto [ptr, ec] =
      std::to_chars(buffer, buffer + sizeof(buffer), value, std::chars_format::general, 6);
  if (ec == std::errc{}) {
    out.append(buffer, static_cast<size_t>(ptr - buffer));
  } else {
    out += detail::FormatNumberForSVG(value);
  }
}

std::string SerializeTextPositionLengths(std::span<const Lengthd> values) {
  std::string output;
  for (size_t index = 0; index < values.size(); ++index) {
    if (index != 0) {
      output += ' ';
    }
    if (values[index].hasMathExpr()) {
      output += values[index].toRcString().str();
    } else {
      AppendGeneral6(output, values[index].value);
      output += donner::LengthUnitSuffix(values[index].unit);
    }
  }
  return output;
}

std::string SerializeTextPositionRotations(std::span<const double> values) {
  std::string output;
  for (size_t index = 0; index < values.size(); ++index) {
    if (index != 0) {
      output += ' ';
    }
    AppendGeneral6(output, values[index]);
  }
  return output;
}

template <typename Declaration>
std::optional<size_t> TextPositionDeclarationArity(const Declaration& declaration) {
  const auto parse = [](const std::optional<std::string>& value) -> std::optional<size_t> {
    if (!value) {
      return 0;
    }
    const auto parsed = components::ParseAnimationLengths(*value);
    return parsed ? std::optional(parsed->size()) : std::nullopt;
  };
  if constexpr (std::is_same_v<Declaration, components::SetAnimationComponent>) {
    return parse(declaration.to);
  } else {
    if (!declaration.values.empty()) {
      size_t result = 0;
      for (const std::string& value : declaration.values) {
        const auto parsed = parse(std::optional<std::string>(value));
        if (!parsed) {
          return std::nullopt;
        }
        result = std::max(result, *parsed);
      }
      return result;
    }
    const auto first = parse(declaration.from);
    if (!first) {
      return std::nullopt;
    }
    const auto second = declaration.to ? parse(declaration.to) : parse(declaration.by);
    return second ? std::optional(std::max(*first, *second)) : std::nullopt;
  }
}

std::optional<std::string> SampleTextPositionRecipe(
    const components::ContextualLengthRecipe& recipe, std::string underlying,
    const components::AnimationValueContext& context, bool nonAdditive, bool neutralEmpty) {
  return components::SampleContextualAnimationRecipe(
      recipe, std::move(underlying), [&](const auto& sample, const std::string& lower) {
        const auto sampled = std::visit(
            [&](const auto& declaration) {
              const auto arity = TextPositionDeclarationArity(declaration);
              if (!arity || *arity == 0) {
                return std::optional<std::pair<std::string, std::string>>{};
              }
              std::string layerUnderlying = lower;
              if (neutralEmpty && layerUnderlying.empty()) {
                std::vector<Lengthd> zeros(*arity);
                layerUnderlying = SerializeTextPositionLengths(zeros);
              }
              using Declaration = std::decay_t<decltype(declaration)>;
              if constexpr (std::is_same_v<Declaration, components::SetAnimationComponent>) {
                return components::SampleAnimationValue(sample.progress, sample.iteration,
                                                        &declaration, nullptr, nullptr,
                                                        layerUnderlying, context);
              } else {
                components::AnimateValueComponent effective = declaration;
                if (nonAdditive) {
                  effective.additive = false;
                  effective.accumulate = false;
                }
                return components::SampleAnimationValue(sample.progress, sample.iteration, nullptr,
                                                        &effective, nullptr, layerUnderlying,
                                                        context);
              }
            },
            sample.declaration);
        return sampled && components::ParseAnimationLengths(sampled->second)
                   ? std::optional(sampled->second)
                   : std::nullopt;
      });
}

std::optional<size_t> TextPositionRecipeArity(const components::ContextualLengthRecipe& recipe) {
  size_t arity = 0;
  bool hasValidLayer = false;
  for (const auto& sample : recipe.samples) {
    if (sample.frozenUnderlying) {
      if (const auto frozenArity = TextPositionRecipeArity(*sample.frozenUnderlying)) {
        hasValidLayer = true;
        arity = std::max(arity, *frozenArity);
      }
    }
    const auto layerArity = std::visit(
        [](const auto& declaration) { return TextPositionDeclarationArity(declaration); },
        sample.declaration);
    if (!layerArity || *layerArity == 0) {
      continue;
    }
    hasValidLayer = true;
    arity = std::max(arity, *layerArity);
  }
  return hasValidLayer ? std::optional(arity) : std::nullopt;
}

template <typename Values>
const Values* TextPositionValues(Registry& registry, Entity owner, size_t attributeIndex);

template <>
const SmallVector<Lengthd, 1>* TextPositionValues(Registry& registry, Entity owner,
                                                  size_t attributeIndex) {
  const auto* positioning = registry.try_get<components::TextPositioningComponent>(owner);
  if (!positioning || registry.any_of<components::TextPathComponent>(owner) ||
      components::HasDisplayContents(registry, owner)) {
    return nullptr;
  }
  switch (attributeIndex) {
    case 0: return &positioning->x;
    case 1: return &positioning->y;
    case 2: return &positioning->dx;
    case 3: return &positioning->dy;
    default: return nullptr;
  }
}

template <>
const SmallVector<double, 1>* TextPositionValues(Registry& registry, Entity owner, size_t) {
  const auto* positioning = registry.try_get<components::TextPositioningComponent>(owner);
  return positioning && !registry.any_of<components::TextPathComponent>(owner) &&
                 !components::HasDisplayContents(registry, owner)
             ? &positioning->rotateDegrees
             : nullptr;
}

Entity ParentTextPositionOwner(Registry& registry, Entity current) {
  if (registry.any_of<components::TextRootComponent>(current)) {
    return entt::null;
  }
  const auto* tree = registry.try_get<donner::components::TreeComponent>(current);
  return tree ? tree->parent() : entt::null;
}

template <typename Value>
struct PositionLookup {
  bool handled = false;
  std::optional<Value> value;
};

template <typename Value>
PositionLookup<Value> LookupSampledTextPosition(
    const std::unordered_map<Entity, SampledTextPositions>& sampled, Entity owner, size_t index,
    size_t attributeIndex, bool repeatLast) {
  const auto replacement = sampled.find(owner);
  if (replacement == sampled.end()) {
    return {};
  }
  if constexpr (std::is_same_v<Value, double>) {
    if (!replacement->second.rotations) {
      return {};
    }
    const auto& values = *replacement->second.rotations;
    if (index < values.size()) {
      return {true, values[index]};
    }
    return {true, repeatLast && !values.empty() ? std::optional(values.back()) : std::nullopt};
  } else {
    const auto& values = replacement->second.lengths[attributeIndex];
    if (!values) {
      return {};
    }
    return {true, index < values->size() ? std::optional((*values)[index]) : std::nullopt};
  }
}

template <typename Value>
std::optional<Value> LookupStaticTextPosition(Registry& registry, Entity owner, size_t index,
                                              size_t attributeIndex, bool repeatLast) {
  const auto* values = TextPositionValues<SmallVector<Value, 1>>(registry, owner, attributeIndex);
  if (!values || values->empty()) {
    return std::nullopt;
  }
  if (index < values->size()) {
    return (*values)[index];
  }
  return repeatLast ? std::optional(values->back()) : std::nullopt;
}

template <typename Value>
std::optional<Value> ResolveSpanTextPosition(
    Registry& registry, const components::ComputedTextComponent& text,
    std::span<const size_t> spanPrefix,
    const std::unordered_map<Entity, SampledTextPositions>& sampled, size_t spanIndex,
    size_t characterIndex, size_t attributeIndex, bool repeatLast,
    Entity* resolvedOwner = nullptr) {
  Entity current = text.spans[spanIndex].sourceEntity;
  while (current != entt::null && registry.valid(current)) {
    const auto range = text.ownerSpanRanges.find(current);
    if (range == text.ownerSpanRanges.end() || range->second.begin >= spanPrefix.size()) {
      break;
    }
    const size_t index = spanPrefix[spanIndex] - spanPrefix[range->second.begin] + characterIndex;
    const PositionLookup<Value> sampledValue =
        LookupSampledTextPosition<Value>(sampled, current, index, attributeIndex, repeatLast);
    if (sampledValue.value) {
      if (resolvedOwner) {
        *resolvedOwner = current;
      }
      return sampledValue.value;
    }
    if (!sampledValue.handled) {
      if (const auto value = LookupStaticTextPosition<Value>(registry, current, index,
                                                             attributeIndex, repeatLast)) {
        if (resolvedOwner) {
          *resolvedOwner = current;
        }
        return value;
      }
    }
    current = ParentTextPositionOwner(registry, current);
  }
  return std::nullopt;
}

void ResizeProjectedPositionLists(components::ComputedTextComponent::TextSpan& span, size_t count) {
  span.xList.resize(count);
  span.yList.resize(count);
  span.dxList.resize(count);
  span.dyList.resize(count);
  span.xListOwners.resize(count);
  span.yListOwners.resize(count);
  span.dxListOwners.resize(count);
  span.dyListOwners.resize(count);
  std::fill(span.xListOwners.begin(), span.xListOwners.end(), entt::null);
  std::fill(span.yListOwners.begin(), span.yListOwners.end(), entt::null);
  std::fill(span.dxListOwners.begin(), span.dxListOwners.end(), entt::null);
  std::fill(span.dyListOwners.begin(), span.dyListOwners.end(), entt::null);
}

void ProjectSpanTextPositions(Registry& registry, components::ComputedTextComponent& text,
                              std::span<const size_t> spanPrefix,
                              const std::unordered_map<Entity, SampledTextPositions>& sampled,
                              size_t spanIndex) {
  auto& span = text.spans[spanIndex];
  const size_t count = spanPrefix[spanIndex + 1] - spanPrefix[spanIndex];
  if (span.hidden || span.sourceEntity == entt::null) {
    return;
  }
  ResizeProjectedPositionLists(span, count);
  for (size_t index = 0; index < count; ++index) {
    span.xList[index] = ResolveSpanTextPosition<Lengthd>(
        registry, text, spanPrefix, sampled, spanIndex, index, 0, false, &span.xListOwners[index]);
    span.yList[index] = ResolveSpanTextPosition<Lengthd>(
        registry, text, spanPrefix, sampled, spanIndex, index, 1, false, &span.yListOwners[index]);
    span.dxList[index] = ResolveSpanTextPosition<Lengthd>(
        registry, text, spanPrefix, sampled, spanIndex, index, 2, false, &span.dxListOwners[index]);
    span.dyList[index] = ResolveSpanTextPosition<Lengthd>(
        registry, text, spanPrefix, sampled, spanIndex, index, 3, false, &span.dyListOwners[index]);
  }
  span.rotateList.clear();
  for (size_t index = 0; index < count; ++index) {
    const auto rotation = ResolveSpanTextPosition<double>(registry, text, spanPrefix, sampled,
                                                          spanIndex, index, 0, true);
    if (rotation) {
      span.rotateList.push_back(*rotation);
    }
  }
  const bool textPath = span.pathSpline.has_value();
  span.startsNewChunk = !textPath && !span.xList.empty() &&
                        (span.xList.front().has_value() || span.yList.front().has_value());
}

void ProjectAnimatedTextPositions(Registry& registry, components::ComputedTextComponent& text,
                                  std::span<const size_t> spanPrefix,
                                  const std::unordered_map<Entity, SampledTextPositions>& sampled) {
  for (size_t spanIndex = 0; spanIndex < text.spans.size(); ++spanIndex) {
    ProjectSpanTextPositions(registry, text, spanPrefix, sampled, spanIndex);
  }
}

struct TextPositionRecipe {
  Entity owner = entt::null;
  size_t attributeIndex = 0;
  bool rotate = false;
  std::shared_ptr<const components::ContextualLengthRecipe> value;
};

bool AddTextPositionRecipe(std::vector<TextPositionRecipe>& recipes, Entity owner,
                           size_t attributeIndex, bool rotate,
                           const std::shared_ptr<const components::ContextualLengthRecipe>& value,
                           size_t& work) {
  if (value->evaluationWork > std::numeric_limits<size_t>::max() - work) {
    return false;
  }
  const auto arity = TextPositionRecipeArity(*value);
  if (!arity || *arity > components::AnimationResourceBudget::kMaximumNumbersPerValue ||
      *arity > std::numeric_limits<size_t>::max() / 16) {
    return true;
  }
  const size_t serializationWork = *arity * 16;
  work += value->evaluationWork;
  if (serializationWork > std::numeric_limits<size_t>::max() - work) {
    return false;
  }
  work += serializationWork;
  recipes.push_back({owner, attributeIndex, rotate, value});
  return true;
}

bool CollectOwnerTextPositionRecipes(const components::AnimatedValuesComponent& animated,
                                     Entity owner, std::vector<TextPositionRecipe>& recipes,
                                     size_t& work) {
  for (size_t index = 0; index < kTextLengthListNames.size(); ++index) {
    const auto found = animated.contextualLengths.find(std::string(kTextLengthListNames[index]));
    if (found != animated.contextualLengths.end() &&
        !AddTextPositionRecipe(recipes, owner, index, false, found->second, work)) {
      return false;
    }
  }
  const auto rotate = animated.contextualLengths.find("rotate");
  return rotate == animated.contextualLengths.end() ||
         AddTextPositionRecipe(recipes, owner, 0, true, rotate->second, work);
}

bool CollectTextPositionRecipes(Registry& registry, const components::ComputedTextComponent& text,
                                std::span<const size_t> spanPrefix,
                                std::vector<TextPositionRecipe>& recipes, size_t& work) {
  for (const auto& [owner, range] : text.ownerSpanRanges) {
    const auto* animated = registry.try_get<components::AnimatedValuesComponent>(owner);
    if (range.end >= spanPrefix.size()) {
      return false;
    }
    if (animated && !CollectOwnerTextPositionRecipes(*animated, owner, recipes, work)) {
      return false;
    }
  }
  return true;
}

std::optional<size_t> TextPositionProjectionWork(Registry& registry, Entity source,
                                                 size_t characters) {
  if (characters == 0 || source == entt::null) {
    return 0;
  }
  size_t depth = 0;
  for (Entity current = source; current != entt::null && registry.valid(current);) {
    ++depth;
    if (registry.any_of<components::TextRootComponent>(current)) {
      break;
    }
    const auto* tree = registry.try_get<donner::components::TreeComponent>(current);
    current = tree ? tree->parent() : entt::null;
  }
  if (depth > (std::numeric_limits<size_t>::max() - 4) / 5 ||
      characters > std::numeric_limits<size_t>::max() / (depth * 5 + 4)) {
    return std::nullopt;
  }
  return characters * (depth * 5 + 4);
}

bool AddTextPositionProjectionWork(Registry& registry,
                                   const components::ComputedTextComponent& text,
                                   std::span<const size_t> spanPrefix, size_t& work) {
  for (size_t index = 0; index < text.spans.size(); ++index) {
    const auto added = TextPositionProjectionWork(registry, text.spans[index].sourceEntity,
                                                  spanPrefix[index + 1] - spanPrefix[index]);
    if (!added || *added > std::numeric_limits<size_t>::max() - work) {
      return false;
    }
    work += *added;
  }
  return true;
}

void SampleRotationRecipe(Registry& registry, const TextPositionRecipe& recipe,
                          const components::AnimationValueContext& context,
                          std::unordered_map<Entity, SampledTextPositions>& sampled) {
  std::vector<double> underlying;
  if (const auto* local = TextPositionValues<SmallVector<double, 1>>(registry, recipe.owner, 0)) {
    if (local->size() > components::AnimationResourceBudget::kMaximumNumbersPerValue) {
      return;
    }
    underlying.assign(local->begin(), local->end());
  }
  const auto result = SampleTextPositionRecipe(
      *recipe.value, SerializeTextPositionRotations(underlying), context, true, false);
  const auto parsed = result ? components::ParseAnimationLengths(*result) : std::nullopt;
  if (!parsed) {
    return;
  }
  std::vector<double> rotations;
  rotations.reserve(parsed->size());
  for (const Lengthd& value : *parsed) {
    if (value.unit != Lengthd::Unit::None) {
      return;
    }
    rotations.push_back(value.value);
  }
  sampled[recipe.owner].rotations = std::move(rotations);
}

void SampleLengthRecipe(Registry& registry, const TextPositionRecipe& recipe,
                        components::AnimationValueContext context,
                        std::unordered_map<Entity, SampledTextPositions>& sampled) {
  context.extent = recipe.attributeIndex % 2 == 0 ? Lengthd::Extent::X : Lengthd::Extent::Y;
  std::vector<Lengthd> underlying;
  if (const auto* local = TextPositionValues<SmallVector<Lengthd, 1>>(registry, recipe.owner,
                                                                      recipe.attributeIndex)) {
    if (local->size() > components::AnimationResourceBudget::kMaximumNumbersPerValue) {
      return;
    }
    underlying.assign(local->begin(), local->end());
  }
  const auto result =
      SampleTextPositionRecipe(*recipe.value, SerializeTextPositionLengths(underlying), context,
                               false, recipe.attributeIndex >= 2);
  auto parsed = result ? components::ParseAnimationLengths(*result) : std::nullopt;
  if (parsed) {
    sampled[recipe.owner].lengths[recipe.attributeIndex] = std::move(*parsed);
  }
}

std::optional<std::unordered_map<Entity, SampledTextPositions>> SampleTextPositionRecipes(
    Registry& registry, const components::ComputedTextComponent& text,
    std::span<const size_t> spanPrefix, const Box2d& viewBox,
    std::span<const TextPositionRecipe> recipes,
    const std::function<FontMetrics(Entity)>& resolveOwnerMetrics) {
  std::unordered_map<Entity, SampledTextPositions> sampled;
  for (const TextPositionRecipe& recipe : recipes) {
    const auto range = text.ownerSpanRanges.find(recipe.owner);
    if (range == text.ownerSpanRanges.end() || range->second.end >= spanPrefix.size()) {
      return std::nullopt;
    }
    components::AnimationValueContext context;
    context.viewBox = viewBox;
    context.fontMetrics = resolveOwnerMetrics(recipe.owner);
    if (recipe.rotate) {
      SampleRotationRecipe(registry, recipe, context, sampled);
    } else {
      SampleLengthRecipe(registry, recipe, context, sampled);
    }
  }
  return sampled;
}

void ResolveAnimatedTextPositions(Registry& registry, components::ComputedTextComponent& text,
                                  const Box2d& viewBox,
                                  const std::function<FontMetrics(Entity)>& resolveOwnerMetrics) {
  std::vector<size_t> spanPrefix(text.spans.size() + 1);
  for (size_t index = 0; index < text.spans.size(); ++index) {
    spanPrefix[index + 1] = spanPrefix[index] + TextSpanCodepointCount(text.spans[index]);
  }

  std::vector<TextPositionRecipe> recipes;
  size_t evaluationWork = 0;
  if (!CollectTextPositionRecipes(registry, text, spanPrefix, recipes, evaluationWork) ||
      recipes.empty()) {
    return;
  }

  if (!AddTextPositionProjectionWork(registry, text, spanPrefix, evaluationWork)) {
    return;
  }

  auto* budget = registry.ctx().find<components::AnimationResourceBudget>();
  if (!budget || !budget->reserveContextualWork(evaluationWork)) {
    return;
  }

  const auto sampled =
      SampleTextPositionRecipes(registry, text, spanPrefix, viewBox, recipes, resolveOwnerMetrics);
  if (sampled) {
    ProjectAnimatedTextPositions(registry, text, spanPrefix, *sampled);
  }
}

/// Whether a span progresses right to left on its line, which in vertical text is bottom to top,
/// or top to bottom under `sideways-lr`. On a path it progresses toward the start of the path.
bool RightToLeftInline(const PropertyRegistry& properties) {
  return UsedDirection(properties.direction.get().value(), properties.writingMode.get().value(),
                       properties.textOrientation.get().value()) == Direction::Rtl;
}

/// The anchor edge, in left-to-right inline terms, that \p anchor names. `start` and `end` name
/// the logical edges, so a right-to-left chunk starts at its right edge.
TextAnchor PhysicalTextAnchor(TextAnchor anchor, bool rightToLeft) {
  if (!rightToLeft || anchor == TextAnchor::Middle) {
    return anchor;
  }
  return anchor == TextAnchor::Start ? TextAnchor::End : TextAnchor::Start;
}

/// Collects the inline elements from the span's own element up to the text root whose
/// `unicode-bidi` encloses their content in bidi controls, outermost first.
void ResolveBidiEmbeddings(Registry& registry, Entity styleEntity,
                           const TextStyleContext* styleContext,
                           components::ComputedTextComponent::TextSpan& span) {
  span.bidiEmbeddings.clear();
  for (Entity element = styleEntity; element != entt::null;) {
    if ((styleContext && element == styleContext->rootEntity) ||
        registry.any_of<components::TextRootComponent>(element)) {
      break;
    }
    if (const auto* style = registry.try_get<components::ComputedStyleComponent>(element);
        style && style->properties()) {
      const UnicodeBidi value = style->properties()->unicodeBidi.get().value();
      if (value != UnicodeBidi::Normal) {
        span.bidiEmbeddings.push_back({element, value, RightToLeftInline(*style->properties())});
      }
    }
    const auto* tree = registry.try_get<donner::components::TreeComponent>(element);
    element = tree ? tree->parent() : entt::null;
  }
  std::reverse(span.bidiEmbeddings.begin(), span.bidiEmbeddings.end());
}

/**
 * The font-family lists of the spans of one text element, resolved once per style entity, with
 * each distinct list kept once.
 *
 * Each text node becomes a span styled by its element, and every element inherits its parent's
 * `font-family`, so a text with many child elements, empty ones included, has many spans whose
 * lists are equal. Within one text element, its spans then hold one copy of each distinct list
 * rather than one per span. This bounds the spans only: each element's computed style still holds
 * its own copy of an inherited list, and the sharing does not reach across text elements.
 */
std::size_t SaturatingAddSize(std::size_t a, std::size_t b) {
  return a > std::numeric_limits<std::size_t>::max() - b ? std::numeric_limits<std::size_t>::max()
                                                         : a + b;
}

std::size_t FontFamilyListBytes(const SmallVector<RcString, 1>& families) {
  std::size_t bytes = sizeof(SmallVector<RcString, 1>);
  const std::size_t maxItems = std::numeric_limits<std::size_t>::max() / sizeof(RcString);
  const std::size_t arrayBytes = families.capacity() > maxItems
                                     ? std::numeric_limits<std::size_t>::max()
                                     : families.capacity() * sizeof(RcString);
  bytes = SaturatingAddSize(bytes, arrayBytes);
  for (const RcString& family : families) {
    bytes = SaturatingAddSize(bytes, family.size());
  }
  return bytes;
}

}  // namespace

/// Bounded per-engine cache of immutable pseudo font-family lists, canonical measured font metrics,
/// and resolved span faces shared across `<use>` occurrences and repeated layouts.
struct text_engine_detail::PseudoFontCache {
  static constexpr std::size_t kMaxEntries = 2048;

  struct ResolvedPseudoMetrics {
    std::shared_ptr<const FontMetrics> fontMetrics;
    Lengthd resolvedFontSize;
    std::optional<double> pseudoLineHeightPx;
  };

  struct CanonicalMetricsKey {
    const SmallVector<RcString, 1>* fontFamilies = nullptr;
    double fontSizeValue = 0.0;
    Lengthd::Unit fontSizeUnit = Lengthd::Unit::None;
    double authoredFontSizeValue = 0.0;
    Lengthd::Unit authoredFontSizeUnit = Lengthd::Unit::None;
    LineHeight::Kind lineHeightKind = LineHeight::Kind::Normal;
    double lineHeightValue = 0.0;
    Lengthd::Unit lineHeightUnit = Lengthd::Unit::None;
    int fontWeight = 400;
    FontStyleValue fontStyle;
    int fontStretch = 100;
    bool fontOpticalSizing = true;
    bool hasFontSizeAdjust = false;
    double fontSizeAdjust = 0.0;
    WritingMode writingMode = WritingMode::HorizontalTb;
    TextOrientation textOrientation = TextOrientation::Mixed;
    bool measured = true;
    bool operator==(const CanonicalMetricsKey&) const = default;
  };

  struct EngineMetricsKey {
    CanonicalMetricsKey canonical;
    const components::ComputedStyle* rootStyle = nullptr;
    double viewBoxMinX = 0.0;
    double viewBoxMinY = 0.0;
    double viewBoxMaxX = 0.0;
    double viewBoxMaxY = 0.0;
    bool hasAutoViewport = false;
    double autoViewportW = 0.0;
    double autoViewportH = 0.0;
    bool hasFallbackViewport = false;
    double fallbackViewportW = 0.0;
    double fallbackViewportH = 0.0;
    bool operator==(const EngineMetricsKey&) const = default;
  };

  struct ResolvedFaceKey {
    const SmallVector<RcString, 1>* families = nullptr;
    int fontWeight = 400;
    FontStyle fontStyle = FontStyle::Normal;
    FontStretch fontStretch = FontStretch::Normal;
    FontHandle fallback;
    bool operator==(const ResolvedFaceKey&) const = default;
  };

  static void combineHash(std::size_t& seed, std::size_t value) noexcept {
    seed ^= value + 0x9e3779b9 + (seed << 6) + (seed >> 2);
  }

  struct CanonicalMetricsKeyHash {
    std::size_t operator()(const CanonicalMetricsKey& key) const noexcept {
      std::size_t h = std::hash<const SmallVector<RcString, 1>*>()(key.fontFamilies);
      combineHash(h, std::hash<double>()(key.fontSizeValue));
      combineHash(h, static_cast<std::size_t>(key.fontSizeUnit));
      combineHash(h, std::hash<double>()(key.authoredFontSizeValue));
      combineHash(h, static_cast<std::size_t>(key.authoredFontSizeUnit));
      combineHash(h, static_cast<std::size_t>(key.lineHeightKind));
      combineHash(h, std::hash<double>()(key.lineHeightValue));
      combineHash(h, static_cast<std::size_t>(key.lineHeightUnit));
      combineHash(h, std::hash<int>()(key.fontWeight));
      combineHash(h, static_cast<std::size_t>(key.fontStyle.style));
      combineHash(h, std::hash<double>()(key.fontStyle.obliqueAngleDeg));
      combineHash(h, std::hash<int>()(key.fontStretch));
      combineHash(h, static_cast<std::size_t>(key.fontOpticalSizing) |
                         (static_cast<std::size_t>(key.hasFontSizeAdjust) << 1) |
                         (static_cast<std::size_t>(key.measured) << 2));
      combineHash(h, std::hash<double>()(key.fontSizeAdjust));
      combineHash(h, static_cast<std::size_t>(key.writingMode));
      combineHash(h, static_cast<std::size_t>(key.textOrientation));
      return h;
    }
  };

  struct EngineMetricsKeyHash {
    std::size_t operator()(const EngineMetricsKey& key) const noexcept {
      std::size_t h = CanonicalMetricsKeyHash()(key.canonical);
      combineHash(h, std::hash<const components::ComputedStyle*>()(key.rootStyle));
      combineHash(h, std::hash<double>()(key.viewBoxMinX));
      combineHash(h, std::hash<double>()(key.viewBoxMinY));
      combineHash(h, std::hash<double>()(key.viewBoxMaxX));
      combineHash(h, std::hash<double>()(key.viewBoxMaxY));
      combineHash(h, static_cast<std::size_t>(key.hasAutoViewport) |
                         (static_cast<std::size_t>(key.hasFallbackViewport) << 1));
      combineHash(h, std::hash<double>()(key.autoViewportW));
      combineHash(h, std::hash<double>()(key.autoViewportH));
      combineHash(h, std::hash<double>()(key.fallbackViewportW));
      combineHash(h, std::hash<double>()(key.fallbackViewportH));
      return h;
    }
  };

  struct ResolvedFaceKeyHash {
    std::size_t operator()(const ResolvedFaceKey& key) const noexcept {
      std::size_t h = std::hash<const SmallVector<RcString, 1>*>()(key.families);
      combineHash(h, std::hash<int>()(key.fontWeight));
      combineHash(h, static_cast<std::size_t>(key.fontStyle));
      combineHash(h, static_cast<std::size_t>(key.fontStretch));
      combineHash(h, std::hash<FontHandle>()(key.fallback));
      return h;
    }
  };

  struct MetricsEntry {
    std::weak_ptr<const SmallVector<RcString, 1>> familiesGuard;
    std::weak_ptr<const components::ComputedStyle> rootStyleGuard;
    ResolvedPseudoMetrics metrics;
  };

  struct CachedResolvedFace {
    FontHandle font;
    std::vector<FontFaceDependency> dependencies;
  };

  struct FaceEntry {
    std::weak_ptr<const SmallVector<RcString, 1>> familiesGuard;
    CachedResolvedFace resolved;
  };

  struct CompositeFallbackEntry {
    std::weak_ptr<const SmallVector<RcString, 1>> familiesGuard;
    bool composite = false;
  };

  struct WrappedFirstLetterKey {
    const components::ComputedStyle* baseStyle = nullptr;
    const PropertyRegistry* firstLetterProps = nullptr;
    const components::RetainedStyleBytes* retainedAccount = nullptr;
    components::ComputedTextComponent::TextSpan::PseudoPropertyMask mask;
    bool operator==(const WrappedFirstLetterKey&) const = default;
  };

  struct WrappedFirstLetterKeyHash {
    std::size_t operator()(const WrappedFirstLetterKey& key) const noexcept {
      std::size_t h = std::hash<const components::ComputedStyle*>()(key.baseStyle);
      combineHash(h, std::hash<const PropertyRegistry*>()(key.firstLetterProps));
      combineHash(h, std::hash<const components::RetainedStyleBytes*>()(key.retainedAccount));
      combineHash(h, std::hash<components::ComputedTextComponent::TextSpan::PseudoPropertyMask>()(
                         key.mask));
      return h;
    }
  };

  struct WrappedFirstLetterEntry {
    std::weak_ptr<const components::ComputedStyle> baseStyleGuard;
    std::weak_ptr<const PropertyRegistry> firstLetterPropsGuard;
    std::weak_ptr<const components::RetainedStyleBytes> retainedAccountGuard;
    std::shared_ptr<const PropertyRegistry> style;
    bool overridesFill = false;
    bool overridesStroke = false;
    std::size_t requiredBytes = 0;
  };

  void syncFontRevision(const FontManager& fontManager) {
    const uint64_t rev = fontManager.fontResourceRevision();
    const uint64_t famRev = fontManager.familySelectionRevision();
    const uint64_t hostKey = fontManager.hostFontKey();
    LockGuard lock(mutex_);
    if (rev != fontResourceRevision || famRev != familySelectionRevision ||
        hostKey != hostFontKey) {
      fontResourceRevision = rev;
      familySelectionRevision = famRev;
      hostFontKey = hostKey;
      canonicalPseudoMetrics.clear();
      resolvedFaces.clear();
      compositeFallbacks.clear();
    }
    purgeExpiredLocked();
  }

  void clearMetrics() {
    LockGuard lock(mutex_);
    canonicalPseudoMetrics.clear();
  }

  void clearFontCaches() {
    LockGuard lock(mutex_);
    canonicalPseudoMetrics.clear();
    resolvedFaces.clear();
    compositeFallbacks.clear();
    purgeExpiredLocked();
  }

  std::optional<ResolvedPseudoMetrics> findCanonicalMetrics(
      const EngineMetricsKey& key, const std::shared_ptr<const SmallVector<RcString, 1>>& families,
      const std::shared_ptr<const components::ComputedStyle>& rootStyle) {
    if (!families || !rootStyle) {
      return std::nullopt;
    }
    LockGuard lock(mutex_);
    const auto it = canonicalPseudoMetrics.find(key);
    if (it == canonicalPseudoMetrics.end()) {
      return std::nullopt;
    }
    if (it->second.familiesGuard.lock().get() != families.get() ||
        it->second.rootStyleGuard.lock().get() != rootStyle.get()) {
      canonicalPseudoMetrics.erase(it);
      return std::nullopt;
    }
    return it->second.metrics;
  }

  void storeCanonicalMetrics(const EngineMetricsKey& key,
                             const std::shared_ptr<const SmallVector<RcString, 1>>& families,
                             const std::shared_ptr<const components::ComputedStyle>& rootStyle,
                             const ResolvedPseudoMetrics& metrics) {
    if (!families || !rootStyle) {
      return;
    }
    LockGuard lock(mutex_);
    if (canonicalPseudoMetrics.size() >= kMaxEntries) {
      purgeExpiredLocked();
      if (canonicalPseudoMetrics.size() >= kMaxEntries) {
        canonicalPseudoMetrics.clear();
      }
    }
    canonicalPseudoMetrics[key] = MetricsEntry{families, rootStyle, metrics};
  }

  std::optional<CachedResolvedFace> findResolvedFace(
      const ResolvedFaceKey& key, const std::shared_ptr<const SmallVector<RcString, 1>>& families) {
    if (!families) {
      return std::nullopt;
    }
    LockGuard lock(mutex_);
    const auto it = resolvedFaces.find(key);
    if (it == resolvedFaces.end()) {
      return std::nullopt;
    }
    if (it->second.familiesGuard.lock().get() != families.get()) {
      resolvedFaces.erase(it);
      return std::nullopt;
    }
    return it->second.resolved;
  }

  void storeResolvedFace(const ResolvedFaceKey& key,
                         const std::shared_ptr<const SmallVector<RcString, 1>>& families,
                         FontHandle font, std::vector<FontFaceDependency> dependencies) {
    if (!families) {
      return;
    }
    LockGuard lock(mutex_);
    if (resolvedFaces.size() >= kMaxEntries) {
      purgeExpiredLocked();
      if (resolvedFaces.size() >= kMaxEntries) {
        resolvedFaces.clear();
      }
    }
    resolvedFaces[key] = FaceEntry{families, CachedResolvedFace{font, std::move(dependencies)}};
  }

  std::optional<bool> findCompositeFallback(
      const ResolvedFaceKey& key, const std::shared_ptr<const SmallVector<RcString, 1>>& families) {
    if (!families) {
      return std::nullopt;
    }
    LockGuard lock(mutex_);
    const auto it = compositeFallbacks.find(key);
    if (it == compositeFallbacks.end()) {
      return std::nullopt;
    }
    if (it->second.familiesGuard.lock().get() != families.get()) {
      compositeFallbacks.erase(it);
      return std::nullopt;
    }
    return it->second.composite;
  }

  void storeCompositeFallback(const ResolvedFaceKey& key,
                              const std::shared_ptr<const SmallVector<RcString, 1>>& families,
                              bool composite) {
    if (!families) {
      return;
    }
    LockGuard lock(mutex_);
    if (compositeFallbacks.size() >= kMaxEntries) {
      purgeExpiredLocked();
      if (compositeFallbacks.size() >= kMaxEntries) {
        compositeFallbacks.clear();
      }
    }
    compositeFallbacks[key] = CompositeFallbackEntry{families, composite};
  }

  std::optional<WrappedFirstLetterEntry> findWrappedFirstLetter(
      const std::shared_ptr<const components::ComputedStyle>& baseStyle,
      const std::shared_ptr<const PropertyRegistry>& firstLetterProps,
      const std::shared_ptr<components::RetainedStyleBytes>& retainedAccount,
      const components::ComputedTextComponent::TextSpan::PseudoPropertyMask& mask) {
    if (!baseStyle || !firstLetterProps) {
      return std::nullopt;
    }
    const WrappedFirstLetterKey key{baseStyle.get(), firstLetterProps.get(), retainedAccount.get(),
                                    mask};
    LockGuard lock(mutex_);
    const auto it = wrappedFirstLetterStyles.find(key);
    if (it == wrappedFirstLetterStyles.end()) {
      return std::nullopt;
    }
    const bool retainedExpired =
        retainedAccount && it->second.retainedAccountGuard.lock().get() != retainedAccount.get();
    if (it->second.baseStyleGuard.lock().get() != baseStyle.get() ||
        it->second.firstLetterPropsGuard.lock().get() != firstLetterProps.get() ||
        retainedExpired) {
      wrappedFirstLetterStyles.erase(it);
      return std::nullopt;
    }
    return it->second;
  }

  void storeWrappedFirstLetter(
      const std::shared_ptr<const components::ComputedStyle>& baseStyle,
      const std::shared_ptr<const PropertyRegistry>& firstLetterProps,
      const std::shared_ptr<components::RetainedStyleBytes>& retainedAccount,
      const components::ComputedTextComponent::TextSpan::PseudoPropertyMask& mask,
      std::shared_ptr<const PropertyRegistry> style, bool overridesFill, bool overridesStroke,
      std::size_t requiredBytes) {
    if (!baseStyle || !firstLetterProps) {
      return;
    }
    const WrappedFirstLetterKey key{baseStyle.get(), firstLetterProps.get(), retainedAccount.get(),
                                    mask};
    LockGuard lock(mutex_);
    if (wrappedFirstLetterStyles.size() >= kMaxEntries) {
      purgeExpiredLocked();
      if (wrappedFirstLetterStyles.size() >= kMaxEntries) {
        wrappedFirstLetterStyles.clear();
      }
    }
    wrappedFirstLetterStyles[key] =
        WrappedFirstLetterEntry{baseStyle,     firstLetterProps, retainedAccount, std::move(style),
                                overridesFill, overridesStroke,  requiredBytes};
  }

  void purgeExpiredLocked() {
    std::erase_if(canonicalPseudoMetrics, [](const auto& entry) {
      return entry.second.familiesGuard.expired() || entry.second.rootStyleGuard.expired();
    });
    std::erase_if(resolvedFaces,
                  [](const auto& entry) { return entry.second.familiesGuard.expired(); });
    std::erase_if(compositeFallbacks,
                  [](const auto& entry) { return entry.second.familiesGuard.expired(); });
    std::erase_if(wrappedFirstLetterStyles, [](const auto& entry) {
      return entry.second.baseStyleGuard.expired() ||
             entry.second.firstLetterPropsGuard.expired() ||
             (entry.first.retainedAccount != nullptr &&
              entry.second.retainedAccountGuard.expired());
    });
  }

  Mutex mutex_;
  uint64_t fontResourceRevision = 0;
  uint64_t familySelectionRevision = 0;
  uint64_t hostFontKey = 0;
  std::unordered_map<EngineMetricsKey, MetricsEntry, EngineMetricsKeyHash> canonicalPseudoMetrics;
  std::unordered_map<ResolvedFaceKey, FaceEntry, ResolvedFaceKeyHash> resolvedFaces;
  std::unordered_map<ResolvedFaceKey, CompositeFallbackEntry, ResolvedFaceKeyHash>
      compositeFallbacks;
  std::unordered_map<WrappedFirstLetterKey, WrappedFirstLetterEntry, WrappedFirstLetterKeyHash>
      wrappedFirstLetterStyles;
};

namespace {

using PseudoFontCache = text_engine_detail::PseudoFontCache;

class SpanFontFamilyLists {
public:
  explicit SpanFontFamilyLists(
      std::shared_ptr<components::RetainedStyleBytes> retainedStyleBytes = nullptr)
      : retainedStyleBytes_(std::move(retainedStyleBytes)) {}

  /// The font-family list of the spans styled by \p styleEntity, whose style is \p properties.
  std::shared_ptr<const SmallVector<RcString, 1>> listFor(Entity styleEntity,
                                                          const PropertyRegistry& properties) {
    auto [found, inserted] = byStyle_.try_emplace(styleEntity);
    if (inserted) {
      found->second = share(properties.fontFamily.get().value(), /*chargeBudget=*/false);
    }
    return found->second;
  }

  /// The font-family list for a pseudo-styled span. When \p fontFamilyOwner is an immutable
  /// pseudo-property owner with a stored list, aliases that list directly (zero copies, zero
  /// retained-budget pinning, identical pointer across draws and `<use>` occurrences). Otherwise
  /// caches by immutable pseudo owner across `<tspan>`s or by
  /// `(styleEntity, pseudoStylePtr, pseudo flags)`, reusing \p existing when unchanged and
  /// charging genuinely new lists to \ref retainedStyleBytes_.
  std::shared_ptr<const SmallVector<RcString, 1>> listForPseudo(
      Entity styleEntity, const PropertyRegistry* pseudoStylePtr,
      const std::shared_ptr<const PropertyRegistry>& fontFamilyOwner, bool hasFirstLine,
      bool hasFirstLetter, const PropertyRegistry& properties,
      const std::shared_ptr<const SmallVector<RcString, 1>>& existing = nullptr) {
    if (fontFamilyOwner != nullptr) {
      if (const SmallVector<RcString, 1>* stored = fontFamilyOwner->fontFamily.getStoredValue()) {
        return std::shared_ptr<const SmallVector<RcString, 1>>(fontFamilyOwner, stored);
      }
      if (const auto it = byPseudoSource_.find(fontFamilyOwner.get());
          it != byPseudoSource_.end()) {
        return it->second;
      }
      auto result =
          share(fontFamilyOwner->fontFamily.get().value(), /*chargeBudget=*/true, existing);
      byPseudoSource_.emplace(fontFamilyOwner.get(), result);
      return result;
    }
    if (pseudoStylePtr != nullptr) {
      const PseudoKey key{styleEntity, pseudoStylePtr, hasFirstLine, hasFirstLetter};
      if (const auto it = byPseudoStyle_.find(key); it != byPseudoStyle_.end()) {
        return it->second;
      }
      auto result = share(properties.fontFamily.get().value(), /*chargeBudget=*/true, existing);
      byPseudoStyle_.emplace(key, result);
      return result;
    }
    return share(properties.fontFamily.get().value(), /*chargeBudget=*/true, existing);
  }

private:
  struct PseudoKey {
    Entity entity = entt::null;
    const PropertyRegistry* pseudoStyle = nullptr;
    bool hasFirstLine = false;
    bool hasFirstLetter = false;
    bool operator==(const PseudoKey&) const = default;
  };

  struct PseudoKeyHash {
    std::size_t operator()(const PseudoKey& key) const noexcept {
      std::size_t h = std::hash<Entity>()(key.entity);
      h ^= std::hash<const PropertyRegistry*>()(key.pseudoStyle) + 0x9e3779b9 + (h << 6) + (h >> 2);
      h ^= (static_cast<std::size_t>(key.hasFirstLine) |
            (static_cast<std::size_t>(key.hasFirstLetter) << 1)) +
           0x9e3779b9 + (h << 6) + (h >> 2);
      return h;
    }
  };
  std::shared_ptr<const SmallVector<RcString, 1>> allocateList(SmallVector<RcString, 1> families,
                                                               bool chargeBudget) {
    if (!chargeBudget || !retainedStyleBytes_) {
      return std::make_shared<const SmallVector<RcString, 1>>(std::move(families));
    }
    const std::size_t bytes = FontFamilyListBytes(families);
    if (!retainedStyleBytes_->reserve(bytes)) {
      return nullptr;
    }
    auto* heapList = new SmallVector<RcString, 1>(std::move(families));
    std::shared_ptr<components::RetainedStyleBytes> account = retainedStyleBytes_;
    auto deleter = [account, bytes](const SmallVector<RcString, 1>* ptr) {
      delete ptr;
      if (account) {
        account->release(bytes);
      }
    };
    return std::shared_ptr<const SmallVector<RcString, 1>>(heapList, std::move(deleter));
  }

  /// The kept copy of \p families, keeping unbudgeted lists separate so non-pseudo spans never
  /// pin allocations charged to \ref retainedStyleBytes_.
  std::shared_ptr<const SmallVector<RcString, 1>> share(
      const SmallVector<RcString, 1>& families, bool chargeBudget,
      const std::shared_ptr<const SmallVector<RcString, 1>>& existing = nullptr) {
    std::size_t hash = families.size();
    for (const RcString& family : families) {
      hash = hash * 31 + std::hash<std::string_view>()(std::string_view(family));
    }
    const std::span<const RcString> list(families.data(), families.size());
    if (auto found = findDistinct(distinct_, hash, list)) {
      return found;
    }
    if (!chargeBudget) {
      auto shared = allocateList(families, /*chargeBudget=*/false);
      if (shared) {
        distinct_.emplace(hash, shared);
      }
      return shared;
    }
    if (existing != nullptr &&
        std::ranges::equal(std::span<const RcString>(existing->data(), existing->size()), list)) {
      distinctBudgeted_.emplace(hash, existing);
      return existing;
    }
    if (auto found = findDistinct(distinctBudgeted_, hash, list)) {
      return found;
    }
    auto shared = allocateList(families, /*chargeBudget=*/true);
    if (shared) {
      distinctBudgeted_.emplace(hash, shared);
    }
    return shared;
  }

  static std::shared_ptr<const SmallVector<RcString, 1>> findDistinct(
      const std::unordered_multimap<std::size_t, std::shared_ptr<const SmallVector<RcString, 1>>>&
          map,
      std::size_t hash, std::span<const RcString> list) {
    auto [first, last] = map.equal_range(hash);
    for (; first != last; ++first) {
      const std::span<const RcString> kept(first->second->data(), first->second->size());
      if (std::ranges::equal(kept, list)) {
        return first->second;
      }
    }
    return nullptr;
  }

  std::shared_ptr<components::RetainedStyleBytes> retainedStyleBytes_;
  std::unordered_map<Entity, std::shared_ptr<const SmallVector<RcString, 1>>> byStyle_;
  std::unordered_map<const PropertyRegistry*, std::shared_ptr<const SmallVector<RcString, 1>>>
      byPseudoSource_;
  std::unordered_map<PseudoKey, std::shared_ptr<const SmallVector<RcString, 1>>, PseudoKeyHash>
      byPseudoStyle_;
  std::unordered_multimap<std::size_t, std::shared_ptr<const SmallVector<RcString, 1>>> distinct_;
  std::unordered_multimap<std::size_t, std::shared_ptr<const SmallVector<RcString, 1>>>
      distinctBudgeted_;
};

bool LengthNeedsMeasuredFont(const Lengthd& length) {
  return length.usesFontMetricUnit();
}

bool PositionListsNeedMeasuredFont(const components::ComputedTextComponent::TextSpan& span) {
  const auto listNeedsMetrics = [](const auto& list) {
    return std::ranges::any_of(list, [](const auto& value) {
      return value.has_value() && LengthNeedsMeasuredFont(*value);
    });
  };
  return listNeedsMetrics(span.xList) || listNeedsMetrics(span.yList) ||
         listNeedsMetrics(span.dxList) || listNeedsMetrics(span.dyList);
}

bool StyleLengthsNeedMeasuredFont(const PropertyRegistry& properties) {
  const LineHeight lineHeight = properties.lineHeight.get().value();
  const bool measuredLineHeight =
      (lineHeight.isLength() && LengthNeedsMeasuredFont(lineHeight.length)) ||
      (lineHeight.isNumber() && lineHeight.number.expr &&
       lineHeight.number.expr->usesFontMetricUnit());
  return LengthNeedsMeasuredFont(properties.fontSize.get().value()) ||
         LengthNeedsMeasuredFont(properties.letterSpacing.get().value()) ||
         LengthNeedsMeasuredFont(properties.wordSpacing.get().value()) ||
         LengthNeedsMeasuredFont(properties.baselineShift.get().value().length) ||
         measuredLineHeight;
}

bool TextShadowsNeedMeasuredFont(const PropertyRegistry& properties) {
  return std::ranges::any_of(properties.textShadow.get().value(), [](const TextShadow& shadow) {
    return LengthNeedsMeasuredFont(shadow.offsetX) || LengthNeedsMeasuredFont(shadow.offsetY) ||
           LengthNeedsMeasuredFont(shadow.blurRadius);
  });
}

bool SpanNeedsMeasuredFont(const components::ComputedTextComponent::TextSpan& span,
                           const PropertyRegistry& properties) {
  const bool measuredTextLength = span.textLength && LengthNeedsMeasuredFont(*span.textLength);
  return StyleLengthsNeedMeasuredFont(properties) || measuredTextLength ||
         PositionListsNeedMeasuredFont(span) || TextShadowsNeedMeasuredFont(properties);
}

std::optional<double> ResolvePseudoSpanLineHeight(const PropertyRegistry& properties,
                                                  const Box2d& viewBox, FontMetrics& fm) {
  const LineHeight lh = properties.lineHeight.get().value();
  if (lh.isLength()) {
    const double px = lh.length.toPixels(viewBox, fm, Lengthd::Extent::Y);
    if (std::isfinite(px) && px >= 0.0) {
      fm.lhPx = px;
      return px;
    }
  } else if (lh.isNumber()) {
    const double mult = lh.number.evaluate(viewBox, fm, LengthExtent::Y);
    const double px = mult * fm.fontSize;
    if (std::isfinite(mult) && mult >= 0.0 && std::isfinite(px)) {
      fm.lhPx = px;
      return px;
    }
  }
  return std::nullopt;
}

using CanonicalPseudoMetricsKey = PseudoFontCache::CanonicalMetricsKey;
using CanonicalPseudoMetricsKeyHash = PseudoFontCache::CanonicalMetricsKeyHash;

double NormalizeZero(double value) noexcept {
  return value == 0.0 ? 0.0 : value;
}

bool HasCanonicalPseudoMetricsContext(const Registry& registry,
                                      const SmallVector<RcString, 1>* fontFamilies, bool measured) {
  if (fontFamilies == nullptr) {
    return false;
  }
  if (measured) {
    const auto* provider = registry.ctx().find<FontMetricsProvider>();
    if (!provider || !provider->resolveForPropertiesReadOnly) {
      return false;
    }
  }
  const auto* docCtx = registry.ctx().find<components::SVGDocumentContext>();
  return docCtx && registry.valid(docCtx->rootEntity);
}

}  // namespace

namespace text_engine_detail {
namespace {
thread_local const ScopedSharedFontFamilies* gCurrentSharedFontFamilies = nullptr;
}  // namespace

ScopedSharedFontFamilies::ScopedSharedFontFamilies(
    const void* propertyAddr, std::shared_ptr<const SmallVector<RcString, 1>> families)
    : propertyAddr_(propertyAddr),
      families_(std::move(families)),
      prev_(gCurrentSharedFontFamilies) {
  gCurrentSharedFontFamilies = this;
}

ScopedSharedFontFamilies::~ScopedSharedFontFamilies() {
  gCurrentSharedFontFamilies = prev_;
}

std::shared_ptr<const SmallVector<RcString, 1>> ScopedSharedFontFamilies::find(
    const void* propertyAddr) {
  for (const ScopedSharedFontFamilies* cur = gCurrentSharedFontFamilies; cur != nullptr;
       cur = cur->prev_) {
    if (cur->propertyAddr_ == propertyAddr) {
      return cur->families_;
    }
  }
  return nullptr;
}
}  // namespace text_engine_detail

namespace {

using text_engine_detail::ScopedSharedFontFamilies;

bool IsCanonicalPseudoLineHeight(const LineHeight& lh) {
  if (lh.isNormal()) {
    return true;
  }
  if (lh.isNumber()) {
    return lh.number.isConstant() && std::isfinite(lh.number.constantValue);
  }
  return lh.isLength() && lh.ancestorHops == 0 && !lh.length.hasMathExpr() &&
         std::isfinite(lh.length.value) && lh.length.unit != Lengthd::Unit::Lh;
}

bool HasCanonicalPseudoMetricProperties(const PropertyRegistry& properties,
                                        const Lengthd& authoredFontSize) {
  const Lengthd fontSize = properties.fontSize.get().value();
  if (fontSize.hasMathExpr() || authoredFontSize.hasMathExpr()) {
    return false;
  }
  if (!std::isfinite(fontSize.value) || !std::isfinite(authoredFontSize.value)) {
    return false;
  }
  if (!IsCanonicalPseudoLineHeight(properties.lineHeight.get().value()) ||
      !properties.fontVariationSettings.get().value().empty()) {
    return false;
  }
  const std::optional<double> sizeAdjust = properties.fontSizeAdjust.get().value();
  return !sizeAdjust.has_value() || std::isfinite(*sizeAdjust);
}

std::optional<CanonicalPseudoMetricsKey> TryBuildCanonicalPseudoMetricsKey(
    const Registry& registry, const SmallVector<RcString, 1>* fontFamilies,
    const PropertyRegistry& properties, const Lengthd& authoredFontSize, bool measured) {
  if (!HasCanonicalPseudoMetricsContext(registry, fontFamilies, measured) ||
      !HasCanonicalPseudoMetricProperties(properties, authoredFontSize)) {
    return std::nullopt;
  }
  const Lengthd fontSize = properties.fontSize.get().value();
  const LineHeight lh = properties.lineHeight.get().value();
  const double lhValue = lh.isNumber()   ? lh.number.constantValue
                         : lh.isLength() ? lh.length.value
                                         : 0.0;
  const std::optional<double> sizeAdjust = properties.fontSizeAdjust.get().value();
  return CanonicalPseudoMetricsKey{
      .fontFamilies = fontFamilies,
      .fontSizeValue = NormalizeZero(fontSize.value),
      .fontSizeUnit = fontSize.unit,
      .authoredFontSizeValue = NormalizeZero(authoredFontSize.value),
      .authoredFontSizeUnit = authoredFontSize.unit,
      .lineHeightKind = lh.kind,
      .lineHeightValue = NormalizeZero(lhValue),
      .lineHeightUnit = lh.isLength() ? lh.length.unit : Lengthd::Unit::None,
      .fontWeight = properties.fontWeight.get().value(),
      .fontStyle = properties.fontStyle.get().value(),
      .fontStretch = properties.fontStretch.get().value(),
      .fontOpticalSizing = properties.fontOpticalSizing.get().value(),
      .hasFontSizeAdjust = sizeAdjust.has_value(),
      .fontSizeAdjust = sizeAdjust ? NormalizeZero(*sizeAdjust) : 0.0,
      .writingMode = properties.writingMode.get().value(),
      .textOrientation = properties.textOrientation.get().value(),
      .measured = measured,
  };
}

struct EngineMetricsLookup {
  PseudoFontCache::EngineMetricsKey key;
  std::shared_ptr<const components::ComputedStyle> rootStyle;
};

std::optional<EngineMetricsLookup> TryBuildEngineMetricsLookup(
    const Registry& registry, const CanonicalPseudoMetricsKey& canonical, const Box2d& viewBox,
    const FontMetrics& fallback) {
  const auto* docCtx = registry.ctx().find<components::SVGDocumentContext>();
  if (!docCtx || !registry.valid(docCtx->rootEntity)) {
    return std::nullopt;
  }
  const auto* rootStyleComp =
      registry.try_get<components::ComputedStyleComponent>(docCtx->rootEntity);
  if (!rootStyleComp || !rootStyleComp->style) {
    return std::nullopt;
  }
  const std::optional<Vector2d> autoViewport =
      components::StyleSystem::resolveAutomaticViewportSize(registry);
  const Vector2d autoSize = autoViewport.value_or(Vector2d::Zero());
  const bool hasFallbackViewport = fallback.viewportSize.has_value();
  const Vector2d fallbackSize = hasFallbackViewport ? *fallback.viewportSize : Vector2d::Zero();
  return EngineMetricsLookup{
      .key =
          PseudoFontCache::EngineMetricsKey{
              .canonical = canonical,
              .rootStyle = rootStyleComp->style.get(),
              .viewBoxMinX = NormalizeZero(viewBox.topLeft.x),
              .viewBoxMinY = NormalizeZero(viewBox.topLeft.y),
              .viewBoxMaxX = NormalizeZero(viewBox.bottomRight.x),
              .viewBoxMaxY = NormalizeZero(viewBox.bottomRight.y),
              .hasAutoViewport = autoViewport.has_value(),
              .autoViewportW = NormalizeZero(autoSize.x),
              .autoViewportH = NormalizeZero(autoSize.y),
              .hasFallbackViewport = hasFallbackViewport,
              .fallbackViewportW = NormalizeZero(fallbackSize.x),
              .fallbackViewportH = NormalizeZero(fallbackSize.y),
          },
      .rootStyle = rootStyleComp->style,
  };
}

class SpanMetricsCache {
public:
  using ResolvedPseudoMetrics = PseudoFontCache::ResolvedPseudoMetrics;

  SpanMetricsCache(Registry& registry, const Box2d& viewBox, const FontMetrics& fallback,
                   PseudoFontCache* engineCache = nullptr)
      : registry_(registry), viewBox_(viewBox), fallback_(fallback), engineCache_(engineCache) {}

  std::shared_ptr<const FontMetrics> get(Entity entity, bool measured) {
    auto& cache = measured ? measured_ : cheap_;
    auto [found, inserted] = cache.try_emplace(entity);
    if (!inserted) {
      return found->second;
    }
    FontMetrics resolved =
        components::LayoutSystem::resolveFontMetrics(registry_, entity, viewBox_, measured);
    if (!resolved.viewportSize.has_value()) {
      resolved.viewportSize = fallback_.viewportSize;
    }
    found->second = std::make_shared<const FontMetrics>(std::move(resolved));
    return found->second;
  }

  /// Returns cached font metrics, resolved pixel `font-size`, and pseudo `line-height` for a
  /// pseudo-styled span, keyed by `(entity, pseudoStyle, flags, measured)` and deduplicated across
  /// spans and `<use>` occurrences with identical canonical font-metric inputs so repeated chunks,
  /// `<tspan>`s, and `<use>` occurrences measure fonts only once. The reference is valid while this
  /// cache exists.
  const ResolvedPseudoMetrics& getPseudo(
      Entity entity, const PropertyRegistry* pseudoStyle,
      const std::shared_ptr<const SmallVector<RcString, 1>>& fontFamilies, bool hasFirstLine,
      bool hasFirstLetter, const PropertyRegistry& properties, bool measured,
      const Lengthd& authoredFontSize) UTILS_LIFETIME_BOUND {
    const PseudoMetricsKey key{entity, pseudoStyle, hasFirstLine, hasFirstLetter, measured};
    auto [found, inserted] = pseudoMetrics_.try_emplace(key);
    if (!inserted) {
      return found->second;
    }
    if (const auto canonicalKey = TryBuildCanonicalPseudoMetricsKey(
            registry_, fontFamilies.get(), properties, authoredFontSize, measured)) {
      found->second = getOrComputeCanonical(entity, *canonicalKey, fontFamilies, properties,
                                            measured, authoredFontSize);
      return found->second;
    }
    found->second =
        computePseudoMetrics(entity, fontFamilies, properties, measured, authoredFontSize);
    return found->second;
  }

  std::shared_ptr<const FontMetrics> getForEffectiveProperties(
      Entity entity, const std::shared_ptr<const SmallVector<RcString, 1>>& fontFamilies,
      const PropertyRegistry& properties) {
    const Lengthd fontSize = properties.fontSize.get().value();
    if (const auto canonicalKey = TryBuildCanonicalPseudoMetricsKey(
            registry_, fontFamilies.get(), properties, fontSize, /*measured=*/true)) {
      return getOrComputeCanonical(entity, *canonicalKey, fontFamilies, properties,
                                   /*measured=*/true, fontSize)
          .fontMetrics;
    }
    return computePseudoMetrics(entity, fontFamilies, properties, /*measured=*/true, fontSize)
        .fontMetrics;
  }

  FontMetrics resolveForProperties(
      Entity entity, const std::shared_ptr<const SmallVector<RcString, 1>>& fontFamilies,
      const PropertyRegistry& properties, bool measured, bool& resolvedFromPropertiesProvider) {
    resolvedFromPropertiesProvider = false;
    if (measured) {
      if (const auto* provider = registry_.ctx().find<FontMetricsProvider>();
          provider && provider->resolveForPropertiesReadOnly) {
        const ScopedSharedFontFamilies sharedGuard(&properties.fontFamily, fontFamilies);
        FontMetrics resolved =
            provider->resolveForPropertiesReadOnly(registry_, entity, properties, viewBox_);
        if (!resolved.viewportSize.has_value()) {
          resolved.viewportSize = fallback_.viewportSize;
        }
        resolvedFromPropertiesProvider = true;
        return resolved;
      }
    }
    return *get(entity, measured);
  }

private:
  ResolvedPseudoMetrics getOrComputeCanonical(
      Entity entity, const CanonicalPseudoMetricsKey& canonicalKey,
      const std::shared_ptr<const SmallVector<RcString, 1>>& fontFamilies,
      const PropertyRegistry& properties, bool measured, const Lengthd& authoredFontSize) {
    auto [canonFound, canonInserted] = canonicalPseudoMetrics_.try_emplace(canonicalKey);
    if (!canonInserted) {
      return canonFound->second;
    }
    const auto engineLookup =
        engineCache_ ? TryBuildEngineMetricsLookup(registry_, canonicalKey, viewBox_, fallback_)
                     : std::nullopt;
    if (engineLookup) {
      if (const auto cached = engineCache_->findCanonicalMetrics(engineLookup->key, fontFamilies,
                                                                 engineLookup->rootStyle)) {
        canonFound->second = *cached;
        return canonFound->second;
      }
    }
    canonFound->second =
        computePseudoMetrics(entity, fontFamilies, properties, measured, authoredFontSize);
    if (engineLookup) {
      engineCache_->storeCanonicalMetrics(engineLookup->key, fontFamilies, engineLookup->rootStyle,
                                          canonFound->second);
    }
    return canonFound->second;
  }

  ResolvedPseudoMetrics computePseudoMetrics(
      Entity entity, const std::shared_ptr<const SmallVector<RcString, 1>>& fontFamilies,
      const PropertyRegistry& properties, bool measured, const Lengthd& authoredFontSize) {
    ResolvedPseudoMetrics result;
    bool resolvedFromPropertiesProvider = false;
    FontMetrics fm = resolveForProperties(entity, fontFamilies, properties, measured,
                                          resolvedFromPropertiesProvider);
    fm.fontSize = authoredFontSize.toPixels(viewBox_, fm, Lengthd::Extent::Mixed);
    result.resolvedFontSize = Lengthd(fm.fontSize, Lengthd::Unit::Px);
    if (resolvedFromPropertiesProvider) {
      const LineHeight lh = properties.lineHeight.get().value();
      if (!lh.isNormal() && fm.lhPx.has_value() && std::isfinite(*fm.lhPx) && *fm.lhPx >= 0.0) {
        result.pseudoLineHeightPx = *fm.lhPx;
      }
    } else {
      result.pseudoLineHeightPx = ResolvePseudoSpanLineHeight(properties, viewBox_, fm);
    }
    result.fontMetrics = std::make_shared<const FontMetrics>(std::move(fm));
    return result;
  }

  struct PseudoMetricsKey {
    Entity entity = entt::null;
    const PropertyRegistry* pseudoStyle = nullptr;
    bool hasFirstLine = false;
    bool hasFirstLetter = false;
    bool measured = false;
    bool operator==(const PseudoMetricsKey&) const = default;
  };

  struct PseudoMetricsKeyHash {
    std::size_t operator()(const PseudoMetricsKey& key) const noexcept {
      std::size_t h = std::hash<Entity>()(key.entity);
      h ^= std::hash<const PropertyRegistry*>()(key.pseudoStyle) + 0x9e3779b9 + (h << 6) + (h >> 2);
      const std::size_t flags = static_cast<std::size_t>(key.hasFirstLine) |
                                (static_cast<std::size_t>(key.hasFirstLetter) << 1) |
                                (static_cast<std::size_t>(key.measured) << 2);
      h ^= flags + 0x9e3779b9 + (h << 6) + (h >> 2);
      return h;
    }
  };

  Registry& registry_;
  const Box2d& viewBox_;
  const FontMetrics& fallback_;
  PseudoFontCache* engineCache_ = nullptr;
  std::unordered_map<Entity, std::shared_ptr<const FontMetrics>> cheap_;
  std::unordered_map<Entity, std::shared_ptr<const FontMetrics>> measured_;
  std::unordered_map<PseudoMetricsKey, ResolvedPseudoMetrics, PseudoMetricsKeyHash> pseudoMetrics_;
  std::unordered_map<CanonicalPseudoMetricsKey, ResolvedPseudoMetrics,
                     CanonicalPseudoMetricsKeyHash>
      canonicalPseudoMetrics_;
};

struct ResolvedSpanStyle {
  Entity entity = entt::null;
  components::ComputedStyleComponent* style = nullptr;
};

ResolvedSpanStyle FindSpanStyle(Registry& registry, Entity source,
                                const TextStyleContext* styleContext) {
  Entity entity = styleContext ? styleContext->styleEntityFor(source) : source;
  auto* style = registry.try_get<components::ComputedStyleComponent>(entity);
  if ((style && style->properties()) ||
      !registry.all_of<donner::components::TreeComponent>(entity)) {
    return {entity, style};
  }
  const Entity parent = registry.get<donner::components::TreeComponent>(entity).parent();
  return parent != entt::null
             ? ResolvedSpanStyle{parent,
                                 registry.try_get<components::ComputedStyleComponent>(parent)}
             : ResolvedSpanStyle{entity, style};
}

void ResolveTextLengthOwnerStyles(Registry& registry, components::ComputedTextComponent& text,
                                  const TextStyleContext* styleContext, SpanMetricsCache& metrics) {
  text.textLengthOwnerFontMetrics.clear();
  for (auto& [owner, fontSize] : text.textLengthOwnerFontSizes) {
    const ResolvedSpanStyle resolved = FindSpanStyle(registry, owner, styleContext);
    if (!resolved.style || !resolved.style->properties()) {
      continue;
    }
    fontSize = resolved.style->properties()->fontSize.get().value();
    const auto* component = registry.try_get<components::TextComponent>(owner);
    const bool measured =
        component && component->textLength && LengthNeedsMeasuredFont(*component->textLength);
    text.textLengthOwnerFontMetrics[owner] = metrics.get(resolved.entity, measured);
  }
}

DominantBaseline ResolveSpanDominantBaseline(Registry& registry, Entity entity,
                                             const PropertyRegistry& properties) {
  const DominantBaseline baseline = properties.dominantBaseline.get().value();
  if (baseline != DominantBaseline::NoChange ||
      !registry.all_of<donner::components::TreeComponent>(entity)) {
    return baseline;
  }
  const Entity parent = registry.get<donner::components::TreeComponent>(entity).parent();
  const auto* parentStyle =
      parent != entt::null ? registry.try_get<components::ComputedStyleComponent>(parent) : nullptr;
  return parentStyle && parentStyle->properties()
             ? parentStyle->properties()->dominantBaseline.get().value()
             : baseline;
}

using SpanBaselineKeyword = components::ComputedTextComponent::TextSpan::BaselineShiftKeyword;

bool IsLineRelativeBaselineShift(SpanBaselineKeyword keyword) {
  return keyword == SpanBaselineKeyword::Top || keyword == SpanBaselineKeyword::Center ||
         keyword == SpanBaselineKeyword::Bottom;
}

using BaselineShiftBox = components::ComputedTextComponent::TextSpan::BaselineShiftBox;

/// A line-relative `baseline-shift` and the element and box that declare it.
struct LineRelativeShift {
  SpanBaselineKeyword keyword;
  Entity element = entt::null;
  BaselineShiftBox box = BaselineShiftBox::Element;
};

/// The line-relative shift that positions a span: its own, or its nearest ancestor's.
std::optional<LineRelativeShift> FindLineRelativeShift(
    const components::ComputedTextComponent::TextSpan& span) {
  if (IsLineRelativeBaselineShift(span.baselineShiftKeyword)) {
    return LineRelativeShift{span.baselineShiftKeyword, span.baselineShiftElement,
                             span.baselineShiftBox};
  }
  for (const auto& ancestor : span.ancestorBaselineShifts) {
    if (IsLineRelativeBaselineShift(ancestor.keyword)) {
      return LineRelativeShift{ancestor.keyword, ancestor.element};
    }
  }
  return std::nullopt;
}

/// Whether `text-orientation: mixed` rotates a glyph whose cluster starts with \p codepoint.
bool IsMixedGlyphSideways(const TextBackend::ShapedGlyph& glyph, uint32_t codepoint) {
  if (glyph.verticalTrSideways) {
    return *glyph.verticalTrSideways;
  }
  // SPEC: UAX #50 rotates `Tr` characters that have no vertical alternate.
  const VerticalOrientation orientation = LookupVerticalOrientation(codepoint);
  return orientation == VerticalOrientation::R || orientation == VerticalOrientation::Tr;
}

/// Whether vertical text with \p orientation rotates a glyph whose cluster starts with \p
/// codepoint.
bool IsGlyphSideways(TextOrientation orientation, const TextBackend::ShapedGlyph& glyph,
                     uint32_t codepoint) {
  return orientation == TextOrientation::Sideways ||
         (orientation == TextOrientation::Mixed && IsMixedGlyphSideways(glyph, codepoint));
}

/**
 * Returns the orientation to kern two shaped glyphs of vertical text with, or nullopt when only one
 * of them is rotated. Shaping kerns no such pair either, because the two have no common baseline.
 */
std::optional<TextOrientation> KernedPairOrientation(bool previousSideways, bool sideways) {
  if (previousSideways != sideways) {
    return std::nullopt;
  }
  return sideways ? TextOrientation::Sideways : TextOrientation::Upright;
}

bool IsTextRoot(Registry& registry, Entity entity, const TextStyleContext* styleContext) {
  return styleContext ? entity == styleContext->rootEntity
                      : registry.any_of<components::TextRootComponent>(entity);
}

bool StopsSpanAncestorWalk(Registry& registry, Entity entity,
                           const TextStyleContext* styleContext) {
  return entity == entt::null || (styleContext && entity == styleContext->rootEntity) ||
         registry.any_of<components::TextRootComponent>(entity);
}

void ResolveSpanAncestorShifts(Registry& registry,
                               components::ComputedTextComponent::TextSpan& span, Entity entity,
                               const TextStyleContext* styleContext, SpanMetricsCache& metrics) {
  while (registry.all_of<donner::components::TreeComponent>(entity)) {
    entity = registry.get<donner::components::TreeComponent>(entity).parent();
    if (StopsSpanAncestorWalk(registry, entity, styleContext)) {
      return;
    }
    const auto* style = registry.try_get<components::ComputedStyleComponent>(entity);
    if (!style || !style->properties()) {
      continue;
    }
    const PropertyRegistry& properties = *style->properties();
    const BaselineShift shift = properties.baselineShift.get().value();
    span.ancestorBaselineShifts.push_back(
        {shift.keyword, shift.length,
         metrics.get(entity, LengthNeedsMeasuredFont(shift.length) ||
                                 StyleLengthsNeedMeasuredFont(properties)),
         entity});
  }
}

/// The baseline of its parent that an element aligns to.
DominantBaseline ResolveAlignmentBaseline(Registry& registry, Entity entity,
                                          const PropertyRegistry& properties) {
  const DominantBaseline alignment = properties.alignmentBaseline.get().value();
  return alignment != DominantBaseline::Auto
             ? alignment
             : ResolveSpanDominantBaseline(registry, entity, properties);
}

/// Resolves the alignment and the size adjustment of the root's own inline box, which line-relative
/// shifts measure.
void ResolveRootBoxStyle(Registry& registry, components::ComputedTextComponent& text,
                         const TextStyleContext* styleContext) {
  text.rootAlignmentBaseline = DominantBaseline::Auto;
  text.rootFontSizeAdjust.reset();
  const auto span = std::find_if(text.spans.begin(), text.spans.end(), [](const auto& candidate) {
    return FindLineRelativeShift(candidate).has_value();
  });
  if (span == text.spans.end()) {
    return;
  }
  Entity entity = span->baselineShiftElement;
  while (!StopsSpanAncestorWalk(registry, entity, styleContext) &&
         registry.all_of<donner::components::TreeComponent>(entity)) {
    entity = registry.get<donner::components::TreeComponent>(entity).parent();
  }
  const auto* style =
      entity != entt::null ? registry.try_get<components::ComputedStyleComponent>(entity) : nullptr;
  if (style && style->properties()) {
    text.rootAlignmentBaseline = ResolveAlignmentBaseline(registry, entity, *style->properties());
    text.rootFontSizeAdjust = style->properties()->fontSizeAdjust.get().value();
  }
}

void ResolveSpanTextLength(Registry& registry, components::ComputedTextComponent::TextSpan& span) {
  const auto* component = registry.try_get<components::TextComponent>(span.sourceEntity);
  if (!component || !component->textLength.has_value() ||
      components::HasDisplayContents(registry, span.sourceEntity)) {
    return;
  }
  span.textLength = component->textLength;
  span.lengthAdjust = components::PresentedLengthAdjust(registry, span.sourceEntity);
}

std::size_t FontFamilyPropertyIndex() {
  static const std::size_t kIndex = []() {
    PropertyRegistry proto;
    std::size_t found = 0;
    const auto tuple = proto.allProperties();
    PropertyRegistry::forEachProperty<0, PropertyRegistry::numProperties()>([&](auto index) {
      if (static_cast<const void*>(&std::get<index.value>(tuple)) ==
          static_cast<const void*>(&proto.fontFamily)) {
        found = index.value;
      }
    });
    return found;
  }();
  return kIndex;
}

bool HasStaticPseudoFontFamily(const std::shared_ptr<const PropertyRegistry>& rawLayer,
                               const std::shared_ptr<const PropertyRegistry>& resolvedLayer) {
  if (!resolvedLayer || !resolvedLayer->fontFamily.isSpecified() || !rawLayer) {
    return false;
  }
  return rawLayer->fontFamily.state == PropertyState::Set &&
         !rawLayer->unparsedProperties.contains("font-family");
}

bool HasUnparsedPseudoFontFamily(const std::shared_ptr<const PropertyRegistry>& rawLayer) {
  return rawLayer != nullptr && rawLayer->unparsedProperties.contains("font-family");
}

std::shared_ptr<const PropertyRegistry> SelectStaticPseudoFontFamilyLayer(
    bool isOccurrence, const std::shared_ptr<const PropertyRegistry>& rawLayer,
    const std::shared_ptr<const PropertyRegistry>& resolvedLayer) {
  if (!resolvedLayer) {
    return nullptr;
  }
  return (!isOccurrence || HasStaticPseudoFontFamily(rawLayer, resolvedLayer)) ? resolvedLayer
                                                                               : nullptr;
}

std::shared_ptr<const PropertyRegistry> PseudoFontFamilyOwner(
    const components::ComputedTextPseudoStylesComponent* pseudoStyles,
    const components::ComputedTextComponent::TextSpan& span, Entity styleEntity) {
  if (pseudoStyles == nullptr) {
    return nullptr;
  }
  const bool isOccurrence = styleEntity != span.sourceEntity;
  const std::size_t fontFamilyIdx = FontFamilyPropertyIndex();
  if (span.hasFirstLetterPseudoStyle && span.firstLetterOverrideMask.test(fontFamilyIdx)) {
    return SelectStaticPseudoFontFamilyLayer(isOccurrence, pseudoStyles->firstLetterRaw,
                                             pseudoStyles->firstLetter);
  }
  if (isOccurrence && span.hasFirstLetterPseudoStyle &&
      HasUnparsedPseudoFontFamily(pseudoStyles->firstLetterRaw)) {
    return nullptr;
  }
  if (span.hasFirstLinePseudoStyle && span.firstLineOverrideMask.test(fontFamilyIdx)) {
    return SelectStaticPseudoFontFamilyLayer(isOccurrence, pseudoStyles->firstLineRaw,
                                             pseudoStyles->firstLine);
  }
  return nullptr;
}

bool PseudoOverridesFontFamily(const components::ComputedTextPseudoStylesComponent* pseudoStyles,
                               const components::ComputedTextComponent::TextSpan& span,
                               Entity styleEntity) {
  if (pseudoStyles == nullptr) {
    return false;
  }
  const bool isOccurrence = styleEntity != span.sourceEntity;
  const std::size_t fontFamilyIdx = FontFamilyPropertyIndex();
  if (span.hasFirstLetterPseudoStyle &&
      (span.firstLetterOverrideMask.test(fontFamilyIdx) ||
       (isOccurrence && HasUnparsedPseudoFontFamily(pseudoStyles->firstLetterRaw)))) {
    return true;
  }
  return span.hasFirstLinePseudoStyle &&
         (span.firstLineOverrideMask.test(fontFamilyIdx) ||
          (isOccurrence && HasUnparsedPseudoFontFamily(pseudoStyles->firstLineRaw)));
}

/// The properties that the height of an inline box depends on.
const components::ComputedTextComponent::TextSpan::PseudoPropertyMask& LineHeightPropertyMask() {
  static const auto kMask = []() {
    components::ComputedTextComponent::TextSpan::PseudoPropertyMask mask;
    const PropertyRegistry proto;
    const auto tuple = proto.allProperties();
    PropertyRegistry::forEachProperty<0, PropertyRegistry::numProperties()>([&](auto index) {
      mask.set(index.value, proto.isInlineBoxHeightProperty(&std::get<index.value>(tuple)));
    });
    return mask;
  }();
  return kMask;
}

void ResolveSpanTypography(Registry& registry, components::ComputedTextComponent::TextSpan& span,
                           Entity styleEntity, const PropertyRegistry& properties,
                           const components::ComputedTextPseudoStylesComponent* pseudoStyles,
                           const Box2d& viewBox, SpanFontFamilyLists& fontFamilyLists,
                           SpanMetricsCache& metrics) {
  span.fontWeight = properties.fontWeight.get().value();
  span.fontStyle = properties.fontStyle.get().value();
  span.fontStretch = static_cast<FontStretch>(properties.fontStretch.get().value());
  span.fontOpticalSizing = properties.fontOpticalSizing.get().value();
  span.fontVariationSettings = properties.fontVariationSettings.get().value();
  span.fontVariant = properties.fontVariant.get().value();
  span.fontSynthesisSmallCaps = properties.fontSynthesisSmallCaps.get().value();
  span.fontSynthesisStyle = properties.fontSynthesisStyle.get().value();
  span.textTransform = properties.textTransform.get().value();
  span.overflowWrap = properties.overflowWrap.get().value();
  span.fontKerning = properties.fontKerning.get().value();
  span.fontSizeAdjust.emplace(properties.fontSizeAdjust.get().value());
  span.fontSize = properties.fontSize.get().value();
  span.hasResolvedFontSize = true;
  ResolveSpanTextLength(registry, span);
  if (span.pseudoStyle) {
    if (!PseudoOverridesFontFamily(pseudoStyles, span, styleEntity)) {
      span.fontFamilies = fontFamilyLists.listFor(styleEntity, properties);
    } else {
      const std::shared_ptr<const PropertyRegistry> fontFamilyOwner =
          PseudoFontFamilyOwner(pseudoStyles, span, styleEntity);
      span.fontFamilies = fontFamilyLists.listForPseudo(
          styleEntity, span.pseudoStyle.get(), fontFamilyOwner, span.hasFirstLinePseudoStyle,
          span.hasFirstLetterPseudoStyle, properties, span.fontFamilies);
    }
    const bool needsMeasured = SpanNeedsMeasuredFont(span, properties);
    const auto& resolved = metrics.getPseudo(
        styleEntity, span.pseudoStyle.get(), span.fontFamilies, span.hasFirstLinePseudoStyle,
        span.hasFirstLetterPseudoStyle, properties, needsMeasured, span.fontSize);
    span.fontSize = resolved.resolvedFontSize;
    span.pseudoLineHeightPx = resolved.pseudoLineHeightPx;
    span.fontMetrics = resolved.fontMetrics;
  } else {
    span.pseudoLineHeightPx.reset();
    span.fontMetrics = metrics.get(styleEntity, SpanNeedsMeasuredFont(span, properties));
    span.fontFamilies = fontFamilyLists.listFor(styleEntity, properties);
  }
  span.lineHeightPx =
      properties.lineHeight.get().value().isNormal() ? std::nullopt : span.fontMetrics->lhPx;
  span.visibility = properties.visibility.get().value();
  span.letterSpacingPx = properties.letterSpacing.get().value().toPixels(viewBox, *span.fontMetrics,
                                                                         Lengthd::Extent::X);
  span.wordSpacingPx =
      properties.wordSpacing.get().value().toPixels(viewBox, *span.fontMetrics, Lengthd::Extent::X);
}

std::size_t BaselineShiftPropertyIndex() {
  static const std::size_t kIndex = []() {
    PropertyRegistry proto;
    std::size_t found = 0;
    const auto tuple = proto.allProperties();
    PropertyRegistry::forEachProperty<0, PropertyRegistry::numProperties()>([&](auto index) {
      if (static_cast<const void*>(&std::get<index.value>(tuple)) ==
          static_cast<const void*>(&proto.baselineShift)) {
        found = index.value;
      }
    });
    return found;
  }();
  return kIndex;
}

/// The box of a span's element whose `baseline-shift` applies to the span.
BaselineShiftBox FindBaselineShiftBox(const components::ComputedTextComponent::TextSpan& span,
                                      bool pseudoOverridesBaselineShift) {
  if (!pseudoOverridesBaselineShift) {
    return BaselineShiftBox::Element;
  }
  const bool firstLetterDeclares =
      span.hasFirstLetterPseudoStyle &&
      (!span.hasFirstLinePseudoStyle ||
       span.firstLetterOverrideMask.test(BaselineShiftPropertyIndex()));
  return firstLetterDeclares ? BaselineShiftBox::FirstLetter : BaselineShiftBox::FirstLine;
}

/// Resolves how \p span aligns to its line and how far it is shifted from there. The box of
/// `::first-letter` is inside the element that contains the letter, so its shift adds to that of
/// the element.
void ResolveSpanBaseline(Registry& registry, components::ComputedTextComponent::TextSpan& span,
                         Entity styleEntity, const PropertyRegistry& properties,
                         const TextStyleContext* styleContext, SpanMetricsCache& metrics,
                         bool pseudoOverridesBaselineShift) {
  const BaselineShift shift = properties.baselineShift.get().value();
  span.baselineShift = shift.length;
  span.baselineShiftElement = styleEntity;
  span.baselineShiftBox = FindBaselineShiftBox(span, pseudoOverridesBaselineShift);
  span.alignmentBaseline = ResolveAlignmentBaseline(registry, styleEntity, properties);
  span.baselineShiftKeyword = SpanBaselineKeyword::Length;
  span.ancestorBaselineShifts.clear();
  if (IsTextRoot(registry, styleEntity, styleContext)) {
    if (pseudoOverridesBaselineShift) {
      span.baselineShiftKeyword = shift.keyword;
    } else {
      span.baselineShift = Lengthd(0, Lengthd::Unit::None);
    }
    return;
  }
  if (span.pseudoStyle) {
    const auto* baseStyle = registry.try_get<components::ComputedStyleComponent>(styleEntity);
    if (baseStyle && baseStyle->properties()) {
      const PropertyRegistry& baseProps = *baseStyle->properties();
      const BaselineShift baseShift = baseProps.baselineShift.get().value();
      span.ancestorBaselineShifts.push_back(
          {baseShift.keyword, baseShift.length,
           metrics.get(styleEntity, LengthNeedsMeasuredFont(baseShift.length) ||
                                        StyleLengthsNeedMeasuredFont(baseProps)),
           styleEntity});
    }
  }
  if (span.pseudoStyle && !pseudoOverridesBaselineShift) {
    span.baselineShift = Lengthd(0, Lengthd::Unit::None);
  } else {
    span.baselineShiftKeyword = shift.keyword;
  }
  ResolveSpanAncestorShifts(registry, span, styleEntity, styleContext, metrics);
}

void ResolveSpanPositioningStyle(Registry& registry,
                                 components::ComputedTextComponent::TextSpan& span,
                                 Entity styleEntity, const PropertyRegistry& properties,
                                 const TextStyleContext* styleContext) {
  span.rightToLeftInline = RightToLeftInline(properties);
  ResolveBidiEmbeddings(registry, styleEntity, styleContext, span);
  span.textAnchor = PhysicalTextAnchor(properties.textAnchor.get().value(), span.rightToLeftInline);
  span.textDecoration = properties.textDecoration.get().value();
  span.textOrientation = properties.textOrientation.get().value();
}

void BindOwnedPositionList(Registry& registry, SmallVector<std::optional<Lengthd>, 1>& values,
                           const SmallVector<Entity, 1>& owners, Lengthd::Extent extent,
                           const Box2d& viewBox, const TextStyleContext* styleContext,
                           Entity spanSource, const FontMetrics& spanMetrics, bool hasPseudoStyle,
                           SpanMetricsCache& metrics) {
  const size_t count = std::min(values.size(), owners.size());
  for (size_t index = 0; index < count; ++index) {
    if (!values[index] || owners[index] == entt::null) {
      continue;
    }
    if (!hasPseudoStyle && owners[index] == spanSource) {
      if (!styleContext) {
        values[index] = Lengthd(values[index]->toPixels(viewBox, spanMetrics, extent));
      }
      continue;
    }
    const ResolvedSpanStyle owner = FindSpanStyle(registry, owners[index], styleContext);
    if (owner.style && owner.style->properties()) {
      const bool measured = LengthNeedsMeasuredFont(*values[index]) ||
                            StyleLengthsNeedMeasuredFont(*owner.style->properties());
      values[index] =
          Lengthd(values[index]->toPixels(viewBox, *metrics.get(owner.entity, measured), extent));
    }
  }
}

void BindOwnedPositionLists(Registry& registry, components::ComputedTextComponent::TextSpan& span,
                            const Box2d& viewBox, const TextStyleContext* styleContext,
                            const FontMetrics& rootMetrics, SpanMetricsCache& metrics) {
  FontMetrics localMetrics = styleContext || !span.fontMetrics ? rootMetrics : *span.fontMetrics;
  if (!styleContext && span.hasResolvedFontSize) {
    localMetrics.fontSize = span.fontSize.toPixels(viewBox, rootMetrics, Lengthd::Extent::Mixed);
  }
  const bool hasPseudoStyle = span.pseudoStyle != nullptr;
  BindOwnedPositionList(registry, span.xList, span.xListOwners, Lengthd::Extent::X, viewBox,
                        styleContext, span.sourceEntity, localMetrics, hasPseudoStyle, metrics);
  BindOwnedPositionList(registry, span.yList, span.yListOwners, Lengthd::Extent::Y, viewBox,
                        styleContext, span.sourceEntity, localMetrics, hasPseudoStyle, metrics);
  BindOwnedPositionList(registry, span.dxList, span.dxListOwners, Lengthd::Extent::X, viewBox,
                        styleContext, span.sourceEntity, localMetrics, hasPseudoStyle, metrics);
  BindOwnedPositionList(registry, span.dyList, span.dyListOwners, Lengthd::Extent::Y, viewBox,
                        styleContext, span.sourceEntity, localMetrics, hasPseudoStyle, metrics);
}

std::size_t StrokeDasharrayPropertyIndex() {
  static const std::size_t kIndex = []() {
    PropertyRegistry proto;
    std::size_t found = 0;
    const auto tuple = proto.allProperties();
    PropertyRegistry::forEachProperty<0, PropertyRegistry::numProperties()>([&](auto index) {
      if (static_cast<const void*>(&std::get<index.value>(tuple)) ==
          static_cast<const void*>(&proto.strokeDasharray)) {
        found = index.value;
      }
    });
    return found;
  }();
  return kIndex;
}

std::shared_ptr<const SmallVector<RcString, 1>> MatchStoredFontFamilies(
    const std::shared_ptr<const PropertyRegistry>& owner, const SmallVector<RcString, 1>& target) {
  if (!owner) {
    return nullptr;
  }
  const auto* stored = owner->fontFamily.getStoredValue();
  if (!stored || !std::ranges::equal(*stored, target)) {
    return nullptr;
  }
  return std::shared_ptr<const SmallVector<RcString, 1>>(owner, stored);
}

std::shared_ptr<const SmallVector<RcString, 1>> ResolveOccurrenceEffectiveSharedFamilies(
    const Registry& registry, const components::ComputedTextPseudoStylesComponent* pseudoStyles,
    Entity resolveEntity, const PropertyRegistry& effectiveProps) {
  const auto* target = effectiveProps.fontFamily.getStoredValue();
  if (!target) {
    return nullptr;
  }
  if (pseudoStyles != nullptr) {
    if (auto match = MatchStoredFontFamilies(pseudoStyles->firstLetter, *target)) {
      return match;
    }
    if (auto match = MatchStoredFontFamilies(pseudoStyles->firstLine, *target)) {
      return match;
    }
  }
  if (const auto* style = registry.try_get<components::ComputedStyleComponent>(resolveEntity);
      style && style->style) {
    if (const auto* stored = style->style->properties.fontFamily.getStoredValue();
        stored && std::ranges::equal(*stored, *target)) {
      return std::shared_ptr<const SmallVector<RcString, 1>>(style->style, stored);
    }
  }
  return nullptr;
}

struct OccurrenceLayoutStyleKey {
  using PseudoPropertyMask = components::ComputedTextComponent::TextSpan::PseudoPropertyMask;

  Entity sourceEntity = entt::null;
  Entity styleEntity = entt::null;
  bool hasFirstLine = false;
  bool hasFirstLetter = false;
  PseudoPropertyMask firstLineMask;
  PseudoPropertyMask firstLetterMask;
  bool operator==(const OccurrenceLayoutStyleKey&) const = default;
};

struct OccurrenceLayoutStyleKeyHash {
  using PseudoPropertyMask = components::ComputedTextComponent::TextSpan::PseudoPropertyMask;

  std::size_t operator()(const OccurrenceLayoutStyleKey& key) const noexcept {
    std::size_t h = std::hash<Entity>()(key.sourceEntity);
    h ^= std::hash<Entity>()(key.styleEntity) + 0x9e3779b9 + (h << 6) + (h >> 2);
    h ^= (static_cast<std::size_t>(key.hasFirstLine) |
          (static_cast<std::size_t>(key.hasFirstLetter) << 1)) +
         0x9e3779b9 + (h << 6) + (h >> 2);
    h ^= std::hash<PseudoPropertyMask>()(key.firstLineMask) + 0x9e3779b9 + (h << 6) + (h >> 2);
    h ^= std::hash<PseudoPropertyMask>()(key.firstLetterMask) + 0x9e3779b9 + (h << 6) + (h >> 2);
    return h;
  }
};

/// What the pseudo-element rules that apply to a span override.
struct PseudoLayoutOverrides {
  bool baselineShift = false;
  /// True if `::first-letter` overrides a property in \ref LineHeightPropertyMask.
  bool firstLetterLineHeight = false;
};

struct CachedOccurrenceLayoutStyle {
  std::shared_ptr<const PropertyRegistry> merged;
  PseudoLayoutOverrides overrides;
};

using OccurrenceLayoutStyleCache =
    std::unordered_map<OccurrenceLayoutStyleKey, CachedOccurrenceLayoutStyle,
                       OccurrenceLayoutStyleKeyHash>;

/// The style that lays out \p span in one occurrence: \p occurrenceProperties, which must not be
/// null, with the pseudo-element rules of the span applied. The result is \p occurrenceProperties
/// or an entry of \p occurrenceStyleCache, and must not outlive either.
const PropertyRegistry* LookupOrResolveOccurrenceLayoutStyle(
    Registry& registry, Entity textRootEntity,
    const components::ComputedTextPseudoStylesComponent* pseudoStyles,
    const components::ComputedTextComponent::TextSpan& span, Entity styleEntity,
    const PropertyRegistry* occurrenceProperties UTILS_LIFETIME_BOUND, SpanMetricsCache& metrics,
    OccurrenceLayoutStyleCache& occurrenceStyleCache UTILS_LIFETIME_BOUND,
    PseudoLayoutOverrides& overrides,
    std::shared_ptr<const PropertyRegistry>* effectivePseudoStyle = nullptr) {
  auto firstLineMask = span.firstLineOverrideMask;
  auto firstLetterMask = span.firstLetterOverrideMask;
  const std::size_t dashIdx = StrokeDasharrayPropertyIndex();
  firstLineMask.reset(dashIdx);
  firstLetterMask.reset(dashIdx);
  const OccurrenceLayoutStyleKey key{span.sourceEntity,
                                     styleEntity,
                                     span.hasFirstLinePseudoStyle,
                                     span.hasFirstLetterPseudoStyle,
                                     firstLineMask,
                                     firstLetterMask};
  if (const auto found = occurrenceStyleCache.find(key); found != occurrenceStyleCache.end()) {
    overrides = found->second.overrides;
    if (effectivePseudoStyle != nullptr) {
      *effectivePseudoStyle = found->second.merged;
    }
    return found->second.merged ? found->second.merged.get() : occurrenceProperties;
  }
  const components::StyleSystem::OccurrenceFontMetricsResolver metricsResolver =
      [&](Entity resolveEntity, const PropertyRegistry& effectiveProps,
          const Box2d&) -> FontMetrics {
    const auto sharedFamilies = ResolveOccurrenceEffectiveSharedFamilies(
        registry, pseudoStyles, resolveEntity, effectiveProps);
    if (sharedFamilies != nullptr) {
      return *metrics.getForEffectiveProperties(resolveEntity, sharedFamilies, effectiveProps);
    }
    bool resolvedFromProvider = false;
    return metrics.resolveForProperties(resolveEntity, nullptr, effectiveProps,
                                        /*measured=*/true, resolvedFromProvider);
  };
  components::StyleSystem::OccurrencePseudoMetadata occMeta;
  std::optional<PropertyRegistry> merged = components::StyleSystem::tryResolveOccurrencePseudoStyle(
      registry, textRootEntity, span.sourceEntity, styleEntity, *occurrenceProperties,
      span.hasFirstLinePseudoStyle, span.hasFirstLetterPseudoStyle, firstLineMask, firstLetterMask,
      &occMeta, &metricsResolver);
  const PseudoLayoutOverrides applied{
      .baselineShift = merged.has_value() && occMeta.overridesBaselineShift,
      .firstLetterLineHeight = merged.has_value() && occMeta.firstLetterOverridesLineHeight,
  };
  std::shared_ptr<const PropertyRegistry> sharedMerged;
  if (merged.has_value()) {
    sharedMerged = std::make_shared<const PropertyRegistry>(std::move(*merged));
  }
  auto [inserted, ok] = occurrenceStyleCache.emplace(
      key, CachedOccurrenceLayoutStyle{std::move(sharedMerged), applied});
  (void)ok;
  overrides = inserted->second.overrides;
  if (effectivePseudoStyle != nullptr) {
    *effectivePseudoStyle = inserted->second.merged;
  }
  return inserted->second.merged ? inserted->second.merged.get() : occurrenceProperties;
}

/// The style that lays out \p span, with or without pseudo-element rules. Null if \p styleEntity is
/// null, or if \p span has no pseudo-element style and \p occurrenceProperties is null. The result
/// is \p occurrenceProperties, the pseudo-element style that \p span owns, or an entry of \p
/// occurrenceStyleCache, and must not outlive any of them.
const PropertyRegistry* ResolveSpanLayoutProperties(
    Registry& registry, Entity textRootEntity,
    const components::ComputedTextPseudoStylesComponent* pseudoStyles,
    const components::ComputedTextComponent::TextSpan& span UTILS_LIFETIME_BOUND,
    Entity styleEntity, const PropertyRegistry* occurrenceProperties UTILS_LIFETIME_BOUND,
    SpanMetricsCache& metrics,
    OccurrenceLayoutStyleCache& occurrenceStyleCache UTILS_LIFETIME_BOUND,
    PseudoLayoutOverrides& overrides,
    std::shared_ptr<const PropertyRegistry>* effectivePseudoStyle = nullptr) {
  overrides = {};
  if (effectivePseudoStyle != nullptr) {
    effectivePseudoStyle->reset();
  }
  if (styleEntity == entt::null) {
    return nullptr;
  }
  if (!span.pseudoStyle) {
    return occurrenceProperties;
  }
  if (styleEntity != span.sourceEntity && occurrenceProperties != nullptr) {
    return LookupOrResolveOccurrenceLayoutStyle(
        registry, textRootEntity, pseudoStyles, span, styleEntity, occurrenceProperties, metrics,
        occurrenceStyleCache, overrides, effectivePseudoStyle);
  }
  const std::size_t baselineIdx = BaselineShiftPropertyIndex();
  overrides = {
      .baselineShift = span.firstLineOverrideMask.test(baselineIdx) ||
                       span.firstLetterOverrideMask.test(baselineIdx),
      .firstLetterLineHeight = span.hasFirstLetterPseudoStyle &&
                               (span.firstLetterOverrideMask & LineHeightPropertyMask()).any(),
  };
  if (effectivePseudoStyle != nullptr) {
    *effectivePseudoStyle = span.pseudoStyle;
  }
  return span.pseudoStyle.get();
}

double ResolveShadowLengthForLayout(const Lengthd& length, double usedSize, const Box2d& viewBox,
                                    const FontMetrics& metrics) {
  if (length.hasMathExpr()) {
    const CssMathExprPtr bound =
        length.mathExpr->bindDeclaringLengths(metrics.fontSize, metrics.rootFontSize, usedSize);
    return bound->evaluate(viewBox, metrics, LengthExtent::Mixed);
  }
  if (length.unit == Lengthd::Unit::Percent) {
    return length.value * usedSize / 100.0;
  }
  return length.toPixels(viewBox, metrics);
}

void ResolveSpanTextEffectsForLayout(const PropertyRegistry& properties, const Box2d& viewBox,
                                     components::ComputedTextComponent::TextSpan& span) {
  const css::RGBA currentColor =
      properties.color.get().value().resolve(css::RGBA::RGB(0, 0, 0), /*opacity=*/1.0f);
  const std::vector<TextShadow> declaredShadows = properties.textShadow.get().value();
  if (declaredShadows.empty()) {
    span.textShadows.reset();
  } else {
    const double usedFontSize = properties.fontSize.get().value().value;
    const FontMetrics shadowMetrics =
        span.fontMetrics ? *span.fontMetrics : FontMetrics::DefaultsWithFontSize(usedFontSize);
    auto resolvedShadows = std::make_shared<std::vector<components::ResolvedTextShadow>>();
    resolvedShadows->reserve(declaredShadows.size());
    for (const TextShadow& shadow : declaredShadows) {
      const double ox =
          ResolveShadowLengthForLayout(shadow.offsetX, usedFontSize, viewBox, shadowMetrics);
      const double oy =
          ResolveShadowLengthForLayout(shadow.offsetY, usedFontSize, viewBox, shadowMetrics);
      const double br =
          ResolveShadowLengthForLayout(shadow.blurRadius, usedFontSize, viewBox, shadowMetrics);
      if (!std::isfinite(ox) || !std::isfinite(oy) || !std::isfinite(br)) {
        continue;
      }
      const css::RGBA color =
          shadow.color.value_or(css::Color(css::Color::CurrentColor{})).resolve(currentColor, 1.0f);
      resolvedShadows->push_back(components::ResolvedTextShadow{ox, oy, std::max(0.0, br), color});
    }
    span.textShadows = resolvedShadows->empty() ? nullptr : std::move(resolvedShadows);
  }
  const TextEmphasisStyle emphasisStyle = properties.textEmphasisStyle.get().value();
  if (emphasisStyle.kind == TextEmphasisStyle::Kind::None) {
    span.emphasis.reset();
    return;
  }
  const css::RGBA emphasisColor = properties.textEmphasisColor.get()
                                      .value_or(css::Color(css::Color::CurrentColor{}))
                                      .resolve(currentColor, 1.0f);
  span.emphasis = components::ResolvedTextEmphasis{emphasisStyle, emphasisColor,
                                                   properties.textEmphasisPosition.get().value()};
}

/// Resolves the layout style of \p span, and writes the pseudo-element style that it uses to \p
/// effectivePseudoStyle if that is not null.
void ResolveSpanLayoutStyle(Registry& registry, Entity textRootEntity,
                            const components::ComputedTextPseudoStylesComponent* pseudoStyles,
                            components::ComputedTextComponent::TextSpan& span, const Box2d& viewBox,
                            const TextStyleContext* styleContext,
                            SpanFontFamilyLists& fontFamilyLists, SpanMetricsCache& metrics,
                            OccurrenceLayoutStyleCache& occurrenceStyleCache,
                            std::shared_ptr<const PropertyRegistry>* effectivePseudoStyle) {
  if (span.sourceEntity == entt::null) {
    return;
  }

  const ResolvedSpanStyle resolved = FindSpanStyle(registry, span.sourceEntity, styleContext);
  PseudoLayoutOverrides overrides;
  const PropertyRegistry* propertiesPtr =
      ResolveSpanLayoutProperties(registry, textRootEntity, pseudoStyles, span, resolved.entity,
                                  resolved.style ? resolved.style->properties() : nullptr, metrics,
                                  occurrenceStyleCache, overrides, effectivePseudoStyle);
  if (!propertiesPtr) {
    return;
  }
  const PropertyRegistry& properties = *propertiesPtr;
  ResolveSpanPositioningStyle(registry, span, resolved.entity, properties, styleContext);

  ResolveSpanTypography(registry, span, resolved.entity, properties, pseudoStyles, viewBox,
                        fontFamilyLists, metrics);
  ResolveSpanTextEffectsForLayout(properties, viewBox, span);
  span.firstLetterSetsLineHeight = overrides.firstLetterLineHeight;

  ResolveSpanBaseline(registry, span, resolved.entity, properties, styleContext, metrics,
                      overrides.baselineShift);
}

void ResolvePerSpanLayoutStyles(
    Registry& registry, Entity textRootEntity, components::ComputedTextComponent& text,
    const Box2d& viewBox, const FontMetrics& fontMetrics,
    const TextStyleContext* styleContext = nullptr, PseudoFontCache* engineCache = nullptr,
    std::vector<std::shared_ptr<const PropertyRegistry>>* effectiveSpanStyles = nullptr) {
  const auto* pseudoStyles =
      registry.try_get<components::ComputedTextPseudoStylesComponent>(textRootEntity);
  std::shared_ptr<components::RetainedStyleBytes> retainedStyleBytes =
      pseudoStyles ? pseudoStyles->retainedStyleBytes : nullptr;
  SpanFontFamilyLists fontFamilyLists(std::move(retainedStyleBytes));
  SpanMetricsCache metrics(registry, viewBox, fontMetrics, engineCache);
  OccurrenceLayoutStyleCache occurrenceStyleCache;
  ResolveTextLengthOwnerStyles(registry, text, styleContext, metrics);
  if (effectiveSpanStyles != nullptr) {
    effectiveSpanStyles->assign(text.spans.size(), nullptr);
  }

  const auto resolveSpan = [&](components::ComputedTextComponent::TextSpan& span,
                               std::shared_ptr<const PropertyRegistry>* effectiveOut) {
    ResolveSpanLayoutStyle(registry, textRootEntity, pseudoStyles, span, viewBox, styleContext,
                           fontFamilyLists, metrics, occurrenceStyleCache, effectiveOut);
  };
  for (std::size_t spanIndex = 0; spanIndex < text.spans.size(); ++spanIndex) {
    resolveSpan(text.spans[spanIndex],
                effectiveSpanStyles != nullptr ? &(*effectiveSpanStyles)[spanIndex] : nullptr);
  }
  if (text.firstLineRootBox) {
    auto rootBox =
        std::make_shared<components::ComputedTextComponent::TextSpan>(*text.firstLineRootBox);
    resolveSpan(*rootBox, nullptr);
    text.firstLineRootBox = std::move(rootBox);
  }
  ResolveRootBoxStyle(registry, text, styleContext);

  const auto resolveOwnerMetrics = [&](Entity owner) {
    const ResolvedSpanStyle resolved = FindSpanStyle(registry, owner, styleContext);
    FontMetrics result =
        resolved.entity != entt::null ? *metrics.get(resolved.entity, true) : fontMetrics;
    if (const auto size = text.textLengthOwnerFontSizes.find(owner);
        size != text.textLengthOwnerFontSizes.end()) {
      result.fontSize = size->second.toPixels(viewBox, fontMetrics, Lengthd::Extent::Y);
    }
    return result;
  };
  ResolveAnimatedTextPositions(registry, text, viewBox, resolveOwnerMetrics);
  for (auto& span : text.spans) {
    BindOwnedPositionLists(registry, span, viewBox, styleContext, fontMetrics, metrics);
  }
}

}  // namespace

namespace text_engine_detail {

/// A baseline that the font defines, else the height synthesized for it.
static double FontBaselineOr(std::optional<int> fontBaseline, double synthesized) {
  return fontBaseline ? static_cast<double>(*fontBaseline) : synthesized;
}

double computeBaselineShift(DominantBaseline baseline, const FontVMetrics& vm, float scale) {
  // SPEC: CSS Inline 3 Appendix A.2 synthesizes only the baselines that the font does not define.
  switch (baseline) {
    case DominantBaseline::Auto:
    case DominantBaseline::Alphabetic:
    case DominantBaseline::UseScript:
    case DominantBaseline::NoChange:
    case DominantBaseline::ResetSize: return 0.0;
    case DominantBaseline::Middle: {
      const double xHeight = vm.xHeight > 0 ? static_cast<double>(vm.xHeight)
                                            : static_cast<double>(vm.ascent - vm.descent) * 0.45;
      return xHeight * 0.5 * scale;
    }
    case DominantBaseline::Central:
      return vm.centralBaseline.value_or(static_cast<double>(vm.ascent + vm.descent) * 0.5) * scale;
    case DominantBaseline::Hanging:
      return FontBaselineOr(vm.hangingBaseline, vm.ascent * 0.8) * scale;
    case DominantBaseline::Mathematical:
      return FontBaselineOr(vm.mathematicalBaseline, vm.ascent * 0.5) * scale;
    case DominantBaseline::TextTop: return static_cast<double>(vm.ascent) * scale;
    case DominantBaseline::TextBottom: return static_cast<double>(vm.descent) * scale;
    case DominantBaseline::Ideographic:
      return FontBaselineOr(vm.ideographicBaseline, vm.descent) * scale;
  }
  return 0.0;
}

std::vector<ChunkRange> findChunkRanges(std::string_view spanText,
                                        const SmallVector<std::optional<Lengthd>, 1>& xList,
                                        const SmallVector<std::optional<Lengthd>, 1>& yList) {
  std::vector<ChunkRange> chunkRanges;
  size_t scanPos = 0;
  unsigned int codepointIndex = 0;
  size_t currentChunkStart = 0;
  bool previousWasJoiner = false;

  while (scanPos < spanText.size()) {
    const size_t byteStart = scanPos;
    const uint32_t cp = decodeUtf8(spanText, scanPos);
    if (BidiParagraph::IsControl(cp)) {
      continue;
    }
    const bool middle = IsTypographicMiddle(cp, codepointIndex, previousWasJoiner);
    const bool hasAbsX = codepointIndex < xList.size() && xList[codepointIndex].has_value();
    const bool hasAbsY = codepointIndex < yList.size() && yList[codepointIndex].has_value();
    if (codepointIndex != 0 && !middle && (hasAbsX || hasAbsY) && byteStart != currentChunkStart) {
      chunkRanges.push_back({currentChunkStart, byteStart});
      currentChunkStart = byteStart;
    }
    previousWasJoiner = cp == 0x200D;
    ++codepointIndex;
  }
  chunkRanges.push_back({currentChunkStart, spanText.size()});
  return chunkRanges;
}

ByteIndexMappings buildByteIndexMappings(std::string_view spanText) {
  ByteIndexMappings result;
  result.byteToCharIdx.resize(spanText.size(), 0);
  unsigned int codepointIndex = 0;
  size_t byteIndex = 0;
  while (byteIndex < spanText.size()) {
    const size_t startIndex = byteIndex;
    const uint32_t cp = decodeUtf8(spanText, byteIndex);
    for (size_t i = startIndex; i < byteIndex; ++i) {
      result.byteToCharIdx[i] = codepointIndex;
    }
    codepointIndex += !BidiParagraph::IsControl(cp);
  }
  return result;
}

/// Pen-space inputs needed when an on-path cluster changes visual position.
struct BidiPathPlacement {
  size_t character;
  double leadingAdvance;
  double trailingSpacing;
  double normalDisplacement;
  double baseline;
};

/// A typographic cluster keeps glyph-local shaping offsets separate from path placement.
struct TextPathCluster {
  size_t runIndex;
  size_t glyphStart;
  size_t glyphEnd;
  unsigned int charIndex;
  double pathOffset;
  double baselineOffset;
  double advance = 0.0;
  TextAnchor circuitAnchor = TextAnchor::Start;
  std::optional<double> absoluteAlong = std::nullopt;
  std::optional<BidiPathPlacement> bidi = std::nullopt;
};

/// Reusable path pen and cluster storage for the current textPath scope.
struct TextPathStagingState {
  double advance = 0.0;
  double dy = 0.0;
  std::vector<TextPathCluster> clusters;
};

/// The measurement of one text path, which the layouts of a text in either order share.
struct TextPathMeasurement {
  /// Whether measuring the path has used work of the document, even if the path is not valid.
  bool measured = false;
  Path::MeasuredPath path;
  /// Document memory of \ref path, or null if there is no valid measurement.
  std::shared_ptr<TextPathMeasurementReservation> reservation;
};

/// Text path measurements by the index of the first run on the path. References stay valid.
using TextPathMeasurements = std::map<size_t, TextPathMeasurement>;

struct DeferredTextPath {
  size_t firstRun = 0;
  size_t endRun = 0;
  TextPathMeasurement& measurement;
  bool closed = false;
  std::vector<TextPathCluster> clusters;
};

constexpr size_t kMaximumDeferredTextPathBytes = Path::kMaximumMeasuredPathRetainedBytes;

std::shared_ptr<components::DocumentResourceFamilyBudget> TextPathResourceFamily(
    Registry& registry) {
  auto& context = registry.ctx();
  if (!context.contains<components::DocumentResourceFamilyContext>()) {
    context.emplace<components::DocumentResourceFamilyContext>();
  }
  auto& familyContext = context.get<components::DocumentResourceFamilyContext>();
  if (!familyContext.budget) {
    familyContext.budget = std::make_shared<components::DocumentResourceFamilyBudget>();
  }
  return familyContext.budget;
}

class ScopedTextPathMeasurementWorkEpoch {
public:
  explicit ScopedTextPathMeasurementWorkEpoch(Registry& registry)
      : family_(TextPathResourceFamily(registry)) {
    family_->beginTextPathMeasurementWorkEpoch();
  }
  ~ScopedTextPathMeasurementWorkEpoch() { family_->endTextPathMeasurementWorkEpoch(); }

  ScopedTextPathMeasurementWorkEpoch(const ScopedTextPathMeasurementWorkEpoch&) = delete;
  ScopedTextPathMeasurementWorkEpoch& operator=(const ScopedTextPathMeasurementWorkEpoch&) = delete;

private:
  std::shared_ptr<components::DocumentResourceFamilyBudget> family_;
};

struct TextPathMeasurementAdmission {
  std::shared_ptr<components::DocumentResourceFamilyBudget> family;
  std::shared_ptr<TextPathMeasurementReservation> reservation;
  size_t workUnits = 0;
};

std::optional<size_t> TextPathSegmentEndBytes(const Path& sourcePath) {
  if (sourcePath.commands().size() > std::numeric_limits<size_t>::max() / sizeof(double)) {
    return std::nullopt;
  }
  return sourcePath.commands().size() * sizeof(double);
}

TextPathMeasurementAdmission AdmitTextPathMeasurement(Registry& registry, const Path& sourcePath,
                                                      size_t localAvailableBytes,
                                                      size_t mappingOverhead) {
  TextPathMeasurementAdmission result;
  result.family = TextPathResourceFamily(registry);
  const auto segmentEndBytes = TextPathSegmentEndBytes(sourcePath);
  const size_t familyAvailable =
      result.family->availableBytes(components::DocumentResourceFamilyBudget::Kind::Geometry);
  const size_t availableBytes = std::min(localAvailableBytes, familyAvailable);
  if (!segmentEndBytes || *segmentEndBytes > availableBytes ||
      mappingOverhead > availableBytes - *segmentEndBytes) {
    return result;
  }
  const size_t measurementBytesAvailable = availableBytes - *segmentEndBytes - mappingOverhead;
  result.workUnits =
      std::min(sourcePath.measurementWorkLimitForRetainedBytes(measurementBytesAvailable),
               result.family->availableTextPathMeasurementWork());
  const auto measurementUpper = sourcePath.measurementRetainedBytesUpperBound(result.workUnits);
  if (!measurementUpper || *measurementUpper > measurementBytesAvailable ||
      result.workUnits == 0u) {
    (void)result.family->reserveTextPathMeasurementWork(1u);
    result.workUnits = 0u;
    return result;
  }
  if (!result.family->reserveTextPathMeasurementWork(result.workUnits)) {
    result.workUnits = 0u;
    return result;
  }
  const size_t reservationBytes = *measurementUpper + *segmentEndBytes + mappingOverhead;
  result.reservation = TextPathMeasurementReservation::Create(result.family, reservationBytes);
  if (!result.reservation) {
    result.family->releaseUnusedTextPathMeasurementWork(result.workUnits);
    result.workUnits = 0u;
  }
  return result;
}

bool FinalizeTextPathMeasurementAdmission(TextPathMeasurementAdmission& admission,
                                          const Path::MeasuredPath& measuredPath,
                                          size_t mappingOverhead) {
  const size_t consumedWork = measuredPath.measurementWorkUnits();
  admission.family->releaseUnusedTextPathMeasurementWork(
      consumedWork < admission.workUnits ? admission.workUnits - consumedWork : 0u);
  if (!measuredPath.valid() && consumedWork >= admission.workUnits) {
    admission.family->rejectTextPathMeasurementWork();
  }
  const std::optional<size_t> measuredBytes = measuredPath.retainedBytes();
  if (!measuredPath.valid() || !measuredBytes ||
      measuredPath.segmentCount() >
          (std::numeric_limits<size_t>::max() - mappingOverhead) / sizeof(double)) {
    return false;
  }
  const size_t measuredMappingBytes =
      *measuredBytes + measuredPath.segmentCount() * sizeof(double) + mappingOverhead;
  admission.reservation->shrink(measuredMappingBytes);
  return true;
}

const FontMetrics& SpanFontMetrics(const components::ComputedTextComponent::TextSpan& span,
                                   const TextLayoutParams& params) {
  return span.fontMetrics ? *span.fontMetrics : params.fontMetrics;
}

/// Resolves a per-character displacement, returning zero when it is absent.
double TextPathDisplacement(const SmallVector<std::optional<Lengthd>, 1>& positions,
                            unsigned int charIndex, const TextLayoutParams& params,
                            const FontMetrics& metrics, Lengthd::Extent extent) {
  return charIndex < positions.size() && positions[charIndex]
             ? positions[charIndex]->toPixels(params.viewBox, metrics, extent)
             : 0.0;
}

/// Resolves the same authored coordinates used for ordinary path chunks.
std::optional<double> TextPathAbsoluteAlong(const components::ComputedTextComponent::TextSpan& span,
                                            unsigned int charIndex,
                                            const TextLayoutParams& params) {
  if (charIndex >= span.xList.size() || !span.xList[charIndex]) {
    return std::nullopt;
  }
  const FontMetrics& metrics = SpanFontMetrics(span, params);
  return span.xList[charIndex]->toPixels(params.viewBox, metrics, Lengthd::Extent::X) +
         TextPathDisplacement(span.dxList, charIndex, params, metrics, Lengthd::Extent::X);
}

/// Returns whether this glyph ends its run-local typographic cluster.
bool EndsTextPathCluster(const TextRun& run, size_t glyphIndex, unsigned int charIndex,
                         const ByteIndexMappings& mappings) {
  if (glyphIndex + 1 == run.glyphs.size()) {
    return true;
  }
  const size_t nextByte = GetPositioningCluster(run.glyphs[glyphIndex + 1]);
  return nextByte >= mappings.byteToCharIdx.size() || mappings.byteToCharIdx[nextByte] != charIndex;
}

/// Preserves glyph-local offsets while advancing one run's logical path clusters.
void StageTextPathRun(TextRun& run, size_t runIndex,
                      const components::ComputedTextComponent::TextSpan& span,
                      std::string_view shapingText, const ByteIndexMappings& mappings,
                      const TextLayoutParams& params, const TextBackend& backend, double defaultY,
                      const SmallVector<std::optional<Lengthd>, 1>& dxList,
                      const SmallVector<std::optional<Lengthd>, 1>& dyList, double boundaryKern,
                      TextPathStagingState& state) {
  state.advance += boundaryKern;
  const std::string_view spanText = shapingText;
  const bool vertical = isVertical(params.writingMode);
  const FontMetrics& metrics = SpanFontMetrics(span, params);
  for (size_t gi = 0; gi < run.glyphs.size(); ++gi) {
    TextGlyph& glyph = run.glyphs[gi];
    const uint32_t positioningCluster = GetPositioningCluster(glyph);
    const unsigned int charIndex = positioningCluster < mappings.byteToCharIdx.size()
                                       ? mappings.byteToCharIdx[positioningCluster]
                                       : 0;
    if (gi > 0) {
      state.advance += glyph.xKern;
    }
    if (gi == 0 || charIndex != state.clusters.back().charIndex) {
      state.advance += TextPathDisplacement(dxList, charIndex, params, metrics, Lengthd::Extent::X);
      state.dy += TextPathDisplacement(dyList, charIndex, params, metrics, Lengthd::Extent::Y);
      state.clusters.push_back(
          {runIndex, gi, gi + 1, charIndex, state.advance, defaultY + state.dy});
      state.clusters.back().circuitAnchor = span.textAnchor;
      state.clusters.back().absoluteAlong = TextPathAbsoluteAlong(span, charIndex, params);
    }
    TextPathCluster& cluster = state.clusters.back();
    if (vertical) {
      const double localX = glyph.xPosition;
      glyph.xPosition = state.advance - cluster.pathOffset + glyph.yPosition;
      glyph.yPosition = -localX;
      glyph.rotateDegrees -= 90.0;
      glyph.xAdvance = glyph.yAdvance;
      glyph.yAdvance = 0.0;
    } else {
      glyph.xPosition += state.advance - cluster.pathOffset;
    }
    state.advance += glyph.xAdvance;
    glyph.trailingSpacing = 0.0;
    cluster.glyphEnd = gi + 1;
    cluster.advance = state.advance - cluster.pathOffset;
    if (EndsTextPathCluster(run, gi, charIndex, mappings)) {
      size_t byteIndex = GetPositioningCluster(run.glyphs[cluster.glyphStart]);
      const uint32_t codepoint = decodeUtf8(spanText, byteIndex);
      if (!backend.isCursive(codepoint)) {
        glyph.trailingSpacing += span.letterSpacingPx;
      }
      if (codepoint == 0x20) {
        glyph.trailingSpacing += span.wordSpacingPx;
      }
      state.advance += glyph.trailingSpacing;
    }
  }
}

/// Applies absolute path coordinates without discarding the same cluster's relative displacement.
void ResetTextPathCoordinates(std::vector<TextPathCluster>& clusters) {
  double shift = 0.0;
  for (TextPathCluster& cluster : clusters) {
    if (cluster.absoluteAlong) {
      shift = *cluster.absoluteAlong - cluster.pathOffset;
    }
    cluster.pathOffset += shift;
  }
}

/// Anchors each path chunk against all of its typographic extents.
void AnchorTextPathClusters(std::vector<TextPathCluster>& clusters) {
  for (size_t first = 0; first < clusters.size();) {
    size_t end = first + 1;
    while (end < clusters.size() && !clusters[end].absoluteAlong) {
      ++end;
    }
    double minimum = std::numeric_limits<double>::infinity();
    double maximum = -std::numeric_limits<double>::infinity();
    for (size_t ci = first; ci < end; ++ci) {
      const TextPathCluster& cluster = clusters[ci];
      minimum = std::min({minimum, cluster.pathOffset, cluster.pathOffset + cluster.advance});
      maximum = std::max({maximum, cluster.pathOffset, cluster.pathOffset + cluster.advance});
    }
    const TextAnchor anchor = clusters[first].circuitAnchor;
    const double alignment = anchor == TextAnchor::Middle ? (minimum + maximum) / 2.0
                             : anchor == TextAnchor::End  ? maximum
                                                          : minimum;
    const double shift = clusters[first].pathOffset - alignment;
    for (size_t ci = first; ci < end; ++ci) {
      clusters[ci].pathOffset += shift;
      clusters[ci].circuitAnchor = anchor;
    }
    first = end;
  }
}

/// Only one closed contour can be sampled as one equivalent circuit.
bool IsSingleClosedTextPath(const Path& source) {
  const auto commands = source.commands();
  if (commands.empty() || commands.size() > Path::kMaximumGeometryQueryWork ||
      commands.front().verb != Path::Verb::MoveTo ||
      commands.back().verb != Path::Verb::ClosePath) {
    return false;
  }
  size_t moves = 0;
  size_t closes = 0;
  for (const auto& command : commands) {
    moves += command.verb == Path::Verb::MoveTo;
    closes += command.verb == Path::Verb::ClosePath;
  }
  return moves == 1 && closes == 1;
}

bool IsStraightTextPath(const Path& source) {
  const auto commands = source.commands();
  return commands.size() == 2u && commands[0].verb == Path::Verb::MoveTo &&
         commands[1].verb == Path::Verb::LineTo;
}

/// Normalize finite distances without changing the open-path clipping policy.
double NormalizeTextPathDistance(double distance, double length) {
  const double normalized = std::fmod(distance, length);
  return normalized < 0.0 ? normalized + length : normalized;
}

/// Closed text is admitted for one circuit about its anchored start, not arbitrary repeats.
bool IsWithinClosedTextCircuit(double midpoint, double length, TextAnchor anchor) {
  const double start = anchor == TextAnchor::Middle ? -length * 0.5
                       : anchor == TextAnchor::End  ? -length
                                                    : 0.0;
  return midpoint >= start && midpoint <= start + length;
}

/// Sample a midpoint, wrapping only admitted finite single-contour positions.
Path::PointOnPath SampleTextPathCluster(const Path::MeasuredPath& path, double startOffset,
                                        double midpoint, bool closed, TextAnchor anchor) {
  const double length = path.pathLength();
  if (!closed) {
    return path.pointAtArcLength(startOffset + midpoint);
  }
  // INVARIANT: The midpoint excludes startOffset, or an offset start would clip text that fits one
  // circuit. An authored x still counts toward the circuit.
  if (!std::isfinite(startOffset) || !std::isfinite(midpoint) ||
      !IsWithinClosedTextCircuit(midpoint, length, anchor)) {
    return {.valid = false};
  }
  const double start = NormalizeTextPathDistance(startOffset, length);
  const double offset = NormalizeTextPathDistance(midpoint, length);
  // INVARIANT: Compare before adding, or the sum can overflow for a large finite path length.
  const double distance = offset >= length - start ? offset - (length - start) : start + offset;
  return path.pointAtArcLength(distance);
}

/// Samples each cluster and places all of its glyphs with their shaped offsets.
void PlaceTextPathClusters(const Path::MeasuredPath& path, double startOffset, bool closed,
                           std::vector<TextRun>& runs, const std::vector<TextPathCluster>& clusters,
                           components::TextPathMethod method, bool vertical) {
  uint32_t visualOrder = 0;
  for (const TextPathCluster& cluster : clusters) {
    const double halfAdvance = cluster.advance * 0.5;
    const auto sample = SampleTextPathCluster(path, startOffset, cluster.pathOffset + halfAdvance,
                                              closed, cluster.circuitAnchor);
    auto& run = runs[cluster.runIndex];
    if (sample.valid) {
      const Vector2d origin(sample.point.x - halfAdvance * std::cos(sample.angle) -
                                std::sin(sample.angle) * cluster.baselineOffset,
                            sample.point.y - halfAdvance * std::sin(sample.angle) +
                                std::cos(sample.angle) * cluster.baselineOffset);
      for (size_t gi = cluster.glyphStart; gi < cluster.glyphEnd; ++gi) {
        TextGlyph& glyph = run.glyphs[gi];
        const double offsetRotation =
            glyph.rotateDegrees + (vertical && !glyph.sideways ? 90.0 : 0.0);
        const double angle = sample.angle + offsetRotation * MathConstants<double>::kDegToRad;
        const double localX = glyph.xPosition;
        const double localY = glyph.yPosition;
        if (method == components::TextPathMethod::Stretch) {
          // INVARIANT: Turn the shaped offset by the authored rotate here, in path-local space, to
          // match the placement of `align`. The warp rotates only the outline about this origin.
          const double localRotate = offsetRotation * MathConstants<double>::kDegToRad;
          const double pathLocalX = localX * std::cos(localRotate) - localY * std::sin(localRotate);
          const double pathLocalY = localX * std::sin(localRotate) + localY * std::cos(localRotate);
          glyph.textPathOrigin = cluster.pathOffset + pathLocalX;
          glyph.textPathNormalOffset = cluster.baselineOffset + pathLocalY;
        }
        glyph.textPathLocalRotateDegrees = glyph.rotateDegrees;
        if (cluster.bidi) {
          glyph.visualOrder = visualOrder++;
        }
        glyph.xPosition = origin.x + localX * std::cos(angle) - localY * std::sin(angle);
        glyph.yPosition = origin.y + localX * std::sin(angle) + localY * std::cos(angle);
        glyph.rotateDegrees += sample.angle * MathConstants<double>::kRadToDeg;
      }
    } else {
      for (size_t gi = cluster.glyphStart; gi < cluster.glyphEnd; ++gi) {
        run.glyphs[gi].glyphIndex = 0;
      }
    }
  }
}

/// Places shaped clusters and returns geometry-based continuation independent of glyph visibility.
std::optional<Vector2d> TextPathContinuation(const Path::MeasuredPath& path, bool closed,
                                             double startOffset) {
  const double length = path.pathLength();
  if (closed && !std::isfinite(startOffset)) {
    return std::nullopt;
  }
  const double distance = closed ? NormalizeTextPathDistance(startOffset, length) : length;
  const auto end = path.pointAtArcLength(distance);
  return end.valid ? std::optional(end.point) : std::nullopt;
}

void placeTextPath(const components::ComputedTextComponent& text, const TextLayoutParams& params,
                   DeferredTextPath& path, std::vector<TextRun>& runs) {
  ResetTextPathCoordinates(path.clusters);
  AnchorTextPathClusters(path.clusters);
  const auto& firstSpan = text.spans[path.firstRun];
  PlaceTextPathClusters(path.measurement.path, firstSpan.pathStartOffset, path.closed, runs,
                        path.clusters, firstSpan.textPathMethod, isVertical(params.writingMode));
  if (firstSpan.textPathMethod == components::TextPathMethod::Stretch) {
    std::vector<double> segmentEnds = path.measurement.path.segmentEndDistances();
    // INVARIANT: Each end distance is kept once. The warper ignores repeats, but it would still
    // visit them, and then its work would not be proportional to the commands it emits.
    segmentEnds.erase(std::unique(segmentEnds.begin(), segmentEnds.end()), segmentEnds.end());
    auto mapping = std::make_shared<StretchedTextPath>(StretchedTextPath{
        std::move(path.measurement.path), std::move(segmentEnds), firstSpan.pathStartOffset,
        path.closed, IsStraightTextPath(*firstSpan.pathSpline),
        std::move(path.measurement.reservation)});
    for (size_t runIndex = path.firstRun; runIndex < path.endRun; ++runIndex) {
      runs[runIndex].stretchedTextPath = mapping;
    }
  }
}

/// A retired owning path establishes an endpoint for the next unanchored flat character.
struct PostTextPathBoundary {
  size_t runIndex;
  std::optional<Vector2d> endpoint;
};

struct PostTextPathTranslation {
  std::optional<Vector2d> endpoint;
  std::optional<Vector2d> origin;

  void clear() {
    endpoint.reset();
    origin.reset();
  }
};

bool IsFiniteTextPosition(const Vector2d& position) {
  return std::isfinite(position.x) && std::isfinite(position.y);
}

bool HasFiniteVerticalPenOffsets(const TextGlyph& glyph) {
  return std::isfinite(glyph.verticalOriginOffset) && std::isfinite(glyph.verticalCrossOffset) &&
         (!glyph.verticalInlineOffset || std::isfinite(*glyph.verticalInlineOffset));
}

/// A quarantined flat glyph must not enter logical metrics, ink, or object bounds.
bool HasFiniteFlatGlyphGeometry(const TextGlyph& glyph) {
  return std::isfinite(glyph.xPosition) && std::isfinite(glyph.yPosition) &&
         std::isfinite(glyph.xAdvance) && std::isfinite(glyph.yAdvance) &&
         std::isfinite(glyph.rotateDegrees) && HasFiniteVerticalPenOffsets(glyph) &&
         std::isfinite(glyph.xPosition + glyph.xAdvance) &&
         std::isfinite(glyph.yPosition + glyph.yAdvance);
}

/// Keep subtraction local to the nominal origin, avoiding cancellation at the first character.
bool TranslatePostPathGlyph(TextGlyph& glyph, const PostTextPathTranslation& state) {
  const Vector2d position =
      *state.endpoint + (Vector2d(glyph.xPosition, glyph.yPosition) - *state.origin);
  if (!IsFiniteTextPosition(position)) {
    return false;
  }
  glyph.xPosition = position.x;
  glyph.yPosition = position.y;
  return HasFiniteFlatGlyphGeometry(glyph);
}

/// Absolute x or y belongs to a typographic positioning group, not a UTF-16 API alias.
bool HasAbsoluteFlatPosition(const components::ComputedTextComponent::TextSpan& span,
                             const ByteIndexMappings& mappings, const TextGlyph& glyph) {
  const size_t byte = GetPositioningCluster(glyph);
  if (byte >= mappings.byteToCharIdx.size()) {
    return false;
  }
  const size_t index = mappings.byteToCharIdx[byte];
  return (index < span.xList.size() && span.xList[index].has_value()) ||
         (index < span.yList.size() && span.yList[index].has_value());
}

/// Find the first anchored source group even when unpositioned shaping uses visual glyph order.
std::optional<uint32_t> FirstAnchoredFlatCluster(
    const TextRun& run, const components::ComputedTextComponent::TextSpan& span,
    const ByteIndexMappings& mappings) {
  std::optional<uint32_t> first;
  for (const auto& glyph : run.glyphs) {
    if (HasAbsoluteFlatPosition(span, mappings, glyph)) {
      const uint32_t cluster = GetPositioningCluster(glyph);
      first = first ? std::min(*first, cluster) : cluster;
    }
  }
  return first;
}

/// Preserve finite glyph order while translating and quarantining in existing storage.
void TranslateAndQuarantineFlatPrefix(TextRun& run, const PostTextPathTranslation& state,
                                      std::optional<uint32_t> anchored) {
  size_t retained = 0;
  for (size_t index = 0; index < run.glyphs.size(); ++index) {
    TextGlyph& glyph = run.glyphs[index];
    const bool anchoredSuffix = anchored && GetPositioningCluster(glyph) >= *anchored;
    const bool keep = anchoredSuffix ? HasFiniteFlatGlyphGeometry(glyph)
                                     : IsFiniteTextPosition(*state.origin) &&
                                           TranslatePostPathGlyph(glyph, state);
    if (keep) {
      if (retained != index) {
        run.glyphs[retained] = std::move(glyph);
      }
      ++retained;
    }
  }
  run.glyphs.resize(retained);
}

/// Translate an unanchored source prefix once; an anchored group retires both components.
void TranslateAfterTextPathRun(TextRun& run,
                               const components::ComputedTextComponent::TextSpan& span,
                               PostTextPathTranslation& state) {
  if (run.glyphs.empty() || !state.endpoint) {
    return;
  }
  const std::string_view spanText(span.text.data() + span.start, span.end - span.start);
  const auto mappings = buildByteIndexMappings(spanText);
  const auto anchored = FirstAnchoredFlatCluster(run, span, mappings);
  if (!state.origin) {
    const auto first = std::min_element(
        run.glyphs.begin(), run.glyphs.end(), [](const TextGlyph& a, const TextGlyph& b) {
          return GetPositioningCluster(a) < GetPositioningCluster(b);
        });
    state.origin = Vector2d(first->xPosition, first->yPosition);
  }
  TranslateAndQuarantineFlatPrefix(run, state, anchored);
  if (anchored) {
    state.clear();
  }
}

/// Walk retired owners and flat glyphs in order after ordinary length/anchor adjustments.
void ApplyPostTextPathTranslations(std::vector<TextRun>& runs,
                                   const components::ComputedTextComponent& text,
                                   const std::vector<PostTextPathBoundary>& boundaries) {
  PostTextPathTranslation state;
  size_t boundary = 0;
  for (size_t run = 0; run < runs.size() && run < text.spans.size(); ++run) {
    while (boundary < boundaries.size() && boundaries[boundary].runIndex == run) {
      state.endpoint = boundaries[boundary].endpoint;
      state.origin.reset();
      ++boundary;
    }
    if (runs[run].onPath) {
      state.clear();
    } else {
      TranslateAfterTextPathRun(runs[run], text.spans[run], state);
    }
  }
}

/// A glyph's inline pen position excludes its intrinsic vertical shaping offset.
double InlinePenPosition(const TextGlyph& glyph, bool vertical) {
  return vertical
             ? glyph.yPosition - glyph.verticalInlineOffset.value_or(glyph.verticalOriginOffset)
             : glyph.xPosition;
}

/// Scales the distances along the line from the pen to the origin of \p glyph.
void ScaleInlineOffsets(TextGlyph& glyph, double scale, bool vertical) {
  glyph.horizontalPenOffset.x *= scale;
  if (vertical) {
    glyph.verticalOriginOffset *= scale;
    if (glyph.verticalInlineOffset) {
      *glyph.verticalInlineOffset *= scale;
    }
  }
}

/**
 * Moves a glyph's pen position to \p pen and scales its inline advance and the spacing after it by
 * \p scale. The stretch of an upright vertical glyph along the inline axis also stretches its
 * offset from the pen.
 */
void PlaceStretchedGlyph(TextGlyph& glyph, double pen, double scale, bool vertical) {
  glyph.trailingSpacing *= scale;
  ScaleInlineOffsets(glyph, scale, vertical);
  if (vertical) {
    glyph.yPosition = pen + glyph.verticalInlineOffset.value_or(glyph.verticalOriginOffset);
    glyph.yAdvance *= scale;
  } else {
    glyph.xPosition = pen;
    glyph.xAdvance *= scale;
  }
}

/**
 * Stretches a glyph's outline by \p scale along the inline axis for
 * `lengthAdjust="spacingAndGlyphs"`. The outline is stretched before the glyph's rotation, so a
 * sideways glyph in vertical text stretches its own x axis.
 *
 * @param glyph Glyph to stretch.
 * @param scale Inline-axis scale factor.
 * @param vertical True for vertical writing modes.
 */
void StretchGlyphAlongInlineAxis(TextGlyph& glyph, double scale, bool vertical) {
  if (vertical && !glyph.sideways) {
    glyph.stretchScaleY *= NarrowToFloat(scale);
  } else {
    glyph.stretchScaleX *= NarrowToFloat(scale);
  }
}

struct OrdinaryLengthScope {
  struct Item {
    size_t index = 0;
    bool scope = false;
    bool path = false;
    bool absoluteReset = false;
    size_t group = 0;
    size_t glyphBegin = 0;
    size_t glyphEnd = 0;
    double start = 0;
    double end = 0;
    double glyphOrigin = 0;
    double position = 0;
    size_t spacingIndex = 0;
  };
  Entity owner = entt::null;
  size_t parent = 0;
  std::optional<Lengthd> authoredTarget;
  std::shared_ptr<const components::ContextualLengthRecipe> recipe;
  LengthAdjust adjust = LengthAdjust::Default;
  FontMetrics metrics;
  std::vector<Item> items;
  double start = 0;
  double end = 0;
  double length = 0;
  double scale = 1;
  double spacing = 0;
  /// Advance that the text after this scope inherits past its end: a spacing scope's per-gap
  /// adjustment, plus the trailing advance of a child scope that ends this one. SVG 2's text-length
  /// loop accrues that adjustment after the last character but leaves following text undefined;
  /// Chrome shifts it by the accrued amount, and the resvg references agree.
  double trailingAdvance = 0;
  /// Distance that the enclosing scopes add between this scope and the text after it.
  double spacingAfter = 0;
  /// Whether no text follows this scope, or only text with a position of its own.
  bool endsText = false;
  double position = 0;
  bool absoluteReset = false;
};

/// A typographic character of reordered text and the scope that contains it.
struct VisualLengthItem {
  OrdinaryLengthScope::Item item;
  size_t scope = 0;
  uint32_t visualOrder = 0;
};

size_t LengthGroupEnd(const TextRun& run, size_t begin) {
  size_t end = begin + 1;
  const auto cluster = GetPositioningCluster(run.glyphs[begin]);
  while (end < run.glyphs.size() && GetPositioningCluster(run.glyphs[end]) == cluster) {
    ++end;
  }
  return end;
}

/**
 * Calls \p turn with each mark of a typographic character and the glyph that the mark belongs to.
 * That is the last glyph with an advance before the mark, or the first one after it. In a character
 * without an advance it is the first glyph.
 *
 * @param count Number of glyphs of the character.
 * @param vertical Whether the line is vertical.
 * @param glyphAt Returns the glyph at an index in reading order.
 * @param turn Takes the mark and its base.
 */
template <typename GlyphAt, typename Turn>
void ForEachAttachedMark(size_t count, bool vertical, const GlyphAt& glyphAt, const Turn& turn) {
  const auto hasAdvance = [&](size_t index) {
    const TextGlyph& glyph = glyphAt(index);
    return (vertical ? glyph.yAdvance : glyph.xAdvance) != 0.0;
  };
  size_t base = 0;
  while (base < count && !hasAdvance(base)) {
    ++base;
  }
  if (base == count) {
    base = 0;
  }
  for (size_t index = 0; index < count; ++index) {
    if (hasAdvance(index)) {
      base = index;
    } else if (index != base) {
      turn(glyphAt(index), glyphAt(base));
    }
  }
}

/// Turns the place of \p mark about the origin of \p base by the authored rotation, in horizontal
/// text. A place that is not finite is not taken.
void RotateHorizontalMark(TextGlyph& mark, const TextGlyph& base) {
  if (mark.rotateDegrees == 0.0) {
    return;
  }
  const Vector2d origin(base.xPosition, base.yPosition);
  const Vector2d place =
      origin + Transform2d::Rotate(mark.rotateDegrees * MathConstants<double>::kDegToRad)
                   .transformPosition(Vector2d(mark.xPosition, mark.yPosition) - origin);
  if (IsFiniteTextPosition(place)) {
    mark.xPosition = place.x;
    mark.yPosition = place.y;
  }
}

/// Turns the marks of horizontal text that is not on a path with their letters. Layout on a path
/// turns whole characters.
void RotateHorizontalMarks(std::vector<TextRun>& runs) {
  for (TextRun& run : runs) {
    if (run.onPath) {
      continue;
    }
    for (size_t begin = 0; begin < run.glyphs.size();) {
      const size_t end = LengthGroupEnd(run, begin);
      const bool backward = run.glyphs[begin].rightToLeft;
      const auto glyphAt = [&](size_t index) -> TextGlyph& {
        return run.glyphs[backward ? end - 1 - index : begin + index];
      };
      ForEachAttachedMark(end - begin, /*vertical=*/false, glyphAt, RotateHorizontalMark);
      begin = end;
    }
  }
}

std::pair<double, double> LengthGroupBounds(const TextRun& run, size_t begin, size_t end,
                                            bool vertical) {
  const double origin = InlinePenPosition(run.glyphs[begin], vertical);
  double left = std::numeric_limits<double>::infinity();
  double right = -std::numeric_limits<double>::infinity();
  for (size_t index = begin; index < end; ++index) {
    const auto& glyph = run.glyphs[index];
    const double advance = vertical ? glyph.yAdvance : glyph.xAdvance;
    if (advance == 0) {
      continue;
    }
    const double position = InlinePenPosition(glyph, vertical);
    left = std::min({left, position, position + advance});
    right = std::max({right, position, position + advance});
  }
  return std::isfinite(left) ? std::pair(left, right) : std::pair(origin, origin);
}

void AppendVisualLengthItems(std::vector<VisualLengthItem>& items, size_t scope, const TextRun& run,
                             size_t runIndex, bool vertical) {
  for (size_t begin = 0; begin < run.glyphs.size();) {
    const size_t end = LengthGroupEnd(run, begin);
    const auto [left, right] = LengthGroupBounds(run, begin, end, vertical);
    const auto first = run.glyphs.begin() + begin;
    const auto last = run.glyphs.begin() + end;
    const auto rank = std::min_element(first, last, [](const auto& a, const auto& b) {
                        return a.visualOrder < b.visualOrder;
                      })->visualOrder;
    const bool reset =
        std::any_of(first, last, [](const auto& glyph) { return glyph.absoluteInlinePosition; });
    items.push_back({.item = {.index = runIndex,
                              .absoluteReset = reset,
                              .glyphBegin = begin,
                              .glyphEnd = end,
                              .start = left,
                              .end = right,
                              .glyphOrigin = left},
                     .scope = scope,
                     .visualOrder = rank.value_or(0)});
    begin = end;
  }
}

size_t LengthCharacterIndex(const ByteIndexMappings& map, const TextGlyph& glyph) {
  const size_t byte = GetPositioningCluster(glyph);
  return byte < map.byteToCharIdx.size() ? map.byteToCharIdx[byte] : 0;
}

std::vector<size_t> LengthRunBoundaries(const TextRun& run,
                                        const components::ComputedTextComponent::TextSpan& span,
                                        bool vertical) {
  const auto& positions = vertical ? span.yList : span.xList;
  const auto map = buildByteIndexMappings(
      std::string_view(span.text.data() + span.start, span.end - span.start));
  std::vector<size_t> result{0};
  for (size_t index = 1; index < run.glyphs.size(); ++index) {
    const size_t current = LengthCharacterIndex(map, run.glyphs[index]);
    const size_t previous = LengthCharacterIndex(map, run.glyphs[index - 1]);
    if (current != 0 && current != previous && current < positions.size() && positions[current]) {
      result.push_back(index);
    }
  }
  result.push_back(run.glyphs.size());
  return result;
}

void AppendLengthRunItems(OrdinaryLengthScope& scope, const TextRun& run, size_t runIndex,
                          const components::ComputedTextComponent::TextSpan& span,
                          const RunPenExtent& extent, bool vertical) {
  const auto& positions = vertical ? span.yList : span.xList;
  const auto boundaries = LengthRunBoundaries(run, span, vertical);
  for (size_t segment = 0; segment + 1 < boundaries.size(); ++segment) {
    const size_t begin = boundaries[segment];
    const size_t end = boundaries[segment + 1];
    const auto& first = run.glyphs[begin];
    const auto& last = run.glyphs[end - 1];
    const double start = begin == 0 ? (vertical ? extent.startY : extent.startX)
                                    : InlinePenPosition(first, vertical);
    const double finish = end == run.glyphs.size() ? (vertical ? extent.endY : extent.endX)
                                                   : InlinePenPosition(last, vertical) +
                                                         (vertical ? last.yAdvance : last.xAdvance);
    const bool reset = segment > 0 || (!positions.empty() && positions.front());
    scope.items.push_back({.index = runIndex,
                           .absoluteReset = reset,
                           .glyphBegin = begin,
                           .glyphEnd = end,
                           .start = start,
                           .end = finish,
                           .glyphOrigin = InlinePenPosition(first, vertical)});
  }
}

size_t LengthSpacingUnits(const OrdinaryLengthScope::Item& item) {
  return item.scope || item.path ? 1 : item.glyphEnd - item.glyphBegin;
}

/// Advance that the text after \p item inherits past the item's end. Only a child scope has one.
double TrailingAdvanceOf(const std::vector<OrdinaryLengthScope>& scopes,
                         const OrdinaryLengthScope::Item& item) {
  return item.scope ? scopes[item.index].trailingAdvance : 0.0;
}

template <typename Declaration>
bool HasNegativeAbsoluteTextLength(const Declaration& declaration) {
  const auto negative = [](const std::optional<std::string>& value) {
    if (!value) {
      return false;
    }
    const auto parsed = components::ParseAnimationLength("textLength", *value);
    return parsed && parsed->value < 0;
  };
  if constexpr (std::is_same_v<Declaration, components::SetAnimationComponent>) {
    return negative(declaration.to);
  } else {
    if (!declaration.values.empty()) {
      return !declaration.additive &&
             std::any_of(declaration.values.begin(), declaration.values.end(),
                         [&](const std::string& value) {
                           return negative(std::optional<std::string>(value));
                         });
    }
    const bool toOnly = declaration.values.empty() && !declaration.from && declaration.to;
    if (!declaration.additive && (negative(declaration.from) || negative(declaration.to))) {
      return true;
    }
    return toOnly && negative(declaration.to);
  }
}

std::optional<Lengthd> SampleValidTextLengthRecipe(
    const components::ContextualLengthRecipe& recipe, Lengthd underlying,
    const components::AnimationValueContext& context) {
  std::optional<Lengthd> sampled = components::SampleContextualAnimationRecipe(
      recipe, underlying, [&](const auto& sample, const Lengthd& lower) {
        const auto value = std::visit(
            [&](const auto& declaration) -> std::optional<std::pair<std::string, std::string>> {
              if (HasNegativeAbsoluteTextLength(declaration)) {
                return std::nullopt;
              }
              using Declaration = std::decay_t<decltype(declaration)>;
              if constexpr (std::is_same_v<Declaration, components::SetAnimationComponent>) {
                return components::SampleAnimationValue(sample.progress, sample.iteration,
                                                        &declaration, nullptr, nullptr,
                                                        lower.toRcString().str(), context);
              } else {
                return components::SampleAnimationValue(sample.progress, sample.iteration, nullptr,
                                                        &declaration, nullptr,
                                                        lower.toRcString().str(), context);
              }
            },
            sample.declaration);
        if (!value) {
          return std::optional<Lengthd>{};
        }
        return components::ParseAnimationLength(value->first, value->second);
      });
  if (sampled && sampled->value < 0) {
    sampled->value = 0;
  }
  return sampled;
}

/// Whether bidi layout reordered the text, on a path or not.
bool HasVisualOrder(const std::vector<TextRun>& runs, const std::vector<DeferredTextPath>& paths) {
  return std::any_of(runs.begin(), runs.end(),
                     [](const TextRun& run) {
                       return !run.glyphs.empty() && run.glyphs.front().visualOrder.has_value();
                     }) ||
         std::any_of(paths.begin(), paths.end(), [](const DeferredTextPath& path) {
           return !path.clusters.empty() && path.clusters.front().bidi.has_value();
         });
}

using LengthAnchorIndex = std::vector<std::vector<size_t>>;

/// Finds the chunks of reordered text whose recorded origin moves with their first glyph. Nothing
/// moves the origin of a first chunk without a position.
LengthAnchorIndex IndexLengthAnchors(std::span<const ChunkBoundary> chunks, size_t runs,
                                     bool vertical) {
  LengthAnchorIndex result(runs);
  for (size_t index = 0; index < chunks.size(); ++index) {
    const auto& chunk = chunks[index];
    const bool absoluteInline = vertical ? chunk.absoluteY : chunk.absoluteX;
    const bool absoluteBlock = vertical ? chunk.absoluteX : chunk.absoluteY;
    if (absoluteInline || (index == 0 && !absoluteBlock) || !chunk.visualFirstGlyph) {
      continue;
    }
    result[chunk.visualFirstGlyph->first].push_back(index);
  }
  for (auto& indexes : result) {
    donner::CompactSort(indexes.begin(), indexes.end(), [&](size_t a, size_t b) {
      return chunks[a].visualFirstGlyph->second < chunks[b].visualFirstGlyph->second;
    });
  }
  return result;
}

void MoveLengthAnchors(const OrdinaryLengthScope::Item& item, double position, double scale,
                       const LengthAnchorIndex& index, std::span<ChunkBoundary> chunks) {
  const auto& candidates = index[item.index];
  auto first = std::lower_bound(candidates.begin(), candidates.end(), item.glyphBegin,
                                [&](size_t candidate, size_t glyph) {
                                  return chunks[candidate].visualFirstGlyph->second < glyph;
                                });
  for (; first != candidates.end(); ++first) {
    auto& chunk = chunks[*first];
    if (chunk.visualFirstGlyph->second >= item.glyphEnd) {
      break;
    }
    if (chunk.anchorPosition) {
      chunk.anchorPosition = position + (*chunk.anchorPosition - item.start) * scale;
    }
  }
}

/**
 * Resolves textLength scopes from children to parents, then emits their glyph transformations.
 * A resolved child keeps its own geometry. Text in logical order measures and places each scope as
 * a sequence of runs and child scopes. In reordered text the characters of a scope need not be next
 * to each other, so \ref VisualTextLength adjusts them one by one.
 */
class TextLengthOwnerPlan {
public:
  TextLengthOwnerPlan(Registry& registry, std::vector<TextRun>& runs,
                      const components::ComputedTextComponent& text,
                      const std::vector<RunPenExtent>& runExtents, const TextLayoutParams& params,
                      bool vertical, std::vector<DeferredTextPath>& paths,
                      std::span<ChunkBoundary> anchors, size_t& visualWork UTILS_LIFETIME_BOUND)
      : registry_(registry),
        runs_(runs),
        text_(text),
        runExtents_(runExtents),
        params_(params),
        vertical_(vertical),
        paths_(paths),
        anchors_(anchors),
        visualWork_(visualWork),
        visual_(HasVisualOrder(runs, paths)),
        pathClustersByRun_(runs.size()),
        runScopes_(runs.size()) {}

  /// Returns whether the plan adjusted the text, or `std::nullopt` when the work limit is exceeded.
  std::optional<bool> apply() {
    if (!visual_) {
      collectPathClusters();
    }
    if (!collectScopes()) {
      return false;
    }
    if (visual_ && !hasSourceOwners_) {
      initializeGlobalScope();
    }
    if (!hasManagedScope_) {
      return false;
    }
    const bool sampleRecipes = admitRecipeWork();
    if (visual_) {
      return applyVisual(sampleRecipes) ? std::optional(true) : std::nullopt;
    }
    for (size_t index = scopes_.size(); index-- > 0;) {
      planScope(index, sampleRecipes);
    }
    emitScopes();
    emitPaths();
    return true;
  }

private:
  using Span = components::ComputedTextComponent::TextSpan;
  using Item = OrdinaryLengthScope::Item;
  struct PathClusterRange {
    size_t group = 0;
    size_t begin = 0;
    size_t end = 0;
  };
  struct PathOutputOrigin {
    double output = 0;
    double localOffset = 0;
  };
  struct Measurement {
    double fixedLength = 0;
    double cursor = 0;
    double previousEnd = 0;
    double previousTrailing = 0;
    size_t spacingUnits = 0;
  };

  void initializeGlobalScope() {
    if (!params_.textLength) {
      return;
    }
    OrdinaryLengthScope& scope = scopes_.front();
    scope.authoredTarget = params_.textLength;
    scope.adjust = params_.lengthAdjust;
    scope.metrics = params_.fontMetrics;
    hasManagedScope_ = true;
  }

  void collectPathClusters() {
    for (size_t group = 0; group < paths_.size(); ++group) {
      const auto& clusters = paths_[group].clusters;
      for (size_t begin = 0; begin < clusters.size();) {
        const size_t run = clusters[begin].runIndex;
        size_t end = begin + 1;
        while (end < clusters.size() && clusters[end].runIndex == run) {
          ++end;
        }
        if (run < pathClustersByRun_.size()) {
          pathClustersByRun_[run] = PathClusterRange{group, begin, end};
        }
        begin = end;
      }
    }
  }

  std::optional<Lengthd> ownerFontSize(Entity owner, const Span& span) const {
    const auto occurrence = text_.textLengthOwnerFontSizes.find(owner);
    if (occurrence != text_.textLengthOwnerFontSizes.end()) {
      return occurrence->second;
    }
    if (span.sourceEntity == owner && span.hasResolvedFontSize) {
      return span.fontSize;
    }
    const auto* style = registry_.try_get<components::ComputedStyleComponent>(owner);
    if (style && style->properties()) {
      return style->properties()->fontSize.get().value();
    }
    return std::nullopt;
  }

  /// Reads `textLength` of \p owner into \p scope. It has no effect with `display: contents`.
  void initializeTargetLength(OrdinaryLengthScope& scope, Entity owner) {
    if (components::HasDisplayContents(registry_, owner)) {
      return;
    }
    if (const auto* component = registry_.try_get<components::TextComponent>(owner)) {
      scope.authoredTarget = component->textLength;
      scope.adjust = components::PresentedLengthAdjust(registry_, owner);
    }
    scope.recipe = components::ContextualLengthFor(registry_, owner, "textLength");
    hasManagedScope_ |= scope.authoredTarget.has_value() || scope.recipe != nullptr;
  }

  void initializeScope(OrdinaryLengthScope& scope, Entity owner, const Span& span) {
    scope.owner = owner;
    if (const auto found = text_.textLengthOwnerFontMetrics.find(owner);
        found != text_.textLengthOwnerFontMetrics.end() && found->second) {
      scope.metrics = *found->second;
    } else if (owner == span.sourceEntity && !span.hasFirstLetterPseudoStyle &&
               !span.hasFirstLinePseudoStyle) {
      scope.metrics = SpanFontMetrics(span, params_);
    } else {
      scope.metrics = params_.fontMetrics;
    }
    if (const auto size = ownerFontSize(owner, span)) {
      const double pixels = size->toPixels(params_.viewBox, scope.metrics, Lengthd::Extent::Y);
      if (std::isfinite(pixels) && pixels >= 0) {
        scope.metrics.fontSize = pixels;
      }
    }
    initializeTargetLength(scope, owner);
  }

  size_t appendScope(size_t parent, OrdinaryLengthScope candidate) {
    const size_t child = scopes_.size();
    candidate.parent = parent;
    scopes_[parent].items.push_back({.index = child, .scope = true});
    scopes_.push_back(std::move(candidate));
    return child;
  }

  size_t syntheticOwner(const Span& span) {
    if (!span.textLength) {
      return 0;
    }
    OrdinaryLengthScope candidate;
    candidate.authoredTarget = span.textLength;
    candidate.adjust = span.lengthAdjust;
    candidate.metrics = SpanFontMetrics(span, params_);
    hasManagedScope_ = true;
    return appendScope(0, std::move(candidate));
  }

  std::optional<size_t> sourceOwner(const Span& span) {
    hasSourceOwners_ = true;
    Entity current = span.sourceEntity;
    std::vector<Entity> ancestors;
    while (current != entt::null && registry_.valid(current) && !ownerScopes_.contains(current)) {
      ancestors.push_back(current);
      if (structuralWork_ == std::numeric_limits<size_t>::max()) {
        return std::nullopt;
      }
      ++structuralWork_;
      const auto* tree = registry_.try_get<donner::components::TreeComponent>(current);
      current = tree ? tree->parent() : entt::null;
    }
    size_t owner =
        current != entt::null && ownerScopes_.contains(current) ? ownerScopes_[current] : 0;
    for (auto it = ancestors.rbegin(); it != ancestors.rend(); ++it) {
      OrdinaryLengthScope candidate;
      initializeScope(candidate, *it, span);
      if (candidate.authoredTarget || candidate.recipe) {
        owner = appendScope(owner, std::move(candidate));
      }
      ownerScopes_.emplace(*it, owner);
    }
    return owner;
  }

  void appendPathItems(size_t owner, const PathClusterRange& range) {
    for (size_t index = range.begin; index < range.end; ++index) {
      const auto& cluster = paths_[range.group].clusters[index];
      double start = hasLogicalEnd_ ? logicalEnd_ : cluster.pathOffset;
      if (previousPathGroup_ && *previousPathGroup_ == range.group) {
        start += cluster.pathOffset - previousPathLocalEnd_;
      }
      const double end = start + cluster.advance;
      scopes_[owner].items.push_back(
          {.index = index, .path = true, .group = range.group, .start = start, .end = end});
      logicalEnd_ = end;
      hasLogicalEnd_ = true;
      previousPathGroup_ = range.group;
      previousPathLocalEnd_ = cluster.pathOffset + cluster.advance;
    }
  }

  void appendRunItems(size_t owner, size_t run, const Span& span) {
    if (runs_[run].glyphs.empty()) {
      return;
    }
    if (const auto& range = pathClustersByRun_[run]) {
      appendPathItems(owner, *range);
      return;
    }
    AppendLengthRunItems(scopes_[owner], runs_[run], run, span, runExtents_[run], vertical_);
    logicalEnd_ = scopes_[owner].items.back().end;
    hasLogicalEnd_ = true;
    previousPathGroup_.reset();
  }

  bool collectScopes() {
    for (size_t run = 0; run < runs_.size() && run < text_.spans.size(); ++run) {
      const auto& span = text_.spans[run];
      const auto owner = span.sourceEntity == entt::null
                             ? std::optional<size_t>(syntheticOwner(span))
                             : sourceOwner(span);
      if (!owner) {
        return false;
      }
      runScopes_[run] = *owner;
      if (!visual_) {
        appendRunItems(*owner, run, span);
      }
    }
    return true;
  }

  /// Appends the clusters of a path in visual order. They take up the flat pen's inline axis where
  /// the text before the path ends.
  void appendVisualPathItems(std::vector<VisualLengthItem>& items, size_t group) const {
    const auto& clusters = paths_[group].clusters;
    if (clusters.empty()) {
      return;
    }
    const double pathStart = clusters.front().pathOffset;
    const double penStart = items.empty() ? pathStart : items.back().item.end;
    for (size_t index = 0; index < clusters.size(); ++index) {
      const double start = penStart + clusters[index].pathOffset - pathStart;
      items.push_back({.item = {.index = index,
                                .path = true,
                                .group = group,
                                .start = start,
                                .end = start + clusters[index].advance},
                       .scope = runScopes_[clusters[index].runIndex]});
    }
  }

  /// Returns the characters of the whole text in visual order. A path separates the flat text
  /// before it from the flat text after it.
  std::vector<VisualLengthItem> visualItems() const {
    std::vector<VisualLengthItem> items;
    size_t flatBegin = 0;
    size_t group = 0;
    const auto startPathsBefore = [&](size_t run) {
      for (; group < paths_.size() && paths_[group].firstRun < run; ++group) {
        orderFlatItems(items, flatBegin);
        appendVisualPathItems(items, group);
        flatBegin = items.size();
      }
    };
    for (size_t run = 0; run < runs_.size(); ++run) {
      if (!runs_[run].onPath) {
        startPathsBefore(run);
        AppendVisualLengthItems(items, runScopes_[run], runs_[run], run, vertical_);
      }
    }
    startPathsBefore(runs_.size());
    orderFlatItems(items, flatBegin);
    return items;
  }

  static void orderFlatItems(std::vector<VisualLengthItem>& items, size_t begin) {
    std::stable_sort(items.begin() + static_cast<std::ptrdiff_t>(begin), items.end(),
                     [](const auto& a, const auto& b) { return a.visualOrder < b.visualOrder; });
  }

  bool applyVisual(bool sampleRecipes) {
    const std::vector<VisualLengthItem> items = visualItems();
    std::vector<VisualLengthCell> cells;
    cells.reserve(items.size());
    std::vector<std::vector<size_t>> members(scopes_.size());
    for (size_t index = 0; index < items.size(); ++index) {
      const Item& item = items[index].item;
      cells.push_back(
          {.start = item.start, .length = item.end - item.start, .absolute = item.absoluteReset});
      members[items[index].scope].push_back(index);
    }
    VisualTextLength lengths(cells, visualWork_);
    // INVARIANT: A child scope has a larger index than its parent, so children come first.
    for (size_t index = scopes_.size(); index-- > 0;) {
      std::vector<size_t> own = std::move(members[index]);
      if (own.empty()) {
        continue;
      }
      donner::CompactSort(own.begin(), own.end());
      if (!adjustVisualScope(scopes_[index], own, sampleRecipes, lengths)) {
        return false;
      }
      if (index != 0) {
        auto& parent = members[scopes_[index].parent];
        parent.insert(parent.end(), own.begin(), own.end());
      }
    }
    emitVisualItems(items, lengths.place());
    return true;
  }

  bool adjustVisualScope(OrdinaryLengthScope& scope, std::span<const size_t> members,
                         bool sampleRecipes, VisualTextLength& lengths) const {
    if (!scope.authoredTarget && !scope.recipe) {
      return true;
    }
    const std::optional<double> length = lengths.extent(members);
    if (!length) {
      return false;
    }
    scope.length = *length;
    const std::optional<double> target = targetPixels(scope, sampleRecipes);
    return !target || lengths.adjust(members, *target, scope.adjust);
  }

  /// Sets the spacing after the cell \p index from \p spacing, which it had before `textLength`.
  /// @param cells All cells at their final position. @param index Cell in \p cells.
  /// @param spacing Letter and word spacing after the last glyph of the cell.
  /// @param[out] last Last glyph of the cell.
  static void setVisualSpacing(std::span<const VisualLengthCell> cells, size_t index,
                               double spacing, TextGlyph& last) {
    if (index + 1 < cells.size() && !cells[index + 1].absolute) {
      const VisualLengthCell& next = cells[index + 1];
      last.trailingSpacing = spacing * next.gapScale + next.addedGap;
    }
  }

  void emitVisualItems(std::span<const VisualLengthItem> items,
                       std::span<const VisualLengthCell> cells) {
    const LengthAnchorIndex anchorIndex = IndexLengthAnchors(anchors_, runs_.size(), vertical_);
    PathOutputOrigin origin;
    for (size_t index = 0; index < items.size(); ++index) {
      const Item& item = items[index].item;
      const VisualLengthCell& cell = cells[index];
      if (item.path) {
        auto& cluster = paths_[item.group].clusters[item.index];
        if (item.index == 0) {
          origin = {cell.start, cluster.pathOffset};
        }
        cluster.pathOffset = origin.localOffset + cell.start - origin.output;
        TextGlyph* last = cluster.glyphEnd > cluster.glyphStart
                              ? &runs_[cluster.runIndex].glyphs[cluster.glyphEnd - 1]
                              : nullptr;
        const double spacing = last ? last->trailingSpacing : 0.0;
        scalePathCluster(cluster, cell.scale);
        if (last) {
          setVisualSpacing(cells, index, spacing, *last);
        }
      } else {
        TextGlyph& last = runs_[item.index].glyphs[item.glyphEnd - 1];
        const double spacing = last.trailingSpacing;
        emitVisualGlyphs(item, cell, anchorIndex);
        setVisualSpacing(cells, index, spacing, last);
      }
    }
  }

  void emitVisualGlyphs(const Item& item, const VisualLengthCell& cell,
                        const LengthAnchorIndex& anchorIndex) {
    MoveLengthAnchors(item, cell.start, cell.scale, anchorIndex, anchors_);
    for (size_t index = item.glyphBegin; index < item.glyphEnd; ++index) {
      auto& glyph = runs_[item.index].glyphs[index];
      const double offset = InlinePenPosition(glyph, vertical_) - item.start;
      PlaceStretchedGlyph(glyph, cell.start + offset * cell.scale, cell.scale, vertical_);
      StretchGlyphAlongInlineAxis(glyph, cell.scale, vertical_);
    }
  }

  bool admitRecipeWork() const {
    auto* budget = registry_.ctx().find<components::AnimationResourceBudget>();
    if (!budget) {
      return false;
    }
    size_t work = structuralWork_;
    for (const auto& scope : scopes_) {
      if (!scope.recipe) {
        continue;
      }
      if (scope.recipe->evaluationWork > std::numeric_limits<size_t>::max() - work) {
        return false;
      }
      work += scope.recipe->evaluationWork;
    }
    return budget->reserveContextualWork(work);
  }

  double itemLength(const Item& item) const {
    return item.scope ? scopes_[item.index].length : item.end - item.start;
  }

  void resetScope(OrdinaryLengthScope& scope) {
    std::erase_if(scope.items, [&](const Item& item) {
      return item.scope && scopes_[item.index].items.empty();
    });
    scope.start = scope.end = scope.length = scope.spacing = scope.trailingAdvance = 0;
    scope.scale = 1;
    scope.absoluteReset = false;
  }

  void measureItem(OrdinaryLengthScope& scope, Item& item, bool first, Measurement& state) {
    if (item.scope) {
      item.start = scopes_[item.index].start;
      item.end = scopes_[item.index].end;
      item.absoluteReset = scopes_[item.index].absoluteReset;
    }
    if (first) {
      scope.start = item.start;
      scope.absoluteReset = item.absoluteReset;
    } else if (item.absoluteReset) {
      state.cursor = item.start - scope.start;
    } else {
      state.cursor += item.start - state.previousEnd + state.previousTrailing;
      state.fixedLength += state.previousTrailing;
    }
    item.position = state.cursor;
    item.spacingIndex = state.spacingUnits;
    const double length = itemLength(item);
    state.cursor += length;
    state.fixedLength += item.scope ? scopes_[item.index].length : 0;
    state.spacingUnits += LengthSpacingUnits(item);
    state.previousEnd = item.end;
    state.previousTrailing = TrailingAdvanceOf(scopes_, item);
  }

  Measurement measureScope(OrdinaryLengthScope& scope) {
    Measurement state;
    for (size_t index = 0; index < scope.items.size(); ++index) {
      measureItem(scope, scope.items[index], index == 0, state);
    }
    scope.end = state.previousEnd;
    scope.length = state.cursor;
    return state;
  }

  std::optional<Lengthd> scopeTarget(const OrdinaryLengthScope& scope, bool sampleRecipes) const {
    auto target = scope.authoredTarget;
    if (!sampleRecipes || !scope.recipe) {
      return target;
    }
    components::AnimationValueContext context;
    context.viewBox = params_.viewBox;
    context.fontMetrics = scope.metrics;
    context.extent = vertical_ ? Lengthd::Extent::Y : Lengthd::Extent::X;
    const auto sampled =
        SampleValidTextLengthRecipe(*scope.recipe, target.value_or(Lengthd(scope.length)), context);
    if (sampled) {
      const double pixels = sampled->toPixels(params_.viewBox, scope.metrics, context.extent);
      if (std::isfinite(pixels) && pixels >= 0) {
        target = sampled;
      }
    }
    return target;
  }

  std::optional<double> targetPixels(const OrdinaryLengthScope& scope, bool sampleRecipes) const {
    const auto target = scopeTarget(scope, sampleRecipes);
    if (!target) {
      return std::nullopt;
    }
    const double pixels = target->toPixels(params_.viewBox, scope.metrics,
                                           vertical_ ? Lengthd::Extent::Y : Lengthd::Extent::X);
    return std::isfinite(pixels) && pixels >= 0 ? std::optional(pixels) : std::nullopt;
  }

  void resolveAdjustment(OrdinaryLengthScope& scope, const Measurement& state,
                         std::optional<double> pixels) const {
    if (!pixels || scope.length <= 0) {
      return;
    }
    if (scope.adjust == LengthAdjust::Spacing && state.spacingUnits > 1) {
      scope.spacing = (*pixels - scope.length) / static_cast<double>(state.spacingUnits - 1);
      return;
    }
    resolveGlyphScale(scope, state, *pixels);
  }

  void resolveGlyphScale(OrdinaryLengthScope& scope, const Measurement& state,
                         double pixels) const {
    const double adjustable = scope.length - state.fixedLength;
    if (scope.adjust != LengthAdjust::SpacingAndGlyphs || adjustable <= 0) {
      return;
    }
    const double scale = std::max(0.0, pixels - state.fixedLength) / adjustable;
    if (std::isfinite(scale) && scale <= std::numeric_limits<float>::max()) {
      scope.scale = scale;
    }
  }

  double internalSpacing(const OrdinaryLengthScope& scope, const Item& item) const {
    if (item.scope || item.path || item.glyphEnd - item.glyphBegin <= 1) {
      return 0;
    }
    return scope.spacing * static_cast<double>(item.glyphEnd - item.glyphBegin - 1);
  }

  void positionItems(OrdinaryLengthScope& scope) {
    double cursor = 0;
    double previousEnd = scope.start;
    double previousTrailing = 0;
    for (auto& item : scope.items) {
      if (item.absoluteReset) {
        cursor = item.start - scope.start;
      } else {
        cursor += (item.start - previousEnd) * scope.scale + previousTrailing;
      }
      item.position = cursor;
      const double length = itemLength(item);
      cursor += item.scope ? length : length * scope.scale;
      cursor += internalSpacing(scope, item) + scope.spacing;
      previousEnd = item.end;
      previousTrailing = TrailingAdvanceOf(scopes_, item);
    }
    scope.length = cursor - scope.spacing;
    scope.trailingAdvance = scope.spacing + previousTrailing;
  }

  void planScope(size_t index, bool sampleRecipes) {
    auto& scope = scopes_[index];
    resetScope(scope);
    if (scope.items.empty()) {
      return;
    }
    const auto state = measureScope(scope);
    resolveAdjustment(scope, state, targetPixels(scope, sampleRecipes));
    positionItems(scope);
  }

  /// Returns whether \p item is the last of the text, or the text after it has its own position.
  static bool itemEndsText(const OrdinaryLengthScope& scope, const Item& item) {
    return &item == &scope.items.back() ? scope.endsText : (&item + 1)->absoluteReset;
  }

  /// Returns the distance that `textLength` adds between \p item and the text after it.
  static double spacingAfterItem(const OrdinaryLengthScope& scope, const Item& item) {
    if (itemEndsText(scope, item)) {
      return 0.0;
    }
    return &item == &scope.items.back() ? scope.spacing + scope.spacingAfter : scope.spacing;
  }

  void emitLeaf(const OrdinaryLengthScope& scope, const Item& item, double position) {
    auto& run = runs_[item.index];
    const double glyphBase = position + item.glyphOrigin - item.start;
    for (size_t index = item.glyphBegin; index < item.glyphEnd; ++index) {
      auto& glyph = run.glyphs[index];
      const double pen = glyphBase +
                         (InlinePenPosition(glyph, vertical_) - item.glyphOrigin) * scope.scale +
                         scope.spacing * static_cast<double>(index - item.glyphBegin);
      PlaceStretchedGlyph(glyph, pen, scope.scale, vertical_);
      StretchGlyphAlongInlineAxis(glyph, scope.scale, vertical_);
      const bool endsItem = index + 1 == item.glyphEnd;
      glyph.trailingSpacing += endsItem ? spacingAfterItem(scope, item) : scope.spacing;
    }
  }

  void emitItem(const OrdinaryLengthScope& scope, const Item& item) {
    const double position = scope.position + item.position;
    if (item.scope) {
      auto& child = scopes_[item.index];
      child.position = position;
      child.endsText = itemEndsText(scope, item);
      child.spacingAfter = spacingAfterItem(scope, item);
    } else if (item.path) {
      pathOutputPositions_[item.group][item.index] = position;
    } else {
      emitLeaf(scope, item, position);
    }
  }

  void emitScopes() {
    scopes_.front().position = scopes_.front().start;
    scopes_.front().endsText = true;
    pathOutputPositions_.reserve(paths_.size());
    for (const auto& path : paths_) {
      pathOutputPositions_.emplace_back(path.clusters.size());
    }
    for (const auto& scope : scopes_) {
      for (const auto& item : scope.items) {
        emitItem(scope, item);
      }
    }
  }

  std::vector<std::optional<PathOutputOrigin>> pathOrigins() const {
    std::vector<std::optional<PathOutputOrigin>> result(paths_.size());
    for (size_t group = 0; group < paths_.size(); ++group) {
      if (!paths_[group].clusters.empty() && pathOutputPositions_[group][0]) {
        result[group] =
            PathOutputOrigin{*pathOutputPositions_[group][0], paths_[group].clusters[0].pathOffset};
      }
    }
    return result;
  }

  void emitPathItem(const OrdinaryLengthScope& scope, const Item& item,
                    const std::vector<std::optional<PathOutputOrigin>>& origins) {
    if (!item.path || !origins[item.group] || !pathOutputPositions_[item.group][item.index]) {
      return;
    }
    auto& cluster = paths_[item.group].clusters[item.index];
    const auto& origin = *origins[item.group];
    cluster.pathOffset =
        origin.localOffset + *pathOutputPositions_[item.group][item.index] - origin.output;
    scalePathCluster(cluster, scope.scale);
    if (cluster.glyphEnd > cluster.glyphStart) {
      runs_[cluster.runIndex].glyphs[cluster.glyphEnd - 1].trailingSpacing +=
          spacingAfterItem(scope, item);
    }
  }

  void scalePathCluster(TextPathCluster& cluster, double scale) {
    cluster.advance *= scale;
    auto& run = runs_[cluster.runIndex];
    for (size_t index = cluster.glyphStart; index < cluster.glyphEnd; ++index) {
      auto& glyph = run.glyphs[index];
      // INVARIANT: A staged x position contains the inline offset. Unless both are scaled, the pen
      // that is found from them is not where the advance starts.
      glyph.xPosition *= scale;
      glyph.xAdvance *= scale;
      glyph.trailingSpacing *= scale;
      ScaleInlineOffsets(glyph, scale, vertical_);
      StretchGlyphAlongInlineAxis(glyph, scale, vertical_);
    }
  }

  void emitPaths() {
    const auto origins = pathOrigins();
    for (const auto& scope : scopes_) {
      for (const auto& item : scope.items) {
        emitPathItem(scope, item, origins);
      }
    }
  }

  Registry& registry_;
  std::vector<TextRun>& runs_;
  const components::ComputedTextComponent& text_;
  const std::vector<RunPenExtent>& runExtents_;
  const TextLayoutParams& params_;
  bool vertical_;
  std::vector<DeferredTextPath>& paths_;
  std::span<ChunkBoundary> anchors_;
  size_t& visualWork_;
  bool visual_;
  std::vector<std::optional<PathClusterRange>> pathClustersByRun_;
  std::vector<size_t> runScopes_;
  std::vector<OrdinaryLengthScope> scopes_{1};
  std::unordered_map<Entity, size_t> ownerScopes_;
  bool hasManagedScope_ = false;
  bool hasSourceOwners_ = false;
  size_t structuralWork_ = 0;
  bool hasLogicalEnd_ = false;
  double logicalEnd_ = 0;
  std::optional<size_t> previousPathGroup_;
  double previousPathLocalEnd_ = 0;
  std::vector<std::vector<std::optional<double>>> pathOutputPositions_;
};

/// Returns whether the plan adjusted the text, or `std::nullopt` when it exceeds \p visualWork.
std::optional<bool> ApplyTextLengthOwnerPlan(Registry& registry, std::vector<TextRun>& runs,
                                             const components::ComputedTextComponent& text,
                                             const std::vector<RunPenExtent>& runExtents,
                                             const TextLayoutParams& params, bool vertical,
                                             std::vector<DeferredTextPath>& paths,
                                             std::span<ChunkBoundary> anchors, size_t& visualWork) {
  return TextLengthOwnerPlan(registry, runs, text, runExtents, params, vertical, paths, anchors,
                             visualWork)
      .apply();
}

/// Moves glyph \p index of \p glyphCount by the gaps that `textLength` adds before it, and records
/// the gap after it. The last glyph has none.
void AddGapsBeforeGlyph(TextGlyph& glyph, std::size_t index, std::size_t glyphCount, double gap,
                        bool vertical) {
  double& position = vertical ? glyph.yPosition : glyph.xPosition;
  position += gap * static_cast<double>(index);
  if (index + 1 < glyphCount) {
    glyph.trailingSpacing += gap;
  }
}

void applyTextLength(std::vector<TextRun>& runs, const components::ComputedTextComponent& text,
                     const std::vector<RunPenExtent>& runExtents, const TextLayoutParams& params,
                     bool vertical, double currentPenX, double currentPenY,
                     TextLengthTraversalStats* traversalStats) {
  bool anySpanHasTextLength = false;
  for (const auto& span : text.spans) {
    if (span.textLength.has_value()) {
      anySpanHasTextLength = true;
      break;
    }
  }

  if (anySpanHasTextLength) {
    double carriedAdvanceDelta = 0.0;
    bool carryActive = false;

    for (size_t i = 0; i < runs.size() && i < text.spans.size(); ++i) {
      if (traversalStats) {
        ++traversalStats->runVisits;
      }
      auto& run = runs[i];
      const auto& span = text.spans[i];

      if (run.onPath) {
        carryActive = false;
        carriedAdvanceDelta = 0.0;
        if (run.textLengthAppliedOnPath) {
          continue;
        }
      } else if (carryActive) {
        const auto& inlinePositions = vertical ? span.yList : span.xList;
        std::optional<size_t> resetCharIndex;
        for (size_t charIndex = 0; charIndex < inlinePositions.size(); ++charIndex) {
          if (traversalStats) {
            ++traversalStats->inlinePositionVisits;
          }
          if (inlinePositions[charIndex].has_value()) {
            resetCharIndex = charIndex;
            break;
          }
        }

        std::optional<ByteIndexMappings> mappings;
        if (resetCharIndex.has_value() && !run.glyphs.empty()) {
          const std::string_view spanText(span.text.data() + span.start, span.end - span.start);
          if (traversalStats) {
            traversalStats->mappedTextBytes += spanText.size();
          }
          mappings = buildByteIndexMappings(spanText);
          std::vector<bool> groupStarts(inlinePositions.size(), false);
          for (const auto& glyph : run.glyphs) {
            if (traversalStats) {
              ++traversalStats->glyphVisits;
            }
            const uint32_t positioningCluster = GetPositioningCluster(glyph);
            if (positioningCluster < mappings->byteToCharIdx.size()) {
              const size_t index = mappings->byteToCharIdx[positioningCluster];
              if (index < groupStarts.size()) {
                groupStarts[index] = true;
              }
            }
          }
          resetCharIndex.reset();
          for (size_t index = 0; index < inlinePositions.size(); ++index) {
            if (traversalStats) {
              ++traversalStats->inlinePositionVisits;
            }
            if (groupStarts[index] && inlinePositions[index]) {
              resetCharIndex = index;
              break;
            }
          }
        }

        for (auto& glyph : run.glyphs) {
          if (traversalStats) {
            ++traversalStats->glyphVisits;
          }
          if (resetCharIndex.has_value()) {
            const uint32_t positioningCluster = GetPositioningCluster(glyph);
            const size_t charIndex = positioningCluster < mappings->byteToCharIdx.size()
                                         ? mappings->byteToCharIdx[positioningCluster]
                                         : 0;
            if (charIndex >= *resetCharIndex) {
              continue;
            }
          }

          if (vertical) {
            glyph.yPosition += carriedAdvanceDelta;
          } else {
            glyph.xPosition += carriedAdvanceDelta;
          }
        }

        if (resetCharIndex.has_value()) {
          carryActive = false;
          carriedAdvanceDelta = 0.0;
        }
      }

      if (!span.textLength.has_value() || run.glyphs.empty()) {
        continue;
      }

      const double runStartPos = InlinePenPosition(run.glyphs[0], vertical);
      const auto& extent = runExtents[i];
      double naturalLength =
          vertical ? (extent.endY - extent.startY) : (extent.endX - extent.startX);

      if (naturalLength <= 0.0) {
        continue;
      }

      const double targetLength =
          span.textLength->toPixels(params.viewBox, SpanFontMetrics(span, params),
                                    vertical ? Lengthd::Extent::Y : Lengthd::Extent::X);

      if (targetLength < 0.0) {
        continue;
      }

      if (span.lengthAdjust == LengthAdjust::Spacing) {
        const size_t numGaps = run.glyphs.size() > 1 ? run.glyphs.size() - 1 : 1;
        const double extraPerGap = (targetLength - naturalLength) / static_cast<double>(numGaps);
        for (size_t gi = 0; gi < run.glyphs.size(); ++gi) {
          if (traversalStats) {
            ++traversalStats->glyphVisits;
          }
          AddGapsBeforeGlyph(run.glyphs[gi], gi, run.glyphs.size(), extraPerGap, vertical);
        }
      } else {
        const double scaleFactor = targetLength / naturalLength;
        for (auto& g : run.glyphs) {
          if (traversalStats) {
            ++traversalStats->glyphVisits;
          }
          PlaceStretchedGlyph(
              g, runStartPos + (InlinePenPosition(g, vertical) - runStartPos) * scaleFactor,
              scaleFactor, vertical);
          StretchGlyphAlongInlineAxis(g, scaleFactor, vertical);
        }
      }

      if (!run.onPath) {
        const double advanceDelta = targetLength - naturalLength;
        if (carryActive) {
          carriedAdvanceDelta += advanceDelta;
        } else {
          carriedAdvanceDelta = advanceDelta;
        }
        carryActive = true;
      }
    }
  }

  double globalStartX = currentPenX;
  double globalStartY = currentPenY;
  for (const auto& r : runs) {
    if (!r.glyphs.empty()) {
      globalStartX = r.glyphs[0].xPosition;
      globalStartY = InlinePenPosition(r.glyphs[0], true);
      break;
    }
  }

  const double globalNaturalLength =
      vertical ? (currentPenY - globalStartY) : (currentPenX - globalStartX);

  if (!anySpanHasTextLength && params.textLength.has_value() && globalNaturalLength > 0.0) {
    const double targetLength = params.textLength->toPixels(
        params.viewBox, params.fontMetrics, vertical ? Lengthd::Extent::Y : Lengthd::Extent::X);

    if (targetLength >= 0.0) {
      size_t totalGlyphs = 0;
      for (const auto& r : runs) {
        totalGlyphs += r.glyphs.size();
      }

      if (params.lengthAdjust == LengthAdjust::Spacing) {
        const size_t numGaps = totalGlyphs > 1 ? totalGlyphs - 1 : 1;
        const double extraPerGap =
            (targetLength - globalNaturalLength) / static_cast<double>(numGaps);
        size_t glyphIdx = 0;
        for (auto& r : runs) {
          for (auto& g : r.glyphs) {
            AddGapsBeforeGlyph(g, glyphIdx, totalGlyphs, extraPerGap, vertical);
            ++glyphIdx;
          }
        }
      } else {
        const double scaleFactor = targetLength / globalNaturalLength;
        for (auto& r : runs) {
          for (auto& g : r.glyphs) {
            const double start = vertical ? globalStartY : globalStartX;
            PlaceStretchedGlyph(g, start + (InlinePenPosition(g, vertical) - start) * scaleFactor,
                                scaleFactor, vertical);
            StretchGlyphAlongInlineAxis(g, scaleFactor, vertical);
          }
        }
      }
    }
  }
}

/// Anchoring uses the full pen extent, including backwards displacements and advances.
struct TextAnchorBounds {
  double initial = 0.0;
  double minimum = 0.0;
  double maximum = 0.0;
  bool initialized = false;

  void startAt(double position) {
    initial = minimum = maximum = position;
    initialized = true;
  }

  void include(double position, double advance) {
    if (!initialized) {
      startAt(position);
    }
    minimum = std::min({minimum, position, position + advance});
    maximum = std::max({maximum, position, position + advance});
  }

  double shift(TextAnchor anchor) const {
    const double alignment = anchor == TextAnchor::Middle ? minimum / 2.0 + maximum / 2.0
                             : anchor == TextAnchor::End  ? maximum
                                                          : minimum;
    return initial - alignment;
  }
};

struct TextAnchorRange {
  ChunkBoundary begin;
  ChunkBoundary end;
};

std::pair<size_t, size_t> AnchorRunRange(const TextAnchorRange& range, size_t runIndex,
                                         size_t size) {
  return {std::min(runIndex == range.begin.runIndex ? range.begin.glyphIndex : 0, size),
          std::min(runIndex == range.end.runIndex ? range.end.glyphIndex : size, size)};
}

template <typename Fn>
void ForEachAnchorGlyph(std::vector<TextRun>& runs, const TextAnchorRange& range, Fn&& fn) {
  if (runs.empty() || range.begin.runIndex >= runs.size()) {
    return;
  }
  for (size_t ri = range.begin.runIndex; ri <= std::min(range.end.runIndex, runs.size() - 1);
       ++ri) {
    if (runs[ri].onPath) {
      continue;
    }
    const auto [begin, end] = AnchorRunRange(range, ri, runs[ri].glyphs.size());
    for (size_t gi = begin; gi < end; ++gi) {
      fn(runs[ri].glyphs[gi], ri);
    }
  }
}

void MarkRejectedAnchorRange(const std::vector<TextRun>& runs, const TextAnchorRange& range,
                             std::vector<std::vector<bool>>& rejected) {
  if (rejected.empty()) {
    rejected.resize(runs.size());
  }
  if (runs.empty() || range.begin.runIndex >= runs.size()) {
    return;
  }
  for (size_t ri = range.begin.runIndex; ri <= std::min(range.end.runIndex, runs.size() - 1);
       ++ri) {
    if (runs[ri].onPath) {
      continue;
    }
    const auto [begin, end] = AnchorRunRange(range, ri, runs[ri].glyphs.size());
    if (rejected[ri].empty()) {
      rejected[ri].resize(runs[ri].glyphs.size(), false);
    }
    std::fill(rejected[ri].begin() + begin, rejected[ri].begin() + end, true);
  }
}

/// Flags the first glyph of every text chunk, so a renderer can paint each chunk's glyphs of a run
/// as one shape.
void MarkTextChunkStarts(std::vector<TextRun>& runs, std::span<const ChunkBoundary> chunks) {
  for (const ChunkBoundary& chunk : chunks) {
    if (!chunk.startsLine && chunk.runIndex < runs.size() &&
        chunk.glyphIndex < runs[chunk.runIndex].glyphs.size()) {
      runs[chunk.runIndex].glyphs[chunk.glyphIndex].startsTextChunk = true;
    }
  }
}

/// Flags the first glyph that a run has on each line after its first one.
/// @param runs Runs to change.
/// @param glyphLines Line of each glyph of each run.
void MarkLineStarts(std::vector<TextRun>& runs,
                    const std::vector<std::vector<size_t>>& glyphLines) {
  for (size_t ri = 0; ri < std::min(runs.size(), glyphLines.size()); ++ri) {
    const std::vector<size_t>& lines = glyphLines[ri];
    for (size_t gi = 1; gi < std::min(runs[ri].glyphs.size(), lines.size()); ++gi) {
      runs[ri].glyphs[gi].startsLine = lines[gi] != lines[gi - 1];
    }
  }
}

void CompactRejectedAnchorGlyphs(std::vector<TextRun>& runs,
                                 const std::vector<std::vector<bool>>& rejected) {
  for (size_t ri = 0; ri < rejected.size(); ++ri) {
    if (rejected[ri].empty()) {
      continue;
    }
    auto& glyphs = runs[ri].glyphs;
    size_t retained = 0;
    for (size_t gi = 0; gi < glyphs.size(); ++gi) {
      if (!rejected[ri][gi]) {
        if (retained != gi) {
          glyphs[retained] = std::move(glyphs[gi]);
        }
        ++retained;
      }
    }
    glyphs.resize(retained);
  }
}

void ShiftAnchorGlyph(TextGlyph& glyph, double shift, bool vertical) {
  if (vertical) {
    glyph.yPosition += shift;
  } else {
    glyph.xPosition += shift;
  }
}

bool IsExcludedAnchorGlyph(const AnchorExclusions& exclusions, size_t runIndex,
                           const TextGlyph& glyph) {
  const size_t cluster = GetPositioningCluster(glyph);
  return runIndex < exclusions.size() && cluster < exclusions[runIndex].size() &&
         exclusions[runIndex][cluster];
}

/// The leading signed margin participates in the existing per-line anchor profile.
double IndentAnchorAdjustment(double indent, TextAnchor anchor) {
  return anchor == TextAnchor::Middle ? -indent * 0.5 : anchor == TextAnchor::End ? -indent : 0.0;
}

/// The adjustment of a line that starts at its physically larger edge, such as a right-to-left
/// line. Its indent moves the content toward smaller positions.
double ReverseIndentAnchorAdjustment(double indent, TextAnchor anchor) {
  return IndentAnchorAdjustment(-indent, PhysicalTextAnchor(anchor, /*rightToLeft=*/true));
}

double TextAreaIndent(const TextLayoutParams& params) {
  return params.inlineSizePx > 0.0 ? params.textIndentPx : 0.0;
}

/// Whether text is laid out in lines: it wraps, forces a line break, or preserves a tab.
bool HasLineLayout(const components::ComputedTextComponent& text, const TextLayoutParams& params) {
  return params.inlineSizePx > 0.0 ||
         std::any_of(text.spans.begin(), text.spans.end(), [](const auto& span) {
           const std::string_view value(span.text.data() + span.start, span.end - span.start);
           return FindForcedLineBreak(value, span.whiteSpace) != std::string_view::npos ||
                  (PreservesSegmentBreaks(span.whiteSpace) &&
                   value.find('\t') != std::string_view::npos);
         });
}

/// Bidi marks retain ink offsets without changing their base's typographic anchor extent.
bool ContributesToAnchorExtent(const TextGlyph& glyph, bool vertical) {
  return !glyph.visualOrder || (vertical ? glyph.yAdvance : glyph.xAdvance) != 0;
}

/// The current text position a chunk leaves for the next chunk without an absolute x.
///
/// Layout records every chunk origin as a left-to-right pen. A right-to-left chunk instead runs
/// leftward from its origin, so before anchoring it spans one chunk width left of that origin, and
/// a left-to-right chunk spans one width right of it. Unpositioned chunks follow one another in the
/// paragraph direction: the pen leaves a chunk at its right edge in a left-to-right paragraph and
/// at its left edge in a right-to-left one, whatever the chunk's own direction. That is the
/// `<text>` element's direction, or under `unicode-bidi: plaintext` the direction each paragraph
/// detects. Anchoring applies afterwards and does not move that position.
///
/// `recordedEnd` is the chunk's far edge as laid out left to right: the gap from it to the next
/// recorded origin, less that chunk's authored shift, is trailing spacing, which the pen places on
/// its side of travel. Between left-to-right chunks of a left-to-right paragraph the next origin
/// keeps its recorded offset, moved by `correction`, the distance between actual and recorded
/// origins accumulated since the last absolute x. Vertical text continues the same way along y.
struct PenContinuation {
  bool paragraphRightToLeft = false;
  bool rightToLeft = false;  //!< Direction of the chunk that left this position.
  double origin = 0.0;       //!< That chunk's origin before anchoring.
  double width = 0.0;        //!< That chunk's inline extent.
  double recordedEnd = 0.0;
  double correction = 0.0;

  /// The actual origin of a following chunk recorded at \p recorded with authored shift
  /// \p authored, whose direction is \p chunkRightToLeft, inline extent \p chunkWidth and
  /// paragraph direction \p chunkParagraphRightToLeft.
  double originFor(double recorded, double authored, bool chunkRightToLeft, double chunkWidth,
                   bool chunkParagraphRightToLeft) const {
    double nearEdge = 0.0;
    if (!paragraphRightToLeft && !rightToLeft) {
      nearEdge = recorded + correction;
    } else {
      const double spacing = recorded - authored - recordedEnd;
      const double left = rightToLeft ? origin - width : origin;
      nearEdge =
          paragraphRightToLeft ? left - spacing + authored : left + width + spacing + authored;
    }
    // INVARIANT: The pen of a chunk against its paragraph direction starts at the side of the chunk
    // that is far from the near edge.
    if (chunkRightToLeft != chunkParagraphRightToLeft) {
      nearEdge += chunkRightToLeft ? chunkWidth : -chunkWidth;
    }
    return nearEdge;
  }
};

/// Anchors one chunk. \p continuation, when set, moves the chunk's origin to the current text
/// position the previous chunk left; on success \p next receives the position this chunk leaves.
bool AnchorTextRange(std::vector<TextRun>& runs, const TextAnchorRange& range, bool vertical,
                     const AnchorExclusions& exclusions, double indent,
                     const std::optional<PenContinuation>& continuation = std::nullopt,
                     std::optional<PenContinuation>* next = nullptr,
                     bool paragraphRightToLeft = false) {
  TextAnchorBounds bounds;
  bool finite = true;
  ForEachAnchorGlyph(runs, range, [&](const TextGlyph& glyph, size_t runIndex) {
    finite &= HasFiniteFlatGlyphGeometry(glyph);
    if (!IsExcludedAnchorGlyph(exclusions, runIndex, glyph) &&
        ContributesToAnchorExtent(glyph, vertical)) {
      bounds.include(InlinePenPosition(glyph, vertical),
                     vertical ? glyph.yAdvance : glyph.xAdvance);
    }
  });
  if (!bounds.initialized) {
    return finite;
  }
  if (range.begin.anchorPosition) {
    bounds.initial = *range.begin.anchorPosition;
  }
  const double recorded = bounds.initial;
  const bool chunkParagraphRightToLeft =
      range.begin.paragraphRightToLeft.value_or(paragraphRightToLeft);
  if (continuation) {
    bounds.initial =
        continuation->originFor(recorded, range.begin.authoredShift, range.begin.rightToLeft,
                                bounds.maximum - bounds.minimum, chunkParagraphRightToLeft);
  }
  // INVARIANT: Only a bidi chunk records its origin, and only that origin puts the indent at the
  // line start.
  const bool reverseIndent = range.begin.anchorPosition && chunkParagraphRightToLeft;
  const double shift =
      bounds.shift(range.begin.textAnchor) +
      (reverseIndent ? ReverseIndentAnchorAdjustment(indent, range.begin.textAnchor)
                     : IndentAnchorAdjustment(indent, range.begin.textAnchor));
  finite &= std::isfinite(shift);
  ForEachAnchorGlyph(runs, range, [&](const TextGlyph& glyph, size_t) {
    auto translated = glyph;
    ShiftAnchorGlyph(translated, shift, vertical);
    finite &= HasFiniteFlatGlyphGeometry(translated);
  });
  if (!finite) {
    return false;
  }
  ForEachAnchorGlyph(runs, range,
                     [&](TextGlyph& glyph, size_t) { ShiftAnchorGlyph(glyph, shift, vertical); });
  if (next) {
    // INVARIANT: Anchoring applies last and never moves the current text position, so the next
    // chunk continues from the origin before the shift.
    *next = PenContinuation{
        chunkParagraphRightToLeft,       range.begin.rightToLeft, bounds.initial,
        bounds.maximum - bounds.minimum, bounds.maximum,          bounds.initial - recorded};
  }
  return true;
}

/// Gives each chunk the anchor and inline direction of the span holding its first glyph, or, for a
/// chunk that carries its paragraph's detected direction, that direction.
void ResolveChunkStyles(const std::vector<TextRun>& runs,
                        std::vector<ChunkBoundary>& chunkBoundaries,
                        const components::ComputedTextComponent& text) {
  for (auto& chunk : chunkBoundaries) {
    for (size_t ri = chunk.runIndex; ri < runs.size(); ++ri) {
      const size_t begin = ri == chunk.runIndex ? chunk.glyphIndex : 0;
      if (begin < runs[ri].glyphs.size()) {
        chunk.textAnchor = text.spans[ri].textAnchor;
        chunk.rightToLeft = text.spans[ri].rightToLeftInline;
        break;
      }
    }
    if (chunk.paragraphRightToLeft) {
      // INVARIANT: The span's anchor is physical for its own direction, but `start` and `end`
      // follow the detected one.
      chunk.textAnchor =
          PhysicalTextAnchor(chunk.textAnchor, chunk.rightToLeft != *chunk.paragraphRightToLeft);
      chunk.rightToLeft = *chunk.paragraphRightToLeft;
    }
  }
}

/// Returns the first-line indent for the first chunk with glyphs, and zero for every other.
double TakeFirstLineIndent(std::vector<TextRun>& runs, const TextAnchorRange& range,
                           double& pendingIndent) {
  if (pendingIndent == 0.0) {
    return 0.0;
  }
  bool hasGlyph = false;
  ForEachAnchorGlyph(runs, range, [&](const TextGlyph&, size_t) { hasGlyph = true; });
  if (!hasGlyph) {
    return 0.0;
  }
  return std::exchange(pendingIndent, 0.0);
}

/// Retain original chunk indices until all groups are validated, then compact each run once.
void applyTextAnchor(std::vector<TextRun>& runs, std::vector<ChunkBoundary>& chunkBoundaries,
                     const components::ComputedTextComponent& text, bool vertical,
                     const AnchorExclusions& exclusions, double firstLineIndent,
                     bool paragraphRightToLeft) {
  ResolveChunkStyles(runs, chunkBoundaries, text);
  std::vector<std::vector<bool>> rejected;
  double pendingIndent = firstLineIndent;
  // INVARIANT: A chunk without an absolute inline position continues from the position the previous
  // chunk left, which differs from the recorded left-to-right pen once a right-to-left chunk ran.
  std::optional<PenContinuation> continuation;
  for (size_t ci = 0; ci < chunkBoundaries.size(); ++ci) {
    const ChunkBoundary end =
        ci + 1 < chunkBoundaries.size() ? chunkBoundaries[ci + 1] : ChunkBoundary{runs.size(), 0};
    const TextAnchorRange range{chunkBoundaries[ci], end};
    const double indent = TakeFirstLineIndent(runs, range, pendingIndent);
    const bool continues = !(vertical ? range.begin.absoluteY : range.begin.absoluteX);
    std::optional<PenContinuation> next;
    if (!AnchorTextRange(runs, range, vertical, exclusions, indent,
                         continues ? continuation : std::nullopt, &next, paragraphRightToLeft)) {
      MarkRejectedAnchorRange(runs, range, rejected);
    }
    continuation = next;
  }
  CompactRejectedAnchorGlyphs(runs, rejected);
}

/// Baseline-shift percentages use the declaring font. Viewport units in the same expression
/// still use the document viewport, including when the layout call supplied it as a fallback.
double BaselineShiftLengthPx(const Lengthd& shift, const Box2d& viewBox,
                             const FontMetrics& metrics) {
  if (!shift.usesPercentage()) {
    return shift.toPixels(viewBox, metrics, Lengthd::Extent::Y);
  }
  FontMetrics measured = metrics;
  if (!measured.viewportSize) {
    measured.viewportSize = viewBox.size();
  }
  const Box2d fontBasis = Box2d::WithSize(Vector2d(metrics.fontSize, metrics.fontSize));
  return shift.toPixels(fontBasis, measured, Lengthd::Extent::Y);
}

/// Compute per-span baseline-shift in pixels, including OS/2 sub/super metrics
/// and ancestor baseline-shift accumulation.
double computeSpanBaselineShiftPx(const TextBackend& backend,
                                  const components::ComputedTextComponent::TextSpan& span,
                                  FontHandle spanFont, float spanScale,
                                  const TextLayoutParams& params) {
  using BSK = components::ComputedTextComponent::TextSpan::BaselineShiftKeyword;

  FontMetrics spanFontMetrics = SpanFontMetrics(span, params);
  const float spanFontSizePx = CheckedFontSizePx(ResolvedSpanFontSizePx(span, params));
  spanFontMetrics.fontSize = spanFontSizePx;

  double spanBaselineShiftPx;
  if (span.baselineShiftKeyword == BSK::Sub || span.baselineShiftKeyword == BSK::Super) {
    const auto subSuper = backend.subSuperMetrics(spanFont);
    if (subSuper.has_value()) {
      if (span.baselineShiftKeyword == BSK::Sub) {
        spanBaselineShiftPx = -static_cast<double>(subSuper->subscriptYOffset) * spanScale;
      } else {
        spanBaselineShiftPx = static_cast<double>(subSuper->superscriptYOffset) * spanScale;
      }
    } else {
      spanBaselineShiftPx =
          BaselineShiftLengthPx(span.baselineShift, params.viewBox, spanFontMetrics);
    }
  } else {
    spanBaselineShiftPx =
        BaselineShiftLengthPx(span.baselineShift, params.viewBox, spanFontMetrics);
  }

  {
    const auto subSuper = backend.subSuperMetrics(spanFont);
    for (const auto& ancestor : span.ancestorBaselineShifts) {
      if (subSuper.has_value() && ancestor.keyword == BSK::Sub) {
        const float ancestorScale =
            backend.scaleForEmToPixels(spanFont, CheckedFontSizePx(ancestor.fontMetrics->fontSize));
        spanBaselineShiftPx += -static_cast<double>(subSuper->subscriptYOffset) * ancestorScale;
      } else if (subSuper.has_value() && ancestor.keyword == BSK::Super) {
        const float ancestorScale =
            backend.scaleForEmToPixels(spanFont, CheckedFontSizePx(ancestor.fontMetrics->fontSize));
        spanBaselineShiftPx += static_cast<double>(subSuper->superscriptYOffset) * ancestorScale;
      } else {
        const FontMetrics& ancestorFm = *ancestor.fontMetrics;
        spanBaselineShiftPx += BaselineShiftLengthPx(ancestor.shift, params.viewBox, ancestorFm);
      }
    }
  }

  return spanBaselineShiftPx;
}

struct WrappingGlyph {
  size_t run;
  size_t glyph;
  double originalX;
  double originalY;
  double originalAdvance;
  double advance;
  uint32_t codepoint;
  WhiteSpace mode;
  WhiteSpace breakMode;
  double halfCh;
  TextAnchor textAnchor;
  bool resetsInline;
  bool resetsBlock;
  bool emergencyBreakBefore;
  bool emergencyLineStart;
  bool hangingBefore;
  size_t chunk = 0;
  size_t anchorGroup = 0;
  size_t block = 0;
  size_t line = 0;
  size_t lineOffset = 0;
  bool blockStartsAtFirstLine = false;
  double origin = 0;
  double inlineDisplacement = 0;
  bool forceBreakBefore = false;

  double x = 0;
  /// Whether the text allows a line to start with this glyph. Never set for a backward glyph.
  bool softBreakBefore = false;
  /// Whether the glyph belongs to a sequence shaped against logical order.
  bool backward = false;

  bool isSpace() const { return codepoint == ' ' || codepoint == '\t' || codepoint == 0x3000; }
  bool isBreak() const { return ForcesLineBreak(codepoint, mode); }
};

/// The orientation that applies to a line: `text-orientation` only affects vertical text.
TextOrientation UsedOrientation(bool vertical, TextOrientation orientation) {
  return vertical ? orientation : TextOrientation::Mixed;
}

/// Inline advance of a glyph shaped on its own. A backend reports the advance of a sideways glyph
/// in vertical text on either axis.
double ShapedInlineAdvance(const TextBackend::ShapedGlyph& glyph, bool vertical) {
  return vertical && glyph.yAdvance > 0.0 ? glyph.yAdvance : glyph.xAdvance;
}

double HalfChAdvance(const TextBackend* backend, const TextRun& run, bool vertical,
                     TextOrientation orientation, TextBackend::VariationWork& variationWork) {
  if (!backend) {
    return 0.0;
  }
  const auto shaped = backend->shapeRunWithVariations(
      run.font, run.usedFontSizePx, "0", 0, 1, vertical, UsedOrientation(vertical, orientation),
      FontVariant::Normal, true, {run.fontVariationSettings, &variationWork});
  if (shaped.glyphs.empty()) {
    return 0.0;
  }
  return ShapedInlineAdvance(shaped.glyphs.front(), vertical) * 0.5;
}

struct WrappingChunkBoundary {
  size_t index;
  bool absoluteX = false;
  bool absoluteY = false;
};

WrappingChunkBoundary AdvanceWrappingChunk(std::span<const ChunkBoundary> chunks, size_t chunk,
                                           size_t run, size_t glyph) {
  WrappingChunkBoundary result{chunk};
  while (result.index < chunks.size() &&
         (chunks[result.index].runIndex < run ||
          (chunks[result.index].runIndex == run && chunks[result.index].glyphIndex <= glyph))) {
    result.absoluteX |= chunks[result.index].absoluteX;
    result.absoluteY |= chunks[result.index].absoluteY;
    ++result.index;
  }
  return result;
}

std::pair<bool, bool> WrappingAxisResets(const WrappingChunkBoundary& boundary, bool vertical) {
  return vertical ? std::pair(boundary.absoluteY, boundary.absoluteX)
                  : std::pair(boundary.absoluteX, boundary.absoluteY);
}

struct EmergencyGlyphFlags {
  bool boundary;
  bool lineStart;
  bool hanging;
};

EmergencyGlyphFlags WrappingEmergencyFlags(const components::ComputedTextComponent::TextSpan& span,
                                           const TextGlyph& glyph) {
  const bool enabled = span.overflowWrap != OverflowWrap::Normal && AllowsSoftWrap(span.whiteSpace);
  return {enabled && !glyph.hangingBefore && glyph.emergencyBreakBefore,
          enabled && glyph.emergencyLineStart, enabled && glyph.hangingBefore};
}

/// Whether glyph \p index belongs to a sequence shaped in backward order.
bool IsBackwardGlyph(const std::vector<TextGlyph>& glyphs, size_t index) {
  const uint32_t cluster = GetPositioningCluster(glyphs[index]);
  return (index > 0 && GetPositioningCluster(glyphs[index - 1]) > cluster) ||
         (index + 1 < glyphs.size() && GetPositioningCluster(glyphs[index + 1]) < cluster);
}

/// Whether glyph \p index is the first of its positioning group.
bool StartsPositioningGroup(const std::vector<TextGlyph>& glyphs, size_t index) {
  return index == 0 ||
         GetPositioningCluster(glyphs[index - 1]) != GetPositioningCluster(glyphs[index]);
}

/// Records whether a line may start, or has to start, with the glyph of \p item in \p glyphs.
void RecordLineStart(WrappingGlyph& item, const std::vector<TextGlyph>& glyphs,
                     const components::ComputedTextComponent::TextSpan& span,
                     const SoftWrapOpportunities& softWraps) {
  item.backward = IsBackwardGlyph(glyphs, item.glyph);
  item.softBreakBefore =
      !item.backward && StartsPositioningGroup(glyphs, item.glyph) &&
      softWraps.allowsBreakBefore(item.run, GetPositioningCluster(glyphs[item.glyph]));
  item.forceBreakBefore = item.glyph == 0 && span.forceWrapBreakBefore;
}

std::vector<WrappingGlyph> CollectWrappingGlyphs(const std::vector<TextRun>& runs,
                                                 const components::ComputedTextComponent& text,
                                                 const SoftWrapOpportunities& softWraps,
                                                 bool vertical, const TextBackend* backend,
                                                 std::span<const ChunkBoundary> chunks,
                                                 TextBackend::VariationWork& variationWork) {
  std::vector<WrappingGlyph> flat;
  size_t block = 0;
  size_t chunk = 0;
  for (size_t ri = 0; ri < runs.size() && ri < text.spans.size(); ++ri) {
    if (runs[ri].onPath) {
      ++block;
      continue;
    }
    const auto& span = text.spans[ri];
    const std::string_view spanText(span.text.data() + span.start, span.end - span.start);
    const double halfCh =
        spanText.find('\t') != std::string_view::npos
            ? HalfChAdvance(backend, runs[ri], vertical, span.textOrientation, variationWork)
            : 0.0;
    for (size_t gi = 0; gi < runs[ri].glyphs.size(); ++gi) {
      const auto& glyph = runs[ri].glyphs[gi];
      const auto boundary = AdvanceWrappingChunk(chunks, chunk, ri, gi);
      chunk = boundary.index;
      const auto [resetsInline, resetsBlock] = WrappingAxisResets(boundary, vertical);
      size_t byte = GetPositioningCluster(glyph);
      const uint32_t cp = SpanLayoutCodepoint(span, byte);
      const double advance = vertical ? glyph.yAdvance : glyph.xAdvance;
      const auto flags = WrappingEmergencyFlags(span, glyph);
      flat.push_back(
          {ri, gi, InlinePenPosition(glyph, vertical), vertical ? glyph.xPosition : glyph.yPosition,
           advance, advance, cp, span.whiteSpace,
           gi + 1 == runs[ri].glyphs.size() ? span.boundaryWhiteSpace.value_or(span.whiteSpace)
                                            : span.whiteSpace,
           halfCh, span.textAnchor, resetsInline, resetsBlock, flags.boundary, flags.lineStart,
           flags.hanging, chunk, 0, block});
      RecordLineStart(flat.back(), runs[ri].glyphs, span, softWraps);
    }
  }
  return flat;
}

/// Consume only metadata for the current run/glyph, skipping retired path runs.
double TakeInlineDisplacement(std::span<const InlineDisplacement> values, size_t& index, size_t run,
                              size_t glyph) {
  while (index < values.size() &&
         (values[index].runIndex < run ||
          (values[index].runIndex == run && values[index].glyphIndex < glyph))) {
    ++index;
  }
  return index < values.size() && values[index].runIndex == run && values[index].glyphIndex == glyph
             ? values[index++].distance
             : 0.0;
}

/// SVG relative positions accumulate after CSS layout; immutable origins survive overflow retries.
void ResolveWrappingOrigins(std::vector<WrappingGlyph>& flat,
                            std::span<const InlineDisplacement> displacements) {
  size_t next = 0;
  double origin = 0.0;
  for (size_t i = 0; i < flat.size(); ++i) {
    auto& item = flat[i];
    item.inlineDisplacement = TakeInlineDisplacement(displacements, next, item.run, item.glyph);
    if (i == 0 || item.block != flat[i - 1].block || item.resetsInline) {
      origin = item.originalX;
    } else {
      origin += item.inlineDisplacement;
    }
    item.origin = origin;
  }
}

double LeadingHangingPosition(const std::vector<WrappingGlyph>& flat, size_t index, size_t start,
                              double width) {
  if (index > start && flat[index - 1].hangingBefore) {
    return flat[index - 1].x + flat[index - 1].advance;
  }
  double extent = 0.0;
  for (size_t end = index; end < flat.size() && flat[end].hangingBefore; ++end) {
    if (end > index && flat[end].emergencyLineStart) {
      break;
    }
    extent += flat[end].advance;
  }
  return width - extent;
}

double WrappingGap(const std::vector<WrappingGlyph>& flat, size_t index, size_t start) {
  if (index == start || flat[index - 1].hangingBefore) {
    return 0.0;
  }
  const auto& item = flat[index];
  return item.originalX - (flat[index - 1].originalX + flat[index - 1].originalAdvance) -
         item.inlineDisplacement;
}

/// Resolves tab stops from the line start, retaining glyph-local kerning between ordinary letters.
double PlaceWrappingGlyph(std::vector<WrappingGlyph>& flat, size_t index, size_t start,
                          double width, size_t line) {
  auto& item = flat[index];
  item.line = line;
  if (item.hangingBefore) {
    item.x = LeadingHangingPosition(flat, index, start, width);
    return width;
  }
  item.x = width + WrappingGap(flat, index, start);
  if (item.isBreak()) {
    item.advance = 0.0;
  } else if (item.codepoint == '\t' && item.originalAdvance > 0.0) {
    const double stop = item.originalAdvance * 8.0;
    const double remainder = std::fmod(item.x, stop);
    item.advance = remainder < 0.0 ? -remainder : stop - remainder;
    if (item.advance < item.halfCh) {
      item.advance += stop;
    }
  }
  return item.x + item.advance;
}

bool IsWrappingOverflow(const WrappingGlyph& item, double width, double measurePx,
                        std::optional<size_t> lastBreak, size_t start) {
  return measurePx > 0.0 && width > measurePx + 1e-3 && lastBreak && *lastBreak > start &&
         (!item.isSpace() || item.mode == WhiteSpace::BreakSpaces);
}

void TrimSoftBreakSpaces(std::vector<WrappingGlyph>& flat, size_t start, size_t end) {
  for (size_t trim = end; trim > start && flat[trim - 1].isSpace(); --trim) {
    if (!PreservesSpaces(flat[trim - 1].mode) && flat[trim - 1].codepoint != 0x3000) {
      flat[trim - 1].advance = 0.0;
    }
  }
}

/// Whether a soft wrap may separate item \p index from the next one. Glyphs shaped in backward
/// order wrap only after a sequence of spaces.
bool IsSoftBreakAfter(const std::vector<WrappingGlyph>& flat, size_t index) {
  const auto& item = flat[index];
  if (item.hangingBefore || !AllowsSoftWrap(item.breakMode) || index + 1 == flat.size()) {
    return false;
  }
  if (item.isSpace() && item.mode == WhiteSpace::BreakSpaces) {
    return true;
  }
  const auto& following = flat[index + 1];
  return following.backward ? item.isSpace() && !following.isSpace() : following.softBreakBefore;
}

bool AllowsEmergencyBoundary(const std::vector<WrappingGlyph>& flat, size_t index, size_t start) {
  return index > start && AllowsSoftWrap(flat[index - 1].breakMode);
}

bool IsEmergencyLineStart(const std::vector<WrappingGlyph>& flat, size_t index, size_t start) {
  return flat[index].emergencyLineStart && AllowsEmergencyBoundary(flat, index, start);
}

bool IsForcedOrEmergencyLineStart(const std::vector<WrappingGlyph>& flat, size_t index,
                                  size_t start) {
  return (flat[index].forceBreakBefore && index > start) ||
         IsEmergencyLineStart(flat, index, start);
}

void TrimForcedLineBreakSpaces(std::vector<WrappingGlyph>& flat, size_t start, size_t index) {
  if (flat[index].forceBreakBefore) {
    TrimSoftBreakSpaces(flat, start, index);
  }
}

bool IsEmergencyCandidate(const std::vector<WrappingGlyph>& flat, size_t index, size_t start,
                          double width, double measure, std::optional<size_t> previous) {
  return flat[index].emergencyBreakBefore && AllowsEmergencyBoundary(flat, index, start) &&
         (width <= measure + 1e-3 || !previous);
}

void TrimNormalWrappingBreak(std::vector<WrappingGlyph>& flat, size_t start,
                             std::optional<size_t> normalBreak) {
  if (normalBreak) {
    TrimSoftBreakSpaces(flat, start, *normalBreak);
  }
}

/// An authored inline reset retains the margin only at the first glyph of the first line.
double IndentForInlineReset(size_t index, size_t line, double firstLineIndent) {
  return index == 0 && line == 0 ? firstLineIndent : 0.0;
}

/// Greedy line selection prefers ordinary opportunities over emergency grapheme boundaries. Text
/// after a path gets a new line number, but it continues the first line until a line break.
size_t AssignWrappingLines(std::vector<WrappingGlyph>& flat, double measurePx,
                           double firstLineIndent = 0.0) {
  size_t line = 0;
  size_t firstLine = 0;
  size_t blockLine = 0;
  size_t block = flat.front().block;
  size_t start = 0;
  size_t index = 0;
  std::optional<size_t> lastBreak;
  std::optional<size_t> emergencyBreak;
  double width = firstLineIndent;
  while (index < flat.size()) {
    auto& item = flat[index];
    if (item.block != block) {
      block = item.block;
      firstLine += static_cast<size_t>(line == firstLine);
      blockLine = ++line;
      start = index;
      width = 0.0;
      lastBreak.reset();
      emergencyBreak.reset();
    }
    if (IsForcedOrEmergencyLineStart(flat, index, start)) {
      TrimForcedLineBreakSpaces(flat, start, index);
      start = index;
      ++line;
      width = 0.0;
      lastBreak.reset();
      emergencyBreak.reset();
    }
    // INVARIANT: Read the line at every visit, because an overflow retry visits the authored reset
    // again on its newly assigned line.
    if (item.resetsBlock) {
      blockLine = line;
    }
    if (item.resetsInline) {
      start = index;
      width = IndentForInlineReset(index, line, firstLineIndent);
      lastBreak.reset();
      emergencyBreak.reset();
    }
    if (IsEmergencyCandidate(flat, index, start, width, measurePx, emergencyBreak)) {
      emergencyBreak = index;
    }
    width = PlaceWrappingGlyph(flat, index, start, width, line);
    item.lineOffset = line - blockLine;
    item.blockStartsAtFirstLine = (blockLine == firstLine);
    if (item.isBreak()) {
      start = ++index;
      ++line;
      width = 0.0;
      lastBreak.reset();
      emergencyBreak.reset();
      continue;
    }
    const std::optional<size_t> candidate = lastBreak ? lastBreak : emergencyBreak;
    if (IsWrappingOverflow(item, width, measurePx, candidate, start)) {
      TrimNormalWrappingBreak(flat, start, lastBreak);
      start = *candidate;
      index = start;
      ++line;
      width = 0.0;
      lastBreak.reset();
      emergencyBreak.reset();
      continue;
    }
    if (IsSoftBreakAfter(flat, index)) {
      lastBreak = index + 1;
    }
    ++index;
  }
  return line + 1;
}

/// Preserved end spaces hang after a soft wrap; before a forced break they hang only on overflow.
bool CountsForLineWidth(const WrappingGlyph& item, bool forcedEnd, double measurePx) {
  if (item.isBreak()) {
    return false;
  }
  if (!item.isSpace() || item.mode == WhiteSpace::Pre || item.mode == WhiteSpace::BreakSpaces) {
    return true;
  }
  return item.mode == WhiteSpace::PreWrap && forcedEnd &&
         (!(measurePx > 0.0) || item.x + item.advance <= measurePx);
}

std::vector<bool> ForcedWrappingEnds(const std::vector<WrappingGlyph>& flat, size_t numLines) {
  std::vector<bool> result(numLines, false);
  for (size_t i = 0; i < flat.size(); ++i) {
    const auto& item = flat[i];
    result[item.line] = result[item.line] || item.isBreak() || i + 1 == flat.size() ||
                        item.block != flat[i + 1].block;
  }
  return result;
}

/// Only a line's trailing whitespace can hang; its CSS decision precedes SVG textLength.
std::vector<bool> ExcludedWrappingItems(const std::vector<WrappingGlyph>& flat, size_t numLines,
                                        double measurePx) {
  const auto forcedEnds = ForcedWrappingEnds(flat, numLines);
  std::vector<bool> result(flat.size(), false);
  size_t line = flat.back().line;
  size_t block = flat.back().block;
  bool trailing = true;
  for (size_t i = flat.size(); i-- > 0;) {
    const auto& item = flat[i];
    if (item.line != line || item.block != block) {
      line = item.line;
      block = item.block;
      trailing = true;
    }
    if (item.isBreak() || item.hangingBefore) {
      result[i] = true;
    } else if (!item.isSpace()) {
      trailing = false;
    } else {
      result[i] = trailing && !CountsForLineWidth(item, forcedEnds[item.line], measurePx);
    }
  }
  return result;
}

void RecordAnchorExclusions(const std::vector<TextRun>& runs,
                            const components::ComputedTextComponent& text,
                            const std::vector<WrappingGlyph>& flat,
                            const std::vector<bool>& excluded, AnchorExclusions* output) {
  if (!output) {
    return;
  }
  auto& result = *output;
  for (size_t i = 0; i < flat.size(); ++i) {
    if (!excluded[i]) {
      continue;
    }
    if (result.empty()) {
      result.resize(runs.size());
    }
    const auto& item = flat[i];
    auto& mask = result[item.run];
    if (mask.empty()) {
      mask.resize(text.spans[item.run].end - text.spans[item.run].start, false);
    }
    const size_t cluster = GetPositioningCluster(runs[item.run].glyphs[item.glyph]);
    if (cluster < mask.size()) {
      mask[cluster] = true;
    }
  }
}

struct WrappingAnchorGroup {
  TextAnchor anchor = TextAnchor::Start;
  TextAnchorBounds bounds;
};

void AccumulateWrappingAnchor(WrappingAnchorGroup& group, const WrappingGlyph& item,
                              bool contributesWidth) {
  if (!group.bounds.initialized && !item.isBreak()) {
    group.anchor = item.textAnchor;
    group.bounds.startAt(item.origin + (item.hangingBefore ? 0.0 : item.x));
  }
  if (contributesWidth) {
    group.bounds.include(item.origin + item.x, item.advance);
  }
}

/// A line start or authored x/y reset starts an anchored chunk; a style-only span does not.
std::vector<double> WrappingAnchorShifts(std::vector<WrappingGlyph>& flat,
                                         const std::vector<bool>& excluded,
                                         double firstLineIndent) {
  std::vector<WrappingAnchorGroup> groups;
  for (size_t i = 0; i < flat.size(); ++i) {
    auto& item = flat[i];
    if (i == 0 || item.line != flat[i - 1].line || item.chunk != flat[i - 1].chunk) {
      groups.emplace_back();
    }
    item.anchorGroup = groups.size() - 1;
    AccumulateWrappingAnchor(groups.back(), item, !excluded[i]);
  }
  std::vector<double> shifts;
  shifts.reserve(groups.size());
  for (const auto& group : groups) {
    const double indent = shifts.empty() ? firstLineIndent : 0.0;
    shifts.push_back(group.bounds.shift(group.anchor) +
                     IndentAnchorAdjustment(indent, group.anchor));
  }
  return shifts;
}

/// Per-line block-axis offsets derived from each line's tallest inline box.
struct WrappedLineOffsets {
  double baseLineHeightPx = 0.0;         //!< Text root's default line height.
  std::vector<double> lineOffsets;       //!< Local offset from each block's reset line.
  std::vector<size_t> offsetBlockLines;  //!< Block reset line that `lineOffsets[line]` sums from.
  std::vector<size_t> customLineCounts;  //!< Custom line count in `[offsetBlockLines[line], line)`.
  std::vector<double> lineHeights;       //!< Resolved height of each line (fallback summation).

  /// Distance from the start of \p item's block to \p item's line.
  double offsetFor(const WrappingGlyph& item) const {
    if (item.lineOffset == 0) {
      return 0.0;
    }
    const size_t blockLine = item.line - item.lineOffset;
    if (item.line >= lineOffsets.size() || blockLine >= lineHeights.size()) {
      return static_cast<double>(item.lineOffset) * baseLineHeightPx;
    }
    if (offsetBlockLines[item.line] == blockLine) {
      if (customLineCounts[item.line] == 0) {
        // INVARIANT: equal heights give an exact multiple of the line height, as for other blocks.
        return static_cast<double>(item.lineOffset) * baseLineHeightPx;
      }
      return lineOffsets[item.line];
    }
    double offset = 0.0;
    for (size_t line = blockLine; line < item.line; ++line) {
      offset += lineHeights[line];
    }
    return offset;
  }
};

/// Build a \ref WrappedLineOffsets table with no per-line overrides.
WrappedLineOffsets BuildUniformLineOffsets(double lineHeightPx) {
  return {.baseLineHeightPx = lineHeightPx};
}

/// Deduplicate \p runsOnLine in place using \p seen, leaving \p seen cleared on return.
void DeduplicateLineRuns(std::vector<size_t>& runsOnLine, std::vector<uint8_t>& seen) {
  size_t uniqueCount = 0;
  for (const size_t ri : runsOnLine) {
    if (!seen[ri]) {
      seen[ri] = 1;
      runsOnLine[uniqueCount++] = ri;
    }
  }
  runsOnLine.resize(uniqueCount);
  for (const size_t ri : runsOnLine) {
    seen[ri] = 0;
  }
}

/// Compute the height of one line from its root box height and participating runs.
double ResolveLineHeightFromRuns(
    bool isFirstLine, std::span<const size_t> runsOnLine, double lineHeightPx,
    const std::function<double(std::span<const size_t>)>& resolveFirstLineHeight,
    const std::function<double(size_t)>& resolveSpanLineHeight) {
  double height =
      isFirstLine && resolveFirstLineHeight ? resolveFirstLineHeight(runsOnLine) : lineHeightPx;
  if (!resolveSpanLineHeight) {
    return height;
  }
  for (const size_t ri : runsOnLine) {
    const double spanHeight = resolveSpanLineHeight(ri);
    if (std::isfinite(spanHeight)) {
      height = std::max(height, spanHeight);
    }
  }
  return height;
}

/// Collect per-line first-line flags and participating run indices from \p flat.
/// Forced line breaks only participate on otherwise empty lines so a break starting a new span or
/// ending `::first-line` does not inflate the preceding line.
void CollectLineMetadata(const std::vector<WrappingGlyph>& flat, size_t numLines, size_t runCount,
                         std::vector<uint8_t>& isFirstLine, std::vector<uint8_t>& startsBlock,
                         std::vector<std::vector<size_t>>& lineRuns) {
  isFirstLine.assign(numLines, 0);
  startsBlock.assign(numLines, 0);
  lineRuns.assign(numLines, {});
  std::vector<std::vector<size_t>> breakLineRuns(numLines);
  for (const auto& item : flat) {
    if (item.line >= numLines) {
      continue;
    }
    if (item.lineOffset == 0) {
      startsBlock[item.line] = 1;
    }
    if (item.blockStartsAtFirstLine && item.lineOffset == 0) {
      isFirstLine[item.line] = 1;
    }
    if (item.run < runCount) {
      if (item.isBreak()) {
        breakLineRuns[item.line].push_back(item.run);
      } else {
        lineRuns[item.line].push_back(item.run);
      }
    }
  }
  for (size_t line = 0; line < numLines; ++line) {
    if (lineRuns[line].empty()) {
      lineRuns[line] = std::move(breakLineRuns[line]);
    }
  }
}

/// Pool deduplicated run indices across all lines belonging to the logical first line (including
/// text before and after a `<textPath>` until the first line break).
std::vector<size_t> CollectFirstLineRuns(std::span<const uint8_t> isFirstLine,
                                         const std::vector<std::vector<size_t>>& lineRuns,
                                         std::vector<uint8_t>& seen) {
  std::vector<size_t> pooled;
  for (size_t line = 0; line < lineRuns.size(); ++line) {
    if (isFirstLine[line] == 0) {
      continue;
    }
    for (const size_t ri : lineRuns[line]) {
      if (!seen[ri]) {
        seen[ri] = 1;
        pooled.push_back(ri);
      }
    }
  }
  for (const size_t ri : pooled) {
    seen[ri] = 0;
  }
  return pooled;
}

/// Accumulate block-local line offsets for \p flat across \p numLines lines.
///
/// SPEC: CSS Inline 3 section 5.1 / 5.3: each line starts at the root box height (using the
/// `::first-line` root box on first lines) and grows to hold the tallest inline box present on it.
WrappedLineOffsets BuildWrappedLineOffsets(
    const std::vector<WrappingGlyph>& flat, size_t numLines, size_t runCount, double lineHeightPx,
    const std::function<double(std::span<const size_t>)>& resolveFirstLineHeight,
    const std::function<double(size_t)>& resolveSpanLineHeight) {
  WrappedLineOffsets result;
  result.baseLineHeightPx = lineHeightPx;
  if (flat.empty() || numLines == 0 || (!resolveFirstLineHeight && !resolveSpanLineHeight)) {
    return result;
  }
  std::vector<uint8_t> isFirstLine;
  std::vector<uint8_t> startsBlock;
  std::vector<std::vector<size_t>> lineRuns;
  CollectLineMetadata(flat, numLines, runCount, isFirstLine, startsBlock, lineRuns);
  std::vector<uint8_t> seen(runCount, 0);
  const std::vector<size_t> firstLineRuns = CollectFirstLineRuns(isFirstLine, lineRuns, seen);
  std::optional<double> pooledFirstLineHeight;
  double runningOffset = 0.0;
  size_t runningBlockLine = 0;
  size_t runningCustomCount = 0;
  result.lineOffsets.assign(numLines, 0.0);
  result.offsetBlockLines.assign(numLines, 0);
  result.customLineCounts.assign(numLines, 0);
  result.lineHeights.assign(numLines, lineHeightPx);
  for (size_t line = 0; line < numLines; ++line) {
    result.lineOffsets[line] = runningOffset;
    result.offsetBlockLines[line] = runningBlockLine;
    result.customLineCounts[line] = runningCustomCount;
    if (startsBlock[line] != 0) {
      runningOffset = 0.0;
      runningBlockLine = line;
      runningCustomCount = 0;
    }
    const bool first = isFirstLine[line] != 0;
    double height = lineHeightPx;
    if (first) {
      if (!pooledFirstLineHeight.has_value()) {
        pooledFirstLineHeight = ResolveLineHeightFromRuns(
            true, firstLineRuns, lineHeightPx, resolveFirstLineHeight, resolveSpanLineHeight);
      }
      height = *pooledFirstLineHeight;
    } else {
      DeduplicateLineRuns(lineRuns[line], seen);
      height = ResolveLineHeightFromRuns(false, lineRuns[line], lineHeightPx,
                                         resolveFirstLineHeight, resolveSpanLineHeight);
    }
    result.lineHeights[line] = height;
    runningOffset += height;
    runningCustomCount += static_cast<size_t>(height != lineHeightPx);
  }
  return result;
}

void PlaceWrappedGlyph(TextGlyph& glyph, const WrappingGlyph& item, const TextLayoutParams& params,
                       double shift, const WrappedLineOffsets& lineOffsets) {
  const double lineOffset = lineOffsets.offsetFor(item);
  // INVARIANT: A line break, or a space that is removed at the end of a line, leaves no spacing
  // behind. A combining mark has no advance of its own, but keeps the spacing after it.
  if (item.isBreak() || (item.advance == 0.0 && item.originalAdvance != 0.0)) {
    glyph.trailingSpacing = 0.0;
  }
  if (isVertical(params.writingMode)) {
    glyph.yPosition = item.origin + item.x + shift +
                      glyph.verticalInlineOffset.value_or(glyph.verticalOriginOffset);
    glyph.xPosition =
        item.originalY + (params.writingMode == WritingMode::VerticalLr ? lineOffset : -lineOffset);
    glyph.yAdvance = item.advance;
  } else {
    glyph.xPosition = item.origin + item.x + shift;
    glyph.yPosition = item.originalY + lineOffset;
    glyph.xAdvance = item.advance;
  }
}

std::vector<bool> FiniteWrappingGroups(const std::vector<TextRun>& runs,
                                       const std::vector<WrappingGlyph>& flat,
                                       const TextLayoutParams& params,
                                       const std::vector<double>& shifts,
                                       const WrappedLineOffsets& lineOffsets) {
  std::vector<bool> finite(shifts.size(), true);
  for (const auto& item : flat) {
    auto translated = runs[item.run].glyphs[item.glyph];
    PlaceWrappedGlyph(translated, item, params, shifts[item.anchorGroup], lineOffsets);
    finite[item.anchorGroup] = finite[item.anchorGroup] && HasFiniteFlatGlyphGeometry(translated);
  }
  return finite;
}

void DiscardNonfiniteWrappingGroups(std::vector<TextRun>& runs,
                                    const std::vector<WrappingGlyph>& flat,
                                    const std::vector<bool>& finite) {
  size_t index = 0;
  for (size_t ri = 0; ri < runs.size(); ++ri) {
    if (runs[ri].onPath) {
      continue;
    }
    auto& glyphs = runs[ri].glyphs;
    size_t retained = 0;
    for (size_t gi = 0; gi < glyphs.size(); ++gi) {
      bool keep = true;
      if (index < flat.size() && flat[index].run == ri && flat[index].glyph == gi) {
        keep = finite[flat[index].anchorGroup];
        ++index;
      }
      if (keep) {
        if (retained != gi) {
          glyphs[retained] = std::move(glyphs[gi]);
        }
        ++retained;
      }
    }
    glyphs.resize(retained);
  }
}

bool HasWrappingLines(const std::vector<WrappingGlyph>& flat) {
  size_t block = flat.front().block;
  size_t line = flat.front().line;
  for (const auto& item : flat) {
    if (item.isBreak()) {
      return true;
    }
    if (item.block != block) {
      block = item.block;
      line = item.line;
    } else if (item.line != line) {
      return true;
    }
  }
  return false;
}

std::vector<std::vector<size_t>> BuildWrappedGlyphLines(const std::vector<TextRun>& runs,
                                                        const std::vector<WrappingGlyph>& flat,
                                                        const std::vector<bool>& finite) {
  std::vector<std::vector<size_t>> result(runs.size());
  size_t index = 0;
  for (size_t ri = 0; ri < runs.size(); ++ri) {
    if (runs[ri].onPath) {
      continue;
    }
    const size_t glyphCount = runs[ri].glyphs.size();
    result[ri].reserve(glyphCount);
    for (size_t gi = 0; gi < glyphCount; ++gi) {
      bool keep = true;
      size_t line = 0;
      if (index < flat.size() && flat[index].run == ri && flat[index].glyph == gi) {
        keep = finite[flat[index].anchorGroup];
        line = flat[index].line;
        ++index;
      }
      if (keep) {
        result[ri].push_back(line);
      }
    }
  }
  return result;
}

/// Preflights anchored groups before committing positions and compacting rejected geometry.
void ApplyWrappingPositions(std::vector<TextRun>& runs, const std::vector<WrappingGlyph>& flat,
                            const TextLayoutParams& params, const std::vector<double>& shifts,
                            const WrappedLineOffsets& lineOffsets, bool wrapped,
                            std::vector<std::vector<size_t>>* glyphLines) {
  const auto finite = wrapped ? FiniteWrappingGroups(runs, flat, params, shifts, lineOffsets)
                              : std::vector<bool>(shifts.size(), true);
  for (const auto& item : flat) {
    if (finite[item.anchorGroup]) {
      PlaceWrappedGlyph(runs[item.run].glyphs[item.glyph], item, params,
                        wrapped ? shifts[item.anchorGroup] : 0.0, lineOffsets);
    }
  }
  if (wrapped) {
    if (glyphLines) {
      *glyphLines = BuildWrappedGlyphLines(runs, flat, finite);
    }
    DiscardNonfiniteWrappingGroups(runs, flat, finite);
  }
}

struct FirstWrapBreak {
  size_t spanIndex = 0;
  size_t byteOffset = 0;
};

bool IsEarlierWrapBreak(const std::optional<FirstWrapBreak>& current, size_t spanIndex,
                        size_t byteOffset) {
  return !current || spanIndex < current->spanIndex ||
         (spanIndex == current->spanIndex && byteOffset < current->byteOffset);
}

/// The index in \p flat, which must not be empty, of the first item after the first line. Text
/// before a path, on it and after it is on one line, so only a line break ends the first line.
size_t FirstLineEnd(const std::vector<WrappingGlyph>& flat) {
  const auto end = std::adjacent_find(
      flat.begin(), flat.end(), [](const WrappingGlyph& item, const WrappingGlyph& next) {
        return item.isBreak() || (item.block == next.block && item.line != next.line);
      });
  return end == flat.end() ? flat.size() : static_cast<size_t>(end - flat.begin()) + 1;
}

/// Records where the second line starts in logical order, if there is one.
void RecordFirstWrapBreak(const std::vector<TextRun>& runs, const std::vector<WrappingGlyph>& flat,
                          std::optional<FirstWrapBreak>* firstWrapBreak) {
  if (firstWrapBreak == nullptr || flat.empty()) {
    return;
  }
  const size_t begin = FirstLineEnd(flat);
  std::optional<FirstWrapBreak> earliest;
  for (size_t index = begin; index < flat.size() && flat[index].line == flat[begin].line; ++index) {
    const auto& item = flat[index];
    const size_t cluster = GetPositioningCluster(runs[item.run].glyphs[item.glyph]);
    if (IsEarlierWrapBreak(earliest, item.run, cluster)) {
      earliest = FirstWrapBreak{.spanIndex = item.run, .byteOffset = cluster};
    }
  }
  if (earliest) {
    *firstWrapBreak = *earliest;
  }
}

bool applyInlineSizeWrapWithFirstBreak(
    std::vector<TextRun>& runs, const components::ComputedTextComponent& text,
    const TextLayoutParams& params, double measurePx, double lineHeightPx,
    TextBackend::VariationWork& variationWork, const TextBackend* backend,
    std::span<const ChunkBoundary> chunks, std::span<const InlineDisplacement> displacements,
    AnchorExclusions* exclusions, std::vector<std::vector<size_t>>* glyphLines,
    std::optional<FirstWrapBreak>* firstWrapBreak,
    const std::function<double(std::span<const size_t>)>& resolveFirstLineHeight = {},
    const std::function<double(size_t)>& resolveSpanLineHeight = {}) {
  const SoftWrapOpportunities softWraps =
      measurePx > 0.0 ? SoftWrapOpportunities(text) : SoftWrapOpportunities();
  auto flat = CollectWrappingGlyphs(runs, text, softWraps, isVertical(params.writingMode), backend,
                                    chunks, variationWork);
  if (flat.empty()) {
    return false;
  }
  ResolveWrappingOrigins(flat, displacements);
  const double indent = TextAreaIndent(params);
  const size_t numLines = AssignWrappingLines(flat, measurePx, indent);
  RecordFirstWrapBreak(runs, flat, firstWrapBreak);
  const bool hasControls = std::any_of(flat.begin(), flat.end(), [](const WrappingGlyph& item) {
    return item.isBreak() || item.codepoint == '\t';
  });
  const bool wrapped = HasWrappingLines(flat);
  const auto excluded = ExcludedWrappingItems(flat, numLines, measurePx);
  if (!wrapped) {
    RecordAnchorExclusions(runs, text, flat, excluded, exclusions);
  }
  if (!wrapped && !hasControls && indent == 0.0) {
    return false;
  }
  const auto shifts = WrappingAnchorShifts(flat, excluded, indent);
  const WrappedLineOffsets lineOffsets =
      wrapped ? BuildWrappedLineOffsets(flat, numLines, runs.size(), lineHeightPx,
                                        resolveFirstLineHeight, resolveSpanLineHeight)
              : BuildUniformLineOffsets(lineHeightPx);
  ApplyWrappingPositions(runs, flat, params, shifts, lineOffsets, wrapped, glyphLines);
  return wrapped;
}

bool applyInlineSizeWrap(std::vector<TextRun>& runs, const components::ComputedTextComponent& text,
                         const TextLayoutParams& params, double measurePx, double lineHeightPx,
                         TextBackend::VariationWork& variationWork, const TextBackend* backend,
                         std::span<const ChunkBoundary> chunks,
                         std::span<const InlineDisplacement> displacements,
                         AnchorExclusions* exclusions,
                         std::vector<std::vector<size_t>>* glyphLines) {
  return applyInlineSizeWrapWithFirstBreak(runs, text, params, measurePx, lineHeightPx,
                                           variationWork, backend, chunks, displacements,
                                           exclusions, glyphLines, nullptr);
}

}  // namespace text_engine_detail

using namespace text_engine_detail;  // NOLINT(google-build-using-namespace)

namespace {

constexpr std::size_t kMaximumBitmapGlyphDecodeOutcomes = 64 * 1024;

struct BitmapGlyphDecodeKey {
  std::uint32_t font = 0;
  int glyphIndex = 0;
  std::uint32_t requestedScale = 0;

  bool operator==(const BitmapGlyphDecodeKey&) const = default;
};

struct BitmapGlyphDecodeKeyHash {
  std::size_t operator()(const BitmapGlyphDecodeKey& key) const {
    std::size_t result = key.font;
    result = result * 31u + static_cast<std::uint32_t>(key.glyphIndex);
    return result * 31u + key.requestedScale;
  }
};

struct BitmapGlyphDecodeOutcome {
  TextBackend::BitmapGlyphMetrics metrics;
  TextEngine::BitmapGlyphDecodeResult result = TextEngine::BitmapGlyphDecodeResult::Unavailable;
};

struct BitmapGlyphDecodeOutcomes {
  std::unordered_map<BitmapGlyphDecodeKey, BitmapGlyphDecodeOutcome, BitmapGlyphDecodeKeyHash>
      entries;
  /// Keys in insertion order. A full cache replaces the oldest key, so that no new strike needs a
  /// scan of all entries. The geometry of an evicted result is conservative again.
  std::vector<BitmapGlyphDecodeKey> order;
  std::size_t next = 0;
  std::uint64_t revision = 0;
};

BitmapGlyphDecodeKey BitmapDecodeKey(const TextBackend::BitmapGlyphMetrics& metrics) {
  return BitmapGlyphDecodeKey{
      .font = static_cast<std::uint32_t>(metrics.font.entity()),
      .glyphIndex = metrics.glyphIndex,
      .requestedScale = std::bit_cast<std::uint32_t>(metrics.requestedScale),
  };
}

#ifdef DONNER_TEXT_ENABLED
/// Text-local extent of an SVG glyph's ink, from design-unit bounds with the baseline at zero.
Box2d OpenTypeSvgGlyphExtent(const OpenTypeSvgGlyphResolution& svg, const Box2d& designBounds,
                             const TextGlyph& glyph, float pixelEmSize) {
  const Transform2d localFromGlyph =
      Transform2d::Scale(static_cast<double>(pixelEmSize) / svg.unitsPerEm) *
      Transform2d::Scale(glyph.stretchScaleX, glyph.stretchScaleY) *
      Transform2d::Rotate(glyph.rotateDegrees * MathConstants<double>::kPi / 180.0) *
      Transform2d::Translate(glyph.xPosition, glyph.yPosition);
  return localFromGlyph.transformBox(designBounds);
}
#endif

/// What is known about a glyph without decoding its color layers. By default, it is a plain glyph.
struct ColrGlyphBounds {
  bool replacesOutline = false;      ///< Whether the glyph certainly has color layers.
  bool paintsUnread = false;         ///< Whether it has a color record, but its paints are unknown.
  std::optional<Box2d> layerBounds;  ///< Box around the color layers that it has or can have.
};

struct TextGeometryWork {
#ifdef DONNER_TEXT_ENABLED
  /// Chooses SVG glyph documents under the same per-text-root caps the renderers apply.
  OpenTypeSvgGlyphSelector svgGlyphs;
#endif
  std::size_t stretchedBytes = 0;
  /// Temporary decoded storage left for every span of one text root. Public geometry queries can
  /// precede the first render, so the caps of the renderers do not cover them.
  std::size_t bitmapBytesLeft = components::GeometryPreparationResourceBudget::kMaximumBytes;
  /// Distinct bitmap checks left for every span of one text root.
  std::size_t bitmapChecksLeft = 4096;
  /// COLR layer outlines left to decode for every span of one text root.
  std::size_t colrLayerDecodesLeft = 4096;
  std::size_t colrWorkLeft = 1u << 20;
  /// COLR paints left to read for every span of one text root.
  std::size_t colrPaintsLeft = 1u << 15;
  bool colrBudgetExhausted = false;
#ifdef DONNER_TEXT_ENABLED
  /// Glyphs whose paints were read, also if they were refused, and glyphs that were looked up after
  /// the budget had ended, by font and glyph index.
  std::map<std::pair<Entity, int>, ColrGlyphBounds> colrGlyphBounds;
#endif
};

/// An sbix strike and a scalable outline can occupy different parts of the same glyph cell.
/// Prove which representation is available once, before exposing ink or outline geometry.
/// A refused reservation is not evidence about the font; leave both extents eligible.
std::optional<TextEngine::BitmapGlyphDecodeResult> ResolveBitmapGeometry(
    TextEngine& engine, Registry& registry, FontManager& fonts,
    const TextBackend::BitmapGlyphMetrics& metrics, TextGeometryWork& work) {
  using Result = TextEngine::BitmapGlyphDecodeResult;
  if (const auto known = engine.bitmapGlyphDecodeResult(metrics)) {
    return known;
  }
  if (!metrics.font || !fonts.isTrustedFont(metrics.font) ||
      !fonts.sfntTable(metrics.font, "sbix")) {
    return std::nullopt;
  }
  if (metrics.rgbaBytes == 0 || metrics.rgbaBytes > work.bitmapBytesLeft / 2 ||
      work.bitmapChecksLeft == 0) {
    return std::nullopt;
  }

  const std::size_t charge = 2 * metrics.rgbaBytes;
  const auto family = TextPathResourceFamily(registry);
  constexpr auto kDecodedImage = components::DocumentResourceFamilyBudget::Kind::DecodedImage;
  if (!family->tryReserve(kDecodedImage, charge)) {
    return std::nullopt;
  }
  work.bitmapBytesLeft -= charge;
  --work.bitmapChecksLeft;
  const bool decoded = engine
                           .bitmapGlyph(metrics.font, metrics.glyphIndex, metrics.requestedScale,
                                        metrics, metrics.rgbaBytes)
                           .has_value();
  family->release(kDecodedImage, charge);
  const Result result = decoded ? Result::Decoded : Result::Unavailable;
  engine.recordBitmapGlyphDecodeResult(metrics, result);
  return result;
}

std::optional<Box2d> BitmapGlyphExtent(
    const TextGlyph& glyph, const std::optional<TextBackend::BitmapGlyphMetrics>& bitmap) {
  if (!bitmap || bitmap->width <= 0 || bitmap->height <= 0) {
    return std::nullopt;
  }
  const Transform2d localFromBitmap = computeLocalFromBitmapGlyph(glyph, *bitmap);
  return localFromBitmap.transformBox(Box2d::FromXYWH(0, 0, bitmap->width, bitmap->height));
}

/// The silhouette of a bitmap strike in bitmap space, decoded at most once per \p budget. Empty if
/// the strike has no ink or cannot be decoded, and std::nullopt if it does not fit the budget or
/// the limits of the document family.
const std::optional<Path>& BitmapStrikeSilhouette(const TextEngine& engine, Registry& registry,
                                                  const TextBackend::BitmapGlyphMetrics& metrics,
                                                  BitmapSilhouetteBudget& budget) {
  static const std::optional<Path> kNoInk = Path();
  static const std::optional<Path> kRefused;
  const BitmapSilhouetteBudget::StrikeKey key(static_cast<std::uint32_t>(metrics.font.entity()),
                                              metrics.glyphIndex,
                                              std::bit_cast<std::uint32_t>(metrics.requestedScale));
  if (const auto known = budget.silhouettes.find(key); known != budget.silhouettes.end()) {
    return known->second;
  }
  if (metrics.rgbaBytes == 0) {
    return kNoInk;
  }
  if (metrics.rgbaBytes > budget.decodedBytesLeft / 2 || budget.decodesLeft == 0) {
    return kRefused;
  }

  const std::size_t charge = 2 * metrics.rgbaBytes;
  const auto family = TextPathResourceFamily(registry);
  constexpr auto kDecodedImage = components::DocumentResourceFamilyBudget::Kind::DecodedImage;
  if (!family->tryReserve(kDecodedImage, charge)) {
    return kRefused;
  }
  if (!family->tryReserveClipBitmapDecode(charge)) {
    family->release(kDecodedImage, charge);
    return kRefused;
  }
  budget.decodedBytesLeft -= charge;
  --budget.decodesLeft;
  std::optional<Path> silhouette = Path();
  if (const auto bitmap = engine.bitmapGlyph(metrics.font, metrics.glyphIndex,
                                             metrics.requestedScale, metrics, metrics.rgbaBytes)) {
    silhouette = TraceBitmapGlyphSilhouette(
        *bitmap, std::min(BitmapSilhouetteBudget::kMaximumPointsPerGlyph, budget.pointsLeft));
  }
  family->release(kDecodedImage, charge);
  return budget.silhouettes.emplace(key, std::move(silhouette)).first->second;
}

/// The silhouette of a glyph's bitmap where the renderers draw it, or an empty path if the glyph
/// has no bitmap with ink or \p budget refuses it. The budget counts the refusal.
Path PlacedBitmapSilhouette(const TextEngine& engine, Registry& registry, const TextRun& run,
                            const TextGlyph& glyph, BitmapSilhouetteBudget& budget) {
  const FontHandle font = GlyphFont(run, glyph);
  if (!font) {
    return Path();
  }
  const float scale = engine.scaleForPixelHeight(font, run.usedFontSizePx) * glyph.fontSizeScale;
  const auto metrics = engine.bitmapGlyphMetrics(font, glyph.glyphIndex, scale);
  if (!metrics || engine.bitmapGlyphDecodeResult(*metrics) ==
                      TextEngine::BitmapGlyphDecodeResult::Unavailable) {
    return Path();
  }
  const std::optional<Path>& silhouette =
      BitmapStrikeSilhouette(engine, registry, *metrics, budget);
  if (!silhouette || silhouette->points().size() > budget.pointsLeft) {
    ++budget.refusals;
    return Path();
  }
  budget.pointsLeft -= silhouette->points().size();
  return transformPath(*silhouette, computeLocalFromBitmapGlyph(glyph, *metrics));
}

struct ApiCharacterIndexMappings {
  std::vector<size_t> byteToFirstUnit;
  std::vector<size_t> firstUnitByUnit;
  size_t leadingInheritedUnits = 0;
};

/// Associate UTF-16 units with the first unit of their shaped typographic character.
ApiCharacterIndexMappings BuildApiCharacterIndexMappings(std::string_view text,
                                                         std::span<const TextGlyph> glyphs) {
  std::vector<uint8_t> shapedClusterStarts(text.size(), 0);
  for (const auto& glyph : glyphs) {
    if (glyph.cluster < text.size()) {
      shapedClusterStarts[glyph.cluster] = 1;
    }
  }
  ApiCharacterIndexMappings result;
  result.byteToFirstUnit.resize(text.size());
  result.firstUnitByUnit.reserve(text.size());
  size_t firstUnit = 0;
  bool seenClusterStart = false;
  size_t position = 0;
  while (position < text.size()) {
    const size_t start = position;
    const uint32_t codepoint = decodeUtf8(text, position);
    if (BidiParagraph::IsControl(codepoint)) {
      continue;
    }
    const bool startsCluster =
        std::find(shapedClusterStarts.begin() + start, shapedClusterStarts.begin() + position, 1) !=
        shapedClusterStarts.begin() + position;
    if (startsCluster && !IsNonSpacingCodepoint(codepoint)) {
      seenClusterStart = true;
      firstUnit = result.firstUnitByUnit.size();
    }
    for (size_t byte = start; byte < position; ++byte) {
      result.byteToFirstUnit[byte] = firstUnit;
    }
    const size_t units = codepoint >= 0x10000 ? 2 : 1;
    for (size_t unit = 0; unit < units; ++unit) {
      result.firstUnitByUnit.push_back(firstUnit);
    }
    if (!seenClusterStart) {
      result.leadingInheritedUnits = result.firstUnitByUnit.size();
    }
  }
  return result;
}

void ExpandApiCharacterGeometryAliases(components::ComputedTextGeometryComponent& cache,
                                       size_t baseIndex, const ApiCharacterIndexMappings& mappings,
                                       std::optional<size_t> inheritedClusterUnit) {
  for (size_t unit = 0; unit < mappings.firstUnitByUnit.size(); ++unit) {
    if (inheritedClusterUnit && unit < mappings.leadingInheritedUnits) {
      const Entity sourceEntity = cache.characters[baseIndex + unit].sourceEntity;
      cache.characters[baseIndex + unit] = cache.characters[*inheritedClusterUnit];
      cache.characters[baseIndex + unit].sourceEntity = sourceEntity;
      cache.characters[baseIndex + unit].advance = 0.0;
      continue;
    }
    const size_t firstUnit = mappings.firstUnitByUnit[unit];
    if (unit != firstUnit) {
      cache.characters[baseIndex + unit] = cache.characters[baseIndex + firstUnit];
      // INVARIANT: The UTF-16 units of a character share its glyph cell, but only the first one has
      // the advance, or the length of a substring counts it twice.
      cache.characters[baseIndex + unit].advance = 0.0;
    }
  }
}

void addBox(Box2d& accum, bool& initialized, const Box2d& box) {
  if (box.isEmpty()) {
    return;
  }

  if (!initialized) {
    accum = box;
    initialized = true;
  } else {
    accum.addBox(box);
  }
}

void AddTextObjectBounds(components::ComputedTextGeometryComponent& cache, Entity sourceEntity,
                         const Box2d& bounds) {
  if (bounds.isEmpty()) {
    return;
  }
  auto [stored, inserted] = cache.objectBoundsByEntity.try_emplace(sourceEntity, bounds);
  if (!inserted) {
    stored->second.addBox(bounds);
  }
}

void BuildTextObjectBoundsIndex(Registry& registry, Entity textRootEntity,
                                components::ComputedTextGeometryComponent& cache) {
  if (cache.objectBoundsByEntity.empty()) {
    return;
  }

  std::vector<Entity> subtreeEntities{textRootEntity};
  for (size_t index = 0; index < subtreeEntities.size(); ++index) {
    const auto* tree = registry.try_get<donner::components::TreeComponent>(subtreeEntities[index]);
    if (!tree) {
      continue;
    }
    for (Entity child = tree->firstChild(); child != entt::null;
         child = registry.get<donner::components::TreeComponent>(child).nextSibling()) {
      subtreeEntities.push_back(child);
    }
  }

  // INVARIANT: Visit children before their parent, so that the parent propagates complete bounds.
  for (auto it = subtreeEntities.rbegin(); it != subtreeEntities.rend(); ++it) {
    if (*it == textRootEntity) {
      continue;
    }
    const auto bounds = cache.objectBoundsByEntity.find(*it);
    if (bounds == cache.objectBoundsByEntity.end()) {
      continue;
    }
    const Box2d childBounds = bounds->second;
    const Entity parent = registry.get<donner::components::TreeComponent>(*it).parent();
    AddTextObjectBounds(cache, parent, childBounds);
  }
}

/// Fills \ref components::ComputedTextGeometryComponent::firstRunByEntity for all elements of a
/// text.
void BuildFirstRunIndex(const Registry& registry, Entity textRootEntity,
                        components::ComputedTextGeometryComponent& cache) {
  cache.firstRunByEntity.clear();
  for (std::size_t run = 0; run < cache.sourceEntityByRun.size(); ++run) {
    // INVARIANT: If an element has an entry, all elements around it have one too. So this visits
    // each element once.
    for (Entity entity = cache.sourceEntityByRun[run];
         entity != entt::null && cache.firstRunByEntity.try_emplace(entity, run).second &&
         entity != textRootEntity;) {
      const auto* tree = registry.try_get<donner::components::TreeComponent>(entity);
      entity = tree != nullptr ? tree->parent() : Entity(entt::null);
    }
  }
}

std::vector<const components::ComputedTextGeometryComponent::CharacterGeometry*> filteredCharacters(
    Registry& registry, EntityHandle handle,
    const components::ComputedTextGeometryComponent& cache) {
  std::vector<const components::ComputedTextGeometryComponent::CharacterGeometry*> result;
  for (const auto& character : cache.characters) {
    if (character.rendered && isDescendantOf(registry, character.sourceEntity, handle.entity())) {
      result.push_back(&character);
    }
  }
  return result;
}

/// The font manager state a prepared result is checked against.
struct FontResolutionState {
  uint64_t revision = 0;                         ///< Current font resource revision.
  uint64_t familySelectionRevision = 0;          ///< Revision of the last family selection change.
  uint64_t hostFontKey = 0;                      ///< Identity of the lent host fonts, if any.
  std::span<const FontFaceDependency> resolved;  ///< Current provider dependencies.
};

template <typename Geometry>
bool FontDependenciesChanged(Geometry& geometry, const FontResolutionState& state) {
  // INVARIANT: Geometry prepared under other lent fonts, or none, may name faces that this document
  // does not see now.
  if (geometry.hostFontKey != state.hostFontKey) {
    geometry.hostFontKey = state.hostFontKey;
    geometry.fontResourceRevision = state.revision;
    return true;
  }
  if (geometry.fontResourceRevision == state.revision) {
    return false;
  }
  // INVARIANT: Compare the selection revision too. A family selection can move a lookup to another
  // face without recording any dependency.
  const bool preparedBeforeSelectionChange =
      geometry.fontResourceRevision < state.familySelectionRevision;
  geometry.fontResourceRevision = state.revision;
  if (preparedBeforeSelectionChange) {
    return true;
  }
  const std::span<const FontFaceDependency> resolved = state.resolved;
  for (const auto& dependency : geometry.fontDependencies) {
    const auto current = std::find_if(resolved.begin(), resolved.end(), [&](const auto& face) {
      return face.family == dependency.family && face.request == dependency.request;
    });
    if (current == resolved.end() ||
        (current->state == FontFaceLoadState::Loaded &&
         (dependency.state != FontFaceLoadState::Loaded ||
          dependency.availability.contentId != current->availability.contentId ||
          dependency.availability.contentGeneration != current->availability.contentGeneration))) {
      return true;
    }
  }
  return false;
}

/// Appends each holder of @p Component whose prepared result is stale under @p state.
template <typename Component>
void AppendStaleFontResults(Registry& registry, const FontResolutionState& state,
                            std::vector<Entity>& stale) {
  for (auto view = registry.view<Component>(); const Entity entity : view) {
    if (FontDependenciesChanged(view.template get<Component>(entity), state)) {
      stale.push_back(entity);
    }
  }
}

/// Marks each stale holder of @p Component dirty with @p flags and appends it to @p changed.
template <typename Component>
void MarkStaleFontResults(Registry& registry, const FontResolutionState& state, uint16_t flags,
                          std::vector<Entity>& changed) {
  const size_t first = changed.size();
  AppendStaleFontResults<Component>(registry, state, changed);
  for (size_t i = first; i < changed.size(); ++i) {
    registry.get_or_emplace<components::DirtyFlagsComponent>(changed[i]).mark(flags);
  }
}

/// The computed shapes whose font-relative lengths may have changed. A `ch` length measured
/// without a provider face records no dependency, so after a family selection change every
/// computed shape may have measured the face the change replaced.
std::vector<Entity> StaleFontMetricShapes(Registry& registry, const FontResolutionState& state,
                                          bool familySelectionChanged) {
  std::vector<Entity> shapes;
  AppendStaleFontResults<components::FontMetricDependenciesComponent>(registry, state, shapes);
  if (familySelectionChanged) {
    for (const Entity entity : registry.view<components::ComputedPathComponent>(
             entt::exclude<components::FontMetricDependenciesComponent>)) {
      shapes.push_back(entity);
    }
    for (const Entity entity : registry.view<components::ComputedLocalTransformComponent>(
             entt::exclude<components::FontMetricDependenciesComponent>)) {
      shapes.push_back(entity);
    }
    for (const Entity entity : registry.view<components::ComputedSizedElementComponent>(
             entt::exclude<components::FontMetricDependenciesComponent>)) {
      shapes.push_back(entity);
    }
  }
  return shapes;
}

}  // namespace

TextEngine::TextEngine(FontManager& fontManager, Registry& registry)
    : TextEngine(fontManager, registry, nullptr) {
#ifdef DONNER_TEXT_FULL
  backend_ = std::make_unique<TextBackendFull>(fontManager_, registry_);
#else
  backend_ = std::make_unique<TextBackendSimple>(fontManager_, registry_);
#endif
}

TextEngine::TextEngine(FontManager& fontManager, Registry& registry,
                       std::unique_ptr<TextBackend> backend)
    : fontManager_(fontManager),
      registry_(registry),
      backend_(std::move(backend)),
      observedFontResourceRevision_(fontManager.fontResourceRevision()),
      pseudoFontCache_(std::make_unique<text_engine_detail::PseudoFontCache>()) {}

TextEngine::~TextEngine() {
  *alive_ = false;
}

void TextEngine::syncPseudoFontCache() const {
  if (pseudoFontCache_) {
    pseudoFontCache_->syncFontRevision(fontManager_);
  }
}

void TextEngine::installFontMetricsProvider(Registry& registry, TextEngine& engine) {
  if (engine.pseudoFontCache_) {
    engine.pseudoFontCache_->clearMetrics();
  }
  if (!registry.ctx().contains<FontMetricsProvider>()) {
    // INVARIANT: Discard layout computed without fonts, which can hold sizes in font units from
    // fallback metrics.
    components::LayoutSystem::discardComputedLayout(registry);
    // INVARIANT: A document can render without a provider first, so its next draw must prepare
    // layout again.
    if (auto* renderState = registry.ctx().find<components::RenderTreeState>();
        renderState && renderState->hasBeenBuilt) {
      renderState->requestFullStyleRecompute();
    }
  }
  registry.ctx().insert_or_assign<FontMetricsProvider>(FontMetricsProvider{
      [&engine, alive = engine.alive_](Registry&, Entity entity, const Box2d& viewBox) {
        return *alive
                   ? engine.resolveEntityFontMetrics(entity, viewBox, /*recordDependencies=*/true)
                   : FontMetrics();
      },
      [&engine, alive = engine.alive_](const Registry&, Entity entity, const Box2d& viewBox) {
        return *alive
                   ? engine.resolveEntityFontMetrics(entity, viewBox, /*recordDependencies=*/false)
                   : FontMetrics();
      },
      [&engine, alive = engine.alive_](const Registry&, Entity entity,
                                       const PropertyRegistry& properties, const Box2d& viewBox) {
        return *alive ? engine.resolveFontMetricsForProperties(entity, properties, viewBox)
                      : FontMetrics();
      }});
}

bool TextEngine::needsFontResourceRefresh() const {
  return fontManager_.fontResourceRevision() != observedFontResourceRevision_ ||
         fontManager_.hostFontKey() != observedHostFontKey_ || fontManager_.needsResourceRefresh();
}

std::vector<Entity> TextEngine::refreshFontResources() {
  {
    LockGuard lock(faceUnitsCacheMutex_);
    faceUnitsCache_.clear();
  }
  if (pseudoFontCache_) {
    pseudoFontCache_->clearFontCaches();
  }
  fontManager_.refreshPendingFonts();
  const auto resolved = fontManager_.faceDependencies();
  const FontResolutionState state{.revision = fontManager_.fontResourceRevision(),
                                  .familySelectionRevision = fontManager_.familySelectionRevision(),
                                  .hostFontKey = fontManager_.hostFontKey(),
                                  .resolved = resolved};

  std::vector<Entity> changedRoots;
  AppendStaleFontResults<components::ComputedTextGeometryComponent>(registry_, state, changedRoots);
  for (const Entity root : changedRoots) {
    components::InvalidateTextLayout(EntityHandle(registry_, root));
  }
  for (const Entity shape : StaleFontMetricShapes(
           registry_, state, state.familySelectionRevision > observedFontResourceRevision_)) {
    registry_.remove<components::ComputedPathComponent>(shape);
    registry_.remove<components::ComputedLocalTransformComponent>(shape);
    registry_.remove<components::ComputedSizedElementComponent>(shape);
    registry_.get_or_emplace<components::DirtyFlagsComponent>(shape).mark(
        components::DirtyFlagsComponent::Shape | components::DirtyFlagsComponent::Transform |
        components::DirtyFlagsComponent::LayoutCascade |
        components::DirtyFlagsComponent::RenderInstance);
    changedRoots.push_back(shape);
  }
  MarkStaleFontResults<components::ComputedClipPathsComponent>(
      registry_, state,
      components::DirtyFlagsComponent::TextGeometry | components::DirtyFlagsComponent::Paint |
          components::DirtyFlagsComponent::RenderInstance,
      changedRoots);
  MarkStaleFontResults<components::FontPaintDependenciesComponent>(
      registry_, state,
      components::DirtyFlagsComponent::TextGeometry | components::DirtyFlagsComponent::Filter |
          components::DirtyFlagsComponent::RenderInstance,
      changedRoots);
  if (state.revision != observedFontResourceRevision_) {
    if (const auto* fsState = registry_.ctx().find<FontMetricFontSizeState>();
        fsState && fsState->present.load(std::memory_order_relaxed)) {
      if (auto* renderState = registry_.ctx().find<components::RenderTreeState>()) {
        renderState->requestFullStyleRecompute();
      }
    }
  }
  observedFontResourceRevision_ = state.revision;
  observedHostFontKey_ = state.hostFontKey;
  return changedRoots;
}

std::function<FontSourceVerdict(const css::FontFaceSource&)> TextEngine::fontSourceCheck(
    Registry& registry) {
  return [&registry](const css::FontFaceSource& source) {
    auto& fontManager = registry.ctx().contains<FontManager>()
                            ? registry.ctx().get<FontManager>()
                            : registry.ctx().emplace<FontManager>(registry);
    return fontManager.checkSource(source);
  };
}

namespace {

void InvalidateComputedTextRoots(Registry& registry) {
  const auto roots = registry.view<const components::ComputedTextComponent>();
  const std::vector<Entity> invalidated(roots.begin(), roots.end());
  for (const Entity root : invalidated) {
    const Entity owner = components::InvalidateTextLayout(EntityHandle(registry, root));
    if (owner != entt::null) {
      registry.remove<components::ComputedTextComponent>(owner);
    }
  }
}

}  // namespace

void TextEngine::ensureDocumentFontsPrepared(Registry& registry) {
  auto* resourceManager = registry.ctx().find<components::ResourceManagerContext>();
  if (!resourceManager) {
    return;
  }
  ParseWarningSink disabledSink = ParseWarningSink::Disabled();
  components::StyleSystem::synchronizeDocumentFontFaces(registry);
  if (!resourceManager->loadResourcesForFontQuery(disabledSink, fontSourceCheck(registry))) {
    return;
  }

  auto& fontManager = registry.ctx().contains<FontManager>()
                          ? registry.ctx().get<FontManager>()
                          : registry.ctx().emplace<FontManager>(registry);
  auto& engine = registry.ctx().contains<TextEngine>()
                     ? registry.ctx().get<TextEngine>()
                     : registry.ctx().emplace<TextEngine>(fontManager, registry);
  installFontMetricsProvider(registry, engine);
  if (const auto& order = resourceManager->layeredFontFaceOrder()) {
    if (fontManager.synchronizeLayeredResourceFaces(resourceManager->fontFaces(), *order)) {
      InvalidateComputedTextRoots(registry);
    }
  } else {
    for (const auto& face : resourceManager->fontFaces()) {
      fontManager.addFontFace(face);
    }
  }
  if (engine.needsFontResourceRefresh()) {
    std::ignore = engine.refreshFontResources();
  }
  if (components::StyleSystem::invalidateFontMetricStyles(registry)) {
    components::StyleSystem().computeAllStyles(
        registry, disabledSink, components::StyleSystem::FullRestyle::ComputeMissing);
  }
}

namespace {

void PrepareTextRootStyles(Registry& registry, Entity textRootEntity,
                           ParseWarningSink& outWarnings) {
  components::StyleSystem styleSystem;
  const EntityHandle textRootHandle(registry, textRootEntity);
  bool needsPseudoStyles = !textRootHandle.all_of<components::ComputedStyleComponent>() ||
                           !textRootHandle.all_of<components::ComputedTextComponent>();
  styleSystem.computeStyle(textRootHandle, outWarnings);
  donner::components::ForAllChildrenRecursive(textRootHandle, [&](EntityHandle child) {
    if (child.any_of<components::ElementTypeComponent, components::ShadowEntityComponent>()) {
      if (!child.all_of<components::ComputedStyleComponent>()) {
        needsPseudoStyles = true;
      }
      styleSystem.computeStyle(child, outWarnings);
    }
  });
  if (needsPseudoStyles) {
    styleSystem.computeTextPseudoStylesForEntity(registry, textRootEntity, outWarnings);
  }
}

}  // namespace

void TextEngine::prepareForElement(EntityHandle handle, ParseWarningSink& outWarnings) {
  UTILS_RELEASE_ASSERT(handle.registry() == &registry_);
  const Entity textRootEntity = findTextRootEntity(handle);
  if (textRootEntity == entt::null) {
    return;
  }

  auto* resourceManager = registry_.ctx().find<components::ResourceManagerContext>();
  if (!resourceManager) {
    return;
  }

  components::StyleSystem::synchronizeDocumentFontFaces(registry_);
  std::ignore = resourceManager->loadResourcesForFontQuery(outWarnings, fontSourceCheck(registry_));

  auto& fontManager = registry_.ctx().contains<FontManager>()
                          ? registry_.ctx().get<FontManager>()
                          : registry_.ctx().emplace<FontManager>(registry_);
  if (!registry_.ctx().contains<TextEngine>()) {
    auto& created = registry_.ctx().emplace<TextEngine>(fontManager, registry_);
    installFontMetricsProvider(registry_, created);
  } else {
    installFontMetricsProvider(registry_, *this);
  }
  if (const auto& order = resourceManager->layeredFontFaceOrder()) {
    if (fontManager.synchronizeLayeredResourceFaces(resourceManager->fontFaces(), *order)) {
      const auto roots = registry_.view<const components::ComputedTextComponent>();
      const std::vector<Entity> invalidated(roots.begin(), roots.end());
      for (Entity root : invalidated) {
        const Entity owner = components::InvalidateTextLayout(EntityHandle(registry_, root));
        if (owner != entt::null) {
          registry_.remove<components::ComputedTextComponent>(owner);
        }
      }
    }
  } else {
    addFontFaces(resourceManager->fontFaces());
  }

  const EntityHandle textRootHandle(registry_, textRootEntity);
  PrepareTextRootStyles(registry_, textRootEntity, outWarnings);

  components::TextSystem().instantiateComputedComponent(textRootHandle, outWarnings);
}

namespace {

std::optional<FirstWrapBreak> FindFirstWrappedLineBreak(
    Registry& registry, FontManager& fontManager, TextBackend& backend,
    const components::ComputedTextComponent& text, const TextLayoutParams& params,
    std::size_t variationWorkLimit, PseudoFontCache* engineCache = nullptr);

bool IsBidiControlCodepoint(char32_t cp) {
  return cp == 0x061C || (cp >= 0x200E && cp <= 0x200F) || (cp >= 0x202A && cp <= 0x202E) ||
         (cp >= 0x2066 && cp <= 0x2069);
}

size_t CountUtf8Codepoints(std::string_view text) {
  size_t count = 0;
  for (size_t offset = 0; offset < text.size();) {
    const auto [cp, length] = Utf8::NextCodepoint(text.substr(offset));
    offset += static_cast<size_t>(length);
    count += !IsBidiControlCodepoint(cp);
  }
  return count;
}

/// Moves the entries of \p left from \p cut on into the returned list. The longer part keeps the
/// storage, so only the shorter part is copied.
template <typename T, std::size_t N>
SmallVector<T, N> TakeListTail(SmallVector<T, N>& left, std::size_t cut) {
  cut = std::min(cut, left.size());
  if (cut == 0) {
    return std::move(left);
  }
  SmallVector<T, N> right;
  if (cut > left.size() / 2) {
    right.assign(left.begin() + static_cast<std::ptrdiff_t>(cut), left.end());
    left.resize(cut);
    return right;
  }
  right = std::move(left);
  left.assign(right.begin(), right.begin() + static_cast<std::ptrdiff_t>(cut));
  std::move(right.begin() + static_cast<std::ptrdiff_t>(cut), right.end(), right.begin());
  right.resize(right.size() - cut);
  return right;
}

/// The lists of a text span that have entries for each character.
struct CharacterLists {
  using TextSpan = components::ComputedTextComponent::TextSpan;

  /// Moves the entries of \p span from character \p cut on out of its lists.
  static CharacterLists TakeFrom(TextSpan& span, std::size_t cut) {
    return CharacterLists{
        .x = TakeListTail(span.xList, cut),
        .y = TakeListTail(span.yList, cut),
        .dx = TakeListTail(span.dxList, cut),
        .dy = TakeListTail(span.dyList, cut),
        .xOwners = TakeListTail(span.xListOwners, cut),
        .yOwners = TakeListTail(span.yListOwners, cut),
        .dxOwners = TakeListTail(span.dxListOwners, cut),
        .dyOwners = TakeListTail(span.dyListOwners, cut),
        .rotate = TakeListTail(span.rotateList, cut),
    };
  }

  /// Moves these lists into \p span.
  void moveTo(TextSpan& span) && {
    span.xList = std::move(x);
    span.yList = std::move(y);
    span.dxList = std::move(dx);
    span.dyList = std::move(dy);
    span.xListOwners = std::move(xOwners);
    span.yListOwners = std::move(yOwners);
    span.dxListOwners = std::move(dxOwners);
    span.dyListOwners = std::move(dyOwners);
    span.rotateList = std::move(rotate);
  }

  decltype(TextSpan::xList) x;
  decltype(TextSpan::yList) y;
  decltype(TextSpan::dxList) dx;
  decltype(TextSpan::dyList) dy;
  decltype(TextSpan::xListOwners) xOwners;
  decltype(TextSpan::yListOwners) yOwners;
  decltype(TextSpan::dxListOwners) dxOwners;
  decltype(TextSpan::dyListOwners) dyOwners;
  decltype(TextSpan::rotateList) rotate;
};

/// Splits \p original after \p splitCodepoints characters and returns the second part. The caller
/// divides the text itself.
components::ComputedTextComponent::TextSpan SplitSpanAfterCharacters(
    components::ComputedTextComponent::TextSpan& original, size_t splitCodepoints) {
  CharacterLists rest = CharacterLists::TakeFrom(original, splitCodepoints);
  if (rest.rotate.empty() && !original.rotateList.empty()) {
    // SPEC: SVG 2, section 11.2.1: the last `rotate` value applies to all remaining characters.
    rest.rotate.push_back(original.rotateList.back());
  }
  CharacterLists first = CharacterLists::TakeFrom(original, 0);
  auto right = original;
  std::move(first).moveTo(original);
  std::move(rest).moveTo(right);
  return right;
}

void SplitComputedTextSpanAtByte(const Registry& registry, components::ComputedTextComponent& text,
                                 size_t spanIndex, size_t splitOffsetInSlice) {
  auto& original = text.spans[spanIndex];
  const RcString savedText = original.text;
  const std::string_view slice(savedText.data() + original.start, original.end - original.start);
  if (splitOffsetInSlice == 0 || splitOffsetInSlice >= slice.size()) {
    return;
  }

  const size_t splitCodepoints = CountUtf8Codepoints(slice.substr(0, splitOffsetInSlice));
  auto right = SplitSpanAfterCharacters(original, splitCodepoints);

  original.text = RcString(slice.substr(0, splitOffsetInSlice));
  original.start = 0;
  original.end = original.text.size();

  right.text = RcString(slice.substr(splitOffsetInSlice));
  right.start = 0;
  right.end = right.text.size();

  const bool isTextPath = registry.all_of<components::TextPathComponent>(original.sourceEntity);
  right.startsNewChunk = !isTextPath && !right.xList.empty() &&
                         (right.xList.front().has_value() || right.yList.front().has_value());

  text.spans.insert(text.spans.begin() + static_cast<std::ptrdiff_t>(spanIndex + 1),
                    std::move(right));
  for (auto& [owner, range] : text.ownerSpanRanges) {
    (void)owner;
    if (range.begin > spanIndex) {
      ++range.begin;
    }
    if (range.end > spanIndex) {
      ++range.end;
    }
  }
}

std::size_t OpacityPropertyIndex() {
  static const std::size_t kIndex = []() {
    PropertyRegistry proto;
    std::size_t found = 0;
    const auto tuple = proto.allProperties();
    PropertyRegistry::forEachProperty<0, PropertyRegistry::numProperties()>([&](auto index) {
      if (static_cast<const void*>(&std::get<index.value>(tuple)) ==
          static_cast<const void*>(&proto.opacity)) {
        found = index.value;
      }
    });
    return found;
  }();
  return kIndex;
}

std::shared_ptr<const PropertyRegistry> AllocateRebuiltPseudoStyle(
    PropertyRegistry merged,
    const std::shared_ptr<components::RetainedStyleBytes>& retainedStyleBytes) {
  if (!retainedStyleBytes) {
    return std::make_shared<const PropertyRegistry>(std::move(merged));
  }
  const std::size_t bytes = sizeof(PropertyRegistry) + merged.complexPropertyBytes();
  if (!retainedStyleBytes->reserve(bytes)) {
    return nullptr;
  }
  auto* heapProps = new PropertyRegistry(std::move(merged));
  std::shared_ptr<components::RetainedStyleBytes> account = retainedStyleBytes;
  return std::shared_ptr<const PropertyRegistry>(heapProps,
                                                 [account, bytes](const PropertyRegistry* ptr) {
                                                   delete ptr;
                                                   if (account) {
                                                     account->release(bytes);
                                                   }
                                                 });
}

void ResetAllPseudoStyleFields(components::ComputedTextComponent::TextSpan& target) {
  target.pseudoStyle.reset();
  target.fontFamilies.reset();
  target.firstLineOverrideMask.reset();
  target.firstLetterOverrideMask.reset();
  target.pseudoOpacity.reset();
  target.pseudoLineHeightPx.reset();
  target.firstLetterSetsLineHeight = false;
  target.firstLineDecorationStyle = {};
  target.firstLetterDecorationStyle = {};
  target.pseudoOverridesFill = false;
  target.pseudoOverridesStroke = false;
  target.hasFirstLinePseudoStyle = false;
  target.hasFirstLetterPseudoStyle = false;
}

PropertyRegistry MergeFirstLetterProperties(
    const PropertyRegistry& baseProps, const PropertyRegistry& firstLetterProps,
    const components::ComputedTextComponent::TextSpan::PseudoPropertyMask& mask,
    bool& overridesFill, bool& overridesStroke) {
  PropertyRegistry merged = baseProps;
  const auto srcTuple = firstLetterProps.allProperties();
  auto dstTuple = merged.allPropertiesMutable();
  PropertyRegistry::forEachProperty<0, PropertyRegistry::numProperties()>([&](auto index) {
    if (!mask.test(index.value)) {
      return;
    }
    const auto& src = std::get<index.value>(srcTuple);
    std::get<index.value>(dstTuple) = src;
    using PropType = std::decay_t<decltype(src)>;
    if constexpr (std::is_same_v<PropType, decltype(firstLetterProps.fill)>) {
      if (&src == &firstLetterProps.fill) {
        overridesFill = true;
      } else if (&src == &firstLetterProps.stroke) {
        overridesStroke = true;
      }
    }
  });
  return merged;
}

std::size_t DasharrayStorageBytes(const StrokeDasharray* dashes) {
  if (dashes == nullptr) {
    return 0;
  }
  const std::size_t maxItems = std::numeric_limits<std::size_t>::max() / sizeof(Lengthd);
  return dashes->size() > maxItems ? std::numeric_limits<std::size_t>::max()
                                   : dashes->size() * sizeof(Lengthd);
}

std::size_t FontFamilyMinBytes(const SmallVector<RcString, 1>* families) {
  if (families == nullptr) {
    return 0;
  }
  const std::size_t maxItems = std::numeric_limits<std::size_t>::max() / sizeof(RcString);
  std::size_t bytes = sizeof(SmallVector<RcString, 1>);
  const std::size_t arrayBytes = families->size() > maxItems
                                     ? std::numeric_limits<std::size_t>::max()
                                     : families->size() * sizeof(RcString);
  bytes = SaturatingAddSize(bytes, arrayBytes);
  for (const RcString& family : *families) {
    bytes = SaturatingAddSize(bytes, family.size());
  }
  return bytes;
}

/// Conservative lower bound on the deep copy performed by MergeFirstLetterProperties before
/// cloning \p baseProps, including complex properties such as mask-image gradient stops plus any
/// masked stroke-dasharray or font-family storage copied from \p firstLetterProps.
std::size_t MinimumMergedFirstLetterBytes(
    const PropertyRegistry& baseProps, const PropertyRegistry& firstLetterProps,
    const components::ComputedTextComponent::TextSpan::PseudoPropertyMask& mask) {
  std::size_t bytes = SaturatingAddSize(sizeof(PropertyRegistry), baseProps.complexPropertyBytes());
  const std::size_t dashIdx = StrokeDasharrayPropertyIndex();
  if (mask.test(dashIdx)) {
    bytes = SaturatingAddSize(
        bytes, DasharrayStorageBytes(firstLetterProps.strokeDasharray.getStoredValue()));
  }
  const std::size_t familyIdx = FontFamilyPropertyIndex();
  if (mask.test(familyIdx)) {
    bytes =
        SaturatingAddSize(bytes, FontFamilyMinBytes(firstLetterProps.fontFamily.getStoredValue()));
  }
  return bytes;
}

struct WrappedFirstLetterCache {
  struct Key {
    const PropertyRegistry* baseProps = nullptr;
    components::ComputedTextComponent::TextSpan::PseudoPropertyMask mask;
    bool operator==(const Key&) const = default;
  };

  struct KeyHash {
    std::size_t operator()(const Key& key) const noexcept {
      std::size_t h = std::hash<const PropertyRegistry*>()(key.baseProps);
      h ^= std::hash<components::ComputedTextComponent::TextSpan::PseudoPropertyMask>()(key.mask) +
           0x9e3779b9u + (h << 6) + (h >> 2);
      return h;
    }
  };

  struct Entry {
    std::shared_ptr<const PropertyRegistry> style;
    bool overridesFill = false;
    bool overridesStroke = false;
  };

  std::unordered_map<Key, Entry, KeyHash> entries;
  bool budgetRejected = false;
};

void ApplyRebuiltFirstLetterEntry(components::ComputedTextComponent::TextSpan& target,
                                  const PropertyRegistry& firstLetterProps,
                                  const WrappedFirstLetterCache::Entry& entry,
                                  bool hadFirstLetterDecoration) {
  target.pseudoStyle = entry.style;
  target.pseudoOverridesFill = entry.overridesFill;
  target.pseudoOverridesStroke = entry.overridesStroke;
  const bool overridesOpacity = target.firstLetterOverrideMask.test(OpacityPropertyIndex()) &&
                                firstLetterProps.opacity.isSpecified();
  target.pseudoOpacity = overridesOpacity
                             ? std::optional<double>(firstLetterProps.opacity.get().value())
                             : std::nullopt;
  if (hadFirstLetterDecoration) {
    target.firstLetterDecorationStyle = {target.pseudoStyle, target.firstLetterOverrideMask,
                                         entry.overridesFill, entry.overridesStroke};
  }
}

void ClearFirstLineMetadataFromSpan(components::ComputedTextComponent::TextSpan& target) {
  target.hasFirstLinePseudoStyle = false;
  target.firstLineOverrideMask.reset();
  target.firstLineDecorationStyle = {};
  target.pseudoLineHeightPx.reset();
  target.fontFamilies.reset();
}

bool TryApplyCachedWrappedFirstLetter(
    const components::ComputedTextPseudoStylesComponent& pseudoStyles,
    const std::shared_ptr<const components::ComputedStyle>& baseStyle,
    components::ComputedTextComponent::TextSpan& target, bool hadFirstLetterDecoration,
    WrappedFirstLetterCache& cache, PseudoFontCache* engineCache,
    std::optional<std::size_t>& outCachedRequiredBytes) {
  const PropertyRegistry& firstLetterProps = *pseudoStyles.firstLetter;
  const WrappedFirstLetterCache::Key key{&baseStyle->properties, target.firstLetterOverrideMask};
  if (const auto cached = cache.entries.find(key); cached != cache.entries.end()) {
    ApplyRebuiltFirstLetterEntry(target, firstLetterProps, cached->second,
                                 hadFirstLetterDecoration);
    return true;
  }
  if (engineCache == nullptr) {
    return false;
  }
  const auto shared = engineCache->findWrappedFirstLetter(baseStyle, pseudoStyles.firstLetter,
                                                          pseudoStyles.retainedStyleBytes,
                                                          target.firstLetterOverrideMask);
  if (!shared) {
    return false;
  }
  if (shared->style) {
    const WrappedFirstLetterCache::Entry entry{shared->style, shared->overridesFill,
                                               shared->overridesStroke};
    cache.entries.emplace(key, entry);
    ApplyRebuiltFirstLetterEntry(target, firstLetterProps, entry, hadFirstLetterDecoration);
    return true;
  }
  outCachedRequiredBytes = shared->requiredBytes;
  return false;
}

void StoreWrappedFirstLetterRejection(
    const components::ComputedTextPseudoStylesComponent& pseudoStyles,
    const std::shared_ptr<const components::ComputedStyle>& baseStyle,
    components::ComputedTextComponent::TextSpan& target, WrappedFirstLetterCache& cache,
    PseudoFontCache* engineCache, std::size_t requiredBytes) {
  if (engineCache != nullptr) {
    engineCache->storeWrappedFirstLetter(
        baseStyle, pseudoStyles.firstLetter, pseudoStyles.retainedStyleBytes,
        target.firstLetterOverrideMask, nullptr, false, false, requiredBytes);
  }
  cache.budgetRejected = true;
  ResetAllPseudoStyleFields(target);
}

bool HasValidWrappedFirstLetterInputs(
    const components::ComputedTextPseudoStylesComponent* pseudoStyles,
    const ResolvedSpanStyle& base) {
  return pseudoStyles != nullptr && pseudoStyles->firstLetter != nullptr && base.style != nullptr &&
         base.style->style != nullptr;
}

void StoreWrappedFirstLetterSuccess(
    const components::ComputedTextPseudoStylesComponent& pseudoStyles,
    const std::shared_ptr<const components::ComputedStyle>& baseStyle,
    const components::ComputedTextComponent::TextSpan& target,
    const std::shared_ptr<const PropertyRegistry>& rebuilt, bool overridesFill,
    bool overridesStroke, std::size_t actualBytes, PseudoFontCache* engineCache) {
  if (engineCache != nullptr) {
    engineCache->storeWrappedFirstLetter(
        baseStyle, pseudoStyles.firstLetter, pseudoStyles.retainedStyleBytes,
        target.firstLetterOverrideMask, rebuilt, overridesFill, overridesStroke, actualBytes);
  }
}

void RebuildWrappedFirstLetterContinuation(Registry& registry, Entity textRootEntity,
                                           components::ComputedTextComponent::TextSpan& target,
                                           WrappedFirstLetterCache& cache,
                                           PseudoFontCache* engineCache) {
  const bool hadFirstLetterDecoration = target.firstLetterDecorationStyle.style != nullptr;
  ClearFirstLineMetadataFromSpan(target);
  if (cache.budgetRejected) {
    ResetAllPseudoStyleFields(target);
    return;
  }

  const auto* pseudoStyles =
      registry.try_get<components::ComputedTextPseudoStylesComponent>(textRootEntity);
  const ResolvedSpanStyle base = FindSpanStyle(registry, target.sourceEntity, nullptr);
  if (!HasValidWrappedFirstLetterInputs(pseudoStyles, base)) {
    ResetAllPseudoStyleFields(target);
    return;
  }

  const std::shared_ptr<const components::ComputedStyle>& baseStyle = base.style->style;
  std::optional<std::size_t> cachedRequiredBytes;
  if (TryApplyCachedWrappedFirstLetter(*pseudoStyles, baseStyle, target, hadFirstLetterDecoration,
                                       cache, engineCache, cachedRequiredBytes)) {
    return;
  }

  target.pseudoStyle.reset();
  target.firstLetterDecorationStyle = {};
  const PropertyRegistry& firstLetterProps = *pseudoStyles->firstLetter;
  const std::size_t minBytes =
      cachedRequiredBytes.has_value()
          ? *cachedRequiredBytes
          : MinimumMergedFirstLetterBytes(baseStyle->properties, firstLetterProps,
                                          target.firstLetterOverrideMask);
  if (pseudoStyles->retainedStyleBytes && !pseudoStyles->retainedStyleBytes->canReserve(minBytes)) {
    StoreWrappedFirstLetterRejection(*pseudoStyles, baseStyle, target, cache, engineCache,
                                     minBytes);
    return;
  }

  bool overridesFill = false;
  bool overridesStroke = false;
  PropertyRegistry merged =
      MergeFirstLetterProperties(baseStyle->properties, firstLetterProps,
                                 target.firstLetterOverrideMask, overridesFill, overridesStroke);
  const std::size_t actualBytes =
      SaturatingAddSize(sizeof(PropertyRegistry), merged.complexPropertyBytes());
  auto rebuilt = AllocateRebuiltPseudoStyle(std::move(merged), pseudoStyles->retainedStyleBytes);
  if (!rebuilt) {
    StoreWrappedFirstLetterRejection(*pseudoStyles, baseStyle, target, cache, engineCache,
                                     std::max(minBytes, actualBytes));
    return;
  }
  StoreWrappedFirstLetterSuccess(*pseudoStyles, baseStyle, target, rebuilt, overridesFill,
                                 overridesStroke, actualBytes, engineCache);
  const WrappedFirstLetterCache::Key key{&baseStyle->properties, target.firstLetterOverrideMask};
  const WrappedFirstLetterCache::Entry entry{std::move(rebuilt), overridesFill, overridesStroke};
  cache.entries.emplace(key, entry);
  ApplyRebuiltFirstLetterEntry(target, firstLetterProps, entry, hadFirstLetterDecoration);
}

bool ClearFirstLinePseudoStylesFrom(Registry& registry, Entity textRootEntity,
                                    components::ComputedTextComponent& text, size_t clearStartSpan,
                                    PseudoFontCache* engineCache) {
  WrappedFirstLetterCache cache;
  bool clearedAny = false;
  for (size_t i = clearStartSpan; i < text.spans.size(); ++i) {
    auto& target = text.spans[i];
    if (!target.hasFirstLinePseudoStyle) {
      continue;
    }
    if (!target.hasFirstLetterPseudoStyle) {
      ResetAllPseudoStyleFields(target);
    } else {
      RebuildWrappedFirstLetterContinuation(registry, textRootEntity, target, cache, engineCache);
    }
    clearedAny = true;
  }
  return clearedAny;
}

void DuplicateSplitEffectiveSpanStyle(
    std::vector<std::shared_ptr<const PropertyRegistry>>* effectiveSpanStyles,
    std::size_t splitIndex) {
  if (effectiveSpanStyles == nullptr || splitIndex >= effectiveSpanStyles->size()) {
    return;
  }
  const std::shared_ptr<const PropertyRegistry> splitStyle = (*effectiveSpanStyles)[splitIndex];
  effectiveSpanStyles->insert(
      effectiveSpanStyles->begin() + static_cast<std::ptrdiff_t>(splitIndex + 1), splitStyle);
}

void TrimWrappedFirstLinePseudoStyles(
    Registry& registry, Entity textRootEntity, FontManager& fontManager, TextBackend& backend,
    components::ComputedTextComponent& text, const TextLayoutParams& params,
    const TextStyleContext* styleContext, std::size_t variationWorkLimit,
    PseudoFontCache* engineCache = nullptr,
    std::vector<std::shared_ptr<const PropertyRegistry>>* effectiveSpanStyles = nullptr) {
  if (!text.needsWrappedFirstLineTrim) {
    return;
  }
  text.needsWrappedFirstLineTrim = false;
  if (!(params.inlineSizePx > 0.0)) {
    return;
  }
  const auto breakPoint = FindFirstWrappedLineBreak(registry, fontManager, backend, text, params,
                                                    variationWorkLimit, engineCache);
  if (!breakPoint.has_value() || breakPoint->spanIndex >= text.spans.size()) {
    return;
  }

  size_t clearStartSpan = breakPoint->spanIndex;
  const auto& span = text.spans[breakPoint->spanIndex];
  const size_t sliceSize = span.end - span.start;
  if (breakPoint->byteOffset > 0 && breakPoint->byteOffset < sliceSize) {
    SplitComputedTextSpanAtByte(registry, text, breakPoint->spanIndex, breakPoint->byteOffset);
    DuplicateSplitEffectiveSpanStyle(effectiveSpanStyles, breakPoint->spanIndex);
    clearStartSpan = breakPoint->spanIndex + 1;
  } else if (breakPoint->byteOffset >= sliceSize) {
    clearStartSpan = breakPoint->spanIndex + 1;
  }

  if (ClearFirstLinePseudoStylesFrom(registry, textRootEntity, text, clearStartSpan, engineCache)) {
    if (clearStartSpan < text.spans.size()) {
      text.spans[clearStartSpan].forceWrapBreakBefore = true;
    }
    ResolvePerSpanLayoutStyles(registry, textRootEntity, text, params.viewBox, params.fontMetrics,
                               styleContext, engineCache, effectiveSpanStyles);
  }
}

/// Like \ref TrimWrappedFirstLinePseudoStyles, for a text that is measured. Each `<use>` occurrence
/// repeats this work, so it counts against the allowance of the query. After a refusal the
/// occurrence has no pseudo-element styles.
void TrimMeasuredFirstLinePseudoStyles(
    Registry& registry, Entity textRootEntity, FontManager& fontManager, TextBackend& backend,
    components::ComputedTextComponent& text, const TextLayoutParams& params,
    const TextStyleContext* styleContext, std::size_t variationWorkLimit,
    PseudoFontCache* engineCache,
    std::vector<std::shared_ptr<const PropertyRegistry>>* effectiveSpanStyles) {
  if (styleContext != nullptr && text.needsWrappedFirstLineTrim && params.inlineSizePx > 0.0 &&
      !components::StyleSystem::reserveOccurrenceTextCopy(
          registry, components::EstimateComputedTextCopyBytes(text))) {
    text.needsWrappedFirstLineTrim = false;
    for (auto& span : text.spans) {
      ResetAllPseudoStyleFields(span);
    }
    text.firstLineRootBox.reset();
    ResolvePerSpanLayoutStyles(registry, textRootEntity, text, params.viewBox, params.fontMetrics,
                               styleContext, engineCache, effectiveSpanStyles);
    return;
  }
  TrimWrappedFirstLinePseudoStyles(registry, textRootEntity, fontManager, backend, text, params,
                                   styleContext, variationWorkLimit, engineCache,
                                   effectiveSpanStyles);
}

}  // namespace

void TextEngine::resolvePerSpanLayoutStyles(EntityHandle textRootHandle,
                                            components::ComputedTextComponent& text,
                                            const TextStyleContext* styleContext) const {
  syncPseudoFontCache();
  const auto* textComp = registry_.try_get<components::TextComponent>(textRootHandle.entity());
  const EntityHandle styleRoot(registry_,
                               styleContext ? styleContext->rootEntity : textRootHandle.entity());
  const auto* style = styleRoot.try_get<components::ComputedStyleComponent>();
  if (!textComp || !style || !style->properties()) {
    return;
  }

  const TextLayoutParams params = buildTextLayoutParams(registry_, styleRoot, *style, *textComp);
  ResolvePerSpanLayoutStyles(registry_, textRootHandle.entity(), text, params.viewBox,
                             params.fontMetrics, styleContext, pseudoFontCache_.get());
  TrimWrappedFirstLinePseudoStyles(registry_, textRootHandle.entity(), fontManager_, *backend_,
                                   text, params, styleContext, variationWorkLimit_,
                                   pseudoFontCache_.get());
}

void TextEngine::addFontFace(const css::FontFace& face) {
  fontManager_.addFontFace(face);
  ++registeredFontFaceCount_;
}

void TextEngine::addFontFaces(std::span<const css::FontFace> faces) {
  if (faces.size() <= registeredFontFaceCount_) {
    return;
  }

  for (size_t i = registeredFontFaceCount_; i < faces.size(); ++i) {
    fontManager_.addFontFace(faces[i]);
  }
  registeredFontFaceCount_ = faces.size();
}

namespace {

/**
 * @brief The glyphs of \p run whose painted geometry belongs in the text geometry cache.
 *
 * `visibility: hidden` and `visibility: collapse` suppress painting only. The span is still laid
 * out and keeps its positioned glyphs so it contributes to the element's object bounding box, per
 * the SVG object-bounding-box definition, but it produces no ink geometry. Logical character
 * metrics are recorded separately. Returns an empty span for such a run.
 *
 * @param span The span that produced \p run.
 * @param run The positioned layout run.
 * @return The glyphs to record as painted, which is empty when the span is not painted.
 */
std::span<const TextGlyph> PaintedSpanGlyphs(
    const components::ComputedTextComponent::TextSpan& span, const TextRun& run) {
  return span.visibility == Visibility::Visible ? std::span<const TextGlyph>(run.glyphs)
                                                : std::span<const TextGlyph>();
}

/// Painting visibility and used size gate ink, not positioned logical character records.
bool HasPaintedTextGlyphs(const components::ComputedTextComponent::TextSpan& span,
                          const TextRun& run) {
  return run.usedFontSizePx > 0.0f && !PaintedSpanGlyphs(span, run).empty();
}

/// Resolves the face of \p families with the given weight, style and stretch.
/// @param fallback Face for a list that matches nothing, if there is no default family.
FontHandle ResolveFace(FontManager& fontManager, std::span<const RcString> families, int weight,
                       const FontStyleValue& style, FontStretch stretch, FontHandle fallback) {
  const FontStyle faceStyle = style.faceStyle();
  const int styleValue = static_cast<int>(faceStyle);
  const int stretchValue = static_cast<int>(stretch);
  FontHandle font = FindFirstAvailableFont(fontManager, families);
  if (!font) {
    // INVARIANT: A list that matches nothing resolves to the user agent's default family with the
    // requested weight, style and stretch.
    font = fontManager.hasDefaultFamily()
               ? fontManager.defaultFont(weight, styleValue, stretchValue)
               : fallback;
  }
  if (weight != 400 || faceStyle != FontStyle::Normal || stretch != FontStretch::Normal) {
    const FontHandle candidate =
        FindFirstAvailableFont(fontManager, families, weight, styleValue, stretchValue);
    if (candidate) {
      font = candidate;
    }
  }

  return font;
}

/// Resolves a span's inherited font family and face attributes.
FontHandle ResolveSpanFace(FontManager& fontManager,
                           const components::ComputedTextComponent::TextSpan& span,
                           std::span<const RcString> families, FontHandle fallback) {
  return ResolveFace(fontManager, span.fontFamilyList().empty() ? families : span.fontFamilyList(),
                     span.fontWeight, span.fontStyle, span.fontStretch, fallback);
}

/// Applies the requested x-height ratio after the final face has been selected.
float AdjustFontSize(const TextBackend& backend, FontHandle font, float sizePx,
                     const std::optional<double>& fontSizeAdjust) {
  sizePx = CheckedFontSizePx(sizePx);
  if (sizePx == 0.0f || !fontSizeAdjust) {
    return sizePx;
  }
  if (!std::isfinite(*fontSizeAdjust) || *fontSizeAdjust <= 0.0) {
    return 0.0f;
  }
  const FontVMetrics metrics = backend.fontVMetrics(font);
  if (metrics.xHeight <= 0 || metrics.unitsPerEm <= 0) {
    return sizePx;
  }
  const double aspect = static_cast<double>(metrics.xHeight) / metrics.unitsPerEm;
  return CheckedFontSizePx(static_cast<double>(sizePx) * *fontSizeAdjust / aspect);
}

/// Apply synthesis policy to the actual face without mutating its native feature state.
FontVariant EffectiveSmallCapsVariant(const TextBackend& backend, FontHandle font,
                                      FontVariant variant, FontSynthesisSmallCaps synthesis,
                                      std::string_view text, size_t start, size_t length,
                                      bool vertical, TextOrientation orientation,
                                      const TextBackend::ShapingContext* context) {
  return variant == FontVariant::SmallCaps && synthesis == FontSynthesisSmallCaps::None &&
                 !backend.hasSmallCapsFeatureForRun(font, text, start, length, vertical,
                                                    orientation, context)
             ? FontVariant::Normal
             : variant;
}

/// Preserve same-family boundary shaping across size/face changes, using the preceding face's kern.
/// \p currentFont and \p previousFont are the faces that draw the glyphs on each side of the
/// boundary, which may be fallback faces rather than the spans' primary faces.
bool CompatibleKerningRuns(const FontManager& fontManager, FontHandle currentFont,
                           float currentSizePx, FontVariant currentVariant, FontHandle previousFont,
                           float previousSizePx, FontVariant previousVariant, bool currentKerning,
                           bool previousKerning) {
  return currentKerning && previousKerning && currentVariant == previousVariant &&
         currentSizePx > 0.0f && previousSizePx > 0.0f &&
         fontManager.fontsShareFamily(currentFont, previousFont);
}

/// Only adjacent flat runs or runs owned by the same textPath share a pair predecessor.
bool ContinuesKerningScope(const std::optional<Entity>& previousPath,
                           const components::ComputedTextComponent::TextSpan& current) {
  if (!current.pathSpline) {
    return !previousPath;
  }
  return previousPath && *previousPath != entt::null &&
         *previousPath == current.textPathSourceEntity;
}

/// An ignored absolute y cannot start a new horizontal path kerning chunk.
bool StartsNewKerningChunk(const components::ComputedTextComponent::TextSpan& span, bool vertical) {
  if (span.pathSpline && !vertical) {
    return !span.xList.empty() && span.xList.front().has_value();
  }
  return span.startsNewChunk;
}

/// Discard predecessor evidence that belongs to a different layout domain.
uint32_t KerningPredecessorForScope(const std::optional<Entity>& previousPath,
                                    const components::ComputedTextComponent::TextSpan& current,
                                    uint32_t codepoint) {
  return ContinuesKerningScope(previousPath, current) ? codepoint : 0;
}

/// Distinguish a flat span from an owned or unowned path span.
std::optional<Entity> SpanKerningPathSource(
    const components::ComputedTextComponent::TextSpan& span) {
  return span.pathSpline ? std::optional(span.textPathSourceEntity) : std::nullopt;
}

/// Keep source clusters in the positioning pipeline without invoking a font backend at size zero.
TextBackend::ShapedRun ShapeAddressableZeroSizeText(std::string_view text, size_t start,
                                                    size_t length) {
  TextBackend::ShapedRun result;
  const size_t end = start + length;
  for (size_t offset = start; offset < end;) {
    TextBackend::ShapedGlyph glyph;
    glyph.cluster = static_cast<uint32_t>(offset);
    result.glyphs.push_back(glyph);
    decodeUtf8(text, offset);
  }
  return result;
}

/// Joiners and selectors that fonts need not map; they never make a cluster fall back.
bool IsClusterJoiner(uint32_t cp) {
  return cp == 0x200C || cp == 0x200D || cp == 0x034F || (cp >= 0xFE00 && cp <= 0xFE0F) ||
         (cp >= 0xE0100 && cp <= 0xE01EF);
}

/// Returns the end of the cluster starting at \p start: its base codepoint, the nonspacing
/// codepoints that follow it, and each codepoint a zero-width joiner attaches.
size_t ClusterEnd(std::string_view text, size_t start, size_t end) {
  size_t position = start;
  uint32_t previous = decodeUtf8(text, position);
  while (position < end) {
    size_t next = position;
    const uint32_t codepoint = decodeUtf8(text, next);
    if (!IsNonSpacingCodepoint(codepoint) && previous != 0x200D) {
      break;
    }
    previous = codepoint;
    position = next;
  }
  return position;
}

/**
 * Memoizes and bounds the codepoint coverage queries that cluster fallback makes for one text
 * element. Each query shapes one codepoint, so a document with many faces and many distinct
 * unmapped codepoints could otherwise demand faces times codepoints shaping calls. Each span grants
 * a fixed number of queries per byte of its text, once for whole clusters and once for parts of
 * clusters. When a grant is spent, its unknown pairs report no coverage, and the clusters or the
 * parts stay `.notdef`. At most \ref TextEngine::kMaximumFallbackCoverageEntries answers for whole
 * clusters are retained, and none for parts, so memory does not grow with text length times face
 * count.
 */
class FallbackCoverage {
public:
  /// What a query is for. Each purpose has an allowance of the same size, so a query for a part of
  /// a cluster never uses one that a whole cluster needs.
  enum class Purpose : uint8_t {
    Cluster,  ///< Find a face for a whole cluster.
    Part,     ///< Find the faces for the parts of a cluster that no face covers.
  };

  /// Adds the query allowances for a span of \p textBytes UTF-8 bytes, which bounds its
  /// codepoint count.
  void grant(size_t textBytes) { add(textBytes * kQueriesPerByte); }

  /// Raises the element's total grant to at least \p queries, so a short span can still try each
  /// of its fallback candidates once.
  void ensureGrantAtLeast(size_t queries) {
    if (granted_ < queries) {
      add(queries - granted_);
    }
  }

  /// Whether the element's query grant for \p purpose is spent, after which it can learn no new
  /// coverage.
  bool exhausted(Purpose purpose) const { return remaining(purpose) == 0; }

  /// Number of retained coverage answers.
  std::size_t entries() const { return cache_.size(); }

  /// Number of queries that a spent grant refused.
  std::size_t refusals() const { return refusals_; }

  /// Whether \p font maps \p codepoint, from the cache or one budgeted backend query.
  bool covers(const TextBackend& backend, FontHandle font, float sizePx, uint32_t codepoint,
              Purpose purpose) {
    const uint64_t key =
        (static_cast<uint64_t>(static_cast<uint32_t>(font.entity())) << 32) | codepoint;
    if (const auto cached = cache_.find(key); cached != cache_.end()) {
      return cached->second;
    }
    if (exhausted(purpose)) {
      ++refusals_;
      return false;
    }
    --remaining_[static_cast<size_t>(purpose)];
    const bool covered = fontSupportsCodepoint(backend, font, sizePx, codepoint);
    // INVARIANT: Answers past the bound are recomputed when asked again and charged to the grant,
    // so memory stays fixed. Answers for parts take no space that whole clusters need.
    if (purpose == Purpose::Cluster &&
        cache_.size() < TextEngine::kMaximumFallbackCoverageEntries) {
      cache_.emplace(key, covered);
    }
    return covered;
  }

private:
  /// Enough to try every face of a typical fallback chain for each codepoint.
  static constexpr size_t kQueriesPerByte = 32;

  size_t remaining(Purpose purpose) const { return remaining_[static_cast<size_t>(purpose)]; }

  void add(size_t queries) {
    granted_ += queries;
    for (size_t& remaining : remaining_) {
      remaining += queries;
    }
  }

  std::unordered_map<uint64_t, bool> cache_;
  size_t granted_ = 0;                 ///< Queries granted for each purpose.
  std::array<size_t, 2> remaining_{};  ///< Queries left, by \ref Purpose.
  std::size_t refusals_ = 0;
};

/**
 * The family names of the registered `@font-face` rules in declaration order, which cluster
 * fallback tries after a span's listed families. One layout reads the list at most once and shares
 * it across its spans. Faces are registered only outside layout, so the list stays current until
 * the layout ends and is discarded with it.
 */
class DeclaredFaceFamilies {
public:
  explicit DeclaredFaceFamilies(const FontManager& fontManager) : fontManager_(fontManager) {}

  /// The family names, one per registered rule, in declaration order.
  const std::vector<RcString>& get() {
    if (!families_) {
      families_ = fontManager_.faceFamilyNamesInDeclarationOrder();
      ++builds_;
    }
    return *families_;
  }

  /// Number of times the list was read from the font manager.
  std::size_t builds() const { return builds_; }

private:
  const FontManager& fontManager_;
  std::optional<std::vector<RcString>> families_;
  std::size_t builds_ = 0;
};

/// Where a span's clusters may fall back, in priority order after the span's own face: its
/// remaining font families, then every registered face, matched at the span's weight and style.
struct ClusterFallback {
  FontManager& fontManager;
  FallbackCoverage& coverage;
  DeclaredFaceFamilies& declaredFamilies;
  std::span<const RcString> families;
  int weight = 400;
  int style = 0;
  int stretch = 5;
  text_engine_detail::PseudoFontCache* engineCache = nullptr;
  std::shared_ptr<const SmallVector<RcString, 1>> sharedFamilies;
};

/// The orientation that places a span's glyphs. It has no effect on horizontal lines, nor on a path
/// in the vertical typographic modes.
TextOrientation UsedSpanOrientation(const components::ComputedTextComponent::TextSpan& span,
                                    WritingMode mode) {
  const bool applies = isSidewaysWritingMode(mode) || (isVertical(mode) && !span.pathSpline);
  return applies ? span.textOrientation : TextOrientation::Mixed;
}

/// Owns scalar, byte and span identities for one ordinary inline layout.
class NormalBidiPlan {
public:
  using TextSpan = components::ComputedTextComponent::TextSpan;
  struct Character {
    size_t span = 0;
    uint32_t byte = 0;
    uint32_t sourceByte = 0;
    uint32_t position = 0;
    char32_t codepoint = 0;
    uint32_t paragraph = 0;
    uint32_t rank = 0;
    uint8_t level = 0;
    uint32_t shapingRun = 0;
    double dx = 0;
    double dy = 0;
    uint32_t positioningGroup = 0;
    /// The preserved tab or line feed that \ref codepoint shapes as a space, or zero.
    char32_t control = 0;
    /// Line of a wrapped or multi-line layout, counted over the whole text.
    uint32_t line = 0;
    /// Distance from the line that holds the last absolute block position to this line.
    double lineDistance = 0;
  };
  struct Span {
    size_t byte = 0;
    size_t endByte = 0;
    size_t first = 0;
    size_t end = 0;
  };
  struct Paragraph {
    size_t first = 0;
    size_t end = 0;
    std::vector<BidiParagraph::Run> visual;
    struct Context {
      TextBackend::ShapingContext shaping;
      std::optional<TextOrientation> orientation;

      size_t endByte() const { return shaping.byteOffset + shaping.byteLength; }
    };
    std::vector<Context> contexts;
    /// Source-order references alias the pre-reserved context storage for this paragraph.
    std::vector<const Context*> logical;
    bool hasAddressable = false;
    /// Whether the paragraph's resolved base direction is right to left.
    bool rightToLeft = false;
#ifdef DONNER_TEXT_ENABLED
    /// The resolved levels, kept while lines of the paragraph still need their order.
    std::optional<BidiParagraph> resolved;
#endif
  };

  explicit NormalBidiPlan(Registry& registry, size_t* candidates,
                          std::optional<size_t> candidateLimit)
      : family_(TextPathResourceFamily(registry)), candidates_(candidates) {
    if (candidateLimit) {
      budget.remaining.runCandidates = *candidateLimit;
    }
  }
  ~NormalBidiPlan() {
    family_->release(components::DocumentResourceFamilyBudget::Kind::Geometry, admittedBytes_);
  }
  NormalBidiPlan(const NormalBidiPlan&) = delete;
  NormalBidiPlan& operator=(const NormalBidiPlan&) = delete;

  bool prepare(const components::ComputedTextComponent& text, const TextLayoutParams& params) {
#ifdef DONNER_TEXT_ENABLED
    vertical_ = isVertical(params.writingMode);
    writingMode_ = params.writingMode;
    layoutLines = HasLineLayout(text, params);
    const auto input = scanInputs(text);
    if (!input) {
      exceedsTextSize = true;
      return reject();
    }
    resolveParagraphDirection(params);
    enabled |= hasBidiEmbeddings(text);
    if (!enabled) {
      return true;
    }
    if (!reserveInputs(*input, text.spans.size())) {
      return false;
    }
    for (size_t index = 0; index < text.spans.size(); ++index) {
      if (!appendSpan(text, index)) {
        return false;
      }
    }
    if (!characters.empty()) {
      paragraphs.back().end = characters.size();
    }
    for (auto& paragraph : paragraphs) {
      if (!resolveParagraph(paragraph, text, isVertical(params.writingMode))) {
        return reject();
      }
    }
    // INVARIANT: The allowance covers three-byte characters that are each shaped alone with two
    // faces, as vertical and then as rotated text, and kerned with their neighbors.
    work.bytes = input->bytes * 128u + 4096u;
    work.calls = input->count * 8u + 16u;
    resolveShifts(text, params);
    return true;
#else
    (void)text;
    (void)params;
    enabled = false;
    return true;
#endif
  }

  /**
   * Reserves document memory for storage that only bidi layout needs, before it is allocated.
   *
   * @param count Number of elements.
   * @param bytesEach Storage of one element.
   * @return False over the limit, which rejects the plan but no other text of the document.
   */
  bool admit(size_t count, size_t bytesEach) {
    constexpr size_t kMaximumBytes = 64u * 1024u * 1024u;
    if (count > (kMaximumBytes - admittedBytes_) / bytesEach ||
        !family_->tryReserve(components::DocumentResourceFamilyBudget::Kind::Geometry,
                             count * bytesEach)) {
      return reject();
    }
    admittedBytes_ += count * bytesEach;
    return true;
  }

  /// Takes the paragraph level and override from the `<text>` element. A right-to-left base or an
  /// override reorders even text whose characters are all left-to-right, so either one needs the
  /// paragraph plan.
  void resolveParagraphDirection(const TextLayoutParams& params) {
    paragraphBase_ = params.bidiPlaintext ? 2 : (params.direction == Direction::Rtl ? 1 : 0);
    paragraphOverride_ = params.bidiOverride;
    enabled |= paragraphBase_ != 0 || paragraphOverride_;
  }

  /// The returned view aliases immutable storage alive through this invocation.
  std::string_view spanText(size_t span) const UTILS_LIFETIME_BOUND {
    return std::string_view(source).substr(spans[span].byte,
                                           spans[span].endByte - spans[span].byte);
  }

  size_t byteAt(size_t character) const {
    return character == characters.size() ? source.size() : characters[character].byte;
  }

  std::optional<size_t> characterAt(size_t span, uint32_t localByte) const {
    const auto& range = spans[span];
    const size_t byte = range.byte + localByte;
    const auto begin = characters.begin() + range.first;
    const auto end = characters.begin() + range.end;
    const auto found =
        std::lower_bound(begin, end, byte,
                         [](const Character& value, size_t target) { return value.byte < target; });
    return found != end && found->byte == byte ? std::optional<size_t>(found - characters.begin())
                                               : std::nullopt;
  }

  std::vector<const Paragraph::Context*> items(size_t span, const ChunkRange& range) {
    std::vector<const Paragraph::Context*> result;
    const auto first = characterAt(span, range.byteStart);
    if (!first) {
      return result;
    }
    const auto& paragraph = paragraphs[characters[*first].paragraph];
    const size_t begin = spans[span].byte + range.byteStart;
    const size_t end = spans[span].byte + range.byteEnd;
    const auto firstRun = firstLogicalRun(paragraph, begin);
    if (!firstRun) {
      return {};
    }
    auto candidate = paragraph.logical.begin() + *firstRun;
    for (; candidate != paragraph.logical.end(); ++candidate) {
      if (!examineCandidate()) {
        return {};
      }
      const auto* context = *candidate;
      if (context->shaping.byteOffset >= end) {
        break;
      }
      result.push_back(context);
    }
    donner::CompactSort(result.begin(), result.end());
    return result;
  }

  /// Whether any character of \p span, at index \p spanIndex, has an absolute x, and an absolute y.
  std::pair<bool, bool> absoluteAxes(const TextSpan& span, size_t spanIndex) const {
    std::pair<bool, bool> result;
    for (size_t index = spans[spanIndex].first; index < spans[spanIndex].end; ++index) {
      if (!BidiParagraph::IsControl(characters[index].codepoint)) {
        result.first |= hasAbsoluteX(span, characters[index].position);
        result.second |= hasAbsoluteY(span, characters[index].position);
      }
    }
    return result;
  }

  /// Orders the characters of each line on their own, once every character has its line. Ranks keep
  /// growing from one line of a paragraph to the next.
  /// SPEC: UAX #9 section 3.4, reordering applies to one line at a time, after line breaking.
  bool resolveLineOrder() {
#ifdef DONNER_TEXT_ENABLED
    for (const Paragraph& paragraph : paragraphs) {
      uint32_t rank = 0;
      for (size_t first = paragraph.first; first < paragraph.end;) {
        size_t end = first + 1;
        while (end < paragraph.end && characters[end].line == characters[first].line) {
          ++end;
        }
        const auto runs =
            paragraph.resolved->visualRuns(static_cast<uint32_t>(first - paragraph.first),
                                           static_cast<uint32_t>(end - paragraph.first), budget);
        if (!runs) {
          return reject();
        }
        for (const auto& run : *runs) {
          rank = rankRun(paragraph, run, rank);
        }
        first = end;
      }
    }
#endif
    return true;
  }

  /// Whether \p character is a forced line break that also ends its paragraph.
  static bool endsParagraph(const Character& character) {
    return character.control == U'\n' || character.control == U'\v';
  }

  bool reject() {
    budget.rejected = true;
    return false;
  }
  BidiResourceBudget budget;
  TextBackend::ShapingContext::WorkBudget work{0, 0};
  bool enabled = false;
  /// Whether the text has more characters than any layout accepts, reordered or not.
  bool exceedsTextSize = false;
  /// Whether the text is laid out in lines, which are ordered after line breaking.
  bool layoutLines = false;
  /// Base level of every paragraph: 1 for an `rtl` `<text>`, or 2 to detect it from the first
  /// strong character under `unicode-bidi: plaintext`.
  uint8_t paragraphBase_ = 0;
  /// Whether the `<text>` element overrides every character to the base level.
  bool paragraphOverride_ = false;
  std::string source;
  std::vector<Span> spans;
  std::vector<Character> characters;
  std::vector<Paragraph> paragraphs;

private:
  /// Analysis storage of one scalar: copies of the text, its levels, and at worst its own run.
  static constexpr size_t kAnalysisBytes = 128u;
  /// Storage of one paragraph, in a list that grows by doubling, with its analysis and item list.
  static constexpr size_t kParagraphBytes = 2u * sizeof(Paragraph) + 512u;
  /// Bytes that `text-transform: full-width` can make of one source byte.
  static constexpr size_t kFullWidthExpansion = 3u;

  struct InputSize {
    size_t bytes = 0;
    size_t count = 0;
  };

  bool vertical_ = false;
  WritingMode writingMode_ = WritingMode::HorizontalTb;

  bool setsUpright(const TextSpan& span) const {
    return vertical_ && UsedSpanOrientation(span, writingMode_) == TextOrientation::Upright;
  }

  static bool visibleSpan(const TextSpan& span) { return !span.hidden && !span.textPathFailed; }

#ifdef DONNER_TEXT_ENABLED
  std::optional<InputSize> scanInputs(const components::ComputedTextComponent& text) {
    InputSize result;
    for (const auto& span : text.spans) {
      const std::string_view value(span.text.data() + span.start, span.end - span.start);
      if (value.size() > 64u * 1024u * 1024u - result.bytes) {
        return std::nullopt;
      }
      result.bytes += value.size();
      if (!visibleSpan(span)) {
        continue;
      }
      for (size_t byte = 0; byte < value.size();) {
        const char32_t cp = decodeUtf8(value, byte);
        if (++result.count > budget.remaining.codepoints) {
          return std::nullopt;
        }
        enabled |= BidiParagraph::IsControl(cp) ||
                   (BidiParagraph::NeedsAnalysis(cp) && !setsUpright(span));
      }
    }
    return result;
  }

  bool reserveInputs(const InputSize& input, size_t spanCount) {
    if (!admit(input.count, sizeof(Character) + kAnalysisBytes) ||
        !admit(input.bytes, kFullWidthExpansion) || !admit(spanCount, sizeof(Span))) {
      return false;
    }
    spans.reserve(spanCount);
    characters.reserve(input.count);
    source.reserve(input.bytes * kFullWidthExpansion);
    return true;
  }

  bool resolveParagraph(Paragraph& paragraph, const components::ComputedTextComponent& text,
                        bool vertical) {
    std::vector<char32_t> codepoints;
    codepoints.reserve(paragraph.end - paragraph.first);
    for (size_t index = paragraph.first; index < paragraph.end; ++index) {
      codepoints.push_back(analysisCodepoint(characters[index], text));
    }
    const auto controls = embeddingControls(paragraph, text);
    auto resolved = BidiParagraph::Analyze(std::move(codepoints), budget, paragraphBase_,
                                           /*forceAnalysis=*/false, paragraphOverride_, controls);
    if (!resolved) {
      return false;
    }
    auto runs = resolved->visualRuns(0, paragraph.end - paragraph.first, budget);
    if (!runs) {
      return false;
    }
    paragraph.visual = std::move(*runs);
    paragraph.rightToLeft = resolved->paragraphLevelAt(0) % 2 != 0;
    if (layoutLines) {
      paragraph.resolved = std::move(resolved);
    }
    return prepareRuns(paragraph, text, vertical);
  }

  /// The scalar that stands for \p character in bidi analysis. Every character of an upright box
  /// counts as strong left to right, which any left-to-right letter expresses. A preserved tab is a
  /// segment separator.
  /// SPEC: CSS Writing Modes 4 section 5.1, `text-orientation: upright`, and UAX #9 rule L1.
  char32_t analysisCodepoint(const Character& character,
                             const components::ComputedTextComponent& text) const {
    if (character.control == U'\t') {
      return character.control;
    }
    return setsUpright(text.spans[character.span]) && !BidiParagraph::IsControl(character.codepoint)
               ? U'A'
               : character.codepoint;
  }

  /// Whether an inline element's `unicode-bidi` adds controls.
  static bool hasBidiEmbeddings(const components::ComputedTextComponent& text) {
    return std::any_of(text.spans.begin(), text.spans.end(),
                       [](const TextSpan& span) { return !span.bidiEmbeddings.empty(); });
  }

  /// Appends the controls that open \p embedding before scalar \p before, by the CSS Writing Modes
  /// `unicode-bidi` table.
  static void appendOpeners(const TextSpan::BidiEmbedding& embedding, uint32_t before,
                            std::vector<BidiParagraph::InjectedControl>& controls) {
    const bool rtl = embedding.rightToLeft;
    switch (embedding.unicodeBidi) {
      case UnicodeBidi::Normal: return;
      case UnicodeBidi::Embed:
        controls.push_back({before, rtl ? bidi_control::kRle : bidi_control::kLre});
        return;
      case UnicodeBidi::Isolate:
        controls.push_back({before, rtl ? bidi_control::kRli : bidi_control::kLri});
        return;
      case UnicodeBidi::BidiOverride:
        controls.push_back({before, rtl ? bidi_control::kRlo : bidi_control::kLro});
        return;
      case UnicodeBidi::IsolateOverride:
        controls.push_back({before, bidi_control::kFsi});
        controls.push_back({before, rtl ? bidi_control::kRlo : bidi_control::kLro});
        return;
      case UnicodeBidi::Plaintext: controls.push_back({before, bidi_control::kFsi}); return;
    }
  }

  /// Appends the controls that close \p embedding before scalar \p before.
  static void appendClosers(const TextSpan::BidiEmbedding& embedding, uint32_t before,
                            std::vector<BidiParagraph::InjectedControl>& controls) {
    switch (embedding.unicodeBidi) {
      case UnicodeBidi::Normal: return;
      case UnicodeBidi::Embed:
      case UnicodeBidi::BidiOverride: controls.push_back({before, bidi_control::kPdf}); return;
      case UnicodeBidi::IsolateOverride:
        controls.push_back({before, bidi_control::kPdf});
        controls.push_back({before, bidi_control::kPdi});
        return;
      case UnicodeBidi::Isolate:
      case UnicodeBidi::Plaintext: controls.push_back({before, bidi_control::kPdi}); return;
    }
  }

  /// Translates the `unicode-bidi` of inline elements into controls around their content in this
  /// paragraph. An element that spans a paragraph boundary is closed at the end of one paragraph
  /// and reopened at the start of the next.
  std::vector<BidiParagraph::InjectedControl> embeddingControls(
      const Paragraph& paragraph, const components::ComputedTextComponent& text) const {
    std::vector<BidiParagraph::InjectedControl> controls;
    std::span<const TextSpan::BidiEmbedding> open;
    std::optional<size_t> currentSpan;
    const auto transition = [&](std::span<const TextSpan::BidiEmbedding> next, uint32_t before) {
      size_t common = 0;
      while (common < open.size() && common < next.size() &&
             open[common].element == next[common].element) {
        ++common;
      }
      for (size_t index = open.size(); index > common; --index) {
        appendClosers(open[index - 1], before, controls);
      }
      for (size_t index = common; index < next.size(); ++index) {
        appendOpeners(next[index], before, controls);
      }
      open = next;
    };
    for (size_t index = paragraph.first; index < paragraph.end; ++index) {
      const size_t span = characters[index].span;
      if (currentSpan != span) {
        currentSpan = span;
        const auto& embeddings = text.spans[span].bidiEmbeddings;
        transition({embeddings.data(), embeddings.size()},
                   static_cast<uint32_t>(index - paragraph.first));
      }
    }
    transition({}, static_cast<uint32_t>(paragraph.end - paragraph.first));
    return controls;
  }

  std::pair<TextOrientation, bool> orientationKey(const components::ComputedTextComponent& text,
                                                  size_t index) const {
    const auto& character = characters[index];
    const auto orientation = UsedSpanOrientation(text.spans[character.span], writingMode_);
    // INVARIANT: `Tr` stays `Mixed`; only shaping knows whether `vert` supplies an upright glyph.
    const bool sideways =
        orientation == TextOrientation::Sideways ||
        (orientation == TextOrientation::Mixed &&
         LookupVerticalOrientation(character.codepoint) == VerticalOrientation::R);
    return {orientation, sideways};
  }

  std::pair<size_t, std::optional<TextOrientation>> orientationCluster(
      const components::ComputedTextComponent& text, size_t first, size_t end) const {
    const auto key = orientationKey(text, first);
    const size_t limit = ClusterEnd(source, byteAt(first), byteAt(end));
    bool homogeneous = true;
    size_t next = first + 1;
    while (next < end && byteAt(next) < limit) {
      const auto candidate = orientationKey(text, next);
      homogeneous &=
          candidate.first == key.first &&
          (IsNonSpacingCodepoint(characters[next].codepoint) || candidate.second == key.second);
      ++next;
    }
    if (!homogeneous) {
      return {next, std::nullopt};
    }
    if (key.first == TextOrientation::Upright) {
      return {next, TextOrientation::Upright};
    }
    return {next, key.second ? TextOrientation::Sideways : TextOrientation::Mixed};
  }

  std::pair<size_t, std::optional<TextOrientation>> nextOrientationBoundary(
      const components::ComputedTextComponent& text, size_t first, size_t end) const {
    auto result = orientationCluster(text, first, end);
    if (!result.second) {
      return result;
    }
    while (result.first < end) {
      const auto next = orientationCluster(text, result.first, end);
      if (next.second != result.second) {
        break;
      }
      result.first = next.first;
    }
    return result;
  }

  void appendShapingContext(Paragraph& paragraph, size_t first, size_t end, bool backward,
                            std::optional<TextOrientation> orientation) {
    const size_t index = paragraph.contexts.size();
    const size_t beginByte = byteAt(first);
    const size_t endByte = byteAt(end);
    TextBackend::ShapingContext context{beginByte, endByte - beginByte};
    context.rightToLeft = backward;
    context.work = &work;
    paragraph.contexts.push_back({context, orientation});
    for (size_t character = first; character < end; ++character) {
      characters[character].shapingRun = index;
    }
  }

  void prepareRunContexts(Paragraph& paragraph, const BidiParagraph::Run& run,
                          const components::ComputedTextComponent& text, bool vertical) {
    const size_t first = paragraph.first + run.start;
    const size_t end = paragraph.first + run.end;
    const bool backward = run.level % 2 != 0;
    const size_t contextStart = paragraph.contexts.size();
    for (size_t begin = first; begin < end;) {
      const auto boundary = vertical ? nextOrientationBoundary(text, begin, end)
                                     : std::pair(end, std::optional<TextOrientation>());
      appendShapingContext(paragraph, begin, boundary.first, backward, boundary.second);
      begin = boundary.first;
    }
    if (backward) {
      std::reverse(paragraph.contexts.begin() + contextStart, paragraph.contexts.end());
      const size_t contextEnd = paragraph.contexts.size();
      for (size_t index = first; index < end; ++index) {
        characters[index].shapingRun =
            contextEnd - 1 - (characters[index].shapingRun - contextStart);
      }
    }
  }

  /// Controls may have no run identity; index only exact starts of remapped contexts.
  bool indexLogicalContexts(Paragraph& paragraph) {
    for (size_t index = paragraph.first; index < paragraph.end; ++index) {
      const auto& character = characters[index];
      if (character.shapingRun >= paragraph.contexts.size()) {
        continue;
      }
      const auto* context = &paragraph.contexts[character.shapingRun];
      if (context->shaping.byteOffset == character.byte) {
        paragraph.logical.push_back(context);
      }
    }
    return paragraph.logical.size() == paragraph.contexts.size();
  }

  bool prepareRuns(Paragraph& paragraph, const components::ComputedTextComponent& text,
                   bool vertical) {
    const size_t capacity = vertical ? paragraph.end - paragraph.first : paragraph.visual.size();
    if (!admit(capacity, sizeof(Paragraph::Context) + sizeof(const Paragraph::Context*))) {
      return false;
    }
    paragraph.contexts.reserve(capacity);
    paragraph.logical.reserve(capacity);
    uint32_t rank = 0;
    for (size_t runIndex = 0; runIndex < paragraph.visual.size(); ++runIndex) {
      const auto& run = paragraph.visual[runIndex];
      prepareRunContexts(paragraph, run, text, vertical);
      rank = rankRun(paragraph, run, rank);
    }
    return indexLogicalContexts(paragraph);
  }

  /// Gives the characters of \p run their level, and visual ranks from \p rank on. Returns the next
  /// free rank.
  uint32_t rankRun(const Paragraph& paragraph, const BidiParagraph::Run& run, uint32_t rank) {
    for (size_t offset = run.start; offset < run.end; ++offset) {
      const size_t index =
          paragraph.first + (run.level % 2 ? run.end - 1 - (offset - run.start) : offset);
      characters[index].rank = rank++;
      characters[index].level = run.level;
    }
    return rank;
  }
#endif  // DONNER_TEXT_ENABLED

  bool examineCandidate() {
    if (candidates_) {
      ++*candidates_;
    }
    return budget.consume(budget.remaining.runCandidates, 1);
  }

  std::optional<size_t> firstLogicalRun(const Paragraph& paragraph, size_t byte) {
    size_t first = 0;
    size_t count = paragraph.logical.size();
    while (count != 0) {
      if (!examineCandidate()) {
        return std::nullopt;
      }
      const size_t step = count / 2;
      const size_t candidate = first + step;
      if (paragraph.logical[candidate]->endByte() <= byte) {
        first = candidate + 1;
        count -= step + 1;
      } else {
        count = step;
      }
    }
    return first;
  }

  static bool hasAbsoluteX(const TextSpan& span, size_t index) {
    return index < span.xList.size() && span.xList[index].has_value();
  }

  /// A `y` on a horizontal path has no effect.
  bool hasAbsoluteY(const TextSpan& span, size_t index) const {
    return !(span.pathSpline && !vertical_) && index < span.yList.size() &&
           span.yList[index].has_value();
  }

  bool hasAbsolutePosition(const TextSpan& span, size_t index) const {
    return hasAbsoluteX(span, index) || hasAbsoluteY(span, index);
  }

  bool startsParagraph(const TextSpan& span, size_t byte, size_t position, char32_t cp,
                       bool previousJoiner, bool pathBoundary) const {
    if (paragraphs.empty() || pathBoundary || endsParagraph(characters.back())) {
      return true;
    }
    // INVARIANT: The first addressable character owns the leading controls, including those in
    // earlier paint spans, so its origin starts no second paragraph.
    if (!paragraphs.back().hasAddressable) {
      return false;
    }
    const bool spanOrigin = byte == 0 && (span.startsNewChunk || hasAbsolutePosition(span, 0));
    const bool absolute = !BidiParagraph::IsControl(cp) && hasAbsolutePosition(span, position);
    return !IsTypographicMiddle(cp, position, previousJoiner) && (absolute || spanOrigin);
  }

  /// Appends a character, and starts a paragraph if it needs one. Returns false when the memory
  /// limit refuses the paragraph.
  bool appendCharacter(const TextSpan& span, size_t spanIndex, uint32_t position, size_t byte,
                       uint32_t sourceByte, char32_t cp, bool previousJoiner, bool pathBoundary) {
    if (startsParagraph(span, byte, position, cp, previousJoiner, pathBoundary)) {
      if (!paragraphs.empty()) {
        paragraphs.back().end = characters.size();
      }
      if (!admit(1, kParagraphBytes)) {
        return false;
      }
      paragraphs.push_back({characters.size(), characters.size(), {}, {}, {}});
    }
    const uint32_t current = static_cast<uint32_t>(characters.size());
    const bool continues = current > paragraphs.back().first && !BidiParagraph::IsControl(cp) &&
                           !BidiParagraph::IsControl(characters.back().codepoint) &&
                           IsNonSpacingCodepoint(cp);
    const uint32_t group = continues ? characters.back().positioningGroup : current;
    characters.push_back({spanIndex, static_cast<uint32_t>(source.size()), sourceByte, position, cp,
                          static_cast<uint32_t>(paragraphs.size() - 1)});
    characters.back().positioningGroup = group;
    paragraphs.back().hasAddressable |= !BidiParagraph::IsControl(cp);
    Utf8::Append(cp, std::back_inserter(source));
    return true;
  }

  bool startsPathScope(const components::ComputedTextComponent& text, const TextSpan& span) const {
    if (characters.empty()) {
      return false;
    }
    const auto path = SpanKerningPathSource(span);
    const auto previous = SpanKerningPathSource(text.spans[characters.back().span]);
    return path != previous || (path && *path == entt::null);
  }

  /// Marks the last character when it is a preserved tab or a forced line break of flat text.
  void recordPreservedControl(const TextSpan& span, char32_t decoded) {
    const bool preserved = decoded == U'\t' || ForcesLineBreak(decoded, span.whiteSpace);
    if (preserved && !span.pathSpline) {
      characters.back().control = decoded;
    }
  }

  /// Appends the characters of a span. Returns false when they exceed the memory limit.
  bool appendSpan(const components::ComputedTextComponent& text, size_t spanIndex) {
    const TextSpan& span = text.spans[spanIndex];
    Span mapping{source.size(), source.size(), characters.size(), characters.size()};
    if (!visibleSpan(span)) {
      spans.push_back(mapping);
      return true;
    }
    const bool pathBoundary = startsPathScope(text, span);
    const std::string_view original(span.text.data() + span.start, span.end - span.start);
    std::optional<text_transform::FullWidthText> transformed;
    if (span.textTransform == TextTransform::FullWidth) {
      transformed = text_transform::MakeFullWidth(
          original, span.preservesSpaces || PreservesSpaces(span.whiteSpace));
    }
    const std::string_view value = transformed ? std::string_view(transformed->text) : original;
    uint32_t position = 0;
    size_t scalar = 0;
    bool previousJoiner = false;
    for (size_t byte = 0; byte < value.size(); ++scalar) {
      const size_t start = byte;
      const char32_t decoded = decodeUtf8(value, byte);
      const char32_t cp = IsBlankShapingControl(decoded) ? U' ' : decoded;
      const uint32_t sourceByte = transformed ? transformed->sourceByteOffsets[scalar] : start;
      if (!appendCharacter(span, spanIndex, position, start, sourceByte, cp, previousJoiner,
                           pathBoundary && start == 0)) {
        return false;
      }
      recordPreservedControl(span, decoded);
      if (!BidiParagraph::IsControl(cp)) {
        previousJoiner = cp == 0x200d;
        ++position;
      }
    }
    mapping.end = characters.size();
    mapping.endByte = source.size();
    spans.push_back(mapping);
    return true;
  }

  void resolveShifts(const components::ComputedTextComponent& text,
                     const TextLayoutParams& params) {
    double dx = 0;
    double dy = 0;
    for (auto& character : characters) {
      if (BidiParagraph::IsControl(character.codepoint)) {
        character.dx = dx;
        character.dy = dy;
        continue;
      }
      const auto& span = text.spans[character.span];
      const FontMetrics& metrics = SpanFontMetrics(span, params);
      const size_t index = character.position;
      const auto value = [&](const auto& list, Lengthd::Extent extent) {
        return index < list.size() && list[index]
                   ? list[index]->toPixels(params.viewBox, metrics, extent)
                   : 0.0;
      };
      if (hasAbsoluteX(span, index)) {
        dx = 0;
      }
      if (hasAbsoluteY(span, index)) {
        dy = 0;
      }
      dx += value(span.dxList, Lengthd::Extent::X);
      dy += value(span.dyList, Lengthd::Extent::Y);
      character.dx = dx;
      character.dy = dy;
    }
  }

  std::shared_ptr<components::DocumentResourceFamilyBudget> family_;
  size_t admittedBytes_ = 0;
  size_t* candidates_ = nullptr;
};

bool BackwardShapedGroups(const TextBackend::ShapedRun& shaped);

/// Shapes one span's chunks with its primary face, except clusters that face cannot render. Those
/// take the first fallback face that can, or are split among several faces if none can, as CSS
/// cluster matching does.
class ChunkShaper {
public:
  ChunkShaper(const TextBackend& backend, TextBackend::VariationWork& variationWork,
              const TextRun& run, std::string_view text, bool vertical, TextOrientation orientation,
              FontVariant variant, FontSynthesisSmallCaps synthesis, bool kerning,
              const ClusterFallback& fallback, NormalBidiPlan* bidi = nullptr,
              size_t sourceSpan = 0, std::array<uint32_t, 3> languageTags = {},
              bool suppressOptionalLigatures = false)
      : backend_(backend),
        variationWork_(variationWork),
        run_(run),
        text_(text),
        vertical_(vertical),
        orientation_(orientation),
        variant_(variant),
        synthesis_(synthesis),
        kerning_(kerning),
        fallback_(fallback),
        bidi_(bidi),
        sourceSpan_(sourceSpan),
        languageTags_(languageTags),
        suppressOptionalLigatures_(suppressOptionalLigatures),
        composite_(resolveCompositeFallback(fallback, run.font)) {}

  /// Resolves and caches whether \p fallback requires composite or restricted-range fallback.
  static bool resolveCompositeFallback(const ClusterFallback& fallback, FontHandle primaryFont) {
    if (fallback.engineCache != nullptr && fallback.sharedFamilies != nullptr) {
      const PseudoFontCache::ResolvedFaceKey key{
          fallback.sharedFamilies.get(), fallback.weight, static_cast<FontStyle>(fallback.style),
          static_cast<FontStretch>(fallback.stretch), primaryFont};
      if (const std::optional<bool> cached =
              fallback.engineCache->findCompositeFallback(key, fallback.sharedFamilies)) {
        return *cached;
      }
      const bool composite = fallback.fontManager.hasCompositeFamily(fallback.families) ||
                             hasEarlierRestrictedFamily(fallback, primaryFont);
      fallback.engineCache->storeCompositeFallback(key, fallback.sharedFamilies, composite);
      return composite;
    }
    return fallback.fontManager.hasCompositeFamily(fallback.families) ||
           hasEarlierRestrictedFamily(fallback, primaryFont);
  }

  /// Whether an earlier family in \c fallback.families has a restricted `unicode-range` face that
  /// \c FindFirstAvailableFont skipped in favor of a later unrestricted space-covering face.
  static bool hasEarlierRestrictedFamily(const ClusterFallback& fallback, FontHandle primaryFont) {
    if (fallback.families.size() <= 1) {
      return false;
    }
    FontManager& fontManager = fallback.fontManager;
    for (const RcString& family : fallback.families) {
      if (!fontManager.hasFamily(family)) {
        continue;
      }
      for (const FontHandle face :
           fontManager.findFonts(family, fallback.weight, fallback.style, fallback.stretch)) {
        if (face == primaryFont) {
          return false;
        }
        if (fontManager.hasRestrictedUnicodeRange(face)) {
          return true;
        }
      }
    }
    return false;
  }

  /// Shapes \p chunk, recording each glyph's fallback face in \p faces, which stays empty when the
  /// primary face draws every glyph.
  TextBackend::ShapedRun shape(const ChunkRange& chunk, std::vector<FontHandle>& faces) const {
    if (!bidi_) {
      return shapeFragment(chunk, nullptr, faces, orientation_);
    }
    TextBackend::ShapedRun result;
    const size_t sourceOffset = bidi_->spans[sourceSpan_].byte;
    for (const auto* item : bidi_->items(sourceSpan_, chunk)) {
      const auto& context = item->shaping;
      const size_t start = std::max(context.byteOffset, sourceOffset + chunk.byteStart);
      const size_t limit = std::min(item->endByte(), sourceOffset + chunk.byteEnd);
      const ChunkRange range{start - sourceOffset, limit - sourceOffset};
      std::vector<FontHandle> itemFaces;
      auto shaped =
          shapeFragment(range, &context, itemFaces, item->orientation.value_or(orientation_));
      const size_t oldSize = result.glyphs.size();
      result.glyphs.insert(result.glyphs.end(), shaped.glyphs.begin(), shaped.glyphs.end());
      if (!itemFaces.empty() || !faces.empty()) {
        faces.resize(oldSize);
        if (itemFaces.empty()) {
          faces.resize(result.glyphs.size());
        } else {
          faces.insert(faces.end(), itemFaces.begin(), itemFaces.end());
        }
      }
    }
    return result;
  }

  TextBackend::ShapedRun shapeFragment(const ChunkRange& chunk,
                                       const TextBackend::ShapingContext* context,
                                       std::vector<FontHandle>& faces) const {
    return shapeFragment(chunk, context, faces, orientation_);
  }

  /// Shape a complete fragment with original context, including face fallback.
  TextBackend::ShapedRun shapeFragment(const ChunkRange& chunk,
                                       const TextBackend::ShapingContext* context,
                                       std::vector<FontHandle>& faces,
                                       TextOrientation orientation) const {
    if (run_.usedFontSizePx == 0.0f) {
      return ShapeAddressableZeroSizeText(text_, chunk.byteStart, chunk.byteEnd - chunk.byteStart);
    }
    TextBackend::ShapedRun primary = shapeWith(run_.font, chunk, context, orientation);
    PrimaryClusters clusters = primaryClusters(primary, chunk);
    const bool needsUnicodeRangeSplit =
        fallback_.fontManager.hasRestrictedUnicodeRange(run_.font) || composite_;
    if (!clusters.anyNotdef && !needsUnicodeRangeSplit) {
      return primary;
    }
    unsearchedClusters_.clear();
    std::vector<Item> items = itemize(chunk, clusters);
    if (items.size() == 1 && items.front().face == run_.font) {
      markUnsearchedGlyphs(primary);
      return primary;
    }
    const bool backward = BackwardShapedGroups(primary);
    auto result = shapeItems(items, chunk, context, faces, orientation, backward);
    result.backward = backward;
    markUnsearchedGlyphs(result);
    return result;
  }

private:
  /// A run of adjacent clusters, or a part of one cluster, drawn with one face.
  struct Item {
    ChunkRange range;
    FontHandle face;
    /// The cluster that this item continues, if an earlier item draws the start of it.
    std::optional<ChunkRange> continuedCluster;
  };

  using Purpose = FallbackCoverage::Purpose;

  /// Adjacent clusters for which a limit ended the search for a face.
  struct UnsearchedClusters {
    ChunkRange range;
    /// End of the last character in \ref range that needs a glyph. Only joiners follow it.
    size_t neededEnd = 0;
  };

  /// The face that covers the longest part of a cluster, counted from its start.
  struct ClusterMatch {
    FontHandle face;          ///< Unset when no face covers the start of the cluster.
    size_t coveredBytes = 0;  ///< Length of the covered part.
    /// Whether a limit ended the search before a face that covers the whole cluster was found.
    bool searchRefused = false;
  };

  /// Per-byte flags from the primary shaping of one chunk.
  struct PrimaryClusters {
    std::vector<bool> notdef;        ///< A `.notdef` glyph starts its cluster at this byte.
    std::vector<bool> clusterStart;  ///< The backend starts a cluster at this byte.
    bool anyNotdef = false;
  };

  /// A shaper merges a syllable or a base with its marks into one cluster and reports every glyph
  /// of it at the cluster's first byte, so fallback looks for a face for the whole backend cluster
  /// before it splits one.
  static PrimaryClusters primaryClusters(const TextBackend::ShapedRun& primary,
                                         const ChunkRange& chunk) {
    PrimaryClusters result{std::vector<bool>(chunk.byteEnd - chunk.byteStart, false),
                           std::vector<bool>(chunk.byteEnd - chunk.byteStart, false)};
    for (const TextBackend::ShapedGlyph& glyph : primary.glyphs) {
      if (glyph.cluster < chunk.byteStart || glyph.cluster >= chunk.byteEnd) {
        continue;
      }
      result.clusterStart[glyph.cluster - chunk.byteStart] = true;
      if (glyph.glyphIndex == 0) {
        result.notdef[glyph.cluster - chunk.byteStart] = true;
        result.anyNotdef = true;
      }
    }
    return result;
  }

  size_t nextClusterEnd(size_t start, const ChunkRange& chunk, const PrimaryClusters& clusters,
                        bool splitOnUnicodeRange) const {
    size_t end = ClusterEnd(text_, start, chunk.byteEnd);
    if (splitOnUnicodeRange) {
      return end;
    }
    while (end < chunk.byteEnd && !clusters.clusterStart[end - chunk.byteStart]) {
      end = ClusterEnd(text_, end, chunk.byteEnd);
    }
    return end;
  }

  /// Adds the items that draw the cluster at [start, end) to \p items.
  void appendCluster(std::vector<Item>& items, size_t start, size_t end, const ChunkRange& chunk,
                     const PrimaryClusters& clusters, bool restrictedPrimary) const {
    const auto first =
        clusters.notdef.begin() + static_cast<std::ptrdiff_t>(start - chunk.byteStart);
    const auto last = clusters.notdef.begin() + static_cast<std::ptrdiff_t>(end - chunk.byteStart);
    const bool primaryDraws = std::find(first, last, true) == last &&
                              (!restrictedPrimary || coversUnicodeRange(run_.font, start, end));
    if (primaryDraws && !composite_) {
      appendItem(items, {{start, end}, run_.font, std::nullopt});
      return;
    }
    const ClusterMatch match = matchCluster(start, end, Purpose::Cluster);
    if (match.coveredBytes == end - start) {
      appendItem(items, {{start, end}, match.face, std::nullopt});
      return;
    }
    const FontHandle unmatched = fallbackWhenUnmatched(start, end);
    if (primaryDraws || !match.face || composesCluster(unmatched, start, end)) {
      noteUnsearched(match, {start, end});
      appendItem(items, {{start, end}, unmatched, std::nullopt});
    } else {
      appendSplitCluster(items, {start, end}, match);
    }
  }

  /// Whether \p font, which is not the primary face and lacks a character of the cluster at
  /// [start, end), draws all of it, for example with a precomposed glyph.
  bool composesCluster(FontHandle font, size_t start, size_t end) const {
    if (font == run_.font) {
      return false;
    }
    const auto shaped = shapeWith(font, {start, end}, nullptr, orientation_);
    return !shaped.glyphs.empty() &&
           std::none_of(shaped.glyphs.begin(), shaped.glyphs.end(),
                        [](const auto& glyph) { return glyph.glyphIndex == 0; });
  }

  /// Adds the part of \p cluster that \p match covers and matches each character after it alone.
  ///
  /// SPEC: CSS Fonts 4 section 5.3 step 3 keeps the longest supported sequence in one face and
  /// matches the remaining combining characters separately.
  void appendSplitCluster(std::vector<Item>& items, const ChunkRange& cluster,
                          const ClusterMatch& match) const {
    size_t position = cluster.byteStart + match.coveredBytes;
    appendItem(items, {{cluster.byteStart, position}, match.face, std::nullopt});
    while (position < cluster.byteEnd) {
      const size_t end = characterEnd(position, cluster.byteEnd);
      const ClusterMatch part = matchCluster(position, end, Purpose::Part);
      FontHandle face = part.face;
      if (!face) {
        // INVARIANT: A character that no face has stays with the face before it, which draws it as
        // a missing glyph or as a part of a composed one.
        const FontHandle previous = items.back().face;
        face = coversUnicodeRange(previous, position, end) ? previous
                                                           : fallbackWhenUnmatched(position, end);
        // INVARIANT: The limit removes nothing if this face draws the character.
        if (part.searchRefused && !mapsCharacter(face, position)) {
          noteUnsearched(part, cluster);
        }
      }
      appendItem(items, {{position, end}, face, cluster});
      position = end;
    }
  }

  /// Whether \p font has a glyph for the character at \p position. Does not count as a query, so
  /// ask at most once for each character.
  bool mapsCharacter(FontHandle font, size_t position) const {
    return fontSupportsCodepoint(backend_, font, run_.usedFontSizePx, decodeUtf8(text_, position));
  }

  /// Remembers \p cluster if a limit ended the search of \p match. Clusters come in logical order.
  void noteUnsearched(const ClusterMatch& match, const ChunkRange& cluster) const {
    if (!match.searchRefused) {
      return;
    }
    if (unsearchedClusters_.empty() ||
        unsearchedClusters_.back().range.byteEnd < cluster.byteStart) {
      unsearchedClusters_.push_back({cluster, cluster.byteStart});
    } else if (unsearchedClusters_.back().range.byteEnd == cluster.byteEnd) {
      return;
    }
    UnsearchedClusters& last = unsearchedClusters_.back();
    last.range.byteEnd = cluster.byteEnd;
    for (size_t position = cluster.byteStart; position < cluster.byteEnd;) {
      if (!IsClusterJoiner(decodeUtf8(text_, position))) {
        last.neededEnd = position;
      }
    }
  }

  /// Marks the missing glyphs of \p run that are in the \ref unsearchedClusters_.
  void markUnsearchedGlyphs(TextBackend::ShapedRun& run) const {
    if (unsearchedClusters_.empty()) {
      return;
    }
    for (TextBackend::ShapedGlyph& glyph : run.glyphs) {
      if (glyph.glyphIndex == 0) {
        glyph.searchRefused = isUnsearched(glyph.cluster);
      }
    }
  }

  /// Whether \p byte is in one of the \ref unsearchedClusters_, and a character from there to the
  /// end of that range needs a glyph.
  bool isUnsearched(size_t byte) const {
    const auto next = std::ranges::upper_bound(
        unsearchedClusters_, byte, {},
        [](const UnsearchedClusters& clusters) { return clusters.range.byteStart; });
    // INVARIANT: Look past joiners. The glyphs of a cluster with several faces all name its first
    // byte, which can be a joiner although the missing glyph is a later character.
    return next != unsearchedClusters_.begin() && byte < std::prev(next)->neededEnd;
  }

  /// Adds \p item to \p items, or extends the last one when both are drawn together.
  static void appendItem(std::vector<Item>& items, const Item& item) {
    if (!items.empty() && items.back().face == item.face) {
      const auto& last = items.back().continuedCluster;
      const bool sameCluster =
          last && item.continuedCluster && last->byteStart == item.continuedCluster->byteStart;
      if (!last || sameCluster) {
        items.back().range.byteEnd = item.range.byteEnd;
        return;
      }
    }
    items.push_back(item);
  }

  /// End of the character at \p start with the joiners and selectors after it.
  size_t characterEnd(size_t start, size_t end) const {
    size_t position = start;
    decodeUtf8(text_, position);
    while (position < end) {
      size_t next = position;
      if (!IsClusterJoiner(decodeUtf8(text_, next))) {
        break;
      }
      position = next;
    }
    return position;
  }

  /// Splits \p chunk into runs that share a face, in logical order. When composite
  /// `unicode-range` matching is active, step by grapheme cluster so a primary font's ligature
  /// cannot swallow a code point belonging to an earlier restricted family.
  std::vector<Item> itemize(const ChunkRange& chunk, const PrimaryClusters& clusters) const {
    const bool restrictedPrimary = fallback_.fontManager.hasRestrictedUnicodeRange(run_.font);
    const bool splitOnUnicodeRange = composite_ || restrictedPrimary;
    std::vector<Item> items;
    for (size_t start = chunk.byteStart; start < chunk.byteEnd;) {
      const size_t end = nextClusterEnd(start, chunk, clusters, splitOnUnicodeRange);
      appendCluster(items, start, end, chunk, clusters, restrictedPrimary);
      start = end;
    }
    return items;
  }

  /// Shapes each item with its face as one part of \p chunk, recording fallback faces per glyph
  /// in \p faces. The chunk supplies each item's shaping context, so joining continues across
  /// faces and script-neutral items take the chunk's direction. \p items are in logical order. The
  /// glyphs are in visual order, which is the reverse one if \p backward.
  TextBackend::ShapedRun shapeItems(const std::vector<Item>& items, const ChunkRange& chunk,
                                    const TextBackend::ShapingContext* suppliedContext,
                                    std::vector<FontHandle>& faces, TextOrientation orientation,
                                    bool backward) const {
    const TextBackend::ShapingContext fallbackContext{chunk.byteStart,
                                                      chunk.byteEnd - chunk.byteStart};
    const auto& context = suppliedContext ? *suppliedContext : fallbackContext;
    std::vector<TextBackend::ShapedRun> shaped;
    shaped.reserve(items.size());
    std::optional<TextBackend::ShapedGlyph> base;
    for (size_t index = 0; index < items.size(); ++index) {
      const Item& item = items[index];
      if (!item.continuedCluster) {
        shaped.push_back(shapeWith(item.face, item.range, &context, orientation));
        continue;
      }
      if (!items[index - 1].continuedCluster) {
        base = joinCluster(shaped.back(), *item.continuedCluster);
      }
      shaped.push_back(shapeContinuation(item, context, orientation, base));
    }

    TextBackend::ShapedRun result;
    for (size_t index = 0; index < items.size(); ++index) {
      const size_t visual = backward ? items.size() - 1 - index : index;
      const auto& glyphs = shaped[visual].glyphs;
      result.glyphs.insert(result.glyphs.end(), glyphs.begin(), glyphs.end());
      const FontHandle face = items[visual].face;
      faces.resize(result.glyphs.size(), face == run_.font ? FontHandle() : face);
    }
    return result;
  }

  /// Reports the glyphs of \p run that belong to \p cluster at its first byte, like a shaper that
  /// merges a base with its marks. Returns the glyph of the base, if it has one.
  static std::optional<TextBackend::ShapedGlyph> joinCluster(TextBackend::ShapedRun& run,
                                                             const ChunkRange& cluster) {
    std::optional<TextBackend::ShapedGlyph> base;
    for (TextBackend::ShapedGlyph& glyph : run.glyphs) {
      if (glyph.cluster < cluster.byteStart || glyph.cluster >= cluster.byteEnd) {
        continue;
      }
      if (!base && glyph.cluster == cluster.byteStart) {
        base = glyph;
      }
      glyph.cluster = static_cast<uint32_t>(cluster.byteStart);
    }
    return base;
  }

  /// Shapes the characters of \p item, which continues a cluster that another face begins with
  /// \p base, and places them on that glyph.
  TextBackend::ShapedRun shapeContinuation(
      const Item& item, const TextBackend::ShapingContext& chunkContext,
      TextOrientation orientation, const std::optional<TextBackend::ShapedGlyph>& base) const {
    TextBackend::ShapingContext context = chunkContext;
    context.continuesCluster = true;
    const ChunkRange& cluster = *item.continuedCluster;
    bool upright = false;
    if (vertical_ && base) {
      // SPEC: UAX #50 section 3.2.1 gives a grapheme cluster one orientation, that of its base.
      size_t baseByte = cluster.byteStart;
      upright = !IsGlyphSideways(orientation, *base, decodeUtf8(text_, baseByte));
      if (!upright && orientation == TextOrientation::Mixed) {
        // INVARIANT: The properties detected for mixed text can be those of its upright characters,
        // so a rotated mark is shaped as horizontal text without the text around it.
        context.byteOffset = (bidi_ ? bidi_->spans[sourceSpan_].byte : 0) + item.range.byteStart;
        context.byteLength = item.range.byteEnd - item.range.byteStart;
        context.detected = {};
      }
      orientation = upright ? TextOrientation::Upright : TextOrientation::Sideways;
    }
    TextBackend::ShapedRun result = shapeWith(item.face, item.range, &context, orientation);
    for (TextBackend::ShapedGlyph& glyph : result.glyphs) {
      glyph.cluster = static_cast<uint32_t>(cluster.byteStart);
      if (base) {
        glyph.verticalTrSideways = base->verticalTrSideways;
      }
      if (upright && glyph.yAdvance == 0.0) {
        // INVARIANT: An upright base is centered on the line, so its horizontal advance ends as far
        // right of the line as it starts left of it. A mark begins there, one cell back.
        glyph.xOffset = -base->xOffset;
        glyph.yOffset = base->yOffset - base->yAdvance;
      }
    }
    return result;
  }

  TextBackend::ShapedRun shapeWith(FontHandle font, const ChunkRange& chunk,
                                   const TextBackend::ShapingContext* context,
                                   TextOrientation orientation) const {
    const bool needsLanguageTags = variant_ == FontVariant::SmallCaps && languageTags_.front() != 0;
    if (!needsLanguageTags && !suppressOptionalLigatures_) {
      return shapeWithContext(font, chunk, context, orientation);
    }
    TextBackend::ShapingContext authored =
        context ? *context
                : TextBackend::ShapingContext{chunk.byteStart, chunk.byteEnd - chunk.byteStart};
    if (needsLanguageTags) {
      authored.openTypeLanguageTags = languageTags_;
    }
    if (suppressOptionalLigatures_) {
      authored.suppressOptionalLigatures = true;
    }
    auto result = shapeWithContext(font, chunk, &authored, orientation);
    if (context) {
      context->detected = authored.detected;
      context->simpleUnicodeScript = authored.simpleUnicodeScript;
    }
    return result;
  }

  TextBackend::ShapedRun shapeWithContext(FontHandle font, const ChunkRange& chunk,
                                          const TextBackend::ShapingContext* context,
                                          TextOrientation orientation) const {
    const size_t length = chunk.byteEnd - chunk.byteStart;
    const bool useBidiContext = context && bidi_;
    const size_t offset = useBidiContext ? bidi_->spans[sourceSpan_].byte : 0;
    const std::string_view input = useBidiContext ? std::string_view(bidi_->source) : text_;
    const size_t start = offset + chunk.byteStart;
    const FontVariant variant =
        EffectiveSmallCapsVariant(backend_, font, variant_, synthesis_, input, start, length,
                                  vertical_, orientation, context);
    if (context) {
      auto shaped = backend_.shapeRunInContextWithVariations(
          font, run_.usedFontSizePx, input, *context, start, length, vertical_, orientation,
          variant, kerning_, {run_.fontVariationSettings, &variationWork_});
      if (bidi_) {
        if (shaped.glyphs.size() > length * 8u) {
          bidi_->reject();
          return {};
        }
        for (auto& glyph : shaped.glyphs) {
          if (glyph.cluster < offset || glyph.cluster - offset >= text_.size()) {
            bidi_->reject();
            return {};
          }
          glyph.cluster -= offset;
        }
      }
      return shaped;
    }
    return kerning_
               ? backend_.shapeRunWithVariations(font, run_.usedFontSizePx, text_, chunk.byteStart,
                                                 length, vertical_, orientation, variant, false,
                                                 {run_.fontVariationSettings, &variationWork_})
               : backend_.shapeRunNoKerningWithVariations(
                     font, run_.usedFontSizePx, text_, chunk.byteStart, length, vertical_,
                     orientation, variant, false, {run_.fontVariationSettings, &variationWork_});
  }

  /// The embedded fallback when \p run_.font's `unicode-range` excludes [start, end), else
  /// \p run_.font itself.
  FontHandle fallbackWhenUnmatched(size_t start, size_t end) const {
    if (!coversUnicodeRange(run_.font, start, end)) {
      const FontHandle embedded = fallback_.fontManager.fallbackFont();
      if (embedded && embedded != run_.font) {
        return embedded;
      }
    }
    return run_.font;
  }

  /// The match for a cluster whose primary glyphs include `.notdef` or whose `unicode-range`
  /// requires per-cluster composite matching, or for the part of such a cluster if \p purpose says
  /// so. Repeated clusters reuse the first answer, bounding the coverage queries per span by its
  /// distinct missing clusters.
  ClusterMatch matchCluster(size_t start, size_t end, Purpose purpose) const {
    auto& matches = purpose == Purpose::Part ? partMatches_ : clusterMatches_;
    const auto [entry, inserted] = matches.try_emplace(text_.substr(start, end - start));
    if (inserted) {
      // INVARIANT: Check the coverage first, because a backend may report `.notdef` for a joiner
      // that the face need not map. Resolve the candidates before the exhaustion check, because
      // that applies the element's minimum grant.
      const size_t refusalsBefore = fallback_.coverage.refusals();
      const size_t primaryBytes = composite_ ? 0 : coveredBytes(run_.font, start, end, purpose);
      if (primaryBytes == end - start) {
        entry->second = {run_.font, primaryBytes};
      } else if (!candidates().empty()) {
        const bool exhausted = fallback_.coverage.exhausted(purpose);
        if (!exhausted) {
          entry->second = findMatch(start, end, primaryBytes, purpose);
        }
        entry->second.searchRefused =
            entry->second.coveredBytes != end - start &&
            (exhausted || fallback_.coverage.refusals() != refusalsBefore);
      }
    }
    return entry->second;
  }

  /// Whether \p font's `unicode-range` includes every non-joiner codepoint of [start, end).
  bool coversUnicodeRange(FontHandle font, size_t start, size_t end) const {
    return unicodeRangeEnd(font, start, end) == end;
  }

  /// Position of the first codepoint in [start, end), other than a joiner, that \p font's
  /// `unicode-range` excludes, or \p end.
  size_t unicodeRangeEnd(FontHandle font, size_t start, size_t end) const {
    for (size_t position = start; position < end;) {
      const size_t codepointStart = position;
      const uint32_t codepoint = decodeUtf8(text_, position);
      if (!IsClusterJoiner(codepoint) &&
          !fallback_.fontManager.unicodeRangeIncludes(font, codepoint)) {
        return codepointStart;
      }
    }
    return end;
  }

  /// Number of bytes from \p start to the first codepoint in [start, end), other than a joiner,
  /// that \p font does not map or that its `unicode-range` excludes. Zero if that part has only
  /// joiners.
  size_t coveredBytes(FontHandle font, size_t start, size_t end, Purpose purpose) const {
    const size_t rangeEnd = unicodeRangeEnd(font, start, end);
    if (rangeEnd != end) {
      // INVARIANT: This face can only match a part, so its queries use the allowance for parts.
      purpose = Purpose::Part;
    }
    bool hasCharacter = false;
    size_t position = start;
    while (position < rangeEnd) {
      size_t next = position;
      const uint32_t codepoint = decodeUtf8(text_, next);
      if (!IsClusterJoiner(codepoint)) {
        if (!fallback_.coverage.covers(backend_, font, run_.usedFontSizePx, codepoint, purpose)) {
          break;
        }
        hasCharacter = true;
      }
      position = next;
    }
    return hasCharacter || position == end ? position - start : 0;
  }

  /// The first fallback face covering the cluster at [start, end), or else the face covering the
  /// longest part from its start. For a part, the listed families come before all other faces, and
  /// the first of several equal faces is used. \p primaryBytes is the length of the part that the
  /// primary face covers, or zero if the primary face is one of the candidates.
  ClusterMatch findMatch(size_t start, size_t end, size_t primaryBytes, Purpose purpose) const {
    const std::vector<FontHandle>& faces = candidates();
    ClusterMatch listed;
    ClusterMatch other;
    updateLongest(listed, run_.font, primaryBytes);
    for (size_t index = 0; index < faces.size(); ++index) {
      const size_t covered = coveredBytes(faces[index], start, end, purpose);
      if (covered == end - start) {
        return {faces[index], covered};
      }
      updateLongest(index < listedCandidates_ ? listed : other, faces[index], covered);
    }
    return listed.face ? listed : other;
  }

  static void updateLongest(ClusterMatch& longest, FontHandle face, size_t covered) {
    if (covered > longest.coveredBytes) {
      longest = {face, covered};
    }
  }

  void addEmbeddedFallbackIfRestricted(FontManager& fontManager) const {
    if (!composite_ && !fontManager.hasRestrictedUnicodeRange(run_.font)) {
      return;
    }
    const FontHandle embedded = fontManager.fallbackFont();
    if (embedded && embedded != run_.font &&
        std::find(candidates_.begin(), candidates_.end(), embedded) == candidates_.end()) {
      candidates_.push_back(embedded);
    }
  }

  /// The distinct fallback faces in priority order, resolved once per span.
  const std::vector<FontHandle>& candidates() const {
    if (candidatesResolved_) {
      return candidates_;
    }
    candidatesResolved_ = true;
    FontManager& fontManager = fallback_.fontManager;
    const auto addFace = [&](FontHandle face) {
      if (face && (composite_ || face != run_.font) &&
          std::find(candidates_.begin(), candidates_.end(), face) == candidates_.end()) {
        candidates_.push_back(face);
      }
    };
    const auto addFamily = [&](std::string_view family) {
      for (const FontHandle face :
           fontManager.findFonts(family, fallback_.weight, fallback_.style, fallback_.stretch)) {
        addFace(face);
      }
    };
    for (const RcString& family : fallback_.families) {
      if (fontManager.hasFamily(family)) {
        addFamily(family);
      }
    }
    listedCandidates_ = candidates_.size();
    if (fontManager.hasDefaultFamily()) {
      addFamily(fontManager.defaultFamily());
    }
    for (const RcString& family : fallback_.declaredFamilies.get()) {
      addFamily(family);
    }
    addEmbeddedFallbackIfRestricted(fontManager);
    // INVARIANT: The grant covers the check of the primary face and one query per candidate.
    fallback_.coverage.ensureGrantAtLeast(candidates_.size() + 1);
    return candidates_;
  }

  const TextBackend& backend_;
  TextBackend::VariationWork& variationWork_;
  const TextRun& run_;
  std::string_view text_;
  bool vertical_;
  TextOrientation orientation_;
  FontVariant variant_;
  FontSynthesisSmallCaps synthesis_;
  bool kerning_;
  const ClusterFallback& fallback_;
  NormalBidiPlan* bidi_ = nullptr;
  size_t sourceSpan_ = 0;
  std::array<uint32_t, 3> languageTags_{};
  bool suppressOptionalLigatures_ = false;
  bool composite_ = false;
  /// Matches keyed by cluster text, which views the span text.
  mutable std::unordered_map<std::string_view, ClusterMatch> clusterMatches_;
  /// Matches for parts of clusters, keyed in the same way.
  mutable std::unordered_map<std::string_view, ClusterMatch> partMatches_;
  /// The clusters of the last fragment for which a limit ended the search for a face, in logical
  /// order. Adjacent ones are joined.
  mutable std::vector<UnsearchedClusters> unsearchedClusters_;
  mutable std::vector<FontHandle> candidates_;
  /// Number of \ref candidates_ that belong to the listed families. They come first.
  mutable size_t listedCandidates_ = 0;
  mutable bool candidatesResolved_ = false;
};

struct EmergencyWrapOptions {
  EmergencyWrapOptions() = default;
  EmergencyWrapOptions(const EmergencyWrapOptions&) = delete;
  EmergencyWrapOptions& operator=(const EmergencyWrapOptions&) = delete;
  EmergencyWrapOptions(EmergencyWrapOptions&&) = delete;
  EmergencyWrapOptions& operator=(EmergencyWrapOptions&&) = delete;

  bool admit(size_t bytes) {
    constexpr size_t kMaximumBytes = 64u * 1024u * 1024u;
    if (bytes <= reservation.bytes) {
      return true;
    }
    if (bytes > kMaximumBytes || !reservation.family ||
        !reservation.family->reserve(components::DocumentResourceFamilyBudget::Kind::Geometry,
                                     bytes - reservation.bytes)) {
      rejected = true;
      return false;
    }
    reservation.bytes = bytes;
    return true;
  }

  struct Reservation {
    std::shared_ptr<components::DocumentResourceFamilyBudget> family;
    size_t bytes = 0;
    ~Reservation() {
      if (family) {
        family->release(components::DocumentResourceFamilyBudget::Kind::Geometry, bytes);
      }
    }
  };
  Reservation reservation;
  size_t baseBytes = 0;
  size_t preparedBytes = 0;
  double measure = 0.0;
  double firstLineIndent = 0.0;
  double letterSpacing = 0.0;
  double wordSpacing = 0.0;
  double halfCh = 0.0;
  WhiteSpace whiteSpace = WhiteSpace::Normal;
  bool endOfFlow = false;
  /// Aliases immutable span source or its owned full-width buffer through this stack frame.
  std::string_view logicalText;
  const TextBackend* backend = nullptr;
  float fontSizePx = 0.0f;
  bool vertical = false;
  TextOrientation orientation = TextOrientation::Mixed;
  std::vector<uint32_t> boundaries;
  /// Ascending offsets where an ordinary soft wrap may start a line.
  std::vector<uint32_t> softBreaks;
  std::vector<uint32_t> blocked;
  std::vector<uint32_t> visualLineStarts;
  std::vector<uint32_t> trimmed;
  std::vector<std::pair<uint32_t, double>> hanging;
  /// Glyphs earlier spans already placed on the line where \ref incomingByte continues, in
  /// logical order. Backward words that continue across a styling-only span boundary are planned
  /// against this occupancy so the span boundary does not change where they wrap. Empty when the
  /// span starts a new line or the bounded lookback declines to collect it.
  std::vector<WrappingGlyph> incomingLine;
  /// Byte offset of the shaping chunk that continues \ref incomingLine.
  size_t incomingByte = 0;
  /// First-line indentation of \ref incomingLine when it is the text's first line, else zero.
  double incomingLineIndent = 0.0;
  bool rejected = false;

  /// Whether an ordinary soft wrap may start a line at \p byte.
  bool allowsSoftBreakBefore(uint32_t byte) const {
    return std::binary_search(softBreaks.begin(), softBreaks.end(), byte);
  }
};

/// The glyphs of \p flat's final assigned line, rebased to a standalone planning block.
std::vector<WrappingGlyph> LastWrappingLine(const std::vector<WrappingGlyph>& flat) {
  size_t start = flat.size() - 1;
  while (start > 0 && flat[start - 1].line == flat.back().line &&
         flat[start - 1].block == flat.back().block) {
    --start;
  }
  std::vector<WrappingGlyph> result(flat.begin() + static_cast<std::ptrdiff_t>(start), flat.end());
  for (auto& item : result) {
    item.block = 0;
    item.resetsBlock = false;
  }
  return result;
}

/// Extent of the word that \p line ends with, which the next span's first word continues.
double IncomingWordExtent(const std::vector<WrappingGlyph>& line) {
  if (line.empty() || line.back().isSpace() || line.back().isBreak()) {
    return 0.0;
  }
  size_t start = line.size() - 1;
  while (start > 0 && !line[start].softBreakBefore && !line[start - 1].isSpace() &&
         !line[start - 1].isBreak()) {
    --start;
  }
  return line.back().x + line.back().advance - line[start].x;
}

/// Match the inline advance selected by ordinary horizontal or vertical placement.
double EmergencyInlineAdvance(const TextBackend::ShapedGlyph& glyph, std::string_view text,
                              const EmergencyWrapOptions& options) {
  if (!options.vertical) {
    return glyph.xAdvance;
  }
  size_t byte = glyph.cluster;
  const uint32_t codepoint = byte < text.size() ? decodeUtf8(text, byte) : 0;
  if (IsGlyphSideways(options.orientation, glyph, codepoint)) {
    return glyph.xAdvance > 0 ? glyph.xAdvance : glyph.yAdvance;
  }
  return glyph.yAdvance > 0 ? glyph.yAdvance : (glyph.xAdvance == 0 ? 0.0 : options.fontSizePx);
}

struct EmergencyCluster {
  uint32_t start;
  double gapBefore = 0.0;
  double pen = 0.0;
  double minimum = 0.0;
  double maximum = 0.0;

  void append(double value, double gap) {
    pen += gap;
    minimum = std::min(minimum, pen);
    maximum = std::max(maximum, pen);
    pen += value;
    minimum = std::min(minimum, pen);
    maximum = std::max(maximum, pen);
  }
};

/// Zero-advance marks share the preceding SVG positioning group.
uint32_t ShapingPositioningCluster(const TextBackend::ShapedGlyph& glyph, std::string_view text,
                                   std::optional<uint32_t> previous) {
  if (previous && glyph.cluster < text.size() && glyph.xAdvance == 0.0) {
    size_t byte = glyph.cluster;
    if (IsNonSpacingCodepoint(decodeUtf8(text, byte))) {
      return *previous;
    }
  }
  return glyph.cluster;
}

bool EndsShapingPositioningGroup(const TextBackend::ShapedRun& shaped, size_t index,
                                 std::string_view text, uint32_t cluster) {
  return index + 1 == shaped.glyphs.size() ||
         ShapingPositioningCluster(shaped.glyphs[index + 1], text, cluster) != cluster;
}

double EmergencyTrailingSpacing(uint32_t codepoint, bool groupEnd,
                                const EmergencyWrapOptions& options) {
  const double letter =
      options.backend && options.backend->isCursive(codepoint) ? 0.0 : options.letterSpacing;
  return letter + (codepoint == 0x20 && groupEnd ? options.wordSpacing : 0.0);
}

void NormalizeEmergencyGaps(std::vector<EmergencyCluster>& clusters, bool backward) {
  if (!backward || clusters.empty()) {
    return;
  }
  // INVARIANT: In backward source order, the visual gap before a cluster is the gap before its
  // logical successor.
  for (size_t index = clusters.size() - 1; index > 0; --index) {
    clusters[index].gapBefore = clusters[index - 1].gapBefore;
  }
  clusters.front().gapBefore = 0;
}

std::vector<EmergencyCluster> EmergencyClusters(const TextBackend::ShapedRun& shaped,
                                                std::string_view text,
                                                const EmergencyWrapOptions& options) {
  std::vector<EmergencyCluster> result;
  result.reserve(shaped.glyphs.size());
  double previousSpacing = 0;
  std::optional<uint32_t> previousGroup;
  for (size_t index = 0; index < shaped.glyphs.size(); ++index) {
    const auto& glyph = shaped.glyphs[index];
    const bool first = result.empty() || result.back().start != glyph.cluster;
    const double incomingGap = previousSpacing + (options.vertical ? glyph.yKern : glyph.xKern);
    if (first) {
      result.push_back({glyph.cluster});
      result.back().gapBefore = incomingGap;
    }
    result.back().append(EmergencyInlineAdvance(glyph, text, options), first ? 0.0 : incomingGap);
    const uint32_t group = ShapingPositioningCluster(glyph, text, previousGroup);
    size_t byte = group;
    const uint32_t codepoint = byte < text.size() ? decodeUtf8(text, byte) : 0;
    previousSpacing = EmergencyTrailingSpacing(
        codepoint, EndsShapingPositioningGroup(shaped, index, text, group), options);
    previousGroup = group;
  }
  donner::CompactSort(result.begin(), result.end(),
                      [](const auto& lhs, const auto& rhs) { return lhs.start < rhs.start; });
  NormalizeEmergencyGaps(result, BackwardShapedGroups(shaped));
  return result;
}

struct EmergencyAnalysisKey {
  uint32_t cluster;
  int glyph;
  FontHandle face;
  bool operator==(const EmergencyAnalysisKey&) const = default;
};

std::vector<EmergencyAnalysisKey> EmergencyAnalysisKeys(const TextBackend::ShapedRun& shaped,
                                                        const std::vector<FontHandle>& faces) {
  std::vector<EmergencyAnalysisKey> result;
  result.reserve(shaped.glyphs.size());
  for (size_t index = 0; index < shaped.glyphs.size(); ++index) {
    result.push_back({shaped.glyphs[index].cluster, shaped.glyphs[index].glyphIndex,
                      faces.empty() ? FontHandle() : faces[index]});
  }
  std::stable_sort(result.begin(), result.end(),
                   [](const auto& lhs, const auto& rhs) { return lhs.cluster < rhs.cluster; });
  return result;
}

bool EmergencySpace(const EmergencyCluster& cluster, std::string_view text) {
  size_t byte = cluster.start;
  const uint32_t cp = byte < text.size() ? decodeUtf8(text, byte) : 0;
  return cp == ' ' || IsBlankShapingControl(cp) || cp == 0x3000;
}

bool EmergencyWordOverflows(std::span<const EmergencyCluster> clusters, double measure,
                            double leading = 0.0) {
  double pen = 0.0;
  double minimum = 0.0;
  double maximum = 0.0;
  for (size_t index = 0; index < clusters.size(); ++index) {
    pen += index == 0 ? 0.0 : clusters[index].gapBefore;
    minimum = std::min(minimum, pen + clusters[index].minimum);
    maximum = std::max(maximum, pen + clusters[index].maximum);
    pen += clusters[index].pen;
  }
  return leading + maximum - minimum > measure + 1e-3;
}

/// Prefer original cluster boundaries; expose optional internal units only when necessary.
std::optional<uint32_t> EmergencyWordCut(std::span<const EmergencyCluster> word, uint32_t end,
                                         const std::vector<uint32_t>& candidates) {
  std::vector<uint32_t> preferred;
  for (size_t index = 1; index < word.size(); ++index) {
    if (std::binary_search(candidates.begin(), candidates.end(), word[index].start)) {
      preferred.push_back(word[index].start);
    }
  }
  if (!preferred.empty()) {
    return preferred[preferred.size() / 2];
  }
  const auto first = std::upper_bound(candidates.begin(), candidates.end(), word.front().start);
  const auto last = std::lower_bound(first, candidates.end(), end);
  return first == last ? std::nullopt : std::optional<uint32_t>(*(first + (last - first) / 2));
}

/// Whether the text at \p start continues the word that the incoming line ends with.
bool ContinuesIncomingWord(uint32_t start, const EmergencyWrapOptions& options) {
  return start == options.incomingByte && !options.incomingLine.empty() &&
         !options.allowsSoftBreakBefore(start);
}

/// Extent a word starting at \p start inherits from the incoming line when it continues the word
/// that line ends with, so a span boundary inside a word does not hide that word's overflow.
double ContinuedWordLeading(uint32_t start, const EmergencyWrapOptions& options) {
  return ContinuesIncomingWord(start, options) ? IncomingWordExtent(options.incomingLine) : 0.0;
}

/// First-line indentation that bounds a word continuing the incoming line, when that word is the
/// first on the line and so cannot move to an unindented line as a whole.
double ContinuedWordIndent(uint32_t start, const EmergencyWrapOptions& options) {
  if (!ContinuesIncomingWord(start, options)) {
    return 0.0;
  }
  const bool wordStartsLine = std::none_of(
      options.incomingLine.begin(), options.incomingLine.end(), [](const WrappingGlyph& item) {
        return item.isSpace() || item.isBreak() || item.softBreakBefore;
      });
  return wordStartsLine ? options.incomingLineIndent : 0.0;
}

/// Only the first source word, or the word continuing the indented first line, can consume the
/// initial margin without an earlier normal break.
double EmergencyWordMeasure(uint32_t start, const EmergencyWrapOptions& options) {
  return options.measure - (start == 0 ? options.firstLineIndent : 0.0) -
         ContinuedWordIndent(start, options);
}

/// End of the word that starts at cluster \p start: the next space or ordinary soft wrap
/// opportunity. Returns \p start when it is a space.
size_t EmergencyWordEnd(std::span<const EmergencyCluster> clusters, size_t start,
                        std::string_view text, const EmergencyWrapOptions& options) {
  size_t end = start;
  while (end < clusters.size() && !EmergencySpace(clusters[end], text) &&
         (end == start || !options.allowsSoftBreakBefore(clusters[end].start))) {
    ++end;
  }
  return end;
}

/// Bisection bounds retries without scanning every possible prefix of an overlong word.
std::vector<uint32_t> EmergencySplitPoints(const TextBackend::ShapedRun& shaped,
                                           const ChunkRange& range, std::string_view text,
                                           const EmergencyWrapOptions& options,
                                           const std::vector<uint32_t>& candidates) {
  const auto clusters = EmergencyClusters(shaped, text, options);
  std::vector<uint32_t> result;
  for (size_t start = 0; start < clusters.size();) {
    if (EmergencySpace(clusters[start], text)) {
      ++start;
      continue;
    }
    const size_t end = EmergencyWordEnd(clusters, start, text, options);
    const auto word = std::span(clusters).subspan(start, end - start);
    const uint32_t byteEnd = end < clusters.size() ? clusters[end].start : range.byteEnd;
    if (EmergencyWordOverflows(word, EmergencyWordMeasure(word.front().start, options),
                               ContinuedWordLeading(word.front().start, options))) {
      if (const auto cut = EmergencyWordCut(word, byteEnd, candidates)) {
        result.push_back(*cut);
      }
    }
    start = end;
  }
  return result;
}

struct PreparedShapingFragment {
  size_t firstGlyph;
  size_t glyphCount;
  bool backward;
};

bool BackwardShapedGroups(const TextBackend::ShapedRun& shaped) {
  return shaped.backward.value_or(shaped.glyphs.size() > 1 &&
                                  shaped.glyphs.front().cluster > shaped.glyphs.back().cluster);
}

struct LamAlefCandidate {
  LamAlefCandidateBreaker breaker;
  size_t start = 0;

  bool consume(char32_t codepoint, size_t byte) {
    if (breaker.breakBefore(codepoint)) {
      start = byte;
    }
    return breaker.completesPair();
  }
};

bool HasLamAlefCandidate(std::string_view text, const ChunkRange& range) {
  LamAlefCandidate candidate;
  for (size_t byte = range.byteStart; byte < range.byteEnd;) {
    const size_t start = byte;
    if (candidate.consume(decodeUtf8(text, byte), start)) {
      return true;
    }
  }
  return false;
}

/// Contextual fragments replace the entire authored chunk, never splice into its old glyph output.
class EmergencyChunkPlanner {
public:
  EmergencyChunkPlanner(const ChunkShaper& shaper, std::string_view text,
                        EmergencyWrapOptions& options, const ChunkRange& range)
      : shaper_(shaper),
        text_(text),
        options_(options),
        context_{range.byteStart, range.byteEnd - range.byteStart},
        remainingBytes_((range.byteEnd - range.byteStart) * 40),
        remainingCalls_((range.byteEnd - range.byteStart) * 4 + 4),
        work_{(range.byteEnd - range.byteStart) * 512 + 512,
              (range.byteEnd - range.byteStart) * 8 + 8} {
    context_.work = &work_;
  }

  TextBackend::ShapedRun prepare(const ChunkRange& range, TextBackend::ShapedRun initial,
                                 std::vector<FontHandle>& faces,
                                 SmallVector<PreparedShapingFragment, 1>& fragments) {
    const size_t bytes = range.byteEnd - range.byteStart;
    if (!admitInitial(initial, bytes)) {
      return {};
    }
    const bool overflows = canOverflow(initial);
    if (!overflows && !HasLamAlefCandidate(text_, range)) {
      return initial;
    }
    if (!admitWorkingStorage(bytes) || !qualifyLamAlef(range)) {
      return {};
    }
    if (!overflows) {
      return initial;
    }
    boundaries_ = [&] {
      TextBackend::ShapingContext analysisContext = context_;
      analysisContext.suppressOptionalSubstitutions = true;
      std::vector<FontHandle> analysisFaces;
      const auto analysis = shape(range, analysisContext, analysisFaces);
      return candidateBoundaries(analysis, analysisFaces, analysisContext, range);
    }();
    if (options_.rejected) {
      return {};
    }
    std::vector<Node> pending;
    pending.push_back({range, std::move(initial), std::move(faces)});
    std::vector<Node> complete;
    while (!pending.empty() && !options_.rejected) {
      Node node = std::move(pending.back());
      pending.pop_back();
      const auto cuts = EmergencySplitPoints(node.shaped, node.range, text_, options_, boundaries_);
      if (cuts.empty()) {
        complete.push_back(std::move(node));
      } else {
        split(std::move(node), cuts, pending);
      }
    }
    return concatenate(std::move(complete), faces, fragments);
  }

private:
  struct Node {
    ChunkRange range;
    TextBackend::ShapedRun shaped;
    std::vector<FontHandle> faces;
  };

  bool admitInitial(const TextBackend::ShapedRun& initial, size_t bytes) {
    if (initial.glyphs.size() > bytes * 8u) {
      options_.rejected = true;
      return false;
    }
    return options_.admit(options_.baseBytes + options_.preparedBytes +
                          initial.glyphs.size() * sizeof(EmergencyCluster));
  }

  bool admitWorkingStorage(size_t bytes) {
    constexpr size_t kStoragePerByte =
        40u * (sizeof(TextBackend::ShapedGlyph) + sizeof(FontHandle)) + 2u * sizeof(Node) +
        12u * sizeof(uint32_t) + 4u * sizeof(EmergencyCluster) + 2u * sizeof(WrappingGlyph);
    // INVARIANT: Admit live analysis, parent/child glyphs, faces and partition metadata before
    // their allocation, or the text decides how much memory the analysis takes.
    if (bytes > (64u * 1024u * 1024u) / kStoragePerByte ||
        !options_.admit(options_.baseBytes + options_.preparedBytes + bytes * kStoragePerByte)) {
      options_.rejected = true;
      return false;
    }
    return true;
  }

  bool usableBoundary(bool before, bool after, uint32_t byte) const {
    return before && after &&
           !std::binary_search(ligatureBoundaries_.begin(), ligatureBoundaries_.end(), byte);
  }

  bool continuesIncomingLine() const {
    return context_.byteOffset == options_.incomingByte && !options_.incomingLine.empty();
  }

  bool canOverflow(const TextBackend::ShapedRun& shaped) const {
    const auto clusters = EmergencyClusters(shaped, text_, options_);
    for (size_t start = 0; start < clusters.size();) {
      const size_t end = EmergencyWordEnd(clusters, start, text_, options_);
      if (end > start &&
          EmergencyWordOverflows(std::span(clusters).subspan(start, end - start),
                                 EmergencyWordMeasure(clusters[start].start, options_),
                                 ContinuedWordLeading(clusters[start].start, options_))) {
        return true;
      }
      start = std::max(end, start + 1);
    }
    return false;
  }

  bool lamAlefSubstitutionsChange(const ChunkRange& pair) {
    std::vector<FontHandle> originalFaces;
    const auto original = shape(pair, context_, originalFaces);
    TextBackend::ShapingContext comparison = context_;
    comparison.suppressRligForAnalysis = true;
    comparison.suppressOptionalSubstitutions = true;
    std::vector<FontHandle> comparisonFaces;
    const auto withoutRlig = shape(pair, comparison, comparisonFaces);
    return !options_.rejected && EmergencyAnalysisKeys(original, originalFaces) !=
                                     EmergencyAnalysisKeys(withoutRlig, comparisonFaces);
  }

  bool qualifyLamAlef(const ChunkRange& range) {
    LamAlefCandidate candidate;
    for (size_t byte = range.byteStart; byte < range.byteEnd;) {
      const size_t boundary = byte;
      const char32_t codepoint = decodeUtf8(text_, byte);
      if (candidate.consume(codepoint, boundary) &&
          lamAlefSubstitutionsChange({candidate.start, byte})) {
        const auto first = std::upper_bound(options_.boundaries.begin(), options_.boundaries.end(),
                                            candidate.start);
        const auto last = std::lower_bound(first, options_.boundaries.end(), byte);
        ligatureBoundaries_.insert(ligatureBoundaries_.end(), first, last);
        options_.blocked.insert(options_.blocked.end(), first, last);
      }
      if (options_.rejected) {
        return false;
      }
    }
    return true;
  }

  bool independentUnit(const ChunkRange& unit, const std::vector<EmergencyAnalysisKey>& expected,
                       const TextBackend::ShapingContext& context) {
    std::vector<FontHandle> faces;
    const auto shaped = shape(unit, context, faces);
    const auto actual = EmergencyAnalysisKeys(shaped, faces);
    const auto before = [](const EmergencyAnalysisKey& glyph, size_t byte) {
      return glyph.cluster < byte;
    };
    const auto first = std::lower_bound(expected.begin(), expected.end(), unit.byteStart, before);
    const auto last = std::lower_bound(first, expected.end(), unit.byteEnd, before);
    return !options_.rejected && std::equal(actual.begin(), actual.end(), first, last);
  }

  std::vector<uint32_t> candidateBoundaries(const TextBackend::ShapedRun& analysis,
                                            const std::vector<FontHandle>& faces,
                                            const TextBackend::ShapingContext& context,
                                            const ChunkRange& range) {
    std::vector<uint32_t> units{static_cast<uint32_t>(range.byteStart)};
    for (const auto& cluster : EmergencyClusters(analysis, text_, options_)) {
      if (cluster.start > range.byteStart &&
          std::binary_search(options_.boundaries.begin(), options_.boundaries.end(),
                             cluster.start)) {
        units.push_back(cluster.start);
      }
    }
    units.push_back(static_cast<uint32_t>(range.byteEnd));
    const auto firstBoundary =
        std::lower_bound(options_.boundaries.begin(), options_.boundaries.end(), range.byteStart);
    const auto lastBoundary =
        std::lower_bound(firstBoundary, options_.boundaries.end(), range.byteEnd);
    for (auto boundary = firstBoundary; boundary != lastBoundary; ++boundary) {
      if (!std::binary_search(units.begin(), units.end(), *boundary)) {
        options_.blocked.push_back(*boundary);
      }
    }
    const auto expected = EmergencyAnalysisKeys(analysis, faces);
    std::vector<bool> independent;
    independent.reserve(units.size() - 1);
    for (size_t index = 1; index < units.size(); ++index) {
      independent.push_back(independentUnit({units[index - 1], units[index]}, expected, context));
      if (options_.rejected) {
        return {};
      }
    }
    std::vector<uint32_t> result;
    for (size_t index = 1; index + 1 < units.size(); ++index) {
      if (usableBoundary(independent[index - 1], independent[index], units[index])) {
        result.push_back(units[index]);
      } else {
        options_.blocked.push_back(units[index]);
      }
    }
    return result;
  }

  TextBackend::ShapedRun shape(const ChunkRange& range, const TextBackend::ShapingContext& context,
                               std::vector<FontHandle>& faces) {
    const size_t bytes = range.byteEnd - range.byteStart;
    if (options_.rejected || bytes > remainingBytes_ || remainingCalls_ == 0) {
      options_.rejected = true;
      return {};
    }
    remainingBytes_ -= bytes;
    --remainingCalls_;
    auto result = shaper_.shapeFragment(range, &context, faces);
    if (work_.rejected || result.glyphs.size() > bytes * 8u) {
      options_.rejected = true;
      return {};
    }
    return result;
  }

  bool canSlice(const Node& node, const std::vector<uint32_t>& cuts) const {
    std::vector<uint32_t> clusters;
    clusters.reserve(node.shaped.glyphs.size());
    for (const auto& glyph : node.shaped.glyphs) {
      clusters.push_back(glyph.cluster);
    }
    donner::CompactSort(clusters.begin(), clusters.end());
    return std::all_of(cuts.begin(), cuts.end(), [&clusters](uint32_t cut) {
      return std::binary_search(clusters.begin(), clusters.end(), cut);
    });
  }

  std::vector<Node> slice(const Node& parent, const std::vector<uint32_t>& cuts) const {
    std::vector<Node> children(cuts.size() + 1);
    size_t start = parent.range.byteStart;
    for (size_t index = 0; index < children.size(); ++index) {
      const size_t end = index < cuts.size() ? cuts[index] : parent.range.byteEnd;
      children[index].range = {start, end};
      children[index].shaped.backward = BackwardShapedGroups(parent.shaped);
      start = end;
    }
    for (size_t index = 0; index < parent.shaped.glyphs.size(); ++index) {
      const auto& glyph = parent.shaped.glyphs[index];
      const size_t child = std::upper_bound(cuts.begin(), cuts.end(), glyph.cluster) - cuts.begin();
      children[child].shaped.glyphs.push_back(glyph);
      if (!parent.faces.empty()) {
        children[child].faces.push_back(parent.faces[index]);
      }
    }
    return children;
  }

  void split(Node parent, const std::vector<uint32_t>& cuts, std::vector<Node>& pending) {
    if (canSlice(parent, cuts)) {
      auto children = slice(parent, cuts);
      pending.insert(pending.end(), std::make_move_iterator(children.begin()),
                     std::make_move_iterator(children.end()));
      return;
    }
    size_t start = parent.range.byteStart;
    for (uint32_t end : cuts) {
      append({start, end}, pending);
      start = end;
    }
    append({start, parent.range.byteEnd}, pending);
  }

  void append(const ChunkRange& range, std::vector<Node>& pending) {
    Node node;
    node.range = range;
    node.shaped = shape(range, context_, node.faces);
    pending.push_back(std::move(node));
  }

  std::vector<WrappingGlyph> logicalMetrics(const Node& node) const {
    const auto clusters = EmergencyClusters(node.shaped, text_, options_);
    std::vector<WrappingGlyph> result;
    result.reserve(clusters.size());
    double pen = 0.0;
    for (const auto& cluster : clusters) {
      size_t byte = cluster.start;
      const uint32_t cp = decodeUtf8(options_.logicalText, byte);
      WrappingGlyph item{};
      item.glyph = cluster.start;
      item.originalX = pen + cluster.gapBefore;
      item.originalAdvance = cluster.pen;
      item.advance = cluster.pen;
      item.codepoint = cp;
      item.mode = options_.whiteSpace;
      item.breakMode = options_.whiteSpace;
      item.emergencyBreakBefore =
          std::binary_search(boundaries_.begin(), boundaries_.end(), cluster.start);
      item.halfCh = options_.halfCh;
      item.softBreakBefore = options_.allowsSoftBreakBefore(cluster.start);
      result.push_back(item);
      pen = item.originalX + item.advance;
    }
    return result;
  }

  bool knownLineEnd(const Node& node) const {
    const size_t end = context_.byteOffset + context_.byteLength;
    if (node.range.byteEnd < end || options_.endOfFlow) {
      return true;
    }
    const size_t next = node.range.byteEnd;
    return next < options_.logicalText.size() &&
           ForcesLineBreak(options_.logicalText[next], options_.whiteSpace);
  }

  void trimCollapsedSpaces(Node& node, std::vector<uint32_t> clusters) {
    donner::CompactSort(clusters.begin(), clusters.end());
    options_.trimmed.insert(options_.trimmed.end(), clusters.begin(), clusters.end());
    for (auto& glyph : node.shaped.glyphs) {
      if (std::binary_search(clusters.begin(), clusters.end(), glyph.cluster)) {
        glyph.xAdvance = 0.0;
        glyph.yAdvance = 0.0;
        glyph.xKern = 0.0;
        glyph.yKern = 0.0;
      }
    }
  }

  bool collapsedEndSpace(const WrappingGlyph& item) const {
    return !PreservesSpaces(options_.whiteSpace) && item.codepoint != 0x3000;
  }

  bool hangsAtEnd(const WrappingGlyph& item, bool softEnd) const {
    return options_.whiteSpace == WhiteSpace::PreWrap &&
           (softEnd || item.x + item.advance > options_.measure + 1e-3);
  }

  void resolveBackwardEndSpaces(Node& node) {
    if (!knownLineEnd(node)) {
      return;
    }
    auto metrics = logicalMetrics(node);
    if (metrics.empty()) {
      return;
    }
    AssignWrappingLines(metrics, options_.measure,
                        node.range.byteStart == 0 ? options_.firstLineIndent : 0.0);
    const bool softEnd = node.range.byteEnd < context_.byteOffset + context_.byteLength;
    std::vector<uint32_t> trimmed;
    for (size_t index = metrics.size(); index > 0 && metrics[index - 1].isSpace(); --index) {
      const auto& item = metrics[index - 1];
      const uint32_t cluster = static_cast<uint32_t>(item.glyph);
      if (collapsedEndSpace(item)) {
        trimmed.push_back(cluster);
      } else if (hangsAtEnd(item, softEnd)) {
        options_.hanging.emplace_back(cluster, item.advance);
      }
    }
    trimCollapsedSpaces(node, std::move(trimmed));
  }

  Node mergeBackward(std::span<Node> nodes) const {
    if (nodes.size() == 1) {
      return std::move(nodes.front());
    }
    struct Entry {
      TextBackend::ShapedGlyph glyph;
      FontHandle face;
    };
    size_t count = 0;
    for (const auto& node : nodes) {
      count += node.shaped.glyphs.size();
    }
    std::vector<Entry> entries;
    entries.reserve(count);
    for (const auto& node : nodes) {
      for (size_t index = 0; index < node.shaped.glyphs.size(); ++index) {
        entries.push_back(
            {node.shaped.glyphs[index], node.faces.empty() ? FontHandle() : node.faces[index]});
      }
    }
    std::stable_sort(entries.begin(), entries.end(), [](const auto& lhs, const auto& rhs) {
      return lhs.glyph.cluster > rhs.glyph.cluster;
    });
    Node result;
    result.range = {nodes.front().range.byteStart, nodes.back().range.byteEnd};
    result.shaped.backward = true;
    result.shaped.glyphs.reserve(count);
    result.faces.reserve(count);
    for (const auto& entry : entries) {
      result.shaped.glyphs.push_back(entry.glyph);
      result.faces.push_back(entry.face);
    }
    return result;
  }

  /// Append \p items after \p metrics with no gap at the junction, retaining internal gaps.
  static void appendContinuing(std::vector<WrappingGlyph>& metrics,
                               std::vector<WrappingGlyph> items) {
    if (items.empty()) {
      return;
    }
    const double shift =
        metrics.empty()
            ? 0.0
            : metrics.back().originalX + metrics.back().originalAdvance - items.front().originalX;
    for (auto& item : items) {
      item.originalX += shift;
      metrics.push_back(item);
    }
  }

  /// First-line indentation applies when the planned sequence starts the text's first line.
  double plannedLineIndent(const Node& node, const std::vector<Node>& preceding) const {
    if (continuesIncomingLine()) {
      return options_.incomingLineIndent;
    }
    const size_t start =
        preceding.empty() ? node.range.byteStart : preceding.front().range.byteStart;
    return start == 0 ? options_.firstLineIndent : 0.0;
  }

  /// Plan backward lines after the glyphs already on the line: earlier spans' glyphs on the line
  /// this chunk continues, then the preceding nodes of this chunk.
  void appendBackwardLines(Node node, std::vector<Node>& result) {
    std::vector<WrappingGlyph> metrics;
    if (continuesIncomingLine()) {
      metrics = options_.incomingLine;
    }
    for (const auto& preceding : result) {
      appendContinuing(metrics, logicalMetrics(preceding));
    }
    const size_t first = metrics.size();
    appendContinuing(metrics, logicalMetrics(node));
    if (!metrics.empty()) {
      AssignWrappingLines(metrics, options_.measure, plannedLineIndent(node, result));
    }
    std::vector<uint32_t> cuts;
    for (size_t index = first + 1; index < metrics.size(); ++index) {
      if (metrics[index].line != metrics[index - 1].line) {
        cuts.push_back(static_cast<uint32_t>(metrics[index].glyph));
      }
    }
    if (cuts.empty()) {
      resolveBackwardEndSpaces(node);
      result.push_back(std::move(node));
      return;
    }
    auto lines = slice(node, cuts);
    for (auto& line : lines) {
      resolveBackwardEndSpaces(line);
      result.push_back(std::move(line));
    }
  }

  std::vector<Node> normalLines(std::vector<Node> complete) {
    donner::CompactSort(complete.begin(), complete.end(), [](const Node& lhs, const Node& rhs) {
      return lhs.range.byteStart < rhs.range.byteStart;
    });
    std::vector<Node> result;
    for (size_t index = 0; index < complete.size();) {
      if (!BackwardShapedGroups(complete[index].shaped)) {
        result.push_back(std::move(complete[index++]));
        continue;
      }
      size_t end = index + 1;
      while (end < complete.size() && BackwardShapedGroups(complete[end].shaped)) {
        ++end;
      }
      appendBackwardLines(mergeBackward(std::span(complete).subspan(index, end - index)), result);
      index = end;
    }
    return result;
  }

  TextBackend::ShapedRun concatenate(std::vector<Node> complete, std::vector<FontHandle>& faces,
                                     SmallVector<PreparedShapingFragment, 1>& fragments) {
    if (options_.rejected) {
      faces.clear();
      return {};
    }
    complete = normalLines(std::move(complete));
    donner::CompactSort(complete.begin(), complete.end(), [](const Node& lhs, const Node& rhs) {
      return lhs.range.byteStart < rhs.range.byteStart;
    });
    TextBackend::ShapedRun result;
    fragments.clear();
    for (const auto& node : complete) {
      if (node.range.byteStart != context_.byteOffset && BackwardShapedGroups(node.shaped) &&
          !node.shaped.glyphs.empty()) {
        options_.visualLineStarts.push_back(node.shaped.glyphs.front().cluster);
      }
      const size_t first = result.glyphs.size();
      fragments.push_back({first, node.shaped.glyphs.size(), BackwardShapedGroups(node.shaped)});
      result.glyphs.insert(result.glyphs.end(), node.shaped.glyphs.begin(),
                           node.shaped.glyphs.end());
      faces.resize(result.glyphs.size());
      if (!node.faces.empty()) {
        std::copy(node.faces.begin(), node.faces.end(), faces.begin() + first);
      }
    }
    return result;
  }

  const ChunkShaper& shaper_;
  std::string_view text_;
  EmergencyWrapOptions& options_;
  TextBackend::ShapingContext context_;
  size_t remainingBytes_;
  size_t remainingCalls_;
  TextBackend::ShapingContext::WorkBudget work_;
  std::vector<uint32_t> ligatureBoundaries_;
  std::vector<uint32_t> boundaries_;
};

/// A shaped chunk retains backend source clusters and separate SVG positioning groups.
struct PreparedSpanChunk {
  TextBackend::ShapedRun shaped;
  SmallVector<PreparedShapingFragment, 1> fragments;
  std::vector<uint32_t> positioningClusters;
  /// Per-glyph fallback faces, null where the run's face draws the glyph; empty when it draws all.
  std::vector<FontHandle> faces;
  /// True when this chunk was shaped together with the preceding span's trailing chunk.
  bool shapedWithPreviousSpan = false;

  /// The fallback face of glyph \p index, or null when the run's face draws it.
  FontHandle face(size_t index) const { return faces.empty() ? FontHandle() : faces[index]; }

  /// The face that draws glyph \p index, given the run's face \p primary.
  FontHandle drawingFace(size_t index, FontHandle primary) const {
    const FontHandle fallback = face(index);
    return fallback ? fallback : primary;
  }
};

/// Keep forced lines in source order while each line shapes into its own visual order.
std::vector<ChunkRange> SplitShapingRangesAtLineBreaks(std::string_view text, WhiteSpace mode,
                                                       const std::vector<ChunkRange>& ranges) {
  std::vector<ChunkRange> result;
  result.reserve(ranges.size());
  for (const auto& range : ranges) {
    const auto chunk = text.substr(range.byteStart, range.byteEnd - range.byteStart);
    size_t start = 0;
    for (size_t position = FindForcedLineBreak(chunk, mode); position != std::string_view::npos;
         position = FindForcedLineBreak(chunk, mode, position + 1)) {
      if (position != start) {
        result.push_back({range.byteStart + start, range.byteStart + position});
      }
      result.push_back({range.byteStart + position, range.byteStart + position + 1});
      start = position + 1;
    }
    if (start != chunk.size()) {
      result.push_back({range.byteStart + start, range.byteEnd});
    }
  }
  return result;
}

std::vector<ChunkRange> FindSpanShapingRanges(
    const components::ComputedTextComponent::TextSpan& span, std::string_view text,
    const SmallVector<std::optional<Lengthd>, 1>& xList,
    const SmallVector<std::optional<Lengthd>, 1>& yList) {
  auto ranges = findChunkRanges(text, xList, yList);
  if (!span.pathSpline && FindForcedLineBreak(text, span.whiteSpace) != std::string_view::npos) {
    return SplitShapingRangesAtLineBreaks(text, span.whiteSpace, ranges);
  }
  return ranges;
}

/// Record control roles before shaping copies or replacements change their byte representation.
std::vector<bool> FindForcedShapingSeparators(
    const components::ComputedTextComponent::TextSpan& span, std::string_view text,
    const std::vector<ChunkRange>& ranges) {
  if (span.pathSpline || FindForcedLineBreak(text, span.whiteSpace) == std::string_view::npos) {
    return {};
  }
  std::vector<bool> result;
  result.reserve(ranges.size());
  for (const auto& range : ranges) {
    result.push_back(range.byteStart < text.size() &&
                     ForcesLineBreak(text[range.byteStart], span.whiteSpace));
  }
  return result;
}

/// Reuses one shaping result per existing chunk and records its positioning group starts.
struct PreparedSpanShaping {
  std::vector<PreparedSpanChunk> chunks;
  std::vector<bool> groupStarts;
};

bool AdmitPreparedBytes(EmergencyWrapOptions* emergency, size_t bytes) {
  if (!emergency) {
    return true;
  }
  constexpr size_t kMaximumBytes = 64u * 1024u * 1024u;
  if (emergency->preparedBytes > kMaximumBytes ||
      bytes > kMaximumBytes - emergency->preparedBytes) {
    emergency->rejected = true;
    return false;
  }
  emergency->preparedBytes += bytes;
  return emergency->admit(emergency->baseBytes + emergency->preparedBytes);
}

bool RetainPreparedChunks(EmergencyWrapOptions* emergency, size_t count) {
  constexpr size_t kMaximumBytes = 64u * 1024u * 1024u;
  if (count > kMaximumBytes / sizeof(PreparedSpanChunk)) {
    if (emergency) {
      emergency->rejected = true;
    }
    return !emergency;
  }
  return AdmitPreparedBytes(emergency, count * sizeof(PreparedSpanChunk));
}

bool RetainEmergencyPreparation(EmergencyWrapOptions* emergency,
                                const PreparedSpanChunk& prepared) {
  if (!emergency) {
    return true;
  }
  const size_t retained = prepared.shaped.glyphs.capacity() * sizeof(TextBackend::ShapedGlyph) +
                          prepared.faces.capacity() * sizeof(FontHandle) +
                          prepared.shaped.glyphs.size() * sizeof(uint32_t) +
                          prepared.fragments.capacity() * sizeof(PreparedShapingFragment);
  return AdmitPreparedBytes(emergency, retained);
}

bool PrepareEmergencyChunk(const ChunkShaper& shaper, std::string_view text,
                           const ChunkRange& range, EmergencyWrapOptions* emergency,
                           PreparedSpanChunk& prepared) {
  if (!emergency) {
    return true;
  }
  EmergencyChunkPlanner planner(shaper, text, *emergency, range);
  prepared.shaped =
      planner.prepare(range, std::move(prepared.shaped), prepared.faces, prepared.fragments);
  return !emergency->rejected;
}

void PreparePositioningGroups(PreparedSpanChunk& prepared, std::string_view text,
                              const ByteIndexMappings& mappings, std::vector<bool>& groupStarts) {
  prepared.positioningClusters.reserve(prepared.shaped.glyphs.size());
  for (size_t index = 0; index < prepared.shaped.glyphs.size(); ++index) {
    const auto& glyph = prepared.shaped.glyphs[index];
    const std::optional<uint32_t> previous =
        prepared.positioningClusters.empty() ? std::nullopt
                                             : std::optional(prepared.positioningClusters.back());
    const uint32_t positioningCluster = ShapingPositioningCluster(glyph, text, previous);
    prepared.positioningClusters.push_back(positioningCluster);
    if (positioningCluster < mappings.byteToCharIdx.size()) {
      groupStarts[mappings.byteToCharIdx[positioningCluster]] = true;
    }
  }
}

PreparedSpanShaping PrepareSpanShaping(const ChunkShaper& shaper, std::string_view text,
                                       const std::vector<ChunkRange>& ranges,
                                       const ByteIndexMappings& mappings,
                                       EmergencyWrapOptions* emergency = nullptr) {
  PreparedSpanShaping result;
  if (!RetainPreparedChunks(emergency, ranges.size())) {
    return result;
  }
  result.chunks.reserve(ranges.size());
  size_t codepointCount = 0;
  for (size_t pos = 0; pos < text.size(); ++codepointCount) {
    decodeUtf8(text, pos);
  }
  result.groupStarts.resize(codepointCount, false);
  for (const auto& range : ranges) {
    PreparedSpanChunk prepared;
    prepared.shaped = shaper.shape(range, prepared.faces);
    prepared.fragments.push_back(
        {0, prepared.shaped.glyphs.size(), BackwardShapedGroups(prepared.shaped)});
    if (!PrepareEmergencyChunk(shaper, text, range, emergency, prepared)) {
      return result;
    }
    if (!RetainEmergencyPreparation(emergency, prepared)) {
      return result;
    }
    PreparePositioningGroups(prepared, text, mappings, result.groupStarts);
    result.chunks.push_back(std::move(prepared));
  }
  return result;
}

/// Word spacing advances only after every glyph attached to the space group.
bool IsWordSpacingGroupEnd(const PreparedSpanChunk& chunk, size_t index, uint32_t codepoint) {
  return codepoint == 0x20 &&
         (index + 1 == chunk.positioningClusters.size() ||
          chunk.positioningClusters[index] != chunk.positioningClusters[index + 1]);
}

/// Applies internal displacements to the following group, retaining end-of-span carry.
SmallVector<std::optional<Lengthd>, 1> ResolveGroupDisplacements(
    const SmallVector<std::optional<Lengthd>, 1>& values, const std::vector<bool>& groupStarts,
    Lengthd::Extent extent, const TextLayoutParams& params, const FontMetrics& metrics,
    double& pending) {
  SmallVector<std::optional<Lengthd>, 1> result;
  result.resize(groupStarts.size());
  for (size_t index = 0; index < groupStarts.size(); ++index) {
    if (index < values.size() && values[index]) {
      pending += values[index]->toPixels(params.viewBox, metrics, extent);
    }
    if (groupStarts[index]) {
      if (pending != 0.0) {
        result[index] = Lengthd(pending);
      }
      pending = 0.0;
    }
  }
  return result;
}

/// Returns a group's authored position only on its first glyph.
std::optional<Lengthd> PositionForGroup(const SmallVector<std::optional<Lengthd>, 1>& values,
                                        unsigned int index, bool firstGlyph) {
  return firstGlyph && index < values.size() ? values[index] : std::nullopt;
}

/// A valid computed zero retains logical characters without shaping at size zero.
bool HasAddressableSpanText(std::string_view text, float size, double specifiedSize,
                            const std::optional<double>& adjustment) {
  return !text.empty() &&
         (HasRenderableSpanText(text, size) || specifiedSize == 0.0 || adjustment == 0.0);
}

/// A zero used size needs no font scale query.
float UsedSpanEmScale(const TextBackend& backend, FontHandle font, float size) {
  return size > 0.0f ? backend.scaleForEmToPixels(font, size) : 0.0f;
}

constexpr uint32_t VariationTag(char a, char b, char c, char d) {
  return (static_cast<uint32_t>(a) << 24) | (static_cast<uint32_t>(b) << 16) |
         (static_cast<uint32_t>(c) << 8) | static_cast<uint32_t>(d);
}

FontVariationSettings EffectiveFontVariations(
    const components::ComputedTextComponent::TextSpan& span, float usedFontSizePx) {
  constexpr std::array<double, 10> kStretchPercent = {100.0, 50.0,  62.5,  75.0,  87.5,
                                                      100.0, 112.5, 125.0, 150.0, 200.0};
  FontVariationSettings result;
  result.set(VariationTag('w', 'g', 'h', 't'), span.fontWeight, /*automatic=*/true);
  result.set(VariationTag('w', 'd', 't', 'h'),
             kStretchPercent[static_cast<std::size_t>(span.fontStretch)], /*automatic=*/true);
  if (span.fontOpticalSizing) {
    result.set(VariationTag('o', 'p', 's', 'z'), usedFontSizePx);
  }
  if (span.fontStyle.style == FontStyle::Italic) {
    result.set(VariationTag('i', 't', 'a', 'l'), 1.0);
  } else if (span.fontStyle.style == FontStyle::Oblique) {
    // SPEC: CSS Fonts 4 section 2.4: a positive `slnt` slants counterclockwise, unlike a CSS angle.
    result.set(VariationTag('s', 'l', 'n', 't'), -span.fontStyle.obliqueAngleDeg);
  }
  for (const FontVariationAxis& axis : span.fontVariationSettings) {
    result.set(axis.tag, axis.value);
  }
  return result;
}

/// Nonempty unshaped text interrupts kerning; an empty span keeps the previous pair.
void UpdateUnshapedSpanPredecessor(std::string_view text, const TextRun& run, bool kerningEnabled,
                                   uint32_t& previousCodepoint, FontHandle& previousFont,
                                   float& previousSizePx, bool& previousKerning) {
  if (text.empty()) {
    return;
  }
  previousCodepoint = 0;
  previousFont = run.font;
  previousSizePx = run.usedFontSizePx;
  previousKerning = kerningEnabled;
}

}  // namespace

ResolvedTextFont TextEngine::resolveUsedFont(EntityHandle styleOwner, const Box2d& viewBox,
                                             const FontMetrics& fontMetrics) const {
  return resolveUsedInstance(styleOwner, viewBox, fontMetrics).font;
}

ResolvedTextFont TextEngine::resolveUsedFont(const PropertyRegistry& properties,
                                             const Box2d& viewBox,
                                             const FontMetrics& fontMetrics) const {
  return resolveUsedInstance(properties, viewBox, fontMetrics).font;
}

ResolvedTextInstance TextEngine::resolveUsedInstance(EntityHandle styleOwner, const Box2d& viewBox,
                                                     const FontMetrics& fontMetrics) const {
  UTILS_RELEASE_ASSERT(styleOwner.registry() == &registry_);
  const auto* style = registry_.try_get<components::ComputedStyleComponent>(styleOwner.entity());
  if (!style || !style->properties()) {
    return {};
  }
  return resolveUsedInstance(*style->properties(), viewBox, fontMetrics);
}

namespace {

FontHandle ResolveFaceWithSharedCache(
    FontManager& fontManager, PseudoFontCache* engineCache,
    const components::ComputedTextComponent::TextSpan& span,
    const std::shared_ptr<const SmallVector<RcString, 1>>& sharedFamilies,
    const PropertyRegistry& properties) {
  const FontHandle fallback = fontManager.fallbackFont();
  if (engineCache != nullptr && sharedFamilies != nullptr && !sharedFamilies->empty()) {
    const PseudoFontCache::ResolvedFaceKey key{sharedFamilies.get(), span.fontWeight,
                                               span.fontStyle.faceStyle(), span.fontStretch,
                                               fallback};
    if (const auto cached = engineCache->findResolvedFace(key, sharedFamilies)) {
      fontManager.recordDependencies(cached->dependencies);
      return cached->font;
    }
    std::vector<FontFaceDependency> dependencies;
    FontHandle font;
    {
      const auto capture = fontManager.captureDependencies(dependencies);
      font = ResolveSpanFace(fontManager, span, *sharedFamilies, fallback);
    }
    engineCache->storeResolvedFace(key, sharedFamilies, font, std::move(dependencies));
    return font;
  }
  if (const SmallVector<RcString, 1>* stored = properties.fontFamily.getStoredValue()) {
    return ResolveSpanFace(fontManager, span, *stored, fallback);
  }
  const SmallVector<RcString, 1> families = properties.fontFamily.get().value();
  return ResolveSpanFace(fontManager, span, families, fallback);
}

}  // namespace

ResolvedTextInstance TextEngine::resolveUsedInstance(const PropertyRegistry& properties,
                                                     const Box2d& viewBox,
                                                     const FontMetrics& fontMetrics) const {
  components::ComputedTextComponent::TextSpan span;
  span.fontWeight = properties.fontWeight.get().value();
  span.fontStyle = properties.fontStyle.get().value();
  span.fontStretch = static_cast<FontStretch>(properties.fontStretch.get().value());
  span.fontOpticalSizing = properties.fontOpticalSizing.get().value();
  span.fontVariationSettings = properties.fontVariationSettings.get().value();
  const auto sharedFamilies = ScopedSharedFontFamilies::find(&properties.fontFamily);
  if (sharedFamilies != nullptr) {
    syncPseudoFontCache();
  }
  FontHandle font = ResolveFaceWithSharedCache(fontManager_, pseudoFontCache_.get(), span,
                                               sharedFamilies, properties);
  font = selectBackendSafeFont(*backend_, fontManager_, font);
  const float size = CheckedFontSizePx(
      properties.fontSize.get().value().toPixels(viewBox, fontMetrics, Lengthd::Extent::Mixed));
  const float usedSizePx =
      AdjustFontSize(*backend_, font, size, properties.fontSizeAdjust.get().value());
  return {.font = {font, usedSizePx}, .variations = EffectiveFontVariations(span, usedSizePx)};
}

namespace {

/// CSS Values 4 takes an unmeasurable zero as 0.5em wide and 1em tall.
double FallbackChInEm(bool vertical, TextOrientation orientation) {
  return vertical && orientation == TextOrientation::Upright ? 1.0 : 0.5;
}

struct ResolvedFaceUnits {
  double exInEm = 0.5;
  double capInEm = 0.7;
  double chInEm = 0.5;
  double icInEm = 1.0;
  double normalLhInEm = 1.2;
};

const PropertyRegistry* TryEntityStyleProperties(const Registry& registry, Entity target) {
  if (target == entt::null || !registry.valid(target)) {
    return nullptr;
  }
  const auto* style = registry.try_get<components::ComputedStyleComponent>(target);
  return (style && style->properties()) ? &*style->properties() : nullptr;
}

ResolvedFaceUnits MeasureFaceUnitsForProperties(const TextEngine& engine,
                                                const PropertyRegistry& properties,
                                                const Box2d& viewBox, double fontSizePx,
                                                bool vertical) {
  const TextOrientation orientation = isSidewaysWritingMode(properties.writingMode.get().value())
                                          ? TextOrientation::Sideways
                                          : properties.textOrientation.get().value();
  ResolvedFaceUnits units;
  units.chInEm = FallbackChInEm(vertical, orientation);
  if (!(fontSizePx > 0.0)) {
    return units;
  }
  const auto [resolved, variations] = engine.resolveUsedInstance(
      properties, viewBox, FontMetrics::DefaultsWithFontSize(fontSizePx));
  if (!resolved.font) {
    return units;
  }
  const float shapeSize =
      resolved.usedSizePx > 0.0f ? resolved.usedSizePx : static_cast<float>(fontSizePx);
  const TextEngine::CachedFaceUnits cached = engine.cachedFaceUnits(
      resolved.font, shapeSize, fontSizePx, vertical, orientation, variations);
  units.exInEm = cached.exInEm;
  units.capInEm = cached.capInEm;
  units.chInEm = cached.chInEm;
  units.icInEm = cached.icInEm;
  units.normalLhInEm = cached.normalLhInEm;
  return units;
}

ResolvedFaceUnits MeasureFaceUnits(TextBackend&, const TextEngine& engine, Registry& registry,
                                   Entity target, const Box2d& viewBox, double fontSizePx,
                                   bool vertical) {
  if (target == entt::null || !registry.valid(target)) {
    ResolvedFaceUnits units;
    units.chInEm = FallbackChInEm(vertical, TextOrientation::Mixed);
    return units;
  }
  const auto* style = registry.try_get<components::ComputedStyleComponent>(target);
  if (style == nullptr || !style->properties()) {
    ResolvedFaceUnits units;
    units.chInEm = FallbackChInEm(vertical, TextOrientation::Mixed);
    return units;
  }
  const PropertyRegistry& properties = *style->properties();
  if (style->style != nullptr) {
    if (const auto* stored = properties.fontFamily.getStoredValue()) {
      const std::shared_ptr<const SmallVector<RcString, 1>> shared(style->style, stored);
      const ScopedSharedFontFamilies guard(&properties.fontFamily, shared);
      return MeasureFaceUnitsForProperties(engine, properties, viewBox, fontSizePx, vertical);
    }
  }
  return MeasureFaceUnitsForProperties(engine, properties, viewBox, fontSizePx, vertical);
}

bool IsEntityVerticalWritingMode(const Registry& registry, Entity target) {
  const auto* props = TryEntityStyleProperties(registry, target);
  if (!props) {
    return false;
  }
  const WritingMode wm = props->writingMode.get().value();
  return isVertical(wm);
}

double GetEntityFontSizePx(const Registry& registry, Entity target) {
  const auto* props = TryEntityStyleProperties(registry, target);
  if (!props) {
    return 12.0;
  }
  const double px = props->fontSize.get().value().value;
  return (std::isfinite(px) && px >= 0.0) ? px : 12.0;
}

FontMetrics BuildLineHeightEvalMetrics(double fs, double rootFontSizePx,
                                       const ResolvedFaceUnits& face,
                                       const ResolvedFaceUnits& rootUnits, bool rootVertical,
                                       double lhPx, double rootLhPx,
                                       std::optional<Vector2d> viewportSize) {
  FontMetrics evalMetrics;
  evalMetrics.fontSize = fs;
  evalMetrics.rootFontSize = rootFontSizePx;
  evalMetrics.exUnitInEm = face.exInEm;
  evalMetrics.capUnitInEm = face.capInEm;
  evalMetrics.chUnitInEm = face.chInEm;
  evalMetrics.icUnitInEm = face.icInEm;
  evalMetrics.rootExUnitInEm = rootUnits.exInEm;
  evalMetrics.rootCapUnitInEm = rootUnits.capInEm;
  evalMetrics.rootChUnitInEm = rootUnits.chInEm;
  evalMetrics.rootIcUnitInEm = rootUnits.icInEm;
  evalMetrics.rootVerticalWritingMode = rootVertical;
  evalMetrics.lhPx = lhPx;
  evalMetrics.rootLhPx = rootLhPx;
  evalMetrics.viewportSize = viewportSize;
  return evalMetrics;
}

struct LineHeightResolveContext {
  TextBackend& backend;
  const TextEngine& engine;
  Registry& registry;
  Entity rootEntity;
  const Box2d& viewBox;
  std::optional<Vector2d> viewportSize;
  double rootFontSizePx;
  const ResolvedFaceUnits& rootUnits;
  bool rootVertical;
  double rootLhPx;
  bool hasResolvedRootLh = false;
};

double ResolveEntityLineHeightPx(const LineHeightResolveContext& ctx, Entity target, int depth);

double ResolveParentOrNormalLhPx(const LineHeightResolveContext& ctx, Entity parent,
                                 bool needsParent, double normalPx, int depth) {
  if (needsParent && parent != entt::null && ctx.registry.valid(parent)) {
    return ResolveEntityLineHeightPx(ctx, parent, depth + 1);
  }
  return normalPx;
}

Entity WalkAncestorHops(const Registry& registry, Entity start, uint16_t hops) {
  Entity current = start;
  for (uint16_t hop = 0; hop < hops; ++hop) {
    const auto* tree = registry.try_get<donner::components::TreeComponent>(current);
    if (!tree || tree->parent() == entt::null || !registry.valid(tree->parent())) {
      break;
    }
    current = tree->parent();
  }
  return current;
}

double ResolveLengthLineHeightPx(const LineHeightResolveContext& ctx, const LineHeight& lh,
                                 Entity target, Entity parent, double fs,
                                 const ResolvedFaceUnits& face, int depth) {
  if (lh.ancestorHops > 0) {
    const Entity declarer = WalkAncestorHops(ctx.registry, target, lh.ancestorHops);
    if (declarer != target && ctx.registry.valid(declarer)) {
      return ResolveEntityLineHeightPx(ctx, declarer, depth + 1);
    }
  }
  const bool needsParentLh = lh.length.unit == Lengthd::Unit::Lh ||
                             (lh.length.hasMathExpr() && lh.length.mathExpr->usesFontMetricUnit());
  const double normalPx = face.normalLhInEm * fs;
  const double parentLh = ResolveParentOrNormalLhPx(ctx, parent, needsParentLh, normalPx, depth);
  const FontMetrics evalMetrics =
      BuildLineHeightEvalMetrics(fs, ctx.rootFontSizePx, face, ctx.rootUnits, ctx.rootVertical,
                                 parentLh, ctx.rootLhPx, ctx.viewportSize);
  const double px = lh.length.toPixels(ctx.viewBox, evalMetrics, Lengthd::Extent::Y);
  return std::isfinite(px) && px >= 0.0 ? px : normalPx;
}

double ResolveNumberLineHeightMultiplier(const LineHeightResolveContext& ctx, const LineHeight& lh,
                                         Entity target, Entity parent, double fs,
                                         const ResolvedFaceUnits& face, int depth) {
  if (lh.number.isConstant()) {
    return lh.number.constantValue;
  }
  Entity evalTarget = target;
  Entity evalParent = parent;
  double evalFs = fs;
  ResolvedFaceUnits evalFace = face;
  if (lh.ancestorHops > 0) {
    evalTarget = WalkAncestorHops(ctx.registry, target, lh.ancestorHops);
    const auto* tree = ctx.registry.try_get<donner::components::TreeComponent>(evalTarget);
    evalParent = tree ? tree->parent() : entt::null;
    evalFs = GetEntityFontSizePx(ctx.registry, evalTarget);
    evalFace =
        (evalTarget == ctx.rootEntity)
            ? ctx.rootUnits
            : MeasureFaceUnits(ctx.backend, ctx.engine, ctx.registry, evalTarget, ctx.viewBox,
                               evalFs, IsEntityVerticalWritingMode(ctx.registry, evalTarget));
  }
  const double evalNormalPx = evalFace.normalLhInEm * evalFs;
  const double parentLh = ResolveParentOrNormalLhPx(ctx, evalParent, true, evalNormalPx, depth);
  const FontMetrics evalMetrics =
      BuildLineHeightEvalMetrics(evalFs, ctx.rootFontSizePx, evalFace, ctx.rootUnits,
                                 ctx.rootVertical, parentLh, ctx.rootLhPx, ctx.viewportSize);
  return lh.number.evaluate(ctx.viewBox, evalMetrics, LengthExtent::Y);
}

double ResolveEntityLineHeightPx(const LineHeightResolveContext& ctx, Entity target, int depth) {
  if (target == ctx.rootEntity && ctx.hasResolvedRootLh) {
    return ctx.rootLhPx;
  }
  const double fs = GetEntityFontSizePx(ctx.registry, target);
  const ResolvedFaceUnits face =
      (target == ctx.rootEntity)
          ? ctx.rootUnits
          : MeasureFaceUnits(ctx.backend, ctx.engine, ctx.registry, target, ctx.viewBox, fs,
                             IsEntityVerticalWritingMode(ctx.registry, target));
  const double normalPx = face.normalLhInEm * fs;
  const auto* props = (depth <= 256) ? TryEntityStyleProperties(ctx.registry, target) : nullptr;
  if (!props || props->lineHeight.get().value().isNormal()) {
    return normalPx;
  }
  const LineHeight lh = props->lineHeight.get().value();
  const auto* tree = ctx.registry.try_get<donner::components::TreeComponent>(target);
  const Entity parent = tree ? tree->parent() : entt::null;

  if (lh.isLength()) {
    return ResolveLengthLineHeightPx(ctx, lh, target, parent, fs, face, depth);
  }

  const double multiplier =
      ResolveNumberLineHeightMultiplier(ctx, lh, target, parent, fs, face, depth);
  return std::isfinite(multiplier) && multiplier >= 0.0 ? multiplier * fs : normalPx;
}

TextEngine::CachedFaceUnits ScaleCachedFaceUnitsForFontSize(TextEngine::CachedFaceUnits units,
                                                            float shapeSize, double fontSizePx) {
  if (shapeSize > 0.0f && std::isfinite(fontSizePx) && fontSizePx > 0.0) {
    const double ratio = static_cast<double>(shapeSize) / fontSizePx;
    units.exInEm *= ratio;
    units.capInEm *= ratio;
    units.chInEm *= ratio;
    units.icInEm *= ratio;
    units.normalLhInEm *= ratio;
  }
  return units;
}

}  // namespace

double TextEngine::measureAdvanceInEm(FontHandle font, float shapeSize, std::string_view utf8,
                                      bool vertical, TextOrientation orientation,
                                      const FontVariationSettings& variations,
                                      double fallback) const {
  TextBackend::VariationWork work;
  work.budget.glyphOutlineWork = variationWorkLimit_;
  auto run =
      backend_->shapeRunWithVariations(font, shapeSize, utf8, 0, utf8.size(), vertical, orientation,
                                       FontVariant::Normal, false, {variations, &work});
  if (work.budget.rejected) {
    run = backend_->shapeRun(font, shapeSize, utf8, 0, utf8.size(), vertical, orientation,
                             FontVariant::Normal, false);
  }
  if (run.glyphs.size() != 1 || run.glyphs[0].glyphIndex == 0) {
    return fallback;
  }
  const double advance = ShapedInlineAdvance(run.glyphs[0], vertical);
  return advance > 0.0 ? advance / static_cast<double>(shapeSize) : fallback;
}

TextEngine::CachedFaceUnits TextEngine::cachedFaceUnits(
    FontHandle font, float shapeSize, double fontSizePx, bool vertical, TextOrientation orientation,
    const FontVariationSettings& variations) const {
  orientation = UsedOrientation(vertical, orientation);
  const double scaled = std::round(static_cast<double>(shapeSize) * 16.0);
  const uint32_t quantizedSize = (std::isfinite(scaled) && scaled > 0.0)
                                     ? static_cast<uint32_t>(std::min(scaled, 2147483647.0))
                                     : 0u;
  FaceUnitsKey key{.face = (static_cast<uint64_t>(entt::to_integral(font.entity())) << 32) |
                           (static_cast<uint64_t>(quantizedSize) << 1) | (vertical ? 1ULL : 0ULL),
                   .orientation = orientation,
                   .applied = AppliedFontVariations(fontManager_, font, variations)};
  {
    LockGuard lock(faceUnitsCacheMutex_);
    if (const auto it = faceUnitsCache_.find(key); it != faceUnitsCache_.end()) {
      return ScaleCachedFaceUnitsForFontSize(it->second, shapeSize, fontSizePx);
    }
  }

  CachedFaceUnits units;
  units.chInEm = FallbackChInEm(vertical, orientation);
  const FontVMetrics vMetrics = backend_->fontVMetrics(font);
  if (vMetrics.unitsPerEm > 0) {
    const double upem = static_cast<double>(vMetrics.unitsPerEm);
    units.exInEm = vMetrics.xHeight > 0 ? static_cast<double>(vMetrics.xHeight) / upem : 0.5;
    units.capInEm = vMetrics.capHeight > 0 ? static_cast<double>(vMetrics.capHeight) / upem : 0.7;
    const double lineSpan =
        static_cast<double>(vMetrics.ascent - vMetrics.descent + vMetrics.lineGap);
    units.normalLhInEm = lineSpan > 0.0 ? lineSpan / upem : 1.2;
  }
  if (shapeSize > 0.0f) {
    units.chInEm =
        measureAdvanceInEm(font, shapeSize, "0", vertical, orientation, variations, units.chInEm);
    static constexpr std::string_view kWaterIdeograph = "\xE6\xB0\xB4";
    units.icInEm = measureAdvanceInEm(font, shapeSize, kWaterIdeograph, vertical, orientation,
                                      variations, units.icInEm);
  }
  {
    LockGuard lock(faceUnitsCacheMutex_);
    if (faceUnitsCache_.size() >= kMaximumCachedFaceUnits) {
      faceUnitsCache_.clear();
    }
    faceUnitsCache_.emplace(std::move(key), units);
  }
  return ScaleCachedFaceUnitsForFontSize(units, shapeSize, fontSizePx);
}

static void RecordEntityFontMetricDependencies(Registry& registry, FontManager& fontManager,
                                               Entity entity,
                                               std::vector<FontFaceDependency>&& dependencies) {
  if (entity == entt::null || !registry.valid(entity)) {
    return;
  }
  if (dependencies.empty()) {
    registry.remove<components::FontMetricDependenciesComponent>(entity);
    return;
  }
  registry.emplace_or_replace<components::FontMetricDependenciesComponent>(
      entity, std::move(dependencies), fontManager.fontResourceRevision(),
      fontManager.hostFontKey());
}

FontMetrics TextEngine::resolveEntityFontMetrics(Entity entity, const Box2d& viewBox,
                                                 bool recordDependencies) const {
  const auto resolveMetrics = [&]() -> FontMetrics {
    const auto* docCtx = registry_.ctx().find<components::SVGDocumentContext>();
    const Entity rootEntity =
        (docCtx && registry_.valid(docCtx->rootEntity)) ? docCtx->rootEntity : entity;
    std::optional<Vector2d> viewportSize =
        components::StyleSystem::resolveAutomaticViewportSize(registry_);
    if (!viewportSize && !viewBox.isEmpty()) {
      viewportSize = viewBox.size();
    }

    const double rootFontSizePx = GetEntityFontSizePx(registry_, rootEntity);
    const bool rootVertical = IsEntityVerticalWritingMode(registry_, rootEntity);
    const ResolvedFaceUnits rootUnits = MeasureFaceUnits(*backend_, *this, registry_, rootEntity,
                                                         viewBox, rootFontSizePx, rootVertical);
    LineHeightResolveContext lhCtx{*backend_,      *this,
                                   registry_,      rootEntity,
                                   viewBox,        viewportSize,
                                   rootFontSizePx, rootUnits,
                                   rootVertical,   rootUnits.normalLhInEm * rootFontSizePx};
    const double rootLhPx = ResolveEntityLineHeightPx(lhCtx, rootEntity, 0);
    lhCtx.rootLhPx = rootLhPx;
    lhCtx.hasResolvedRootLh = true;

    const bool isRoot = (entity == rootEntity);
    const double entityFontSizePx =
        isRoot ? rootFontSizePx : GetEntityFontSizePx(registry_, entity);
    const ResolvedFaceUnits entityUnits =
        isRoot ? rootUnits
               : MeasureFaceUnits(*backend_, *this, registry_, entity, viewBox, entityFontSizePx,
                                  IsEntityVerticalWritingMode(registry_, entity));
    const double entityLhPx = isRoot ? rootLhPx : ResolveEntityLineHeightPx(lhCtx, entity, 0);

    FontMetrics result;
    result.fontSize = entityFontSizePx;
    result.rootFontSize = rootFontSizePx;
    result.exUnitInEm = entityUnits.exInEm;
    result.capUnitInEm = entityUnits.capInEm;
    result.chUnitInEm = entityUnits.chInEm;
    result.icUnitInEm = entityUnits.icInEm;
    result.lhPx = entityLhPx;
    result.rootExUnitInEm = rootUnits.exInEm;
    result.rootCapUnitInEm = rootUnits.capInEm;
    result.rootChUnitInEm = rootUnits.chInEm;
    result.rootIcUnitInEm = rootUnits.icInEm;
    result.rootLhPx = rootLhPx;
    result.rootVerticalWritingMode = rootVertical;
    result.viewportSize = viewportSize;
    return result;
  };

  if (recordDependencies && entity != entt::null && registry_.valid(entity)) {
    std::vector<FontFaceDependency> dependencies;
    const FontMetrics result = [&]() {
      const auto capture = fontManager_.captureDependencies(dependencies);
      return resolveMetrics();
    }();
    RecordEntityFontMetricDependencies(registry_, fontManager_, entity, std::move(dependencies));
    return result;
  }
  return resolveMetrics();
}

namespace {

double ResolvePropertiesLineHeightPx(const LineHeightResolveContext& ctx, Entity entity,
                                     const PropertyRegistry& properties, double fontSizePx,
                                     const ResolvedFaceUnits& faceUnits, double normalLhPx) {
  const LineHeight lh = properties.lineHeight.get().value();
  if (lh.isNormal()) {
    return normalLhPx;
  }
  const auto* tree = ctx.registry.try_get<donner::components::TreeComponent>(entity);
  const Entity parent = tree ? tree->parent() : entt::null;
  if (lh.isLength()) {
    return ResolveLengthLineHeightPx(ctx, lh, entity, parent, fontSizePx, faceUnits, 0);
  }
  const double mult =
      ResolveNumberLineHeightMultiplier(ctx, lh, entity, parent, fontSizePx, faceUnits, 0);
  const double px = mult * fontSizePx;
  return (std::isfinite(mult) && mult >= 0.0 && std::isfinite(px)) ? px : normalLhPx;
}

}  // namespace

FontMetrics TextEngine::resolveFontMetricsForProperties(Entity entity,
                                                        const PropertyRegistry& properties,
                                                        const Box2d& viewBox) const {
  const auto* docCtx = registry_.ctx().find<components::SVGDocumentContext>();
  const Entity rootEntity =
      (docCtx && registry_.valid(docCtx->rootEntity)) ? docCtx->rootEntity : entity;
  std::optional<Vector2d> viewportSize =
      components::StyleSystem::resolveAutomaticViewportSize(registry_);
  if (!viewportSize && !viewBox.isEmpty()) {
    viewportSize = viewBox.size();
  }

  const double rootFontSizePx = GetEntityFontSizePx(registry_, rootEntity);
  const bool rootVertical = IsEntityVerticalWritingMode(registry_, rootEntity);
  const ResolvedFaceUnits rootUnits = MeasureFaceUnits(*backend_, *this, registry_, rootEntity,
                                                       viewBox, rootFontSizePx, rootVertical);
  LineHeightResolveContext lhCtx{*backend_,      *this,
                                 registry_,      rootEntity,
                                 viewBox,        viewportSize,
                                 rootFontSizePx, rootUnits,
                                 rootVertical,   rootUnits.normalLhInEm * rootFontSizePx};
  const double rootLhPx = ResolveEntityLineHeightPx(lhCtx, rootEntity, 0);
  lhCtx.rootLhPx = rootLhPx;
  lhCtx.hasResolvedRootLh = true;

  const double rawFontSizePx = properties.fontSize.get().value().value;
  const double fontSizePx =
      (std::isfinite(rawFontSizePx) && rawFontSizePx >= 0.0) ? rawFontSizePx : 12.0;
  const WritingMode wm = properties.writingMode.get().value();
  const bool vertical = isVertical(wm);
  const ResolvedFaceUnits faceUnits =
      MeasureFaceUnitsForProperties(*this, properties, viewBox, fontSizePx, vertical);
  const double normalLhPx = faceUnits.normalLhInEm * fontSizePx;

  FontMetrics result = BuildLineHeightEvalMetrics(fontSizePx, rootFontSizePx, faceUnits, rootUnits,
                                                  rootVertical, normalLhPx, rootLhPx, viewportSize);
  result.lhPx =
      ResolvePropertiesLineHeightPx(lhCtx, entity, properties, fontSizePx, faceUnits, normalLhPx);
  return result;
}

namespace {

bool HasInitialTextPosition(const SmallVector<std::optional<Lengthd>, 1>& positions) {
  return !positions.empty() && positions.front().has_value();
}

/// Whether the font draws the text of \p pair with a required ligature, or with the forms that some
/// fonts use instead of one. \p pair is a range of bidi span \p span.
bool HasRequiredBidiLigature(const ChunkShaper& shaper, NormalBidiPlan& plan, size_t span,
                             const ChunkRange& pair, TextOrientation orientation,
                             TextBackend::ShapingContext::WorkBudget& work) {
  const auto contexts = plan.items(span, pair);
  if (contexts.size() != 1) {
    return false;
  }
  TextBackend::ShapingContext context = contexts.front()->shaping;
  context.work = &work;
  const auto shape = [&] {
    std::vector<FontHandle> faces;
    const auto shaped = shaper.shapeFragment(pair, &context, faces,
                                             contexts.front()->orientation.value_or(orientation));
    return EmergencyAnalysisKeys(shaped, faces);
  };
  const auto original = shape();
  context.suppressRligForAnalysis = true;
  context.suppressOptionalSubstitutions = true;
  const auto withoutLigatures = shape();
  return work.rejected || original != withoutLigatures;
}

class TextLayoutInvocation {
public:
  TextLayoutInvocation(Registry& registry, FontManager& fontManager, TextBackend& backend,
                       const components::ComputedTextComponent& text,
                       const TextLayoutParams& params, TextPathMeasurements& textPathMeasurements,
                       bool* resourceRejected = nullptr,
                       std::size_t* fallbackCoverageEntries = nullptr,
                       std::size_t* bidiRunCandidates = nullptr,
                       std::optional<size_t> bidiRunCandidateLimit = std::nullopt,
                       std::size_t* declaredFamilyListBuilds = nullptr,
                       std::size_t variationWorkLimit = fonts::kMaximumGlyphOutlineWork,
                       std::optional<FirstWrapBreak>* firstWrapBreak = nullptr,
                       PseudoFontCache* engineCache = nullptr,
                       std::size_t* resolvedSpanFaceMisses = nullptr)
      : registry_(registry),
        fontManager_(fontManager),
        backend_(backend),
        text_(text),
        params_(params),
        textPathMeasurements_(textPathMeasurements),
        resourceRejected_(resourceRejected),
        fallbackCoverageEntries_(fallbackCoverageEntries),
        declaredFamilyListBuilds_(declaredFamilyListBuilds),
        firstWrapBreak_(firstWrapBreak),
        engineCache_(engineCache),
        resolvedSpanFaceMisses_(resolvedSpanFaceMisses),
        normalBidi_(registry, bidiRunCandidates, bidiRunCandidateLimit) {
    variationWork_.budget.glyphOutlineWork = variationWorkLimit;
  }

  /// Lays the text out.
  /// @param orderBidiText Whether to give right-to-left text its visual order. Otherwise the text
  ///   stays in logical order, which takes no memory beyond that of left-to-right text.
  std::vector<TextRun> run(bool orderBidiText) {
    resolveBaseFont();
    if (orderBidiText && !prepareBidi()) {
      return rejectLayout();
    }
    prepareWrapping();
    for (const auto& span : text_.spans) {
      layoutSpan(span);
    }
    finishTextPath();
    if (normalBidi_.enabled && !placeNormalBidi()) {
      return rejectLayout();
    }
    applyInlineWrap();
    if (!applyFinalAdjustments()) {
      return rejectLayout();
    }
    ApplyPostTextPathTranslations(runs_, text_, postPathBoundaries_);
    if (!isVertical(params_.writingMode)) {
      // INVARIANT: The line is complete before its marks turn. A turned mark is not at its pen
      // position, which `textLength`, line breaks and `text-anchor` read.
      RotateHorizontalMarks(runs_);
    }
    if (params_.writingMode == WritingMode::SidewaysLr) {
      turnFlatGlyphsToSidewaysLr();
    }
    reportFallbackWork();
    if (variationWork_.budget.rejected) {
      return rejectLayout();
    }
    return std::move(runs_);
  }

  /// Whether \ref run gave up because ordering the text exceeds a limit, and the text can still be
  /// laid out in logical order.
  bool exceedsBidiLimits() const {
    return !normalBidi_.exceedsTextSize &&
           (normalBidi_.budget.rejected || normalBidi_.work.rejected);
  }

private:
  using TextSpan = components::ComputedTextComponent::TextSpan;

  bool prepareBidi() {
    return normalBidi_.prepare(text_, params_) && admitBidiGlyphs(normalBidi_.characters.size());
  }

  static bool allowsEmergencyWrap(const TextSpan& span) {
    return span.overflowWrap != OverflowWrap::Normal && AllowsSoftWrap(span.whiteSpace) &&
           !span.pathSpline;
  }

  /// Finds the line break opportunities that shaping and bidi placement need.
  void prepareWrapping() {
    if (!(params_.inlineSizePx > 0.0)) {
      return;
    }
    prepareEmergency_ = std::any_of(text_.spans.begin(), text_.spans.end(), allowsEmergencyWrap);
    if (prepareEmergency_ || normalBidi_.enabled) {
      softWraps_ = SoftWrapOpportunities(text_);
    }
  }

  /// Reports that the layout exceeded a work limit, and returns no runs.
  std::vector<TextRun> rejectLayout() {
    if (resourceRejected_) {
      *resourceRejected_ = true;
    }
    return {};
  }

  void turnFlatGlyphsToSidewaysLr() {
    for (TextRun& run : runs_) {
      if (run.onPath) {
        continue;
      }
      for (TextGlyph& glyph : run.glyphs) {
        TurnGlyphHalfway(glyph, -180.0);
      }
    }
  }

  /// Hands the fallback work counts of this layout to the engine's test counters.
  void reportFallbackWork() {
    if (fallbackCoverageEntries_) {
      *fallbackCoverageEntries_ = fallbackCoverage_.entries();
    }
    if (declaredFamilyListBuilds_) {
      *declaredFamilyListBuilds_ = declaredFamilies_.builds();
    }
  }

  struct SpanState {
    SpanState() = default;
    SpanState(const SpanState&) = delete;
    SpanState& operator=(const SpanState&) = delete;
    SpanState(SpanState&&) = delete;
    SpanState& operator=(SpanState&&) = delete;

    const TextSpan* span = nullptr;
    TextRun run;
    /// Aliases source text or owned shaping buffers for this immovable stack frame.
    std::string_view text;
    std::string controlShapingText;
    std::optional<text_transform::FullWidthText> fullWidthText;
    EmergencyWrapOptions emergency;
    std::vector<bool> unitStarts;
    FontHandle font;
    double specifiedFontSizePx = 0.0;
    float fontSizePx = 0.0f;
    float scale = 0.0f;
    std::optional<double> fontSizeAdjust;
    bool vertical = false;
    TextOrientation orientation = TextOrientation::Mixed;
    bool fontKerning = true;
    double defaultY = 0.0;
    double verticalBaselineOffset = 0.0;
    /// Index in \ref run of the last glyph of vertical text that advances the pen.
    std::optional<size_t> lastAdvancingGlyph;
    double penX = 0.0;
    double penY = 0.0;
    double initialInlineDisplacement = 0.0;
    double runPenStartX = 0.0;
    double runPenStartY = 0.0;
    SmallVector<std::optional<Lengthd>, 1> xList;
    SmallVector<std::optional<Lengthd>, 1> yList;
    SmallVector<std::optional<Lengthd>, 1> dxList;
    SmallVector<std::optional<Lengthd>, 1> dyList;
    std::vector<ChunkRange> chunkRanges;
    std::vector<bool> forcedSeparators;
    ByteIndexMappings indexMappings;
    PreparedSpanShaping shaping;
    uint32_t lastCodepoint = 0;
    FontHandle lastFont;        ///< Face of the last laid-out glyph.
    bool lastSideways = false;  ///< Whether vertical text rotates the last laid-out glyph.
    double pathBoundaryKern = 0.0;
    uint32_t previousChunkCodepoint = 0;
    bool previousChunkSideways = false;
    FontHandle previousChunkFont;
    float previousChunkFontSizePx = 0.0f;
    FontVariationSettings previousChunkVariations;
    bool previousChunkKerning = true;
  };

  struct KernAdjustment {
    double value = 0.0;
    bool applied = false;
  };

  void resolveBaseFont() {
    baseFont_ = FindFirstAvailableFont(fontManager_, params_.fontFamilies);
    if (!baseFont_) {
      baseFont_ = fontManager_.defaultFont();
    }
    baseFontSizePx_ = CheckedFontSizePx(
        params_.fontSize.toPixels(params_.viewBox, params_.fontMetrics, Lengthd::Extent::Mixed));
  }

  bool startsDifferentTextPath(const TextSpan& span) const {
    return firstPathRun_ && !span.hidden &&
           (!span.pathSpline || span.textPathSourceEntity == entt::null ||
            span.textPathSourceEntity != previousTextPathSource_);
  }

  void layoutSpan(const TextSpan& span) {
    if (startsDifferentTextPath(span)) {
      finishTextPath();
    }
    if (span.hidden || span.textPathFailed) {
      commitHiddenSpan();
      return;
    }

    SpanState state;
    prepareSpan(span, state);
    if (!HasAddressableSpanText(state.text, state.fontSizePx, state.specifiedFontSizePx,
                                state.fontSizeAdjust)) {
      commitUnshapedSpan(state);
      return;
    }

    if (!prepareShaping(state)) {
      commitUnshapedSpan(state);
      return;
    }
    layoutChunks(state);
    commitShapedSpan(state);
  }

  void commitHiddenSpan() {
    runExtents_.push_back({0.0, 0.0, 0.0, 0.0});
    runCrossShifts_.push_back(0.0);
    runs_.emplace_back();
  }

  void prepareSpan(const TextSpan& span, SpanState& state) {
    previousSpanCodepoint_ =
        KerningPredecessorForScope(previousSpanPathSource_, span, previousSpanCodepoint_);
    state.span = &span;
    state.text = std::string_view(span.text.data() + span.start, span.end - span.start);
    prepareSpanFont(state);
    prepareSpanPen(state);
    state.fontKerning = span.fontKerning.value_or(params_.fontKerning) != FontKerning::None;
  }

  void prepareSpanFont(SpanState& state) {
    const TextSpan& span = *state.span;
    state.font = resolveSpanFaceCached(span);
    state.specifiedFontSizePx = ResolvedSpanFontSizePx(span, params_);
    state.fontSizePx = CheckedFontSizePx(state.specifiedFontSizePx);
    state.font = selectBackendSafeFont(backend_, fontManager_, state.font);
    state.fontSizeAdjust = span.fontSizeAdjust.value_or(params_.fontSizeAdjust);
    state.fontSizePx = AdjustFontSize(backend_, state.font, state.fontSizePx, state.fontSizeAdjust);
    state.run.font = state.font;
    state.run.usedFontSizePx = state.fontSizePx;
    state.run.fontVariationSettings = EffectiveFontVariations(span, state.fontSizePx);
    state.run.writingMode = params_.writingMode;
    state.scale = UsedSpanEmScale(backend_, state.font, state.fontSizePx);
  }

  double effectiveBaselineShift(const SpanState& state) const {
    const bool pathLineIsHorizontal =
        isSidewaysWritingMode(params_.writingMode) && state.span->pathSpline;
    if ((!isVertical(params_.writingMode) || pathLineIsHorizontal) &&
        state.span->alignmentBaseline != DominantBaseline::Auto) {
      return computeBaselineShift(state.span->alignmentBaseline, backend_.fontVMetrics(state.font),
                                  state.scale);
    }
    return 0.0;
  }

  /// Distance from the alphabetic to the central baseline, which CSS Inline 3 Appendix A.2 places
  /// halfway between ideographic-over and -under. Without those metrics this uses the unnormalized
  /// ascent/descent midpoint, the A.2 CJK fallback that Chromium and resvg also use.
  /// @param metrics Vertical metrics of the face drawing the glyph.
  /// @param scale Em-to-pixel scale of that face.
  double verticalCentralOriginOffset(const FontVMetrics& metrics, float scale) const {
    return computeBaselineShift(DominantBaseline::Central, metrics, scale);
  }

  /// Whether lines align their content by the central baseline, as the vertical typographic modes
  /// do. The `sideways-*` modes are horizontal typographic modes, which use the alphabetic one.
  bool usesCentralLineBaseline() const {
    return isVertical(params_.writingMode) && !isSidewaysWritingMode(params_.writingMode);
  }

  /// Distance toward line-over that aligning \p baseline with the line's baseline moves a box.
  /// @param baseline Baseline of the box to align.
  /// @param metrics Vertical metrics of the box's face.
  /// @param scale Em-to-pixel scale of that face.
  double alignmentCrossShift(DominantBaseline baseline, const FontVMetrics& metrics,
                             float scale) const {
    if (!usesCentralLineBaseline()) {
      return -computeBaselineShift(baseline, metrics, scale);
    }
    const bool usesCentralOrigin =
        baseline == DominantBaseline::Auto || baseline == DominantBaseline::Central ||
        baseline == DominantBaseline::UseScript || baseline == DominantBaseline::ResetSize ||
        baseline == DominantBaseline::NoChange;
    return usesCentralOrigin ? 0.0
                             : verticalCentralOriginOffset(metrics, scale) -
                                   computeBaselineShift(baseline, metrics, scale);
  }

  double resolveVerticalBaselineOffset(const SpanState& state, double baselineShift) const {
    if (!state.vertical || state.span->pathSpline) {
      return 0.0;
    }
    // SPEC: CSS Writing Modes 4 section 6.4: line-over is right, so shifts toward it add to X.
    // Only sideways-lr differs; it is laid out as sideways-rl and turned later.
    return alignmentCrossShift(state.span->alignmentBaseline, backend_.fontVMetrics(state.font),
                               state.scale) +
           baselineShift;
  }

  void prepareSpanPen(SpanState& state) {
    const TextSpan& span = *state.span;
    state.vertical = isVertical(params_.writingMode);
    state.orientation = UsedSpanOrientation(span, params_.writingMode);
    state.penX = haveCurrentPosition_ ? currentPenX_ : 0.0;
    const double baselineShift =
        computeSpanBaselineShiftPx(backend_, span, state.font, state.scale, params_);
    state.verticalBaselineOffset = resolveVerticalBaselineOffset(state, baselineShift);
    state.defaultY =
        effectiveBaselineShift(state) - (state.vertical && !span.pathSpline ? 0.0 : baselineShift);
    state.penY =
        haveCurrentPosition_ ? currentPenY_ - previousDefaultY_ + state.defaultY : state.defaultY;
    state.xList = span.xList;
    state.yList = span.yList;
    if (span.pathSpline && !state.vertical) {
      state.yList.clear();
    }
    state.dxList = span.dxList;
    state.dyList = span.dyList;
    if (span.startsNewChunk || !haveCurrentPosition_) {
      const bool absoluteX = HasInitialTextPosition(state.xList);
      const bool absoluteY = HasInitialTextPosition(state.yList);
      state.initialInlineDisplacement = spanStartInlineDisplacement(state);
      consumeSpanStartPositions(state);
      chunkBoundaries_.push_back({runs_.size(), 0, span.textAnchor, absoluteX, absoluteY});
      chunkBoundaries_.back().authoredShift = state.initialInlineDisplacement;
    }
  }

  double spanStartInlineDisplacement(const SpanState& state) const {
    const auto& values = state.vertical ? state.dyList : state.dxList;
    return !values.empty() && values[0]
               ? values[0]->toPixels(params_.viewBox, SpanFontMetrics(*state.span, params_),
                                     state.vertical ? Lengthd::Extent::Y : Lengthd::Extent::X)
               : 0.0;
  }

  void consumeSpanStartPositions(SpanState& state) const {
    const FontMetrics& metrics = SpanFontMetrics(*state.span, params_);
    if (!state.xList.empty() && state.xList[0]) {
      state.penX = state.xList[0]->toPixels(params_.viewBox, metrics, Lengthd::Extent::X);
      state.xList[0].reset();
    }
    if (!state.dxList.empty() && state.dxList[0]) {
      state.penX += state.dxList[0]->toPixels(params_.viewBox, metrics, Lengthd::Extent::X);
      state.dxList[0].reset();
    }
    if (!state.yList.empty() && state.yList[0]) {
      state.penY =
          state.yList[0]->toPixels(params_.viewBox, metrics, Lengthd::Extent::Y) + state.defaultY;
      state.yList[0].reset();
    }
    if (!state.dyList.empty() && state.dyList[0]) {
      state.penY += state.dyList[0]->toPixels(params_.viewBox, metrics, Lengthd::Extent::Y);
      state.dyList[0].reset();
    }
  }

  /// Distance toward line-over from the line's baseline to the baseline of a span's box.
  static double spanCrossShift(const SpanState& state) {
    return state.vertical && !state.span->pathSpline ? state.verticalBaselineOffset
                                                     : -state.defaultY;
  }

  void commitUnshapedSpan(SpanState& state) {
    currentPenX_ = state.penX;
    currentPenY_ = state.penY;
    previousDefaultY_ = state.defaultY;
    haveCurrentPosition_ = true;
    UpdateUnshapedSpanPredecessor(state.text, state.run, state.fontKerning, previousSpanCodepoint_,
                                  previousSpanFont_, previousSpanFontSizePx_, previousSpanKerning_);
    runExtents_.push_back({state.penX, state.penY, state.penX, state.penY});
    runCrossShifts_.push_back(spanCrossShift(state));
    runs_.push_back(std::move(state.run));
  }

  bool prepareFullWidthShapingText(SpanState& state) {
    if (normalBidi_.enabled) {
      state.text = normalBidi_.spanText(state.span - text_.spans.data());
      return true;
    }
    if (state.span->textTransform == TextTransform::FullWidth) {
      const bool preserveSpaces =
          state.span->preservesSpaces || PreservesSpaces(state.span->whiteSpace);
      if (text_transform::NeedsFullWidth(state.text, preserveSpaces)) {
        state.fullWidthText = text_transform::MakeFullWidth(state.text, preserveSpaces);
        if (!state.fullWidthText) {
          return false;
        }
        state.text = state.fullWidthText->text;
      }
    }
    return true;
  }

  bool rejectEmergencySpan(SpanState& state) {
    state.run.refused = true;
    if (resourceRejected_) {
      *resourceRejected_ = true;
    }
    return false;
  }

  bool prepareEmergencyBoundaries(SpanState& state) {
    if (!prepareEmergency_) {
      return true;
    }
    state.emergency.reservation.family = TextPathResourceFamily(registry_);
    if (state.text.size() > (64u * 1024u * 1024u) / 96u) {
      return rejectEmergencySpan(state);
    }
    state.emergency.baseBytes = state.text.size() * 96u;
    if (!state.emergency.admit(state.emergency.baseBytes)) {
      return rejectEmergencySpan(state);
    }
    if (state.span->pathSpline) {
      graphemeUnits_ = GraphemeBreaker();
    }
    for (size_t byte = 0; byte < state.text.size();) {
      state.unitStarts.push_back(graphemeUnits_.breakBefore(decodeUtf8(state.text, byte)));
    }
    if (state.span->pathSpline) {
      graphemeUnits_ = GraphemeBreaker();
    }
    return true;
  }

  void prepareControlShapingText(SpanState& state) {
    if (state.text.find_first_of(kBlankShapingControls) != std::string_view::npos) {
      // INVARIANT: Shape controls as blank glyphs instead of removing them. Line layout and the DOM
      // methods need their byte clusters.
      state.controlShapingText = std::string(state.text);
      for (char& c : state.controlShapingText) {
        if (IsBlankShapingControl(static_cast<unsigned char>(c))) {
          c = ' ';
        }
      }
      state.text = state.controlShapingText;
    }
  }

  bool endsFlatFlow(const TextSpan& span) const {
    size_t index = static_cast<size_t>(&span - text_.spans.data());
    while (++index < text_.spans.size()) {
      const auto& next = text_.spans[index];
      if (next.hidden || next.textPathFailed || next.end <= next.start) {
        continue;
      }
      return next.pathSpline.has_value() ||
             ForcesLineBreak(next.text.data()[next.start], next.whiteSpace);
    }
    return true;
  }

  /// Records where the line breaker and emergency wrapping may break the span.
  void recordEmergencyBreaks(SpanState& state, size_t spanIndex) const {
    for (size_t byte = 0; byte < state.text.size();) {
      const size_t start = byte;
      decodeUtf8(state.text, byte);
      const size_t character = state.indexMappings.byteToCharIdx[start];
      if (state.unitStarts[character]) {
        state.emergency.boundaries.push_back(static_cast<uint32_t>(start));
      }
      const size_t sourceByte =
          state.fullWidthText ? state.fullWidthText->sourceByteOffsets[character] : start;
      if (softWraps_.allowsBreakBefore(spanIndex, sourceByte)) {
        state.emergency.softBreaks.push_back(static_cast<uint32_t>(start));
      }
    }
  }

  EmergencyWrapOptions* emergencyOptions(SpanState& state, size_t spanIndex) {
    const TextSpan& span = *state.span;
    EmergencyWrapOptions* emergency = nullptr;
    // INVARIANT: Bidi text keeps the shapes of the unbroken text and breaks only between its
    // clusters, so shaping gets no wrapping options for it.
    if (prepareEmergency_ && !normalBidi_.enabled && allowsEmergencyWrap(span)) {
      state.emergency.measure = params_.inlineSizePx;
      state.emergency.firstLineIndent = firstFlatShaping_ ? TextAreaIndent(params_) : 0.0;
      state.emergency.letterSpacing = span.letterSpacingPx;
      state.emergency.wordSpacing = span.wordSpacingPx;
      state.emergency.backend = &backend_;
      state.emergency.whiteSpace = span.whiteSpace;
      state.emergency.endOfFlow = endsFlatFlow(span);
      state.emergency.logicalText =
          state.fullWidthText
              ? std::string_view(state.fullWidthText->text)
              : std::string_view(span.text.data() + span.start, span.end - span.start);
      state.emergency.halfCh = state.emergency.logicalText.find('\t') != std::string_view::npos
                                   ? HalfChAdvance(&backend_, state.run, state.vertical,
                                                   state.orientation, variationWork_)
                                   : 0.0;
      state.emergency.fontSizePx = state.fontSizePx;
      state.emergency.vertical = state.vertical;
      state.emergency.orientation = state.orientation;
      state.emergency.incomingLine = incomingWrapLine(state, state.emergency.incomingLineIndent);
      state.emergency.incomingByte =
          state.chunkRanges.empty() ? 0 : state.chunkRanges.front().byteStart;
      recordEmergencyBreaks(state, spanIndex);
      emergency = &state.emergency;
    }
    return emergency;
  }

  /// True when this span's first glyph cannot continue the line earlier spans left: a text path
  /// run ends the flow, the text after the `::first-line` starts here, or the span starts with an
  /// absolute inline-axis position.
  bool startsFreshWrapLine(const SpanState& state) const {
    if (runs_.empty() || runs_.back().onPath || state.span->forceWrapBreakBefore) {
      return true;
    }
    const bool startsHere =
        !chunkBoundaries_.empty() && chunkBoundaries_.back().runIndex == runs_.size();
    return startsHere &&
           (state.vertical ? chunkBoundaries_.back().absoluteY : chunkBoundaries_.back().absoluteX);
  }

  /// Bounds the lookback so per-span planning stays linear in document size. The count stops as
  /// soon as it passes the bound, so a long run list costs at most the bound per span.
  bool exceedsIncomingLookback() const {
    constexpr size_t kMaxIncomingWrapItems = 4096;
    if (runs_.size() > kMaxIncomingWrapItems) {
      return true;
    }
    size_t items = runs_.size();
    for (const auto& run : runs_) {
      items += run.glyphs.size();
      if (items > kMaxIncomingWrapItems) {
        return true;
      }
    }
    return false;
  }

  /// Glyphs that earlier spans leave on the line this span continues, as the inline-size pass will
  /// place them. Beyond the lookback bound the span plans its backward words against an empty line.
  std::vector<WrappingGlyph> incomingWrapLine(const SpanState& state, double& indent) const {
    indent = 0.0;
    if (startsFreshWrapLine(state) || exceedsIncomingLookback()) {
      return {};
    }
    auto flat = CollectWrappingGlyphs(runs_, text_, softWraps_, isVertical(params_.writingMode),
                                      &backend_, chunkBoundaries_, variationWork_);
    if (flat.empty() || flat.back().isBreak()) {
      return {};
    }
    ResolveWrappingOrigins(flat, inlineDisplacements_);
    AssignWrappingLines(flat, params_.inlineSizePx, TextAreaIndent(params_));
    indent = flat.back().line == 0 ? TextAreaIndent(params_) : 0.0;
    return LastWrappingLine(flat);
  }

  /// The bidi text of a span with the line breaks that end a paragraph, which otherwise shape as
  /// spaces. Empty when the span has none. A line break inside a paragraph stays a space, because
  /// layout breaks the lines of a paragraph after shaping.
  std::string bidiTextWithParagraphBreaks(const SpanState& state) const {
    std::string result;
    if (!normalBidi_.enabled) {
      return result;
    }
    const auto& range = normalBidi_.spans[state.span - text_.spans.data()];
    for (size_t index = range.first; index < range.end; ++index) {
      if (!NormalBidiPlan::endsParagraph(normalBidi_.characters[index])) {
        continue;
      }
      if (result.empty()) {
        result = std::string(state.text);
      }
      result[normalBidi_.characters[index].byte - range.byte] = kParagraphBreak;
    }
    return result;
  }

  /// Blocks emergency breaks inside the lam-alef sequences for which the font has a required
  /// ligature.
  void blockBidiLigatureBreaks(SpanState& state, size_t spanIndex, const ChunkShaper& shaper) {
    const TextSpan& span = *state.span;
    if (!prepareEmergency_ || !normalBidi_.enabled || !allowsEmergencyWrap(span)) {
      return;
    }
    TextBackend::ShapingContext::WorkBudget work{state.text.size() * 512 + 512,
                                                 state.text.size() * 8 + 8};
    for (const ChunkRange& range : state.chunkRanges) {
      LamAlefCandidate candidate;
      for (size_t byte = range.byteStart; byte < range.byteEnd;) {
        const size_t start = byte;
        if (candidate.consume(decodeUtf8(state.text, byte), start) &&
            HasRequiredBidiLigature(shaper, normalBidi_, spanIndex, {candidate.start, byte},
                                    state.orientation, work)) {
          for (size_t inner = candidate.start + 1; inner < byte; ++inner) {
            state.emergency.blocked.push_back(static_cast<uint32_t>(inner));
          }
        }
      }
    }
  }

  void prepareShapingRanges(SpanState& state) const {
    const std::string paragraphText = bidiTextWithParagraphBreaks(state);
    const std::string_view text = paragraphText.empty() ? state.text : paragraphText;
    state.chunkRanges = FindSpanShapingRanges(*state.span, text, state.xList, state.yList);
    state.forcedSeparators = FindForcedShapingSeparators(*state.span, text, state.chunkRanges);
  }

  ClusterFallback makeClusterFallback(const TextSpan& span) {
    const std::span<const RcString> families = span.fontFamilyList().empty()
                                                   ? std::span<const RcString>(params_.fontFamilies)
                                                   : span.fontFamilyList();
    const std::shared_ptr<const SmallVector<RcString, 1>> shared =
        span.fontFamilyList().empty() ? nullptr : span.fontFamilies;
    return ClusterFallback{fontManager_,
                           fallbackCoverage_,
                           declaredFamilies_,
                           families,
                           span.fontWeight,
                           static_cast<int>(span.fontStyle.faceStyle()),
                           static_cast<int>(span.fontStretch),
                           engineCache_,
                           shared};
  }

  bool prepareShaping(SpanState& state) {
    if (!prepareFullWidthShapingText(state)) {
      return false;
    }
    if (!prepareEmergencyBoundaries(state)) {
      return false;
    }
    prepareShapingRanges(state);
    prepareControlShapingText(state);
    state.runPenStartX = state.penX;
    state.runPenStartY = state.penY;
    state.indexMappings = buildByteIndexMappings(state.text);
    const TextSpan& span = *state.span;
    const size_t spanIndex = static_cast<size_t>(state.span - text_.spans.data());
    std::optional<PreparedSpanChunk> cachedHead = takeCachedCrossSpanChunk(spanIndex, state.text);
    const ClusterFallback fallback = makeClusterFallback(span);
    const ChunkShaper shaper(backend_, variationWork_, state.run, state.text, state.vertical,
                             state.orientation, span.fontVariant, span.fontSynthesisSmallCaps,
                             state.fontKerning, fallback,
                             normalBidi_.enabled ? &normalBidi_ : nullptr, spanIndex,
                             span.openTypeLanguageTags, span.letterSpacingPx != 0.0);
    state.shaping = shapeSpanChunks(state, spanIndex, shaper, fallback, std::move(cachedHead));
    blockBidiLigatureBreaks(state, spanIndex, shaper);
    state.run.shapedWithPreviousRun =
        !state.shaping.chunks.empty() && state.shaping.chunks.front().shapedWithPreviousSpan;
    state.run.joinedRightToLeft = state.run.shapedWithPreviousRun &&
                                  state.shaping.chunks.front().shaped.backward.value_or(false);
    if (state.emergency.rejected || normalBidi_.budget.rejected || normalBidi_.work.rejected) {
      return rejectEmergencySpan(state);
    }
    donner::CompactSort(state.emergency.visualLineStarts.begin(),
                        state.emergency.visualLineStarts.end());
    donner::CompactSort(state.emergency.hanging.begin(), state.emergency.hanging.end());
    donner::CompactSort(state.emergency.trimmed.begin(), state.emergency.trimmed.end());
    donner::CompactSort(state.emergency.blocked.begin(), state.emergency.blocked.end());
    state.emergency.blocked.erase(
        std::unique(state.emergency.blocked.begin(), state.emergency.blocked.end()),
        state.emergency.blocked.end());
    state.dxList = ResolveGroupDisplacements(
        state.span->pathSpline ? state.span->dxList : state.dxList, state.shaping.groupStarts,
        Lengthd::Extent::X, params_, SpanFontMetrics(*state.span, params_), pendingDx_);
    state.dyList = ResolveGroupDisplacements(
        state.span->pathSpline ? state.span->dyList : state.dyList, state.shaping.groupStarts,
        Lengthd::Extent::Y, params_, SpanFontMetrics(*state.span, params_), pendingDy_);
    state.previousChunkCodepoint = previousSpanCodepoint_;
    state.previousChunkSideways = previousSpanSideways_;
    state.previousChunkFont = previousSpanFont_;
    state.previousChunkFontSizePx = previousSpanFontSizePx_;
    state.previousChunkVariations = previousSpanVariations_;
    state.previousChunkKerning = previousSpanKerning_;
    return true;
  }

  void layoutChunks(SpanState& state) {
    for (size_t chunkIndex = 0; chunkIndex < state.chunkRanges.size(); ++chunkIndex) {
      layoutChunk(state, chunkIndex);
    }
  }

  void layoutChunk(SpanState& state, size_t chunkIndex) {
    const PreparedSpanChunk& prepared = state.shaping.chunks[chunkIndex];
    const KernAdjustment crossKern = resolveCrossKern(state, chunkIndex);
    std::optional<unsigned int> previousPositionedGroup;
    for (const auto& fragment : prepared.fragments) {
      const auto yOverride = chunkYOverride(state, chunkIndex, fragment.backward);
      const size_t end = fragment.firstGlyph + fragment.glyphCount;
      for (size_t glyphIndex = fragment.firstGlyph; glyphIndex < end; ++glyphIndex) {
        layoutGlyph(state, chunkIndex, glyphIndex, yOverride, crossKern, previousPositionedGroup);
      }
    }
    updateChunkPredecessor(state, prepared);
  }

  std::optional<double> chunkYOverride(const SpanState& state, size_t chunkIndex,
                                       bool backward) const {
    if (!backward || chunkIndex == 0) {
      return std::nullopt;
    }
    const size_t byteStart = state.chunkRanges[chunkIndex].byteStart;
    const unsigned int firstChar = byteStart < state.indexMappings.byteToCharIdx.size()
                                       ? state.indexMappings.byteToCharIdx[byteStart]
                                       : 0;
    if (firstChar >= state.yList.size() || !state.yList[firstChar]) {
      return std::nullopt;
    }
    return state.yList[firstChar]->toPixels(params_.viewBox, SpanFontMetrics(*state.span, params_),
                                            Lengthd::Extent::Y) +
           state.defaultY;
  }

  bool isForcedSeparator(const SpanState& state, size_t chunkIndex) const {
    return chunkIndex < state.forcedSeparators.size() && state.forcedSeparators[chunkIndex];
  }

  KernAdjustment resolveCrossKern(const SpanState& state, size_t chunkIndex) const {
    if (isForcedSeparator(state, chunkIndex)) {
      return {};
    }
    if (chunkIndex > 0) {
      return resolveCrossChunkKern(state, chunkIndex);
    }
    return resolveCrossSpanKern(state);
  }

  /// The orientation to kern the first glyph of a chunk with, after a glyph that is rotated if
  /// \p previousSideways, or nullopt when the two are not kerned. The chunk must have glyphs.
  std::optional<TextOrientation> firstPairOrientation(const SpanState& state, size_t chunkIndex,
                                                      bool previousSideways) const {
    if (!state.vertical) {
      return state.orientation;
    }
    const PreparedSpanChunk& prepared = state.shaping.chunks[chunkIndex];
    size_t cluster = prepared.positioningClusters.front();
    return KernedPairOrientation(previousSideways,
                                 IsGlyphSideways(state.orientation, prepared.shaped.glyphs.front(),
                                                 decodeUtf8(state.text, cluster)));
  }

  KernAdjustment resolveCrossChunkKern(const SpanState& state, size_t chunkIndex) const {
    const auto& glyphs = state.shaping.chunks[chunkIndex].shaped.glyphs;
    if (state.previousChunkCodepoint == 0 || glyphs.empty()) {
      return {};
    }
    size_t firstByte = state.chunkRanges[chunkIndex].byteStart;
    const uint32_t firstCodepoint = decodeUtf8(state.text, firstByte);
    const auto orientation = firstPairOrientation(state, chunkIndex, state.previousChunkSideways);
    const double value =
        orientation && state.fontKerning && state.previousChunkKerning
            ? backend_.crossSpanKernWithVariations(
                  state.previousChunkFont, state.previousChunkFontSizePx,
                  state.shaping.chunks[chunkIndex].drawingFace(0, state.font), state.fontSizePx,
                  state.previousChunkCodepoint, firstCodepoint, state.vertical, *orientation,
                  nullptr, {state.previousChunkVariations, &variationWork_})
            : 0.0;
    return {value, true};
  }

  /// Whether two runs draw their faces at the same variation coordinates, so that one pair
  /// adjustment suits both. Requested axes that a face does not have are irrelevant.
  bool sameInstance(FontHandle previous, const FontVariationSettings& previousVariations,
                    FontHandle current, const FontVariationSettings& currentVariations) const {
    return previousVariations == currentVariations ||
           AppliedFontVariations(fontManager_, previous, previousVariations) ==
               AppliedFontVariations(fontManager_, current, currentVariations);
  }

  KernAdjustment resolveCrossSpanKern(const SpanState& state) const {
    if (state.shaping.chunks.front().shapedWithPreviousSpan ||
        StartsNewKerningChunk(*state.span, state.vertical) || previousSpanCodepoint_ == 0 ||
        state.shaping.chunks.front().shaped.glyphs.empty()) {
      return {};
    }
    const ChunkRange& chunk = state.chunkRanges.front();
    size_t firstByte = chunk.byteStart;
    const uint32_t firstCodepoint = decodeUtf8(state.text, firstByte);
    const FontHandle firstFace = state.shaping.chunks.front().drawingFace(0, state.font);
    if (!sameInstance(previousSpanFont_, previousSpanVariations_, firstFace,
                      state.run.fontVariationSettings)) {
      return {};
    }
    TextBackend::ShapingContext context{chunk.byteStart, chunk.byteEnd - chunk.byteStart};
    context.openTypeLanguageTags = state.span->openTypeLanguageTags;
    const auto orientation = firstPairOrientation(state, 0, previousSpanSideways_);
    const bool compatible =
        orientation && previousSpanOrientation_ == state.orientation &&
        CompatibleKerningRuns(
            fontManager_, firstFace, state.run.usedFontSizePx,
            EffectiveSmallCapsVariant(backend_, firstFace, state.span->fontVariant,
                                      state.span->fontSynthesisSmallCaps, state.text,
                                      chunk.byteStart, chunk.byteEnd - chunk.byteStart,
                                      state.vertical, state.orientation, &context),
            previousSpanFont_, previousSpanFontSizePx_, previousSpanFontVariant_, state.fontKerning,
            previousSpanKerning_);
    const double value =
        compatible ? backend_.crossSpanKernWithVariations(
                         previousSpanFont_, previousSpanFontSizePx_, firstFace, state.fontSizePx,
                         previousSpanCodepoint_, firstCodepoint, state.vertical, *orientation,
                         nullptr, {previousSpanVariations_, &variationWork_})
                   : 0.0;
    return {value, true};
  }

  void layoutGlyph(SpanState& state, size_t chunkIndex, size_t glyphIndex,
                   const std::optional<double>& yOverride, const KernAdjustment& crossKern,
                   std::optional<unsigned int>& previousPositionedGroup) {
    const PreparedSpanChunk& prepared = state.shaping.chunks[chunkIndex];
    const uint32_t positioningCluster = prepared.positioningClusters[glyphIndex];
    size_t clusterPosition = positioningCluster;
    const uint32_t codepoint = decodeUtf8(state.text, clusterPosition);
    if (BidiParagraph::IsControl(codepoint)) {
      return;
    }
    const unsigned int charIndex = positioningCluster < state.indexMappings.byteToCharIdx.size()
                                       ? state.indexMappings.byteToCharIdx[positioningCluster]
                                       : 0;
    const bool applyPosition = previousPositionedGroup != charIndex;
    previousPositionedGroup = charIndex;
    const auto groupX = PositionForGroup(state.xList, charIndex, applyPosition);
    const auto groupY = PositionForGroup(state.yList, charIndex, applyPosition);
    const auto groupDx = PositionForGroup(state.dxList, charIndex, applyPosition);
    const auto groupDy = PositionForGroup(state.dyList, charIndex, applyPosition);
    recordInlineDisplacement(state, chunkIndex, glyphIndex, groupDx, groupDy);
    if (state.vertical) {
      layoutVerticalGlyph(state, chunkIndex, glyphIndex, codepoint, charIndex, positioningCluster,
                          groupX, groupY, groupDx, groupDy, crossKern);
    } else {
      layoutHorizontalGlyph(state, chunkIndex, glyphIndex, codepoint, charIndex, positioningCluster,
                            groupX, groupY, groupDx, groupDy, yOverride, crossKern);
    }
    state.lastCodepoint = isForcedSeparator(state, chunkIndex) ? 0 : codepoint;
    state.lastFont = prepared.drawingFace(glyphIndex, state.font);
  }

  void recordInlineDisplacement(const SpanState& state, size_t chunkIndex, size_t glyphIndex,
                                const std::optional<Lengthd>& dx,
                                const std::optional<Lengthd>& dy) {
    const auto& value = state.vertical ? dy : dx;
    const FontMetrics& metrics = SpanFontMetrics(*state.span, params_);
    double distance =
        value ? value->toPixels(params_.viewBox, metrics,
                                state.vertical ? Lengthd::Extent::Y : Lengthd::Extent::X)
              : 0.0;
    if (chunkIndex == 0 && glyphIndex == 0) {
      distance += state.initialInlineDisplacement;
    }
    if (distance != 0.0) {
      inlineDisplacements_.push_back({runs_.size(), state.run.glyphs.size(), distance});
    }
  }

  void recordChunkBoundary(const SpanState& state, size_t chunkIndex, size_t glyphIndex,
                           bool hasAbsoluteX, bool hasAbsoluteY) {
    if ((hasAbsoluteX || hasAbsoluteY) && !(chunkIndex == 0 && glyphIndex == 0)) {
      chunkBoundaries_.push_back({runs_.size(), state.run.glyphs.size(), state.span->textAnchor,
                                  hasAbsoluteX, hasAbsoluteY});
    }
  }

  void applyVerticalPosition(SpanState& state, size_t glyphIndex,
                             const TextBackend::ShapedGlyph& shapedGlyph,
                             const std::optional<Lengthd>& groupX,
                             const std::optional<Lengthd>& groupY,
                             const std::optional<Lengthd>& groupDx,
                             const std::optional<Lengthd>& groupDy,
                             const KernAdjustment& crossKern) const {
    const FontMetrics& metrics = SpanFontMetrics(*state.span, params_);
    if (groupY) {
      state.penY = groupY->toPixels(params_.viewBox, metrics, Lengthd::Extent::Y);
    }
    if (groupDy) {
      state.penY += groupDy->toPixels(params_.viewBox, metrics, Lengthd::Extent::Y);
    }
    if (groupX) {
      state.penX = groupX->toPixels(params_.viewBox, metrics, Lengthd::Extent::X);
    }
    if (groupDx) {
      state.penX += groupDx->toPixels(params_.viewBox, metrics, Lengthd::Extent::X);
    }
    if (!groupX && !groupY) {
      if (glyphIndex == 0 && crossKern.applied) {
        state.penY += crossKern.value;
        state.pathBoundaryKern = crossKern.value;
      } else if (glyphIndex != 0) {
        state.penY += shapedGlyph.yKern;
      }
    }
  }

  double rotationFor(const TextSpan& span, unsigned int charIndex, double baseRotation) const {
    if (charIndex < span.rotateList.size()) {
      return span.rotateList[charIndex] + baseRotation;
    }
    if (!span.rotateList.empty()) {
      return span.rotateList.back() + baseRotation;
    }
    return baseRotation;
  }

  void orientVerticalGlyph(const SpanState& state, const TextBackend::ShapedGlyph& shapedGlyph,
                           uint32_t codepoint, unsigned int charIndex, TextGlyph& glyph) const {
    const FontHandle face = glyph.font ? glyph.font : state.font;
    if (IsGlyphSideways(state.orientation, shapedGlyph, codepoint)) {
      glyph.yAdvance = shapedGlyph.xAdvance > 0 ? shapedGlyph.xAdvance : shapedGlyph.yAdvance;
      glyph.xPosition -= shapedGlyph.yOffset;
      glyph.yPosition += shapedGlyph.xOffset;
      if (usesCentralLineBaseline()) {
        // INVARIANT: A fallback glyph centers on its own face's central baseline.
        const float scale =
            glyph.font ? UsedSpanEmScale(backend_, face, state.fontSizePx) : state.scale;
        glyph.xPosition -= verticalCentralOriginOffset(backend_.fontVMetrics(face), scale);
      }
      glyph.rotateDegrees = rotationFor(*state.span, charIndex, 90.0);
      glyph.sideways = true;
      return;
    }

    glyph.yAdvance = shapedGlyph.yAdvance > 0
                         ? shapedGlyph.yAdvance
                         : (shapedGlyph.xAdvance == 0 ? 0.0 : state.fontSizePx);
    glyph.xPosition = state.penX + shapedGlyph.xOffset;
    glyph.yPosition = state.penY + shapedGlyph.yOffset;
    glyph.verticalOriginOffset = shapedGlyph.yOffset;
    glyph.rotateDegrees = rotationFor(*state.span, charIndex, 0.0);
  }

  bool suppressesEmergencySpacing(const SpanState& state, uint32_t cluster) const {
    return std::binary_search(state.emergency.trimmed.begin(), state.emergency.trimmed.end(),
                              cluster);
  }

  /// Returns the letter and word spacing after a glyph.
  double spacingAfter(const SpanState& state, const PreparedSpanChunk& prepared, size_t glyphIndex,
                      uint32_t codepoint) const {
    if (suppressesEmergencySpacing(state, prepared.shaped.glyphs[glyphIndex].cluster)) {
      return 0.0;
    }
    const double letter = backend_.isCursive(codepoint) ? 0.0 : state.span->letterSpacingPx;
    const bool endsWord = IsWordSpacingGroupEnd(prepared, glyphIndex, codepoint);
    return letter + (endsWord ? state.span->wordSpacingPx : 0.0);
  }

  void layoutVerticalGlyph(SpanState& state, size_t chunkIndex, size_t glyphIndex,
                           uint32_t codepoint, unsigned int charIndex, uint32_t positioningCluster,
                           const std::optional<Lengthd>& groupX,
                           const std::optional<Lengthd>& groupY,
                           const std::optional<Lengthd>& groupDx,
                           const std::optional<Lengthd>& groupDy, const KernAdjustment& crossKern) {
    const PreparedSpanChunk& prepared = state.shaping.chunks[chunkIndex];
    const auto& shapedGlyph = prepared.shaped.glyphs[glyphIndex];
    recordChunkBoundary(state, chunkIndex, glyphIndex, groupX.has_value(), groupY.has_value());
    applyVerticalPosition(state, glyphIndex, shapedGlyph, groupX, groupY, groupDx, groupDy,
                          crossKern);
    TextGlyph glyph;
    glyph.glyphIndex = shapedGlyph.glyphIndex;
    glyph.xPosition = state.penX;
    glyph.yPosition = state.penY;
    glyph.xAdvance = 0;
    glyph.fontSizeScale = shapedGlyph.fontSizeScale;
    glyph.cluster = shapedGlyph.cluster;
    glyph.positioningCluster = positioningCluster;
    glyph.font = prepared.face(glyphIndex);
    orientVerticalGlyph(state, shapedGlyph, codepoint, charIndex, glyph);
    glyph.verticalCrossOffset = glyph.xPosition - state.penX;
    glyph.verticalInlineOffset = glyph.yPosition - state.penY;
    glyph.xPosition += state.verticalBaselineOffset;
    rotateDetachedVerticalMark(state, glyph);
    state.run.refused = state.run.refused || shapedGlyph.searchRefused;
    if (state.span->pathSpline) {
      glyph.xPosition -= state.penX;
      glyph.yPosition -= state.penY;
      glyph.xKern = shapedGlyph.yKern;
    }
    recordBidiPlacement(state, prepared, glyphIndex, codepoint, positioningCluster, glyph);
    glyph.trailingSpacing = spacingAfter(state, prepared, glyphIndex, codepoint);
    if (glyph.yAdvance != 0.0) {
      state.lastAdvancingGlyph = state.run.glyphs.size();
    }
    state.run.glyphs.push_back(glyph);
    state.lastSideways = glyph.sideways;
    state.penY += glyph.yAdvance;
    state.penY += glyph.trailingSpacing;
  }

  /// Turns the offset of a combining mark from its base by the authored rotation, so that the mark
  /// stays on its turned base.
  void rotateDetachedVerticalMark(const SpanState& state, TextGlyph& glyph) const {
    // INVARIANT: Bidirectional placement turns the marks itself, after it moved their bases.
    // Turning them here as well would apply the rotation twice.
    if (normalBidi_.enabled || state.span->pathSpline || glyph.yAdvance != 0.0 ||
        glyph.rotateDegrees == (glyph.sideways ? 90.0 : 0.0)) {
      return;
    }
    if (state.lastAdvancingGlyph) {
      const TextGlyph& base = state.run.glyphs[*state.lastAdvancingGlyph];
      if (GetPositioningCluster(base) == GetPositioningCluster(glyph)) {
        rotateVerticalMark(glyph, base);
      }
    }
  }

  void applyHorizontalKerning(SpanState& state, size_t glyphIndex,
                              const TextBackend::ShapedGlyph& shapedGlyph, bool hasAbsoluteX,
                              bool hasAbsoluteY, const KernAdjustment& crossKern) const {
    if (hasAbsoluteX || hasAbsoluteY) {
      return;
    }
    if (glyphIndex == 0 && crossKern.applied) {
      state.penX += crossKern.value;
      state.pathBoundaryKern = crossKern.value;
    } else if (glyphIndex != 0) {
      state.penX += shapedGlyph.xKern;
    }
  }

  void applyHorizontalPosition(SpanState& state, const std::optional<Lengthd>& groupX,
                               const std::optional<Lengthd>& groupY,
                               const std::optional<Lengthd>& groupDx,
                               const std::optional<Lengthd>& groupDy,
                               const std::optional<double>& yOverride) const {
    const FontMetrics& metrics = SpanFontMetrics(*state.span, params_);
    if (groupX) {
      state.penX = groupX->toPixels(params_.viewBox, metrics, Lengthd::Extent::X);
    }
    if (groupDx) {
      state.penX += groupDx->toPixels(params_.viewBox, metrics, Lengthd::Extent::X);
    }
    if (yOverride) {
      state.penY = *yOverride;
    } else if (groupY) {
      state.penY = groupY->toPixels(params_.viewBox, metrics, Lengthd::Extent::Y) + state.defaultY;
    }
    if (groupDy) {
      state.penY += groupDy->toPixels(params_.viewBox, metrics, Lengthd::Extent::Y);
    }
  }

  TextGlyph makeHorizontalGlyph(const SpanState& state, const TextBackend::ShapedGlyph& shapedGlyph,
                                uint32_t positioningCluster, unsigned int charIndex) const {
    TextGlyph glyph;
    glyph.glyphIndex = shapedGlyph.glyphIndex;
    glyph.xPosition =
        state.span->pathSpline ? shapedGlyph.xOffset : state.penX + shapedGlyph.xOffset;
    glyph.yPosition =
        state.span->pathSpline ? shapedGlyph.yOffset : state.penY + shapedGlyph.yOffset;
    glyph.xAdvance = shapedGlyph.xAdvance;
    glyph.yAdvance = shapedGlyph.yAdvance;
    glyph.xKern = shapedGlyph.xKern;
    glyph.horizontalPenOffset = Vector2d(shapedGlyph.xOffset, shapedGlyph.yOffset);
    glyph.fontSizeScale = shapedGlyph.fontSizeScale;
    glyph.cluster = shapedGlyph.cluster;
    glyph.positioningCluster = positioningCluster;
    glyph.rotateDegrees = rotationFor(*state.span, charIndex, 0.0);
    return glyph;
  }

  void layoutHorizontalGlyph(SpanState& state, size_t chunkIndex, size_t glyphIndex,
                             uint32_t codepoint, unsigned int charIndex,
                             uint32_t positioningCluster, const std::optional<Lengthd>& groupX,
                             const std::optional<Lengthd>& groupY,
                             const std::optional<Lengthd>& groupDx,
                             const std::optional<Lengthd>& groupDy,
                             const std::optional<double>& yOverride,
                             const KernAdjustment& crossKern) {
    const PreparedSpanChunk& prepared = state.shaping.chunks[chunkIndex];
    const auto& shapedGlyph = prepared.shaped.glyphs[glyphIndex];
    const bool hasAbsoluteX = groupX.has_value();
    const bool hasAbsoluteY = groupY.has_value();
    recordChunkBoundary(state, chunkIndex, glyphIndex, hasAbsoluteX, hasAbsoluteY);
    applyHorizontalKerning(state, glyphIndex, shapedGlyph, hasAbsoluteX, hasAbsoluteY, crossKern);
    applyHorizontalPosition(state, groupX, groupY, groupDx, groupDy, yOverride);
    TextGlyph glyph = makeHorizontalGlyph(state, shapedGlyph, positioningCluster, charIndex);
    glyph.font = prepared.face(glyphIndex);
    state.run.refused = state.run.refused || shapedGlyph.searchRefused;
    recordBidiPlacement(state, prepared, glyphIndex, codepoint, positioningCluster, glyph);
    glyph.trailingSpacing = spacingAfter(state, prepared, glyphIndex, codepoint);
    state.run.glyphs.push_back(glyph);
    state.penX += shapedGlyph.xAdvance;
    state.penX += glyph.trailingSpacing;
  }

  void recordBidiPlacement(const SpanState& state, const PreparedSpanChunk& prepared,
                           size_t glyphIndex, uint32_t codepoint, uint32_t positioningCluster,
                           const TextGlyph& glyph) {
    if (!normalBidi_.enabled || state.span->pathSpline) {
      return;
    }
    const size_t span = state.span - text_.spans.data();
    const auto character = normalBidi_.characterAt(span, positioningCluster);
    if (!character || !admitNextBidiGlyph()) {
      normalBidi_.reject();
      return;
    }
    double spacing = backend_.isCursive(codepoint) ? 0 : state.span->letterSpacingPx;
    if (IsWordSpacingGroupEnd(prepared, glyphIndex, codepoint)) {
      spacing += state.span->wordSpacingPx;
    }
    const auto& shaped = prepared.shaped.glyphs[glyphIndex];
    bidiPlacements_.push_back({runs_.size(), state.run.glyphs.size(), *character,
                               state.vertical ? glyph.xPosition - state.penX : shaped.xOffset,
                               state.vertical ? glyph.yPosition - state.penY : shaped.yOffset,
                               state.vertical ? shaped.yKern : shaped.xKern,
                               state.vertical ? glyph.yAdvance : shaped.xAdvance, spacing,
                               state.defaultY});
  }

  void updateChunkPredecessor(SpanState& state, const PreparedSpanChunk& prepared) const {
    if (prepared.shaped.glyphs.empty()) {
      return;
    }
    state.previousChunkCodepoint = state.lastCodepoint;
    state.previousChunkSideways = state.lastSideways;
    state.previousChunkFont = prepared.drawingFace(prepared.shaped.glyphs.size() - 1, state.font);
    state.previousChunkFontSizePx = state.fontSizePx;
    state.previousChunkVariations = state.run.fontVariationSettings;
    state.previousChunkKerning = state.fontKerning;
  }

  void updateSpanPredecessor(const SpanState& state) {
    previousSpanCodepoint_ = state.lastCodepoint;
    previousSpanSideways_ = state.lastSideways;
    previousSpanFont_ = state.lastFont ? state.lastFont : state.font;
    previousSpanFontSizePx_ = state.fontSizePx;
    previousSpanVariations_ = state.run.fontVariationSettings;
    previousSpanKerning_ = state.fontKerning;
    if (state.lastCodepoint != 0 && !state.chunkRanges.empty()) {
      const ChunkRange& chunk = state.chunkRanges.back();
      TextBackend::ShapingContext context{chunk.byteStart, chunk.byteEnd - chunk.byteStart};
      context.openTypeLanguageTags = state.span->openTypeLanguageTags;
      previousSpanFontVariant_ = EffectiveSmallCapsVariant(
          backend_, previousSpanFont_, state.span->fontVariant, state.span->fontSynthesisSmallCaps,
          state.text, chunk.byteStart, chunk.byteEnd - chunk.byteStart, state.vertical,
          state.orientation, &context);
    }
    previousSpanOrientation_ = state.orientation;
    previousSpanPathSource_ = SpanKerningPathSource(*state.span);
  }

  void updateCurrentPen(const SpanState& state) {
    currentPenX_ = state.penX;
    currentPenY_ = state.penY;
    previousDefaultY_ = state.defaultY;
    haveCurrentPosition_ = true;
  }

  void recordBidiPathClusters(SpanState& state, size_t first) {
    if (!normalBidi_.enabled || normalBidi_.budget.rejected) {
      return;
    }
    const size_t spanIndex = state.span - text_.spans.data();
    auto& clusters = pathStaging_.clusters;
    for (size_t index = first; index < clusters.size(); ++index) {
      auto& cluster = clusters[index];
      const auto character = normalBidi_.characterAt(
          spanIndex, GetPositioningCluster(state.run.glyphs[cluster.glyphStart]));
      if (!character || !normalBidi_.budget.consume(normalBidi_.budget.remaining.glyphs,
                                                    cluster.glyphEnd - cluster.glyphStart)) {
        normalBidi_.reject();
        return;
      }
      const auto& source = normalBidi_.characters[*character];
      for (size_t glyph = cluster.glyphStart; glyph < cluster.glyphEnd; ++glyph) {
        state.run.glyphs[glyph].rightToLeft = source.level % 2 != 0;
      }
      const double previousEnd = index == 0 ? 0.0
                                            : clusters[index - 1].pathOffset +
                                                  clusters[index - 1].advance +
                                                  clusters[index - 1].bidi->trailingSpacing;
      const double boundaryKern = index == first ? state.pathBoundaryKern : 0.0;
      const double letter =
          backend_.isCursive(source.codepoint) ? 0.0 : state.span->letterSpacingPx;
      const double word = source.codepoint == 0x20 ? state.span->wordSpacingPx : 0.0;
      cluster.bidi = BidiPathPlacement{
          *character, cluster.pathOffset - previousEnd - boundaryKern, letter + word,
          TextPathDisplacement(state.dyList, cluster.charIndex, params_,
                               SpanFontMetrics(*state.span, params_), Lengthd::Extent::Y),
          state.defaultY};
    }
  }

  /// Records how a path span moves the flat pen. Must run before the pen advances past the span.
  void recordBidiPathPen(const SpanState& state) {
    if (!normalBidi_.enabled) {
      return;
    }
    const Vector2d start = haveCurrentPosition_
                               ? Vector2d(currentPenX_, currentPenY_ - previousDefaultY_)
                               : Vector2d::Zero();
    const Vector2d end(state.penX, state.penY - state.defaultY);
    const auto [absoluteX, absoluteY] = normalBidi_.absoluteAxes(*state.span, runs_.size());
    bidiPathPens_.push_back({runs_.size(), start, end, absoluteX, absoluteY});
  }

  void stageTextPathSpan(SpanState& state) {
    if (!firstPathRun_) {
      firstPathRun_ = runs_.size();
      previousTextPathSource_ = state.span->textPathSourceEntity;
    }
    const std::string_view logicalText =
        normalBidi_.enabled   ? state.text
        : state.fullWidthText ? std::string_view(state.fullWidthText->text)
                              : std::string_view(state.span->text.data() + state.span->start,
                                                 state.span->end - state.span->start);
    const size_t firstCluster = pathStaging_.clusters.size();
    StageTextPathRun(state.run, runs_.size(), *state.span, logicalText, state.indexMappings,
                     params_, backend_, state.defaultY, state.dxList, state.dyList,
                     state.pathBoundaryKern, pathStaging_);
    recordBidiPathClusters(state, firstCluster);
    state.run.onPath = true;
  }

  /// Restore source byte indices only after shaping and path staging have consumed transformed
  /// text.
  void restoreSourceClusters(SpanState& state) const {
    if (normalBidi_.enabled) {
      const size_t span = state.span - text_.spans.data();
      for (auto& glyph : state.run.glyphs) {
        if (const auto index = normalBidi_.characterAt(span, glyph.cluster)) {
          glyph.cluster = normalBidi_.characters[*index].sourceByte;
        }
        if (glyph.positioningCluster) {
          if (const auto index = normalBidi_.characterAt(span, *glyph.positioningCluster)) {
            glyph.positioningCluster = normalBidi_.characters[*index].sourceByte;
          }
        }
      }
      return;
    }
    if (!state.fullWidthText) {
      return;
    }
    // INVARIANT: Run this after positioning and path staging, which need the map that it reuses.
    auto byteToSourceByte = std::move(state.indexMappings.byteToCharIdx);
    size_t scalar = 0;
    for (size_t byte = 0; byte < state.text.size();) {
      const size_t start = byte;
      decodeUtf8(state.text, byte);
      std::fill(byteToSourceByte.begin() + start, byteToSourceByte.begin() + byte,
                state.fullWidthText->sourceByteOffsets[scalar++]);
    }
    const auto sourceCluster = [&state, &byteToSourceByte](uint32_t byte) -> uint32_t {
      if (byte >= byteToSourceByte.size()) {
        return static_cast<uint32_t>(state.span->end - state.span->start);
      }
      return byteToSourceByte[byte];
    };
    for (auto& glyph : state.run.glyphs) {
      glyph.cluster = sourceCluster(glyph.cluster);
      if (glyph.positioningCluster) {
        glyph.positioningCluster = sourceCluster(*glyph.positioningCluster);
      }
    }
  }

  void applyHangingAdvance(const SpanState& state, TextGlyph& glyph, uint32_t cluster,
                           bool first) const {
    const auto hanging =
        std::lower_bound(state.emergency.hanging.begin(), state.emergency.hanging.end(), cluster,
                         [](const auto& item, uint32_t value) { return item.first < value; });
    if (hanging != state.emergency.hanging.end() && hanging->first == cluster) {
      glyph.hangingBefore = true;
      const double advance = first ? hanging->second : 0.0;
      if (state.vertical) {
        glyph.yAdvance = advance;
      } else {
        glyph.xAdvance = advance;
      }
    }
  }

  /// Returns the text position of a line break before the glyph at \p index, which starts its
  /// cluster. Backward glyphs without bidi layout break at the end of the cluster. Bidi text breaks
  /// in logical order, so there it is always the start.
  uint32_t emergencyBoundary(const SpanState& state, const std::vector<uint32_t>& clusters,
                             size_t index) const {
    const uint32_t cluster = GetPositioningCluster(state.run.glyphs[index]);
    const bool backward = index != 0 && !normalBidi_.enabled &&
                          GetPositioningCluster(state.run.glyphs[index - 1]) > cluster;
    return backward ? *std::upper_bound(clusters.begin(), clusters.end(), cluster) : cluster;
  }

  void recordEmergencyBoundaries(SpanState& state) const {
    if (state.unitStarts.empty() || state.span->pathSpline) {
      return;
    }
    std::vector<uint32_t> clusters;
    clusters.reserve(state.run.glyphs.size() + 1);
    for (const auto& glyph : state.run.glyphs) {
      clusters.push_back(GetPositioningCluster(glyph));
    }
    clusters.push_back(static_cast<uint32_t>(state.text.size()));
    donner::CompactSort(clusters.begin(), clusters.end());
    clusters.erase(std::unique(clusters.begin(), clusters.end()), clusters.end());
    const auto& mapping = state.indexMappings.byteToCharIdx;
    for (size_t index = 0; index < state.run.glyphs.size(); ++index) {
      auto& glyph = state.run.glyphs[index];
      const uint32_t cluster = GetPositioningCluster(glyph);
      const bool first =
          index == 0 || cluster != GetPositioningCluster(state.run.glyphs[index - 1]);
      applyHangingAdvance(state, glyph, cluster, first);
      if (!first) {
        continue;
      }
      const uint32_t boundary = emergencyBoundary(state, clusters, index);
      if (boundary < mapping.size()) {
        glyph.emergencyBreakBefore = state.unitStarts[mapping[boundary]] &&
                                     !std::binary_search(state.emergency.blocked.begin(),
                                                         state.emergency.blocked.end(), boundary);
      }
      glyph.emergencyLineStart =
          std::binary_search(state.emergency.visualLineStarts.begin(),
                             state.emergency.visualLineStarts.end(), cluster);
    }
  }

  void commitShapedSpan(SpanState& state) {
    if (!state.span->pathSpline && !state.run.glyphs.empty()) {
      firstFlatShaping_ = false;
    }
    recordEmergencyBoundaries(state);
    if (state.span->pathSpline) {
      recordBidiPathPen(state);
    }
    updateSpanPredecessor(state);
    updateCurrentPen(state);
    if (state.span->pathSpline) {
      stageTextPathSpan(state);
    }
    restoreSourceClusters(state);
    runExtents_.push_back({state.runPenStartX, state.runPenStartY, state.penX, state.penY});
    runCrossShifts_.push_back(spanCrossShift(state));
    runs_.push_back(std::move(state.run));
  }

  bool isClosedTextPath(const Path::MeasuredPath& measuredPath, const TextSpan& span) const {
    const double length = measuredPath.pathLength();
    return measuredPath.valid() && std::isfinite(length) && length > 0.0 &&
           IsSingleClosedTextPath(*span.pathSpline);
  }

  bool canRetainTextPath(const std::optional<size_t>& measuredBytes, bool clustersFit,
                         size_t clusterBytes) const {
    return measuredBytes && clustersFit && *measuredBytes <= kMaximumDeferredTextPathBytes &&
           clusterBytes <= kMaximumDeferredTextPathBytes - *measuredBytes &&
           deferredTextPathBytes_ <= kMaximumDeferredTextPathBytes - *measuredBytes - clusterBytes;
  }

  void retainTextPath(TextPathMeasurement& measurement, bool closed, size_t retainedBytes) {
    deferredTextPathBytes_ += retainedBytes;
    deferredTextPaths_.push_back(
        {*firstPathRun_, runs_.size(), measurement, closed, std::move(pathStaging_.clusters)});
  }

  void discardTextPathRuns() {
    for (size_t runIndex = *firstPathRun_; runIndex < runs_.size(); ++runIndex) {
      runs_[runIndex].glyphs.clear();
    }
  }

  void resetTextPathState() {
    pathStaging_.clusters.clear();
    firstPathRun_.reset();
    previousTextPathSource_ = entt::null;
    pathStaging_.advance = 0.0;
    pathStaging_.dy = 0.0;
    previousSpanCodepoint_ = 0;
  }

  std::optional<std::pair<size_t, size_t>> textPathLocalCapacity() const {
    if (pathStaging_.clusters.capacity() >
        kMaximumDeferredTextPathBytes / sizeof(TextPathCluster)) {
      return std::nullopt;
    }
    const size_t clusterBytes = pathStaging_.clusters.capacity() * sizeof(TextPathCluster);
    if (deferredTextPathBytes_ > kMaximumDeferredTextPathBytes ||
        clusterBytes > kMaximumDeferredTextPathBytes - deferredTextPathBytes_) {
      return std::nullopt;
    }
    return std::pair(kMaximumDeferredTextPathBytes - deferredTextPathBytes_ - clusterBytes,
                     clusterBytes);
  }

  /// Accumulates perpendicular path `dy` shifts in logical character order before visual
  /// reordering, so a shift on a later logical character never leaks onto earlier logical
  /// characters in right-to-left runs.
  static void resolveBidiPathBaselineOffsets(std::vector<TextPathCluster>& clusters) {
    const auto logicalOrder = [](const TextPathCluster& a, const TextPathCluster& b) {
      return std::tuple(a.bidi->character, a.runIndex, a.glyphStart) <
             std::tuple(b.bidi->character, b.runIndex, b.glyphStart);
    };
    if (!std::is_sorted(clusters.begin(), clusters.end(), logicalOrder)) {
      donner::CompactSort(clusters.begin(), clusters.end(), logicalOrder);
    }
    double normal = 0.0;
    std::optional<size_t> previousCharacter;
    for (auto& cluster : clusters) {
      const auto& placement = *cluster.bidi;
      if (previousCharacter != placement.character) {
        normal += placement.normalDisplacement;
        previousCharacter = placement.character;
      }
      cluster.baselineOffset = normal + placement.baseline;
    }
  }

  void applyBidiPathOrder() {
    if (!normalBidi_.enabled || normalBidi_.budget.rejected || pathStaging_.clusters.empty()) {
      return;
    }
    auto& clusters = pathStaging_.clusters;
    resolveBidiPathBaselineOffsets(clusters);
    const auto rank = [&](const TextPathCluster& cluster) {
      const auto& source = normalBidi_.characters[cluster.bidi->character];
      return std::tuple(source.paragraph, source.rank, cluster.runIndex, cluster.glyphStart);
    };
    const auto precedes = [&](const TextPathCluster& a, const TextPathCluster& b) {
      return rank(a) < rank(b);
    };
    if (!std::is_sorted(clusters.begin(), clusters.end(), precedes)) {
      donner::CompactSort(clusters.begin(), clusters.end(), precedes);
    }
    // INVARIANT: Do this for clusters already in visual order too. The first visual cluster takes
    // the logical origin.
    double advance = 0.0;
    const TextPathCluster* previous = nullptr;
    std::optional<uint32_t> paragraph;
    std::optional<BidiPathOrigin> origin;
    for (auto& cluster : clusters) {
      const auto& placement = *cluster.bidi;
      const uint32_t clusterParagraph = normalBidi_.characters[placement.character].paragraph;
      cluster.absoluteAlong.reset();
      if (paragraph != clusterParagraph) {
        paragraph = clusterParagraph;
        origin = setBidiPathChunkStart(cluster, clusterParagraph);
      }
      advance += placement.leadingAdvance + bidiPathKern(cluster, previous);
      if (origin && origin->character == placement.character) {
        // INVARIANT: The absolute position already includes the dx of the logical origin.
        advance -= origin->dx;
      }
      cluster.pathOffset = advance;
      advance += cluster.advance + placement.trailingSpacing;
      previous = &cluster;
    }
  }

  struct BidiPathOrigin {
    size_t character;
    double dx;
  };

  std::optional<BidiPathOrigin> setBidiPathChunkStart(TextPathCluster& cluster, size_t paragraph) {
    if (const auto origin = firstBidiAddressable(normalBidi_.paragraphs[paragraph])) {
      const auto& logical = normalBidi_.characters[*origin];
      const auto& span = text_.spans[logical.span];
      cluster.absoluteAlong = TextPathAbsoluteAlong(span, logical.position, params_);
      cluster.circuitAnchor =
          params_.bidiPlaintext
              ? PhysicalTextAnchor(
                    span.textAnchor,
                    span.rightToLeftInline != normalBidi_.paragraphs[paragraph].rightToLeft)
              : span.textAnchor;
      if (cluster.absoluteAlong) {
        return BidiPathOrigin{
            *origin, TextPathDisplacement(span.dxList, logical.position, params_,
                                          SpanFontMetrics(span, params_), Lengthd::Extent::X)};
      }
    }
    return std::nullopt;
  }

  double bidiPathKern(const TextPathCluster& cluster, const TextPathCluster* previous) const {
    if (!previous) {
      return 0.0;
    }
    return bidiCrossSpanKern(
        {cluster.runIndex, cluster.glyphStart, cluster.bidi->character},
        {previous->runIndex, previous->glyphEnd - 1, previous->bidi->character});
  }

  void finishTextPath() {
    if (!firstPathRun_) {
      return;
    }
    if (exceedsBidiLimits()) {
      // INVARIANT: Measure no path for a refused layout. It drops spans, so its first run on the
      // path can differ from that of the layout in logical order, which would then measure the path
      // again.
      discardTextPathRuns();
    } else {
      measureTextPath();
    }
    resetTextPathState();
  }

  /// Returns the measurement of the current path. Measures the path unless a layout of this text in
  /// another order has already used work for it.
  /// @param availableBytes Memory that this layout has left for the measurement.
  TextPathMeasurement& currentTextPathMeasurement(size_t availableBytes) {
    TextPathMeasurement& result = textPathMeasurements_[*firstPathRun_];
    if (result.measured) {
      return result;
    }
    constexpr size_t kMappingOverhead = sizeof(StretchedTextPath) + 2u * sizeof(void*);
    const Path& sourcePath = *text_.spans[*firstPathRun_].pathSpline;
    TextPathMeasurementAdmission admission =
        AdmitTextPathMeasurement(registry_, sourcePath, availableBytes, kMappingOverhead);
    if (!admission.reservation) {
      return result;
    }
    result.measured = true;
    Path::MeasuredPath measuredPath = sourcePath.measure(admission.workUnits);
    if (FinalizeTextPathMeasurementAdmission(admission, measuredPath, kMappingOverhead)) {
      result.path = std::move(measuredPath);
      result.reservation = std::move(admission.reservation);
    }
    return result;
  }

  /// Measures the current path and keeps it for the placement of its text, or drops the text if
  /// the document has too little memory or work left.
  void measureTextPath() {
    applyBidiPathOrder();
    const TextSpan& firstSpan = text_.spans[*firstPathRun_];
    const auto localCapacity = textPathLocalCapacity();
    TextPathMeasurement& measurement =
        currentTextPathMeasurement(localCapacity ? localCapacity->first : 0u);
    const bool closed = isClosedTextPath(measurement.path, firstSpan);
    auto endpoint = TextPathContinuation(measurement.path, closed, firstSpan.pathStartOffset);
    if (endpoint && params_.writingMode == WritingMode::SidewaysLr) {
      // INVARIANT: Flat glyphs hold positions a half turn from their final ones until layout ends.
      endpoint = -*endpoint;
    }
    postPathBoundaries_.push_back({runs_.size(), endpoint});
    const size_t clusterBytes = localCapacity ? localCapacity->second : 0u;
    const std::optional<size_t> measuredBytes = measurement.path.retainedBytes();
    if (measurement.reservation && localCapacity &&
        canRetainTextPath(measuredBytes, true, clusterBytes)) {
      retainTextPath(measurement, closed, *measuredBytes + clusterBytes);
    } else {
      if (resourceRejected_) {
        *resourceRejected_ = true;
      }
      discardTextPathRuns();
      for (size_t runIndex = *firstPathRun_; runIndex < runs_.size(); ++runIndex) {
        const TextSpan& span = text_.spans[runIndex];
        runs_[runIndex].refused = span.start != span.end;
      }
    }
  }

  std::vector<RunPenExtent> flatGlyphExtents() const {
    std::vector<RunPenExtent> result;
    result.reserve(runs_.size());
    for (const auto& run : runs_) {
      if (run.glyphs.empty() || run.onPath) {
        result.push_back({});
        continue;
      }
      const auto& first = run.glyphs.front();
      const auto& last = run.glyphs.back();
      result.push_back({first.xPosition, first.yPosition, last.xPosition + last.xAdvance,
                        last.yPosition + last.yAdvance});
    }
    return result;
  }

  void updateControlOnlyExtents(const std::vector<RunPenExtent>& before) {
    const auto after = flatGlyphExtents();
    for (size_t i = 0; i < runExtents_.size(); ++i) {
      runExtents_[i].startX += after[i].startX - before[i].startX;
      runExtents_[i].startY += after[i].startY - before[i].startY;
      runExtents_[i].endX += after[i].endX - before[i].endX;
      runExtents_[i].endY += after[i].endY - before[i].endY;
    }
    if (!runExtents_.empty()) {
      currentPenX_ = runExtents_.back().endX;
      currentPenY_ = runExtents_.back().endY;
    }
  }

  /// The `normal` line height of \p font at the used size \p fontSizePx, which contains
  /// `font-size-adjust`.
  double computeNormalLineHeight(FontHandle font, float fontSizePx) const {
    const FontVMetrics metrics = backend_.fontVMetrics(font);
    const float pixelHeightScale = backend_.scaleForPixelHeight(font, fontSizePx);
    const double lineHeight =
        static_cast<double>(metrics.ascent - metrics.descent + metrics.lineGap) *
        static_cast<double>(pixelHeightScale);
    return lineHeight > 0.0 ? lineHeight : static_cast<double>(fontSizePx) * 1.2;
  }

  /// The `normal` line height of a box whose font properties select \p font, which has the size
  /// \p specifiedSizePx before \p fontSizeAdjust. It measures the face that draws the text: a
  /// backend that cannot read a document's font uses the fallback instead.
  double normalBoxLineHeight(FontHandle font, float specifiedSizePx,
                             const std::optional<double>& fontSizeAdjust) const {
    const FontHandle usedFont = selectBackendSafeFont(backend_, fontManager_, font);
    return computeNormalLineHeight(
        usedFont, AdjustFontSize(backend_, usedFont, specifiedSizePx, fontSizeAdjust));
  }

  /// The face that the font properties of the text element select and the backend can read.
  FontHandle textFace() const {
    return selectBackendSafeFont(backend_, fontManager_,
                                 ResolveFace(fontManager_, params_.fontFamilies, params_.fontWeight,
                                             params_.fontStyle, params_.fontStretch, baseFont_));
  }

  /// The `normal` line height of the text element, from the face and the size that its font
  /// properties select.
  double textNormalLineHeight() const {
    return normalBoxLineHeight(textFace(), baseFontSizePx_, params_.fontSizeAdjust);
  }

  /// The height of the text element's box on the first line. It uses the font and the size that the
  /// height of the other lines uses, so that a `::first-line` rule without font or line height
  /// properties changes nothing.
  double rootBoxFirstLineHeight(double baseLineHeight) const {
    if (!text_.firstLineRootBox) {
      return baseLineHeight;
    }
    const TextSpan& box = *text_.firstLineRootBox;
    if (box.pseudoLineHeightPx) {
      return std::max(0.0, *box.pseudoLineHeightPx);
    }
    const FontHandle font = ResolveSpanFace(fontManager_, box, params_.fontFamilies, baseFont_);
    return normalBoxLineHeight(font, CheckedFontSizePx(ResolvedSpanFontSizePx(box, params_)),
                               box.fontSizeAdjust.value_or(params_.fontSizeAdjust));
  }

  /// The height of the box of `::first-letter` in run \p ri.
  double firstLetterLineHeight(size_t ri) const {
    const std::optional<double>& explicitHeight = text_.spans[ri].pseudoLineHeightPx;
    return explicitHeight ? std::max(0.0, *explicitHeight)
                          : computeNormalLineHeight(runs_[ri].font ? runs_[ri].font : baseFont_,
                                                    runs_[ri].usedFontSizePx);
  }

  /// Minimum height of the first line, combining the text root's first-line box with any
  /// `::first-letter` run in \p firstLineRuns whose rule sets box height.
  /// \ref BuildWrappedLineOffsets then takes the maximum with every participating span on the line.
  double resolveFirstLineHeight(double baseLineHeight,
                                std::span<const size_t> firstLineRuns) const {
    double height = rootBoxFirstLineHeight(baseLineHeight);
    for (const size_t ri : firstLineRuns) {
      if (ri < runs_.size() && ri < text_.spans.size() &&
          text_.spans[ri].firstLetterSetsLineHeight) {
        height = std::max(height, firstLetterLineHeight(ri));
      }
    }
    return height;
  }

  /// Effective line height of run \p ri's inline box, honoring `::first-letter`, `::first-line`,
  /// explicit `line-height`, and `normal` font metrics.
  double resolveSpanLineHeight(size_t ri) const {
    if (ri >= runs_.size() || ri >= text_.spans.size()) {
      return 0.0;
    }
    const TextSpan& span = text_.spans[ri];
    if (span.firstLetterSetsLineHeight) {
      return firstLetterLineHeight(ri);
    }
    if (span.hasFirstLinePseudoStyle && span.pseudoStyle) {
      return span.pseudoLineHeightPx
                 ? std::max(0.0, *span.pseudoLineHeightPx)
                 : computeNormalLineHeight(runs_[ri].font ? runs_[ri].font : baseFont_,
                                           runs_[ri].usedFontSizePx);
    }
    if (span.lineHeightPx) {
      return std::max(0.0, *span.lineHeightPx);
    }
    return computeNormalLineHeight(runs_[ri].font ? runs_[ri].font : baseFont_,
                                   runs_[ri].usedFontSizePx);
  }

  /// Distance between the lines of wrapped or multi-line text.
  double lineLayoutHeight() const {
    return params_.lineHeightPx.has_value() ? std::max(0.0, *params_.lineHeightPx)
                                            : textNormalLineHeight();
  }

  void applyInlineWrap() {
    // INVARIANT: Placement of flat bidi text already breaks its lines.
    if (runs_.empty() || normalBidi_.enabled || !HasLineLayout(text_, params_)) {
      return;
    }
    const double lineHeight = lineLayoutHeight();
    const auto before = flatGlyphExtents();
    wrappedGlyphLines_.clear();
    wrapped_ = applyInlineSizeWrapWithFirstBreak(
        runs_, text_, params_, params_.inlineSizePx, lineHeight, variationWork_, &backend_,
        chunkBoundaries_, inlineDisplacements_, &anchorExclusions_, &wrappedGlyphLines_,
        firstWrapBreak_,
        [this, lineHeight](std::span<const size_t> firstLineRuns) {
          return resolveFirstLineHeight(lineHeight, firstLineRuns);
        },
        [this](size_t runIndex) { return resolveSpanLineHeight(runIndex); });
    if (!wrapped_) {
      updateControlOnlyExtents(before);
    }
  }

  void placeDeferredTextPaths() {
    for (auto& path : deferredTextPaths_) {
      placeTextPath(text_, params_, path, runs_);
    }
  }

  /// Extent of inline boxes across the line, as distances from the line's baseline toward the
  /// line-over edge.
  struct LineExtent {
    double over = -std::numeric_limits<double>::infinity();
    double under = std::numeric_limits<double>::infinity();

    void include(const LineExtent& other) {
      over = std::max(over, other.over);
      under = std::min(under, other.under);
    }
  };

  /// The content of one line that a line-relative element aligns as a unit.
  struct AlignedSubtree {
    SpanBaselineKeyword keyword;
    LineExtent extent;
  };

  /// Line index, then the line-relative element and its box. An element without an identity is its
  /// own subtree.
  using AlignedSubtreeKey = std::tuple<size_t, uint64_t, BaselineShiftBox>;

  static AlignedSubtreeKey alignedSubtreeKey(size_t line, const LineRelativeShift& shift,
                                             size_t spanIndex) {
    return {line,
            shift.element != entt::null ? static_cast<uint64_t>(entt::to_integral(shift.element))
                                        : (uint64_t{1} << 32) + spanIndex,
            shift.box};
  }

  /// Layout bounds of an inline box: the ascent and descent of its font, with leading.
  ///
  /// SPEC: CSS Inline 3 section 5.3 adds half of the leading, which is what `line-height` leaves
  /// after ascent and descent, on each side. `line-height: normal` has no leading here; the font's
  /// line gap is optional.
  ///
  /// @param font Font of the box.
  /// @param fontSizePx Font size in pixels.
  /// @param crossShift Shift of the box toward line-over.
  /// @param lineHeightPx Used line height, or unset for `normal`.
  LineExtent layoutBounds(FontHandle font, float fontSizePx, double crossShift,
                          std::optional<double> lineHeightPx) const {
    const FontVMetrics metrics = backend_.fontVMetrics(font);
    const float scale = UsedSpanEmScale(backend_, font, fontSizePx);
    const double origin =
        usesCentralLineBaseline() ? verticalCentralOriginOffset(metrics, scale) : 0.0;
    const double ascent = static_cast<double>(metrics.ascent) * scale;
    const double descent = static_cast<double>(metrics.descent) * scale;
    const double halfLeading = lineHeightPx ? (*lineHeightPx - (ascent - descent)) * 0.5 : 0.0;
    return {ascent + halfLeading - origin + crossShift,
            descent - halfLeading - origin + crossShift};
  }

  /// Extent of the text root's own inline box, which every line contains even without root text.
  /// @param firstLine Whether the line is the first one, which `::first-line` styles.
  LineExtent rootLineExtent(bool firstLine) const {
    if (firstLine && text_.firstLineRootBox) {
      const TextSpan& box = *text_.firstLineRootBox;
      const FontHandle font = selectBackendSafeFont(
          backend_, fontManager_,
          ResolveSpanFace(fontManager_, box, params_.fontFamilies, baseFont_));
      return rootBoxExtent(font, CheckedFontSizePx(ResolvedSpanFontSizePx(box, params_)),
                           box.fontSizeAdjust.value_or(text_.rootFontSizeAdjust),
                           box.alignmentBaseline, box.lineHeightPx);
    }
    return rootBoxExtent(textFace(), baseFontSizePx_, text_.rootFontSizeAdjust,
                         text_.rootAlignmentBaseline, params_.lineHeightPx);
  }

  /// Layout bounds of a box of the text root at its size after `font-size-adjust`.
  LineExtent rootBoxExtent(FontHandle font, float fontSizePx,
                           const std::optional<double>& fontSizeAdjust, DominantBaseline alignment,
                           std::optional<double> lineHeightPx) const {
    const float usedSizePx = AdjustFontSize(backend_, font, fontSizePx, fontSizeAdjust);
    const double shift = alignmentCrossShift(alignment, backend_.fontVMetrics(font),
                                             UsedSpanEmScale(backend_, font, usedSizePx));
    return layoutBounds(font, usedSizePx, shift, lineHeightPx);
  }

  /// Layout bounds of one glyph of a run, given those of the run's own font.
  ///
  /// SPEC: CSS Inline 3 section 5.3 encloses all glyphs, those of fallback fonts included, only
  /// when `line-height` is `normal`. Any other value uses the first available font alone. A box
  /// with only fallback glyphs also contains a strut of the first available font.
  ///
  /// @param runIndex Index of the run.
  /// @param glyph Glyph of the run.
  /// @param runBounds Layout bounds of the run's font.
  /// @param fallback Last fallback font of the run and its layout bounds with those of the run's
  ///     font, updated here.
  LineExtent glyphLayoutBounds(size_t runIndex, const TextGlyph& glyph, const LineExtent& runBounds,
                               std::pair<FontHandle, LineExtent>& fallback) const {
    if (!glyph.font || text_.spans[runIndex].lineHeightPx) {
      return runBounds;
    }
    if (fallback.first != glyph.font) {
      fallback = {glyph.font, layoutBounds(glyph.font, runs_[runIndex].usedFontSizePx,
                                           runCrossShifts_[runIndex], std::nullopt)};
      fallback.second.include(runBounds);
    }
    return fallback.second;
  }

  /// Unwrapped text is one line: SVG repositions its glyphs only after line layout.
  size_t glyphLine(size_t runIndex, size_t glyphIndex) const {
    const bool hasLine = wrapped_ && runIndex < wrappedGlyphLines_.size() &&
                         glyphIndex < wrappedGlyphLines_[runIndex].size();
    return hasLine ? wrappedGlyphLines_[runIndex][glyphIndex] : 0;
  }

  /// Grows each line just enough to contain its line-relative subtrees, each away from the edge
  /// that it aligns to.
  static void growLinesForAlignedSubtrees(
      std::map<size_t, LineExtent>& lines,
      const std::map<AlignedSubtreeKey, AlignedSubtree>& subtrees) {
    for (const auto keyword :
         {SpanBaselineKeyword::Top, SpanBaselineKeyword::Bottom, SpanBaselineKeyword::Center}) {
      for (const auto& [key, subtree] : subtrees) {
        LineExtent& line = lines.at(std::get<0>(key));
        const double excess =
            (subtree.extent.over - subtree.extent.under) - (line.over - line.under);
        if (subtree.keyword != keyword || !(excess > 0.0)) {
          continue;
        }
        const double overShare = keyword == SpanBaselineKeyword::Top      ? 0.0
                                 : keyword == SpanBaselineKeyword::Bottom ? 1.0
                                                                          : 0.5;
        line.over += excess * overShare;
        line.under -= excess * (1.0 - overShare);
      }
    }
  }

  static double alignedSubtreeShift(const AlignedSubtree& subtree, const LineExtent& line) {
    const LineExtent& extent = subtree.extent;
    if (subtree.keyword == SpanBaselineKeyword::Top) {
      return line.over - extent.over;
    }
    if (subtree.keyword == SpanBaselineKeyword::Bottom) {
      return line.under - extent.under;
    }
    return (line.over + line.under) * 0.5 - (extent.over + extent.under) * 0.5;
  }

  /// Shifts line-relative subtrees toward line-over by \p shiftFor(line, run).
  /// @param shifts Line-relative shift of each run.
  /// @param shiftFor Returns the shift of a run on a line.
  template <typename ShiftFn>
  void shiftLineRelativeRuns(std::span<const std::optional<LineRelativeShift>> shifts,
                             const ShiftFn& shiftFor) {
    const bool vertical = isVertical(params_.writingMode);
    for (size_t i = 0; i < runs_.size(); ++i) {
      if (runs_[i].onPath || !shifts[i]) {
        continue;
      }
      for (size_t gi = 0; gi < runs_[i].glyphs.size(); ++gi) {
        TextGlyph& glyph = runs_[i].glyphs[gi];
        const double shift = shiftFor(glyphLine(i, gi), i);
        (vertical ? glyph.xPosition : glyph.yPosition) += vertical ? shift : -shift;
      }
    }
    for (auto& path : deferredTextPaths_) {
      for (auto& cluster : path.clusters) {
        if (shifts[cluster.runIndex]) {
          cluster.baselineOffset -= shiftFor(0, cluster.runIndex);
        }
      }
    }
  }

  /// Aligns the content with a line-relative `baseline-shift` to its line. In wrapped text, text
  /// after a path has a line number of its own, so its line contains the root's box but not the
  /// text before the path. If it is still on the first line, its `::first-line` style shows this.
  void applyLineRelativeBaselineShifts() {
    std::vector<std::optional<LineRelativeShift>> shifts;
    shifts.reserve(runs_.size());
    for (size_t i = 0; i < runs_.size(); ++i) {
      shifts.push_back(FindLineRelativeShift(text_.spans[i]));
    }
    if (std::none_of(shifts.begin(), shifts.end(),
                     [](const auto& shift) { return shift.has_value(); })) {
      return;
    }
    const LineExtent firstLineRoot = rootLineExtent(/*firstLine=*/true);
    const LineExtent otherLineRoot = rootLineExtent(/*firstLine=*/false);
    std::map<size_t, LineExtent> lines;
    std::map<AlignedSubtreeKey, AlignedSubtree> subtrees;
    for (size_t i = 0; i < runs_.size(); ++i) {
      const TextRun& run = runs_[i];
      if (run.glyphs.empty() || !run.font) {
        continue;
      }
      const LineExtent runBounds = layoutBounds(run.font, run.usedFontSizePx, runCrossShifts_[i],
                                                text_.spans[i].lineHeightPx);
      std::pair<FontHandle, LineExtent> fallback;
      for (size_t gi = 0; gi < run.glyphs.size(); ++gi) {
        const size_t line = glyphLine(i, gi);
        const bool onFirstLine = line == 0 || text_.spans[i].hasFirstLinePseudoStyle;
        const LineExtent extent = glyphLayoutBounds(i, run.glyphs[gi], runBounds, fallback);
        LineExtent& lineExtent =
            lines.try_emplace(line, onFirstLine ? firstLineRoot : otherLineRoot).first->second;
        if (const auto& shift = shifts[i]) {
          subtrees
              .try_emplace(alignedSubtreeKey(line, *shift, i), AlignedSubtree{shift->keyword, {}})
              .first->second.extent.include(extent);
        } else {
          lineExtent.include(extent);
        }
      }
    }
    growLinesForAlignedSubtrees(lines, subtrees);
    shiftLineRelativeRuns(shifts, [&](size_t line, size_t runIndex) {
      const auto found = subtrees.find(alignedSubtreeKey(line, *shifts[runIndex], runIndex));
      return found == subtrees.end() ? 0.0 : alignedSubtreeShift(found->second, lines.at(line));
    });
  }

  /// Applies `textLength`, line-relative shifts, paths and `text-anchor`. Returns false when
  /// `textLength` exceeds its work limit.
  bool applyFinalAdjustments() {
    if (runs_.empty()) {
      return true;
    }
    MarkTextChunkStarts(runs_, chunkBoundaries_);
    if (wrapped_) {
      MarkLineStarts(runs_, wrappedGlyphLines_);
    }
    const bool vertical = isVertical(params_.writingMode);
    const std::optional<bool> ownerHandled =
        wrapped_ ? true
                 : ApplyTextLengthOwnerPlan(registry_, runs_, text_, runExtents_, params_, vertical,
                                            deferredTextPaths_, chunkBoundaries_,
                                            normalBidi_.budget.remaining.ownerWork);
    if (!ownerHandled) {
      return normalBidi_.reject();
    }
    if (!*ownerHandled) {
      applyTextLength(runs_, text_, runExtents_, params_, vertical, currentPenX_, currentPenY_);
    }
    applyLineRelativeBaselineShifts();
    placeDeferredTextPaths();
    // INVARIANT: Wrapping of text without bidi layout has already anchored every line.
    if (wrapped_ && !normalBidi_.enabled) {
      return true;
    }
    applyTextAnchor(runs_, chunkBoundaries_, text_, vertical, anchorExclusions_,
                    TextAreaIndent(params_), params_.direction == Direction::Rtl);
    return true;
  }

  struct BidiPlacement {
    size_t run;
    size_t glyph;
    size_t character;
    double offsetX;
    double offsetY;
    double kern;
    double advance;
    double spacing;
    double baseline;
  };
  /// The flat pen before and after one path span. Text on a path is placed on its path, but the
  /// flat text after it continues from a pen that includes its advances and shifts.
  struct BidiPathPen {
    size_t run;
    Vector2d start;
    Vector2d end;
    bool absoluteX;
    bool absoluteY;
  };
  struct BidiPen {
    double x = 0;
    double y = 0;
    size_t paragraphOrigin = 0;
    uint32_t visualOrder = 0;
    bool firstVisual = true;
    bool absoluteInline = false;
    size_t nextPath = 0;  //!< First entry of `bidiPathPens_` the pen has not passed.
    std::vector<bool> haveExtent;
    double lineOrigin = 0;         //!< Inline position where the next line starts.
    double blockOrigin = 0;        //!< Cross position of the line with offset zero.
    double indent = 0;             //!< First-line indent that no paragraph has taken yet.
    std::optional<uint32_t> line;  //!< Line of the pen; unset at the start of a flow.
  };

  /// Storage of one placed glyph, with the buffer that sorts it and its entry in a growing list.
  static constexpr size_t kBidiOrderBytes = 2u * sizeof(BidiPlacement) + 3u * sizeof(size_t);
  /// Storage of one glyph during line breaking, and while its run is sorted into lines.
  static constexpr size_t kBidiLineBytes =
      sizeof(WrappingGlyph) + sizeof(TextGlyph) + 6u * sizeof(size_t);
  /// Storage of one glyph that `textLength` adjusts, after line breaking has released its own.
  static constexpr size_t kBidiLengthBytes =
      3u * sizeof(VisualLengthItem) + 4u * sizeof(VisualLengthCell) + 2u * sizeof(size_t);

  /// Reserves memory for \p count more glyphs of bidi text.
  bool admitBidiGlyphs(size_t count) {
    if (!normalBidi_.admit(count, kBidiOrderBytes + std::max(kBidiLineBytes, kBidiLengthBytes))) {
      return false;
    }
    admittedBidiGlyphs_ += count;
    bidiPlacements_.reserve(admittedBidiGlyphs_);
    return true;
  }

  /// Charges one glyph. Text can have more glyphs than characters, so this reserves memory for the
  /// further ones in steps.
  bool admitNextBidiGlyph() {
    constexpr size_t kMinimumStep = 64;
    return normalBidi_.budget.consume(normalBidi_.budget.remaining.glyphs, 1) &&
           (bidiPlacements_.size() < admittedBidiGlyphs_ ||
            admitBidiGlyphs(std::max(kMinimumStep, admittedBidiGlyphs_ / 2)));
  }

  std::vector<std::vector<size_t>> bidiParagraphItems() const {
    std::vector<std::vector<size_t>> result(normalBidi_.paragraphs.size());
    for (size_t index = 0; index < bidiPlacements_.size(); ++index) {
      const auto& placed = bidiPlacements_[index];
      result[normalBidi_.characters[placed.character].paragraph].push_back(index);
    }
    return result;
  }

  std::optional<size_t> firstBidiAddressable(const NormalBidiPlan::Paragraph& paragraph) const {
    size_t first = paragraph.first;
    while (first < paragraph.end &&
           BidiParagraph::IsControl(normalBidi_.characters[first].codepoint)) {
      ++first;
    }
    return first == paragraph.end ? std::nullopt : std::optional(first);
  }

  std::optional<double> bidiAuthoredPosition(const NormalBidiPlan::Character& initial,
                                             const SmallVector<std::optional<Lengthd>, 1>& values,
                                             const FontMetrics& metrics,
                                             Lengthd::Extent extent) const {
    return initial.position < values.size() && values[initial.position]
               ? std::optional(values[initial.position]->toPixels(params_.viewBox, metrics, extent))
               : std::nullopt;
  }

  /// Whether a forced line break ends the paragraph before \p paragraph.
  bool followsBidiParagraphBreak(size_t paragraph) const {
    const size_t first = normalBidi_.paragraphs[paragraph].first;
    return first > 0 && NormalBidiPlan::endsParagraph(normalBidi_.characters[first - 1]);
  }

  void beginBidiParagraph(std::vector<size_t>& order, const NormalBidiPlan::Character& initial,
                          BidiPen& pen) {
    const auto& span = text_.spans[initial.span];
    const FontMetrics& metrics = SpanFontMetrics(span, params_);
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
      return bidiCharacter(a).rank < bidiCharacter(b).rank;
    });
    const bool newLine = !order.empty() && enterBidiLine(bidiCharacter(order.front()), pen);
    const auto x = bidiAuthoredPosition(initial, span.xList, metrics, Lengthd::Extent::X);
    const auto y = bidiAuthoredPosition(initial, span.yList, metrics, Lengthd::Extent::Y);
    moveBidiPen(x, y, pen);
    pen.firstVisual = true;
    const bool vertical = isVertical(params_.writingMode);
    pen.absoluteInline = vertical ? y.has_value() : x.has_value();
    if (order.empty()) {
      return;
    }
    const bool rightToLeft = normalBidi_.paragraphs[initial.paragraph].rightToLeft;
    (vertical ? pen.y : pen.x) += (rightToLeft ? -1.0 : 1.0) * std::exchange(pen.indent, 0.0);
    pushBidiChunk(order, initial, x.has_value(), y.has_value(), pen);
    if (newLine) {
      startChunkOnBidiLine(chunkBoundaries_.back());
    }
    chunkBoundaries_.back().startsLine = followsBidiParagraphBreak(initial.paragraph) && !x && !y &&
                                         !(initial.sourceByte == 0 && span.startsNewChunk);
  }

  /// Records the chunk of \p glyphs, which are in visual order. \p initial is their first character
  /// in logical order.
  void pushBidiChunk(std::span<const size_t> glyphs, const NormalBidiPlan::Character& initial,
                     bool absoluteX, bool absoluteY, const BidiPen& pen) {
    const auto& begin = bidiPlacements_[*std::min_element(glyphs.begin(), glyphs.end())];
    chunkBoundaries_.push_back(
        {begin.run, begin.glyph, text_.spans[initial.span].textAnchor, absoluteX, absoluteY,
         isVertical(params_.writingMode) ? pen.y + initial.dy : pen.x + initial.dx});
    const auto& firstVisual = bidiPlacements_[glyphs.front()];
    chunkBoundaries_.back().visualFirstGlyph = std::pair(firstVisual.run, firstVisual.glyph);
    chunkBoundaries_.back().authoredShift = bidiOwnShift(initial);
    if (params_.bidiPlaintext) {
      chunkBoundaries_.back().paragraphRightToLeft =
          normalBidi_.paragraphs[initial.paragraph].rightToLeft;
    }
  }

  /// Anchors \p chunk at the start of its line instead of the end of the chunk before it.
  void startChunkOnBidiLine(ChunkBoundary& chunk) const {
    (isVertical(params_.writingMode) ? chunk.absoluteY : chunk.absoluteX) = true;
  }

  const NormalBidiPlan::Character& bidiCharacter(size_t placement) const UTILS_LIFETIME_BOUND {
    return normalBidi_.characters[bidiPlacements_[placement].character];
  }

  /// Moves \p pen to authored positions, which later lines of the text start from too.
  void moveBidiPen(std::optional<double> x, std::optional<double> y, BidiPen& pen) const {
    const bool vertical = isVertical(params_.writingMode);
    if (x) {
      pen.x = *x;
      (vertical ? pen.blockOrigin : pen.lineOrigin) = *x;
    }
    if (y) {
      pen.y = *y;
      (vertical ? pen.lineOrigin : pen.blockOrigin) = *y;
    }
  }

  /// Moves \p pen to the line of \p character. Returns whether that line starts there. The first
  /// line of a flow already has its position.
  bool enterBidiLine(const NormalBidiPlan::Character& character, BidiPen& pen) const {
    const bool startsFlow = !pen.line;
    const bool newLine = pen.line != character.line;
    pen.line = character.line;
    if (startsFlow) {
      return wrapped_;
    }
    if (newLine) {
      const double distance = character.lineDistance;
      const bool vertical = isVertical(params_.writingMode);
      const bool leftward = vertical && params_.writingMode != WritingMode::VerticalLr;
      const double cross = pen.blockOrigin + (leftward ? -distance : distance);
      pen.x = vertical ? cross : pen.lineOrigin;
      pen.y = vertical ? pen.lineOrigin : cross;
    }
    return newLine;
  }

  /// Starts the next line of a paragraph with \p glyphs, which are in visual order.
  void continueBidiLine(std::span<const size_t> glyphs, BidiPen& pen) {
    const auto first = *std::min_element(glyphs.begin(), glyphs.end(), [&](size_t a, size_t b) {
      return bidiPlacements_[a].character < bidiPlacements_[b].character;
    });
    enterBidiLine(bidiCharacter(first), pen);
    pushBidiChunk(glyphs, bidiCharacter(first), /*absoluteX=*/false, /*absoluteY=*/false, pen);
    startChunkOnBidiLine(chunkBoundaries_.back());
    chunkBoundaries_.back().startsLine = true;
  }

  /// One item per positioned character of flat bidi text, in logical order.
  struct BidiCells {
    /// Placement indices, grouped by character and in visual order within a character.
    std::vector<size_t> glyphs;
    std::vector<size_t> starts;  //!< First entry of `glyphs` of each cell, then the size.
    std::vector<WrappingGlyph> items;

    std::span<const size_t> cell(size_t index) const UTILS_LIFETIME_BOUND {
      return std::span<const size_t>(glyphs).subspan(starts[index],
                                                     starts[index + 1] - starts[index]);
    }
  };

  /// Whether two glyphs next to each other are parts of one sequence that a line keeps together.
  /// Spaces that UAX #9 rule L1 moves to the line end leave the sequence.
  static bool sameBidiSequence(const NormalBidiPlan::Character& a,
                               const NormalBidiPlan::Character& b) {
    return a.paragraph == b.paragraph && a.level == b.level;
  }

  /// Kerning before the glyph of placement \p index, which follows \p previous on its line.
  double bidiKernBefore(size_t index, std::optional<size_t> previous) const {
    const auto& item = bidiPlacements_[index];
    if (!normalBidi_.layoutLines) {
      return item.kern + bidiCrossSpanKern(item, previous);
    }
    if (!previous || !sameBidiSequence(bidiCharacter(index), bidiCharacter(*previous))) {
      return 0.0;
    }
    // INVARIANT: The shaped kerning of a glyph belongs to its neighbor in its own shaping context,
    // which can be on another line.
    const bool isShapedTogether =
        bidiCharacter(index).shapingRun == bidiCharacter(*previous).shapingRun;
    return (isShapedTogether ? item.kern : 0.0) + bidiCrossSpanKern(item, previous);
  }

  /// Distance between two cells that follow each other in logical order on one line.
  double bidiCellGap(std::span<const size_t> previous, std::span<const size_t> current) const {
    const auto& character = bidiCharacter(current.front());
    if (sameBidiSequence(character, bidiCharacter(previous.front())) && character.level % 2 != 0) {
      return bidiPlacements_[current.back()].spacing +
             bidiKernBefore(previous.front(), current.back());
    }
    return bidiPlacements_[previous.back()].spacing +
           bidiKernBefore(current.front(), previous.back());
  }

  /// The first of the bidi controls right before \p character, which move to its line with it.
  size_t firstBidiLineCharacter(size_t character) const {
    const auto& characters = normalBidi_.characters;
    while (character > 0 && BidiParagraph::IsControl(characters[character - 1].codepoint) &&
           characters[character - 1].paragraph == characters[character].paragraph) {
      --character;
    }
    return character;
  }

  bool bidiSoftBreakBefore(size_t character) const {
    for (size_t index = firstBidiLineCharacter(character); index <= character; ++index) {
      const auto& source = normalBidi_.characters[index];
      if (softWraps_.allowsBreakBefore(source.span, source.sourceByte)) {
        return true;
      }
    }
    return false;
  }

  WrappingGlyph bidiWrappingItem(std::span<const size_t> glyphs) const {
    const auto& front = bidiPlacements_[glyphs.front()];
    const auto& source = normalBidi_.characters[front.character];
    const TextSpan& span = text_.spans[source.span];
    const TextRun& run = runs_[front.run];
    WrappingGlyph item{};
    item.run = front.run;
    item.glyph = front.glyph;
    item.advance = front.advance;
    for (size_t index = 1; index < glyphs.size(); ++index) {
      item.advance += bidiPlacements_[glyphs[index - 1]].spacing +
                      bidiPlacements_[glyphs[index]].kern + bidiPlacements_[glyphs[index]].advance;
    }
    item.originalAdvance = item.advance;
    item.codepoint = source.control != 0 ? source.control : source.codepoint;
    item.mode = span.whiteSpace;
    item.breakMode = span.whiteSpace;
    const bool vertical = isVertical(params_.writingMode);
    const bool absoluteX = source.position < span.xList.size() && span.xList[source.position];
    const bool absoluteY = source.position < span.yList.size() && span.yList[source.position];
    item.resetsInline = vertical ? absoluteY : absoluteX;
    item.resetsBlock = vertical ? absoluteX : absoluteY;
    item.emergencyBreakBefore = WrappingEmergencyFlags(span, run.glyphs[front.glyph]).boundary;
    item.softBreakBefore = bidiSoftBreakBefore(front.character);
    return item;
  }

  /// Measures the unit of tab stops in each span that has a preserved tab.
  void measureBidiTabs(std::vector<WrappingGlyph>& items) const {
    std::optional<size_t> measuredRun;
    double halfCh = 0.0;
    for (WrappingGlyph& item : items) {
      if (item.codepoint != U'\t') {
        continue;
      }
      if (measuredRun != item.run) {
        measuredRun = item.run;
        halfCh = HalfChAdvance(&backend_, runs_[item.run], isVertical(params_.writingMode),
                               UsedSpanOrientation(text_.spans[item.run], params_.writingMode),
                               variationWork_);
      }
      item.halfCh = halfCh;
    }
  }

  BidiCells collectBidiCells() const {
    BidiCells cells;
    cells.glyphs.resize(bidiPlacements_.size());
    std::iota(cells.glyphs.begin(), cells.glyphs.end(), size_t{0});
    std::stable_sort(cells.glyphs.begin(), cells.glyphs.end(), [&](size_t a, size_t b) {
      return bidiPlacements_[a].character < bidiPlacements_[b].character;
    });
    cells.starts.reserve(cells.glyphs.size() + 1);
    for (size_t index = 0; index < cells.glyphs.size(); ++index) {
      if (index == 0 || bidiPlacements_[cells.glyphs[index - 1]].character !=
                            bidiPlacements_[cells.glyphs[index]].character) {
        cells.starts.push_back(index);
      }
    }
    cells.starts.push_back(cells.glyphs.size());
    cells.items.reserve(cells.starts.size());
    size_t nextPath = 0;
    for (size_t index = 0; index + 1 < cells.starts.size(); ++index) {
      WrappingGlyph item = bidiWrappingItem(cells.cell(index));
      while (nextPath < bidiPathPens_.size() && bidiPathPens_[nextPath].run < item.run) {
        ++nextPath;
      }
      item.block = nextPath;
      if (index != 0) {
        WrappingGlyph& previous = cells.items.back();
        item.originalX = previous.originalX + previous.originalAdvance +
                         bidiCellGap(cells.cell(index - 1), cells.cell(index));
        if (previous.run != item.run) {
          applyBoundaryWhiteSpace(previous);
          item.forceBreakBefore = text_.spans[item.run].forceWrapBreakBefore;
        }
      }
      cells.items.push_back(item);
    }
    applyBoundaryWhiteSpace(cells.items.back());
    measureBidiTabs(cells.items);
    return cells;
  }

  /// The white space of the common ancestor governs a break between the last item of a span and the
  /// item after it.
  void applyBoundaryWhiteSpace(WrappingGlyph& last) const {
    last.breakMode = text_.spans[last.run].boundaryWhiteSpace.value_or(last.mode);
  }

  /// Writes the advances that line breaking gave tabs, line feeds and trimmed spaces.
  void commitBidiCellAdvances(const BidiCells& cells) {
    for (size_t cell = 0; cell < cells.items.size(); ++cell) {
      const WrappingGlyph& item = cells.items[cell];
      if (item.advance == item.originalAdvance) {
        continue;
      }
      const auto glyphs = cells.cell(cell);
      for (size_t index : glyphs) {
        auto& placement = bidiPlacements_[index];
        TextGlyph& glyph = runs_[placement.run].glyphs[placement.glyph];
        const bool first = index == glyphs.front();
        placement.advance = first ? item.advance : 0.0;
        placement.kern = first ? placement.kern : 0.0;
        if (item.advance == 0.0) {
          placement.spacing = 0.0;
        }
        (isVertical(params_.writingMode) ? glyph.yAdvance : glyph.xAdvance) = placement.advance;
      }
    }
  }

  /// Gives every character the line of the cell it belongs to.
  void assignBidiCharacterLines(const BidiCells& cells, size_t lineCount) {
    auto& characters = normalBidi_.characters;
    const auto lineBegin = [&](size_t cell) {
      return firstBidiLineCharacter(bidiPlacements_[cells.cell(cell).front()].character);
    };
    const double lineHeight = lineLayoutHeight();
    const WrappedLineOffsets lineOffsets = BuildWrappedLineOffsets(
        cells.items, lineCount, runs_.size(), lineHeight,
        [this, lineHeight](std::span<const size_t> lineRuns) {
          return resolveFirstLineHeight(lineHeight, lineRuns);
        },
        [this](size_t runIndex) { return resolveSpanLineHeight(runIndex); });
    for (size_t cell = 0; cell < cells.items.size(); ++cell) {
      const size_t end = cell + 1 < cells.items.size() ? lineBegin(cell + 1) : characters.size();
      for (size_t index = lineBegin(cell); index < end; ++index) {
        characters[index].line = static_cast<uint32_t>(cells.items[cell].line);
        characters[index].lineDistance = lineOffsets.offsetFor(cells.items[cell]);
      }
    }
  }

  /// Stores the glyphs of each run line by line and in visual order within a line, so that a range
  /// of glyphs covers each line.
  void sortBidiGlyphsByLine() {
    const auto key = [&](const BidiPlacement& item) {
      const auto& character = normalBidi_.characters[item.character];
      return std::tuple(item.run, character.line, character.paragraph, character.rank);
    };
    std::stable_sort(
        bidiPlacements_.begin(), bidiPlacements_.end(),
        [&](const BidiPlacement& a, const BidiPlacement& b) { return key(a) < key(b); });
    wrappedGlyphLines_.assign(runs_.size(), {});
    for (size_t first = 0; first < bidiPlacements_.size();) {
      const size_t run = bidiPlacements_[first].run;
      std::vector<TextGlyph> glyphs;
      glyphs.reserve(runs_[run].glyphs.size());
      for (; first < bidiPlacements_.size() && bidiPlacements_[first].run == run; ++first) {
        auto& item = bidiPlacements_[first];
        glyphs.push_back(runs_[run].glyphs[item.glyph]);
        wrappedGlyphLines_[run].push_back(normalBidi_.characters[item.character].line);
        item.glyph = glyphs.size() - 1;
      }
      runs_[run].glyphs = std::move(glyphs);
    }
  }

  /// Breaks flat bidi text into lines in logical order, then orders each line on its own.
  bool layoutBidiLines() {
    if (!normalBidi_.layoutLines || bidiPlacements_.empty()) {
      return true;
    }
    BidiCells cells = collectBidiCells();
    const size_t lineCount =
        AssignWrappingLines(cells.items, params_.inlineSizePx, TextAreaIndent(params_));
    RecordFirstWrapBreak(runs_, cells.items, firstWrapBreak_);
    RecordAnchorExclusions(runs_, text_, cells.items,
                           ExcludedWrappingItems(cells.items, lineCount, params_.inlineSizePx),
                           &anchorExclusions_);
    commitBidiCellAdvances(cells);
    wrapped_ = HasWrappingLines(cells.items);
    if (!wrapped_) {
      return true;
    }
    assignBidiCharacterLines(cells, lineCount);
    if (!normalBidi_.resolveLineOrder()) {
      return false;
    }
    sortBidiGlyphsByLine();
    return true;
  }

  /// The inline shift that \p initial adds to the shifts of the characters before it.
  double bidiOwnShift(const NormalBidiPlan::Character& initial) const {
    const bool vertical = isVertical(params_.writingMode);
    const auto shift = [&](const NormalBidiPlan::Character& character) {
      return vertical ? character.dy : character.dx;
    };
    const size_t index = static_cast<size_t>(&initial - normalBidi_.characters.data());
    return index == 0 ? shift(initial) : shift(initial) - shift(normalBidi_.characters[index - 1]);
  }

  /// Moves \p pen past the text on a path of the runs before \p run.
  void passBidiPathRuns(size_t run, BidiPen& pen) {
    for (; pen.nextPath < bidiPathPens_.size() && bidiPathPens_[pen.nextPath].run < run;
         ++pen.nextPath) {
      const BidiPathPen& path = bidiPathPens_[pen.nextPath];
      const auto& characters = normalBidi_.characters;
      const size_t first = normalBidi_.spans[path.run].first;
      const size_t end = normalBidi_.spans[path.run].end;
      // INVARIANT: `BidiPen` leaves out the accumulated `dx` and `dy`, which each character
      // carries.
      const auto shift = [&](size_t index) {
        return index == 0 ? Vector2d::Zero()
                          : Vector2d(characters[index - 1].dx, characters[index - 1].dy);
      };
      const Vector2d advance = (path.end - path.start) - (shift(end) - shift(first));
      const Vector2d absolute = path.end - shift(end);
      pen.x = path.absoluteX ? absolute.x : pen.x + advance.x;
      pen.y = path.absoluteY ? absolute.y : pen.y + advance.y;
      // INVARIANT: Text after a path starts a new flow, whose lines start at its first position.
      const bool vertical = isVertical(params_.writingMode);
      pen.lineOrigin = vertical ? pen.y : pen.x;
      pen.blockOrigin = vertical ? pen.x : pen.y;
      pen.line.reset();
    }
  }

  struct BidiGlyphAddress {
    size_t run;
    size_t glyph;
    size_t character;
  };

  double bidiCrossSpanKern(const BidiPlacement& item, std::optional<size_t> previous) const {
    if (!previous) {
      return 0.0;
    }
    const auto& prior = bidiPlacements_[*previous];
    return bidiCrossSpanKern({item.run, item.glyph, item.character},
                             {prior.run, prior.glyph, prior.character});
  }

  /// Whether two adjacent glyphs of a bidi run were shaped apart, so that shaping did not kern
  /// them.
  bool isShapedApart(BidiGlyphAddress item, BidiGlyphAddress prior) const {
    const auto& source = normalBidi_.characters[item.character];
    const auto& priorSource = normalBidi_.characters[prior.character];
    if (priorSource.paragraph != source.paragraph) {
      return false;
    }
    if (priorSource.shapingRun == source.shapingRun) {
      return prior.run != item.run;
    }
    // INVARIANT: Shaping contexts keep `Tr` characters apart from rotated ones, because only
    // shaping finds which `Tr` characters rotate. Two rotated glyphs of one level are kerned.
    return priorSource.level == source.level && runs_[prior.run].glyphs[prior.glyph].sideways &&
           runs_[item.run].glyphs[item.glyph].sideways;
  }

  /// The glyph that \p address's cluster draws its first character with. Marks, which take no
  /// space, can be next to it.
  int bidiBaseGlyph(BidiGlyphAddress address) const {
    const auto& glyphs = runs_[address.run].glyphs;
    const auto space = [&](size_t index) {
      return std::abs(glyphs[index].xAdvance) + std::abs(glyphs[index].yAdvance);
    };
    const auto isInCluster = [&](size_t index) {
      return index < glyphs.size() && glyphs[index].cluster == glyphs[address.glyph].cluster;
    };
    size_t first = address.glyph;
    while (first > 0 && isInCluster(first - 1)) {
      --first;
    }
    size_t base = address.glyph;
    for (size_t index = first; isInCluster(index); ++index) {
      if (space(index) > space(base)) {
        base = index;
      }
    }
    return glyphs[base].glyphIndex;
  }

  /// The context to kern two adjacent glyphs in. If they were shaped in different contexts, their
  /// kerning must not differ from that of text shaped as a whole.
  TextBackend::ShapingContext bidiKerningContext(BidiGlyphAddress item, BidiGlyphAddress prior,
                                                 bool isSameFace) const {
    const auto& characters = normalBidi_.characters;
    const auto& source = characters[item.character];
    const auto& paragraph = normalBidi_.paragraphs[source.paragraph];
    TextBackend::ShapingContext context = paragraph.contexts[source.shapingRun].shaping;
    if (characters[prior.character].shapingRun != source.shapingRun) {
      const size_t first = std::min(item.character, prior.character);
      const size_t last = std::max(item.character, prior.character);
      const auto isMark = [&](size_t index) {
        return IsPositioningCombiningCodepoint(characters[index].codepoint);
      };
      size_t before = first;
      while (before > paragraph.first && isMark(before - 1)) {
        --before;
      }
      size_t after = last + 1;
      while (after < paragraph.end && isMark(after)) {
        ++after;
      }
      using ShapedPair = TextBackend::ShapingContext::ShapedPair;
      context.kernedPair = ShapedPair{
          {bidiBaseGlyph(prior), isSameFace ? bidiBaseGlyph(item) : ShapedPair::kAnyGlyph},
          before > paragraph.first ? characters[before - 1].codepoint : 0,
          after < paragraph.end ? characters[after].codepoint : 0};
    }
    return context;
  }

  double bidiCrossSpanKern(BidiGlyphAddress item, BidiGlyphAddress prior) const {
    const auto& source = normalBidi_.characters[item.character];
    const auto& priorSource = normalBidi_.characters[prior.character];
    const auto& priorSpan = text_.spans[prior.run];
    const auto& span = text_.spans[item.run];
    if (!isShapedApart(item, prior) ||
        priorSpan.fontKerning.value_or(params_.fontKerning) == FontKerning::None ||
        span.fontKerning.value_or(params_.fontKerning) == FontKerning::None) {
      return 0;
    }
    const TextGlyph& priorGlyph = runs_[prior.run].glyphs[prior.glyph];
    const TextGlyph& glyph = runs_[item.run].glyphs[item.glyph];
    const bool vertical = isVertical(params_.writingMode);
    const auto orientation = vertical ? KernedPairOrientation(priorGlyph.sideways, glyph.sideways)
                                      : std::optional(span.textOrientation);
    if (!orientation) {
      return 0;
    }
    const FontHandle priorFace = GlyphFont(runs_[prior.run], priorGlyph);
    const FontHandle face = GlyphFont(runs_[item.run], glyph);
    if (!sameInstance(priorFace, runs_[prior.run].fontVariationSettings, face,
                      runs_[item.run].fontVariationSettings)) {
      return 0;
    }
    const TextBackend::ShapingContext context = bidiKerningContext(item, prior, priorFace == face);
    return backend_.crossSpanKernWithVariations(
        priorFace, runs_[prior.run].usedFontSizePx, face, runs_[item.run].usedFontSizePx,
        priorSource.codepoint, source.codepoint, vertical, *orientation, &context,
        {runs_[prior.run].fontVariationSettings, &variationWork_});
  }

  void rotateVerticalMark(TextGlyph& glyph, const TextGlyph& base) const {
    const double rotation = glyph.rotateDegrees - (glyph.sideways ? 90 : 0);
    const Vector2d offset(glyph.xPosition - base.xPosition, glyph.yPosition - base.yPosition);
    const Vector2d rotated =
        Transform2d::Rotate(rotation * MathConstants<double>::kDegToRad).transformPosition(offset);
    const Vector2d position(base.xPosition + rotated.x, base.yPosition + rotated.y);
    glyph.verticalCrossOffset += position.x - glyph.xPosition;
    glyph.verticalInlineOffset = glyph.verticalInlineOffset.value_or(glyph.verticalOriginOffset) +
                                 position.y - glyph.yPosition;
    glyph.xPosition = position.x;
    glyph.yPosition = position.y;
  }

  /// Aliases run storage after layout has finished appending runs.
  TextGlyph& bidiGlyph(size_t index) UTILS_LIFETIME_BOUND {
    const auto& item = bidiPlacements_[index];
    return runs_[item.run].glyphs[item.glyph];
  }

  /// Turns the marks of one positioning group. Returns false if a mark has no finite place.
  bool rotateVerticalGroupMarks(std::span<const size_t> order) {
    const bool backward = bidiGlyph(order.front()).rightToLeft;
    const auto glyphAt = [&](size_t index) -> TextGlyph& {
      return bidiGlyph(order[backward ? order.size() - 1 - index : index]);
    };
    bool finite = true;
    ForEachAttachedMark(order.size(), /*vertical=*/true, glyphAt,
                        [&](TextGlyph& mark, const TextGlyph& base) {
                          if (mark.rotateDegrees != (mark.sideways ? 90.0 : 0.0)) {
                            rotateVerticalMark(mark, base);
                            finite &= HasFiniteFlatGlyphGeometry(mark);
                          }
                        });
    return finite || normalBidi_.reject();
  }

  uint32_t verticalPositioningGroup(size_t index) const {
    return normalBidi_.characters[bidiPlacements_[index].character].positioningGroup;
  }

  bool rotateVerticalParagraphMarks(std::span<const size_t> order) {
    for (size_t first = 0; first < order.size();) {
      size_t end = first + 1;
      while (end < order.size() &&
             verticalPositioningGroup(order[end]) == verticalPositioningGroup(order[first])) {
        ++end;
      }
      if (!rotateVerticalGroupMarks(order.subspan(first, end - first))) {
        return false;
      }
      first = end;
    }
    return true;
  }

  void updateBidiExtent(const BidiPlacement& item, const NormalBidiPlan::Character& source,
                        const TextGlyph& glyph, BidiPen& pen) {
    auto& extent = runExtents_[item.run];
    const bool vertical = isVertical(params_.writingMode);
    const double begin = vertical ? glyph.yPosition - item.offsetY : glyph.xPosition - item.offsetX;
    const double end = begin + item.advance + item.spacing;
    const double cross =
        vertical ? glyph.xPosition - item.offsetX : pen.y + item.baseline + source.dy;
    if (!pen.haveExtent[item.run]) {
      extent = vertical ? RunPenExtent{cross, begin, cross, end}
                        : RunPenExtent{begin, cross, end, cross};
      pen.haveExtent[item.run] = true;
    } else if (vertical) {
      extent.startY = std::min(extent.startY, begin);
      extent.endY = std::max(extent.endY, end);
    } else {
      extent.startX = std::min(extent.startX, begin);
      extent.endX = std::max(extent.endX, end);
    }
  }

  std::pair<bool, bool> applyBidiGroupPosition(const BidiPlacement& item,
                                               std::optional<size_t> previous, BidiPen& pen) {
    if (item.character == pen.paragraphOrigin ||
        (previous && bidiPlacements_[*previous].character == item.character)) {
      return {};
    }
    const auto& source = normalBidi_.characters[item.character];
    const auto& span = text_.spans[source.span];
    const FontMetrics& metrics = SpanFontMetrics(span, params_);
    const auto x = bidiAuthoredPosition(source, span.xList, metrics, Lengthd::Extent::X);
    const auto y = bidiAuthoredPosition(source, span.yList, metrics, Lengthd::Extent::Y);
    moveBidiPen(x, y, pen);
    if (x || y) {
      chunkBoundaries_.push_back(
          {item.run, item.glyph, span.textAnchor, x.has_value(), y.has_value(),
           isVertical(params_.writingMode) ? pen.y + source.dy : pen.x + source.dx});
      chunkBoundaries_.back().visualFirstGlyph = std::pair(item.run, item.glyph);
      chunkBoundaries_.back().authoredShift =
          isVertical(params_.writingMode) ? source.dy : source.dx;
    }
    return {x.has_value(), y.has_value()};
  }

  bool placeBidiGlyph(size_t index, std::optional<size_t> previous, BidiPen& pen) {
    const auto& item = bidiPlacements_[index];
    const auto& source = normalBidi_.characters[item.character];
    auto& glyph = runs_[item.run].glyphs[item.glyph];
    const auto [absoluteX, absoluteY] = applyBidiGroupPosition(item, previous, pen);
    if (!absoluteX && !absoluteY) {
      const double kern = bidiKernBefore(index, previous);
      if (isVertical(params_.writingMode)) {
        pen.y += kern;
      } else {
        pen.x += kern;
      }
    }
    if (normalBidi_.work.rejected) {
      return normalBidi_.reject();
    }
    glyph.xPosition = pen.x + item.offsetX + source.dx;
    glyph.yPosition = pen.y + item.baseline + item.offsetY + source.dy;
    glyph.trailingSpacing = item.spacing;
    glyph.rightToLeft = source.level % 2 != 0;
    glyph.visualOrder = pen.visualOrder++;
    glyph.absoluteInlinePosition = (isVertical(params_.writingMode) ? absoluteY : absoluteX) ||
                                   (pen.firstVisual && pen.absoluteInline);
    pen.firstVisual = false;
    if (!HasFiniteFlatGlyphGeometry(glyph)) {
      return normalBidi_.reject();
    }
    updateBidiExtent(item, source, glyph, pen);
    if (isVertical(params_.writingMode)) {
      pen.y += item.advance + item.spacing;
    } else {
      pen.x += item.advance + item.spacing;
    }
    return true;
  }

  bool placeBidiParagraph(size_t paragraphIndex, std::vector<size_t>& order, BidiPen& pen) {
    const auto first = firstBidiAddressable(normalBidi_.paragraphs[paragraphIndex]);
    if (!first) {
      return true;
    }
    pen.paragraphOrigin = *first;
    beginBidiParagraph(order, normalBidi_.characters[*first], pen);
    for (size_t begin = 0; begin < order.size();) {
      size_t end = begin + 1;
      while (end < order.size() &&
             bidiCharacter(order[end]).line == bidiCharacter(order[begin]).line) {
        ++end;
      }
      const auto line = std::span<const size_t>(order).subspan(begin, end - begin);
      if (begin != 0) {
        continueBidiLine(line, pen);
      }
      if (!placeBidiLine(line, pen)) {
        return false;
      }
      begin = end;
    }
    return true;
  }

  /// Places the glyphs that one paragraph has on one line, in visual order.
  bool placeBidiLine(std::span<const size_t> glyphs, BidiPen& pen) {
    std::optional<size_t> previous;
    for (size_t index : glyphs) {
      if (!placeBidiGlyph(index, previous, pen)) {
        return false;
      }
      previous = index;
    }
    return !isVertical(params_.writingMode) || rotateVerticalParagraphMarks(glyphs);
  }

  bool placeNormalBidi() {
    if (normalBidi_.budget.rejected || normalBidi_.work.rejected) {
      return normalBidi_.reject();
    }
    if (!normalBidi_.enabled) {
      return true;
    }
    if (!layoutBidiLines()) {
      return normalBidi_.reject();
    }
    auto paragraphs = bidiParagraphItems();
    // INVARIANT: Flat placement replaces the chunks of flat text only.
    std::erase_if(chunkBoundaries_, [&](const ChunkBoundary& chunk) {
      return chunk.runIndex >= runs_.size() || !runs_[chunk.runIndex].onPath;
    });
    MarkTextChunkStarts(runs_, chunkBoundaries_);
    chunkBoundaries_.clear();
    BidiPen pen;
    pen.indent = TextAreaIndent(params_);
    pen.haveExtent.resize(runs_.size(), false);
    for (size_t index = 0; index < paragraphs.size(); ++index) {
      const size_t run = normalBidi_.characters[normalBidi_.paragraphs[index].first].span;
      if (text_.spans[run].pathSpline) {
        continue;
      }
      passBidiPathRuns(run, pen);
      if (!placeBidiParagraph(index, paragraphs[index], pen)) {
        return false;
      }
    }
    passBidiPathRuns(runs_.size(), pen);
    if (!normalBidi_.characters.empty()) {
      const auto& last = normalBidi_.characters.back();
      currentPenX_ = pen.x + last.dx;
      currentPenY_ = pen.y + last.dy + previousDefaultY_;
    }
    return true;
  }

  struct CrossSpanSegment {
    size_t spanIndex;
    size_t localStart;
    size_t localEnd;
    size_t combinedStart;
    size_t combinedEnd;
    std::string_view text;
  };

  std::optional<PreparedSpanChunk> takeCachedCrossSpanChunk(size_t spanIndex,
                                                            std::string_view spanText) {
    if (crossSpanNextOffset_ < crossSpanShapedChunks_.size() &&
        crossSpanFirstSpan_ + crossSpanNextOffset_ == spanIndex) {
      PreparedSpanChunk chunk = std::move(crossSpanShapedChunks_[crossSpanNextOffset_++]);
      if (crossSpanNextOffset_ == crossSpanShapedChunks_.size()) {
        crossSpanShapedChunks_.clear();
        crossSpanNextOffset_ = 0;
      }
      return chunk;
    }
    fallbackCoverage_.grant(spanText.size());
    return std::nullopt;
  }

  PreparedSpanShaping shapeSpanChunks(SpanState& state, size_t spanIndex, const ChunkShaper& shaper,
                                      const ClusterFallback& fallback,
                                      std::optional<PreparedSpanChunk> cachedHead) {
    EmergencyWrapOptions* emergency = emergencyOptions(state, spanIndex);
    std::optional<PreparedSpanChunk> crossSpanTail;
    if (!emergency && (!cachedHead || state.chunkRanges.size() > 1)) {
      crossSpanTail = shapeCrossSpanTail(state, spanIndex, fallback);
    }
    if (cachedHead || crossSpanTail) {
      return prepareSpanShapingWithCrossSpan(shaper, state.text, state.chunkRanges,
                                             state.indexMappings, std::move(cachedHead),
                                             std::move(crossSpanTail));
    }
    return PrepareSpanShaping(shaper, state.text, state.chunkRanges, state.indexMappings,
                              emergency);
  }

  bool sameDeclaredFamilies(const TextSpan& a, const TextSpan& b) const {
    const auto fa = a.fontFamilyList().empty() ? std::span<const RcString>(params_.fontFamilies)
                                               : a.fontFamilyList();
    const auto fb = b.fontFamilyList().empty() ? std::span<const RcString>(params_.fontFamilies)
                                               : b.fontFamilyList();
    if (fa.data() == fb.data() && fa.size() == fb.size()) {
      return true;
    }
    return std::equal(fa.begin(), fa.end(), fb.begin(), fb.end());
  }

  bool hasCrossSpanContinuationText(const SpanState& state, const TextSpan& nextSpan,
                                    std::string_view nextText) const {
    if (nextSpan.hidden || nextSpan.textPathFailed || nextText.empty() || normalBidi_.enabled ||
        StartsNewKerningChunk(nextSpan, state.vertical)) {
      return false;
    }
    const bool hasBreakingY = (!nextSpan.pathSpline || state.vertical) && nextSpan.hasExplicitY();
    return !nextSpan.hasExplicitX() && !hasBreakingY &&
           nextSpan.textTransform != TextTransform::FullWidth &&
           nextText.find_first_of(kBlankShapingControls) == std::string_view::npos;
  }

  bool matchesCrossSpanPathScope(const TextSpan& span, const TextSpan& nextSpan) const {
    if (nextSpan.pathSpline.has_value() != span.pathSpline.has_value()) {
      return false;
    }
    return !span.pathSpline.has_value() ||
           (nextSpan.textPathSourceEntity == span.textPathSourceEntity &&
            span.textPathSourceEntity != entt::null);
  }

  bool matchesCrossSpanStyleAndFont(const SpanState& state, const TextSpan& nextSpan,
                                    std::string_view nextText) const {
    const TextSpan& span = *state.span;
    const bool nextKerning =
        nextSpan.fontKerning.value_or(params_.fontKerning) != FontKerning::None;
    const auto styleTuple = [](const TextSpan& s) {
      return std::tie(s.fontVariant, s.fontSynthesisSmallCaps, s.fontSynthesisStyle,
                      s.openTypeLanguageTags, s.fontWeight, s.fontStyle, s.fontStretch,
                      s.fontOpticalSizing, s.fontVariationSettings, s.visibility, s.effectOwner);
    };
    if (UsedSpanOrientation(nextSpan, params_.writingMode) != state.orientation ||
        nextKerning != state.fontKerning || styleTuple(nextSpan) != styleTuple(span) ||
        !sameDeclaredFamilies(span, nextSpan)) {
      return false;
    }
    FontHandle nextFont = resolveSpanFaceCached(nextSpan);
    const double nextSpecifiedSize = ResolvedSpanFontSizePx(nextSpan, params_);
    float nextFontSizePx = CheckedFontSizePx(nextSpecifiedSize);
    nextFont = selectBackendSafeFont(backend_, fontManager_, nextFont);
    const auto nextAdjust = nextSpan.fontSizeAdjust.value_or(params_.fontSizeAdjust);
    nextFontSizePx = AdjustFontSize(backend_, nextFont, nextFontSizePx, nextAdjust);
    return nextFont == state.font && nextFontSizePx == state.fontSizePx &&
           HasAddressableSpanText(nextText, nextFontSizePx, nextSpecifiedSize, nextAdjust);
  }

  static bool matchesCrossSpanBaseline(const TextSpan& span, const TextSpan& nextSpan) {
    if (std::tie(span.alignmentBaseline, span.baselineShift, span.baselineShiftKeyword) !=
        std::tie(nextSpan.alignmentBaseline, nextSpan.baselineShift,
                 nextSpan.baselineShiftKeyword)) {
      return false;
    }
    return std::equal(span.ancestorBaselineShifts.begin(), span.ancestorBaselineShifts.end(),
                      nextSpan.ancestorBaselineShifts.begin(),
                      nextSpan.ancestorBaselineShifts.end(), [](const auto& a, const auto& b) {
                        return std::tie(a.keyword, a.shift, a.fontMetrics) ==
                               std::tie(b.keyword, b.shift, b.fontMetrics);
                      });
  }

  static bool sameResolvedPaint(const components::ResolvedPaintServer& a,
                                const components::ResolvedPaintServer& b) {
    if (a.index() != b.index()) {
      return false;
    }
    if (std::holds_alternative<PaintServer::None>(a)) {
      return true;
    }
    if (const auto* solidA = std::get_if<PaintServer::Solid>(&a)) {
      return *solidA == std::get<PaintServer::Solid>(b);
    }
    const auto& refA = std::get<components::PaintResolvedReference>(a);
    const auto& refB = std::get<components::PaintResolvedReference>(b);
    return refA.reference.handle.entity() == refB.reference.handle.entity() &&
           refA.fallback == refB.fallback && !refA.contextRemap.has_value() &&
           !refB.contextRemap.has_value();
  }

  static bool sameDecorationOrigin(const components::TextDecorationOrigin& a,
                                   const components::TextDecorationOrigin& b) {
    const auto originTuple = [](const components::TextDecorationOrigin& o) {
      return std::tie(o.lines, o.fillOpacity, o.strokeOpacity, o.strokeWidth, o.paintOrder.order,
                      o.style, o.thickness, o.underlineOffset, o.underlinePosition,
                      o.fillPatternSlot, o.strokePatternSlot);
    };
    const bool sameFont =
        a.font.has_value() == b.font.has_value() &&
        (!a.font || (a.font->font == b.font->font && a.font->usedSizePx == b.font->usedSizePx));
    return originTuple(a) == originTuple(b) && sameFont && sameResolvedPaint(a.fill, b.fill) &&
           sameResolvedPaint(a.stroke, b.stroke);
  }

  static bool sameDecorations(const std::shared_ptr<const components::TextDecorationData>& a,
                              const std::shared_ptr<const components::TextDecorationData>& b) {
    if (a == b) {
      return true;
    }
    if (!a || !b) {
      return false;
    }
    const auto originsA = a->origins();
    const auto originsB = b->origins();
    return std::equal(originsA.begin(), originsA.end(), originsB.begin(), originsB.end(),
                      sameDecorationOrigin);
  }

  static bool sameTextShadows(
      const std::shared_ptr<const std::vector<components::ResolvedTextShadow>>& a,
      const std::shared_ptr<const std::vector<components::ResolvedTextShadow>>& b) {
    if (a == b) {
      return true;
    }
    if (!a || !b) {
      return false;
    }
    return *a == *b;
  }

  static bool matchesCrossSpanPaintAndSpacing(const TextSpan& span, const TextSpan& nextSpan) {
    const auto paintTuple = [](const TextSpan& s) {
      return std::tie(s.hasComputedPaint, s.fillPatternSlot, s.strokePatternSlot, s.fillOpacity,
                      s.strokeOpacity, s.strokeWidth, s.strokeLinecap, s.strokeLinejoin,
                      s.strokeMiterLimit, s.strokeDashOffset, s.opacity, s.paintOrder.order,
                      s.textDecoration, s.emphasis, s.letterSpacingPx, s.wordSpacingPx);
    };
    const auto dashA = span.strokeDashLengths();
    const auto dashB = nextSpan.strokeDashLengths();
    return sameResolvedPaint(span.resolvedFill, nextSpan.resolvedFill) &&
           sameResolvedPaint(span.resolvedStroke, nextSpan.resolvedStroke) &&
           sameDecorations(span.decorations, nextSpan.decorations) &&
           sameTextShadows(span.textShadows, nextSpan.textShadows) &&
           paintTuple(span) == paintTuple(nextSpan) &&
           std::equal(dashA.begin(), dashA.end(), dashB.begin(), dashB.end());
  }

  static std::optional<double> constantSpanRotation(const SmallVector<double, 1>& rotateList) {
    if (rotateList.empty()) {
      return 0.0;
    }
    const double first = rotateList.front();
    return std::all_of(rotateList.begin(), rotateList.end(),
                       [first](double angle) { return angle == first; })
               ? std::optional<double>(first)
               : std::nullopt;
  }

  static bool matchesCrossSpanPositioningAndRotation(const TextSpan& span,
                                                     const TextSpan& nextSpan) {
    const bool nextHasDx = !nextSpan.dxList.empty() && nextSpan.dxList.front().has_value();
    const bool nextHasDy = !nextSpan.dyList.empty() && nextSpan.dyList.front().has_value();
    if (nextHasDx || nextHasDy) {
      return false;
    }
    const std::optional<double> rotA = constantSpanRotation(span.rotateList);
    return rotA.has_value() && rotA == constantSpanRotation(nextSpan.rotateList);
  }

  bool canExtendCrossSpanShaping(const SpanState& state, const TextSpan& nextSpan,
                                 std::string_view nextText) const {
    return hasCrossSpanContinuationText(state, nextSpan, nextText) &&
           matchesCrossSpanPathScope(*state.span, nextSpan) &&
           matchesCrossSpanBaseline(*state.span, nextSpan) &&
           matchesCrossSpanPaintAndSpacing(*state.span, nextSpan) &&
           matchesCrossSpanPositioningAndRotation(*state.span, nextSpan) &&
           matchesCrossSpanStyleAndFont(state, nextSpan, nextText);
  }

  bool canStartCrossSpanShaping(const SpanState& state, size_t spanIndex) const {
    if (!backend_.supportsComplexShaping() || params_.inlineSizePx > 0.0 || normalBidi_.enabled ||
        prepareEmergency_) {
      return false;
    }
    return !state.fullWidthText && state.controlShapingText.empty() && state.fontSizePx > 0.0f &&
           !state.chunkRanges.empty() && spanIndex + 1 < text_.spans.size();
  }

  bool mergeCrossSpanScript(uint32_t& groupScript, std::string_view text) const {
    const uint32_t nextScript = backend_.singleConcreteScript(text);
    if (nextScript == TextBackend::kMixedScripts) {
      return false;
    }
    if (nextScript == TextBackend::kNeutralScript) {
      return true;
    }
    if (groupScript == TextBackend::kNeutralScript) {
      groupScript = nextScript;
      return true;
    }
    return groupScript == nextScript;
  }

  bool tryAppendCrossSpanSegment(const SpanState& state, size_t nextIndex, size_t maxBytes,
                                 size_t& totalBytes, uint32_t& groupScript,
                                 std::vector<CrossSpanSegment>& segments,
                                 bool& moreChunksInSpan) const {
    const TextSpan& nextSpan = text_.spans[nextIndex];
    const std::string_view nextText(nextSpan.text.data() + nextSpan.start,
                                    nextSpan.end - nextSpan.start);
    if (!canExtendCrossSpanShaping(state, nextSpan, nextText)) {
      return false;
    }
    const SmallVector<std::optional<Lengthd>, 1> emptyLengths;
    const auto& nextYList =
        (nextSpan.pathSpline && !state.vertical) ? emptyLengths : nextSpan.yList;
    const auto nextRanges = FindSpanShapingRanges(nextSpan, nextText, nextSpan.xList, nextYList);
    if (nextRanges.empty()) {
      return false;
    }
    const ChunkRange& headRange = nextRanges.front();
    const size_t headLength = headRange.byteEnd - headRange.byteStart;
    const std::string_view headText = nextText.substr(headRange.byteStart, headLength);
    if (headLength == 0 || headLength > maxBytes - totalBytes ||
        !mergeCrossSpanScript(groupScript, headText)) {
      return false;
    }
    segments.push_back({nextIndex, headRange.byteStart, headRange.byteEnd, totalBytes,
                        totalBytes + headLength, headText});
    totalBytes += headLength;
    moreChunksInSpan = nextRanges.size() > 1;
    return true;
  }

  std::vector<CrossSpanSegment> collectCrossSpanSegments(const SpanState& state,
                                                         size_t spanIndex) const {
    constexpr size_t kMaximumCombinedBytes = 64u * 1024u * 1024u;
    const ChunkRange& tailRange = state.chunkRanges.back();
    const size_t tailLength = tailRange.byteEnd - tailRange.byteStart;
    if (tailLength == 0 || tailLength > kMaximumCombinedBytes) {
      return {};
    }

    const std::string_view tailText = state.text.substr(tailRange.byteStart, tailLength);
    uint32_t groupScript = TextBackend::kNeutralScript;
    if (!mergeCrossSpanScript(groupScript, tailText)) {
      return {};
    }

    std::vector<CrossSpanSegment> segments;
    segments.push_back(
        {spanIndex, tailRange.byteStart, tailRange.byteEnd, 0, tailLength, tailText});
    size_t totalBytes = tailLength;
    for (size_t nextIndex = spanIndex + 1; nextIndex < text_.spans.size(); ++nextIndex) {
      bool moreChunksInSpan = false;
      if (!tryAppendCrossSpanSegment(state, nextIndex, kMaximumCombinedBytes, totalBytes,
                                     groupScript, segments, moreChunksInSpan) ||
          moreChunksInSpan) {
        break;
      }
    }
    return segments;
  }

  static std::vector<PreparedSpanChunk> partitionCrossSpanShaped(
      const std::vector<CrossSpanSegment>& segments, const TextBackend::ShapedRun& combinedShaped,
      const std::vector<FontHandle>& combinedFaces) {
    std::vector<PreparedSpanChunk> partitioned(segments.size());
    for (size_t i = 0; i < segments.size(); ++i) {
      partitioned[i].shaped.backward = combinedShaped.backward;
      partitioned[i].shapedWithPreviousSpan = (i > 0);
    }

    for (size_t gi = 0; gi < combinedShaped.glyphs.size(); ++gi) {
      TextBackend::ShapedGlyph glyph = combinedShaped.glyphs[gi];
      const auto it = std::upper_bound(
          segments.begin(), segments.end(), static_cast<size_t>(glyph.cluster),
          [](size_t cluster, const CrossSpanSegment& seg) { return cluster < seg.combinedEnd; });
      const size_t segIdx =
          it != segments.end() ? static_cast<size_t>(it - segments.begin()) : segments.size() - 1;
      const CrossSpanSegment& seg = segments[segIdx];
      const size_t clampedCluster =
          std::clamp(static_cast<size_t>(glyph.cluster), seg.combinedStart, seg.combinedEnd - 1);
      glyph.cluster = static_cast<uint32_t>(seg.localStart + (clampedCluster - seg.combinedStart));
      partitioned[segIdx].shaped.glyphs.push_back(glyph);
      if (!combinedFaces.empty()) {
        partitioned[segIdx].faces.push_back(combinedFaces[gi]);
      }
    }

    for (auto& prepared : partitioned) {
      if (!prepared.faces.empty() && std::all_of(prepared.faces.begin(), prepared.faces.end(),
                                                 [](FontHandle face) { return !face; })) {
        prepared.faces.clear();
      }
      prepared.fragments.push_back(
          {0, prepared.shaped.glyphs.size(), BackwardShapedGroups(prepared.shaped)});
    }
    return partitioned;
  }

  Entity nearestTextLengthOwner(const TextSpan& span) const {
    Entity current = span.sourceEntity;
    while (current != entt::null && registry_.valid(current)) {
      const auto* textComp = registry_.try_get<components::TextComponent>(current);
      if (textComp && textComp->textLength.has_value() &&
          !components::HasDisplayContents(registry_, current)) {
        return current;
      }
      const auto* tree = registry_.try_get<donner::components::TreeComponent>(current);
      current = tree ? tree->parent() : entt::null;
    }
    return entt::null;
  }

  bool hasMergedClusterAcrossTextLengthBoundary(
      const std::vector<CrossSpanSegment>& segments,
      const std::vector<PreparedSpanChunk>& partitioned) const {
    Entity prevOwner = nearestTextLengthOwner(text_.spans[segments[0].spanIndex]);
    for (size_t i = 1; i < segments.size(); ++i) {
      const TextSpan& prevSpan = text_.spans[segments[i - 1].spanIndex];
      const TextSpan& curSpan = text_.spans[segments[i].spanIndex];
      const Entity curOwner = nearestTextLengthOwner(curSpan);
      const bool touchesTextLength = prevSpan.textLength.has_value() ||
                                     curSpan.textLength.has_value() || prevOwner != curOwner;
      prevOwner = curOwner;
      if (!touchesTextLength) {
        continue;
      }
      const auto& glyphs = partitioned[i].shaped.glyphs;
      if (glyphs.empty() || glyphs.front().cluster != segments[i].localStart) {
        return true;
      }
    }
    return false;
  }

  /// Shapes a contiguous run of compatible spans in a single buffer so complex scripts
  /// (e.g. Devanagari conjuncts) shape identically across `<tspan>` boundaries, then partitions
  /// the resulting glyphs back to their owning spans by cluster offset.
  std::optional<PreparedSpanChunk> shapeCrossSpanTail(const SpanState& state, size_t spanIndex,
                                                      const ClusterFallback& fallback) {
    if (spanIndex < crossSpanRejectedUntil_ || !canStartCrossSpanShaping(state, spanIndex)) {
      return std::nullopt;
    }
    const std::vector<CrossSpanSegment> segments = collectCrossSpanSegments(state, spanIndex);
    if (segments.size() < 2) {
      return std::nullopt;
    }

    std::string combinedText;
    combinedText.reserve(segments.back().combinedEnd);
    for (const CrossSpanSegment& seg : segments) {
      combinedText.append(seg.text);
    }
    for (size_t i = 1; i < segments.size(); ++i) {
      const TextSpan& futureSpan = text_.spans[segments[i].spanIndex];
      fallbackCoverage_.grant(futureSpan.end - futureSpan.start);
    }

    const TextSpan& span = *state.span;
    const ChunkShaper combinedShaper(
        backend_, variationWork_, state.run, combinedText, state.vertical, state.orientation,
        span.fontVariant, span.fontSynthesisSmallCaps, state.fontKerning, fallback, nullptr,
        spanIndex, span.openTypeLanguageTags, span.letterSpacingPx != 0.0);
    std::vector<FontHandle> combinedFaces;
    const TextBackend::ShapedRun combinedShaped =
        combinedShaper.shape({0, combinedText.size()}, combinedFaces);

    std::vector<PreparedSpanChunk> partitioned =
        partitionCrossSpanShaped(segments, combinedShaped, combinedFaces);
    if (hasMergedClusterAcrossTextLengthBoundary(segments, partitioned)) {
      crossSpanRejectedUntil_ = std::max(crossSpanRejectedUntil_, segments.back().spanIndex + 1);
      return std::nullopt;
    }
    crossSpanShapedChunks_.clear();
    crossSpanFirstSpan_ = spanIndex + 1;
    crossSpanNextOffset_ = 0;
    crossSpanShapedChunks_.reserve(segments.size() - 1);
    for (size_t i = 1; i < segments.size(); ++i) {
      crossSpanShapedChunks_.push_back(std::move(partitioned[i]));
    }
    return std::move(partitioned[0]);
  }

  static PreparedSpanShaping prepareSpanShapingWithCrossSpan(
      const ChunkShaper& shaper, std::string_view text, const std::vector<ChunkRange>& ranges,
      const ByteIndexMappings& mappings, std::optional<PreparedSpanChunk> cachedHead,
      std::optional<PreparedSpanChunk> crossSpanTail) {
    PreparedSpanShaping result;
    result.chunks.reserve(ranges.size());
    size_t codepointCount = 0;
    for (size_t pos = 0; pos < text.size(); ++codepointCount) {
      decodeUtf8(text, pos);
    }
    result.groupStarts.resize(codepointCount, false);
    for (size_t i = 0; i < ranges.size(); ++i) {
      PreparedSpanChunk prepared;
      if (i == 0 && cachedHead) {
        prepared = std::move(*cachedHead);
      } else if (i + 1 == ranges.size() && crossSpanTail) {
        prepared = std::move(*crossSpanTail);
      } else {
        prepared.shaped = shaper.shape(ranges[i], prepared.faces);
        prepared.fragments.push_back(
            {0, prepared.shaped.glyphs.size(), BackwardShapedGroups(prepared.shaped)});
      }
      PreparePositioningGroups(prepared, text, mappings, result.groupStarts);
      result.chunks.push_back(std::move(prepared));
    }
    return result;
  }

  bool firstFlatShaping_ = true;
  bool prepareEmergency_ = false;
  /// Ordinary wrap opportunities, analyzed only for emergency breaks and for lines of bidi text.
  SoftWrapOpportunities softWraps_;
  GraphemeBreaker graphemeUnits_;
  Registry& registry_;
  FontManager& fontManager_;
  TextBackend& backend_;
  const components::ComputedTextComponent& text_;
  const TextLayoutParams& params_;
  FontHandle baseFont_;
  float baseFontSizePx_ = 0.0f;
  std::vector<TextRun> runs_;
  bool haveCurrentPosition_ = false;
  double pendingDx_ = 0.0;
  double pendingDy_ = 0.0;
  double currentPenX_ = 0.0;
  double currentPenY_ = 0.0;
  double previousDefaultY_ = 0.0;
  uint32_t previousSpanCodepoint_ = 0;
  bool previousSpanSideways_ = false;
  FontHandle previousSpanFont_;
  float previousSpanFontSizePx_ = 0.0f;
  FontVariationSettings previousSpanVariations_;
  bool previousSpanKerning_ = true;
  FontVariant previousSpanFontVariant_ = FontVariant::Normal;
  TextOrientation previousSpanOrientation_ = TextOrientation::Mixed;
  std::optional<Entity> previousSpanPathSource_;
  Entity previousTextPathSource_ = entt::null;
  std::optional<size_t> firstPathRun_;
  TextPathStagingState pathStaging_;
  TextPathMeasurements& textPathMeasurements_;
  std::vector<DeferredTextPath> deferredTextPaths_;
  size_t deferredTextPathBytes_ = 0;
  std::vector<PostTextPathBoundary> postPathBoundaries_;
  std::vector<ChunkBoundary> chunkBoundaries_;
  std::vector<InlineDisplacement> inlineDisplacements_;
  AnchorExclusions anchorExclusions_;
  std::vector<RunPenExtent> runExtents_;
  /// Per run, the baseline distance that \ref spanCrossShift measures.
  std::vector<double> runCrossShifts_;
  std::vector<std::vector<size_t>> wrappedGlyphLines_;
  /// Shared by every shaping and kerning call, including the const kerning helpers.
  mutable TextBackend::VariationWork variationWork_;
  bool wrapped_ = false;
  bool* resourceRejected_ = nullptr;
  std::size_t* fallbackCoverageEntries_ = nullptr;
  std::size_t* declaredFamilyListBuilds_ = nullptr;
  std::optional<FirstWrapBreak>* firstWrapBreak_ = nullptr;
  struct ResolvedFaceKey {
    const SmallVector<RcString, 1>* families = nullptr;
    int fontWeight = 400;
    FontStyle fontStyle = FontStyle::Normal;
    FontStretch fontStretch = FontStretch::Normal;
    bool operator==(const ResolvedFaceKey&) const = default;
  };

  struct ResolvedFaceKeyHash {
    std::size_t operator()(const ResolvedFaceKey& key) const noexcept {
      std::size_t h = std::hash<const SmallVector<RcString, 1>*>()(key.families);
      h ^= std::hash<int>()(key.fontWeight) + 0x9e3779b9 + (h << 6) + (h >> 2);
      h ^= static_cast<std::size_t>(key.fontStyle) + 0x9e3779b9 + (h << 6) + (h >> 2);
      h ^= static_cast<std::size_t>(key.fontStretch) + 0x9e3779b9 + (h << 6) + (h >> 2);
      return h;
    }
  };

  FontHandle resolveSpanFaceCached(const TextSpan& span) const {
    const SmallVector<RcString, 1>* familiesPtr =
        span.fontFamilyList().empty() ? nullptr : span.fontFamilies.get();
    const ResolvedFaceKey key{familiesPtr, span.fontWeight, span.fontStyle.faceStyle(),
                              span.fontStretch};
    auto [found, inserted] = resolvedSpanFaces_.try_emplace(key);
    if (!inserted) {
      return found->second;
    }
    if (engineCache_ != nullptr && familiesPtr != nullptr) {
      const PseudoFontCache::ResolvedFaceKey engineKey{
          familiesPtr, span.fontWeight, span.fontStyle.faceStyle(), span.fontStretch, baseFont_};
      if (const auto cached = engineCache_->findResolvedFace(engineKey, span.fontFamilies)) {
        fontManager_.recordDependencies(cached->dependencies);
        found->second = cached->font;
        return found->second;
      }
      if (resolvedSpanFaceMisses_ != nullptr) {
        ++(*resolvedSpanFaceMisses_);
      }
      std::vector<FontFaceDependency> dependencies;
      {
        const auto capture = fontManager_.captureDependencies(dependencies);
        found->second = ResolveSpanFace(fontManager_, span, params_.fontFamilies, baseFont_);
      }
      engineCache_->storeResolvedFace(engineKey, span.fontFamilies, found->second,
                                      std::move(dependencies));
      return found->second;
    }
    if (resolvedSpanFaceMisses_ != nullptr) {
      ++(*resolvedSpanFaceMisses_);
    }
    found->second = ResolveSpanFace(fontManager_, span, params_.fontFamilies, baseFont_);
    return found->second;
  }

  PseudoFontCache* engineCache_ = nullptr;
  std::size_t* resolvedSpanFaceMisses_ = nullptr;
  FallbackCoverage fallbackCoverage_;
  DeclaredFaceFamilies declaredFamilies_{fontManager_};
  mutable std::unordered_map<ResolvedFaceKey, FontHandle, ResolvedFaceKeyHash> resolvedSpanFaces_;
  NormalBidiPlan normalBidi_;
  std::vector<BidiPathPen> bidiPathPens_;
  std::vector<BidiPlacement> bidiPlacements_;
  size_t admittedBidiGlyphs_ = 0;
  std::vector<PreparedSpanChunk> crossSpanShapedChunks_;
  size_t crossSpanFirstSpan_ = 0;
  size_t crossSpanNextOffset_ = 0;
  size_t crossSpanRejectedUntil_ = 0;
};

void NegatePositions(SmallVector<std::optional<Lengthd>, 1>& positions,
                     const TextLayoutParams& params, const FontMetrics& metrics,
                     Lengthd::Extent extent) {
  for (std::optional<Lengthd>& position : positions) {
    if (position) {
      position = Lengthd(-position->toPixels(params.viewBox, metrics, extent), Lengthd::Unit::Px);
    }
  }
}

/**
 * Returns \p text as the `sideways-*` writing modes lay it out. Both modes set every character
 * sideways, whatever its `text-orientation`. A `sideways-lr` line is a `sideways-rl` line turned
 * by 180 degrees, so its flat text is laid out as `sideways-rl` text at negated positions, and
 * layout turns the result.
 *
 * @param text Text to lay out.
 * @param params Layout parameters, with a `sideways-*` writing mode.
 */
components::ComputedTextComponent MakeSidewaysLayoutText(
    const components::ComputedTextComponent& text, const TextLayoutParams& params) {
  components::ComputedTextComponent result = text;
  for (auto& span : result.spans) {
    span.textOrientation = TextOrientation::Sideways;
    if (params.writingMode != WritingMode::SidewaysLr || span.pathSpline) {
      continue;
    }
    const FontMetrics& metrics = SpanFontMetrics(span, params);
    NegatePositions(span.xList, params, metrics, Lengthd::Extent::X);
    NegatePositions(span.dxList, params, metrics, Lengthd::Extent::X);
    NegatePositions(span.yList, params, metrics, Lengthd::Extent::Y);
    NegatePositions(span.dyList, params, metrics, Lengthd::Extent::Y);
  }
  return result;
}

/**
 * Returns \p text as line layout reads it: without the positions that wrapped text ignores, and
 * changed for the `sideways-*` writing modes.
 *
 * @param text Text to lay out.
 * @param params Layout parameters.
 * @param[out] storage Holds the changed copy, if the text needs one.
 */
const components::ComputedTextComponent& PrepareLayoutText(
    const components::ComputedTextComponent& text UTILS_LIFETIME_BOUND,
    const TextLayoutParams& params,
    std::optional<components::ComputedTextComponent>& storage UTILS_LIFETIME_BOUND) {
  if (params.inlineSizePx > 0.0) {
    storage = WithoutIgnoredPositions(text);
  }
  if (isSidewaysWritingMode(params.writingMode)) {
    storage = MakeSidewaysLayoutText(storage ? *storage : text, params);
  }
  return storage ? *storage : text;
}

/**
 * Lays a text out with right-to-left text in its visual order, or in logical order if ordering it
 * exceeds the limits of bidi layout.
 *
 * @param startLayout Returns a new \ref TextLayoutInvocation for the text.
 * @param discardResults Clears what the refused attempt reported.
 */
template <typename StartLayout, typename DiscardResults>
std::vector<TextRun> RunTextLayout(const StartLayout& startLayout,
                                   const DiscardResults& discardResults) {
  {
    TextLayoutInvocation invocation = startLayout();
    std::vector<TextRun> runs = invocation.run(/*orderBidiText=*/true);
    if (!invocation.exceedsBidiLimits()) {
      return runs;
    }
  }
  discardResults();
  return startLayout().run(/*orderBidiText=*/false);
}

std::optional<FirstWrapBreak> FindFirstWrappedLineBreak(
    Registry& registry, FontManager& fontManager, TextBackend& backend,
    const components::ComputedTextComponent& text, const TextLayoutParams& params,
    std::size_t variationWorkLimit, PseudoFontCache* engineCache) {
  std::optional<components::ComputedTextComponent> storage;
  const components::ComputedTextComponent& layoutText = PrepareLayoutText(text, params, storage);
  TextPathMeasurements textPathMeasurements;
  std::optional<FirstWrapBreak> firstBreak;
  RunTextLayout(
      [&] {
        return TextLayoutInvocation(registry, fontManager, backend, layoutText, params,
                                    textPathMeasurements, /*resourceRejected=*/nullptr,
                                    /*fallbackCoverageEntries=*/nullptr,
                                    /*bidiRunCandidates=*/nullptr,
                                    /*bidiRunCandidateLimit=*/std::nullopt,
                                    /*declaredFamilyListBuilds=*/nullptr, variationWorkLimit,
                                    &firstBreak, engineCache);
      },
      [&] { firstBreak.reset(); });
  return firstBreak;
}

}  // namespace

std::vector<TextRun> TextEngine::layout(const components::ComputedTextComponent& text,
                                        const TextLayoutParams& params, bool* refused) {
  bool resourceRejected = false;
  std::vector<TextRun> runs = layoutWithResourceStatus(text, params, resourceRejected);
  if (refused != nullptr) {
    *refused = resourceRejected && runs.empty();
  }
  return runs;
}

std::vector<TextRun> TextEngine::layoutWithResourceStatus(
    const components::ComputedTextComponent& text, const TextLayoutParams& params,
    bool& resourceRejected) {
  ++layoutCallCount_;
  resourceRejected = false;
  declaredFamilyListBuilds_ = 0;
  resolvedSpanFaceMisses_ = 0;
  bidiRunCandidates_ = 0;
  syncPseudoFontCache();
  std::optional<components::ComputedTextComponent> storage;
  const components::ComputedTextComponent& layoutText = PrepareLayoutText(text, params, storage);
  TextPathMeasurements textPathMeasurements;
  std::vector<TextRun> runs = RunTextLayout(
      [&] {
        return TextLayoutInvocation(
            registry_, fontManager_, *backend_, layoutText, params, textPathMeasurements,
            &resourceRejected, &fallbackCoverageEntries_, &bidiRunCandidates_,
            bidiRunCandidateLimit_, &declaredFamilyListBuilds_, variationWorkLimit_,
            /*firstWrapBreak=*/nullptr, pseudoFontCache_.get(), &resolvedSpanFaceMisses_);
      },
      [&] { resourceRejected = false; });
  for (size_t index = 0; index < runs.size() && index < text.spans.size(); ++index) {
    const auto& span = text.spans[index];
    const bool allow = span.fontSynthesisStyle == FontSynthesisStyle::Auto ||
                       (span.fontSynthesisStyle == FontSynthesisStyle::ObliqueOnly &&
                        span.fontStyle.style == FontStyle::Oblique);
    for (TextGlyph& glyph : runs[index].glyphs) {
      glyph.allowSyntheticOblique = allow;
    }
  }
  return runs;
}

FontVMetrics TextEngine::fontVMetrics(FontHandle font) const {
  return backend_->fontVMetrics(font);
}

float TextEngine::scaleForPixelHeight(FontHandle font, float pixelHeight) const {
  return backend_->scaleForPixelHeight(font, pixelHeight);
}

float TextEngine::scaleForEmToPixels(FontHandle font, float pixelHeight) const {
  return backend_->scaleForEmToPixels(font, pixelHeight);
}

std::optional<UnderlineMetrics> TextEngine::underlineMetrics(FontHandle font) const {
  return backend_->underlineMetrics(font);
}

std::optional<UnderlineMetrics> TextEngine::strikeoutMetrics(FontHandle font) const {
  return backend_->strikeoutMetrics(font);
}

std::optional<SubSuperMetrics> TextEngine::subSuperMetrics(FontHandle font) const {
  return backend_->subSuperMetrics(font);
}

Path TextEngine::glyphOutline(FontHandle font, int glyphIndex, float scale) const {
  return backend_->glyphOutline(font, glyphIndex, scale);
}

Path TextEngine::glyphOutline(FontHandle font, int glyphIndex, float scale,
                              bool allowSyntheticOblique) const {
  return backend_->glyphOutline(font, glyphIndex, scale, allowSyntheticOblique);
}

Path TextEngine::glyphOutline(FontHandle font, int glyphIndex, float scale,
                              bool allowSyntheticOblique,
                              const FontVariationSettings& variations) const {
  return backend_->glyphOutlineWithVariations(font, glyphIndex, scale, allowSyntheticOblique,
                                              variations);
}

#ifdef DONNER_TEXT_ENABLED
std::optional<FontManager::GlyphOutlineComplexity> TextEngine::colrLayerComplexity(
    FontHandle font, const ColrGlyphLayer& layer, const FontVariationSettings& variations) const {
  auto complexity = glyphOutlineComplexity(font, layer.glyphIndex, variations);
  if (complexity) {
    // INVARIANT: Every box needs a look at all points, also if it cuts nothing.
    const std::size_t halves = 2u + layer.clipBoxes.size();
    complexity->work = complexity->work > (std::numeric_limits<std::size_t>::max() - 1u) / halves
                           ? std::numeric_limits<std::size_t>::max()
                           : (complexity->work * halves + 1u) / 2u;
  }
  return complexity;
}

Path TextEngine::colrLayerOutline(FontHandle font, const ColrGlyphLayer& layer, float scale,
                                  bool allowSyntheticOblique,
                                  const FontVariationSettings& variations,
                                  const std::function<bool(std::size_t)>& admitClip) const {
  // INVARIANT: A synthesized oblique slants the whole color glyph, so it comes after the transform
  // of the layer and the clip boxes.
  Path outline = PlaceColrLayerOutline(
      glyphOutline(font, layer.glyphIndex, scale, /*allowSyntheticOblique=*/false, variations),
      layer, scale, admitClip);
  if (allowSyntheticOblique && !outline.empty() &&
      backend_->synthesizesOblique(font, layer.glyphIndex, variations)) {
    outline =
        transformPath(outline, Transform2d::SkewX(-std::atan(TextBackend::kSyntheticObliqueSlant)));
  }
  return outline;
}

Path TextEngine::colrBoxOutline(FontHandle font, int glyphIndex, const Box2d& box, float scale,
                                bool allowSyntheticOblique,
                                const FontVariationSettings& variations) const {
  const Path outline =
      PathBuilder()
          .addRect(Box2d(Vector2d(box.topLeft.x, -box.bottomRight.y) * static_cast<double>(scale),
                         Vector2d(box.bottomRight.x, -box.topLeft.y) * static_cast<double>(scale)))
          .build();
  return allowSyntheticOblique && backend_->synthesizesOblique(font, glyphIndex, variations)
             ? transformPath(outline,
                             Transform2d::SkewX(-std::atan(TextBackend::kSyntheticObliqueSlant)))
             : outline;
}

Transform2d TextEngine::colrLayerPixelFromGradient(FontHandle font, const ColrGlyphLayer& layer,
                                                   float scale, bool allowSyntheticOblique,
                                                   const FontVariationSettings& variations) const {
  const Transform2d pixelFromGradient =
      layer.glyphFromGradient * Transform2d::Scale(Vector2d(scale, -scale));
  return allowSyntheticOblique && backend_->synthesizesOblique(font, layer.glyphIndex, variations)
             ? pixelFromGradient *
                   Transform2d::SkewX(-std::atan(TextBackend::kSyntheticObliqueSlant))
             : pixelFromGradient;
}
#endif

namespace {

bool IsFiniteShapedGlyph(const TextBackend::ShapedGlyph& glyph) {
  return std::isfinite(glyph.xKern) && std::isfinite(glyph.xAdvance) &&
         std::isfinite(glyph.xOffset) && std::isfinite(glyph.yOffset);
}

constexpr std::size_t kMaximumOutlineUtf8Bytes = 64;
constexpr std::size_t kMaximumOutlineShapedGlyphs = 16;
constexpr std::size_t kMaximumOutlineFallbackFaces = 16;

bool ConsumeOutlineWork(std::size_t cost, const TextEngine::ShapedTextOutlineBudget& budget,
                        bool& budgetExhausted) {
  if (budget.remainingWork == nullptr) {
    return true;
  }
  if (cost > *budget.remainingWork) {
    *budget.remainingWork = 0;
    budgetExhausted = true;
    return false;
  }
  *budget.remainingWork -= cost;
  return true;
}

bool AdmitShapedGlyphOutline(const TextEngine& engine, const FontManager& fontManager,
                             FontHandle font, int glyphIndex,
                             const FontVariationSettings* variations,
                             const TextEngine::ShapedTextOutlineBudget& budget, bool& hasComplexity,
                             bool& budgetExhausted) {
  const std::optional<FontManager::GlyphOutlineComplexity> complexity =
      engine.glyphOutlineComplexity(font, glyphIndex,
                                    variations ? *variations : FontVariationSettings{});
  hasComplexity = complexity.has_value();
  if (complexity.has_value()) {
    if (complexity->maximumVertices > Path::kMaximumGeometryQueryWork ||
        complexity->work > Path::kMaximumGeometryQueryWork) {
      budgetExhausted = true;
      return false;
    }
    const std::size_t decodeCost =
        std::max<std::size_t>(1, std::max(complexity->work, complexity->maximumVertices));
    if (!ConsumeOutlineWork(decodeCost, budget, budgetExhausted)) {
      return false;
    }
  } else if (!fontManager.isTrustedFont(font)) {
    if (budget.admitGlyph) {
      (void)budget.admitGlyph(font, glyphIndex, complexity, false);
    }
    budgetExhausted = true;
    return false;
  }
  if (budget.admitGlyph && !budget.admitGlyph(font, glyphIndex, complexity, true)) {
    budgetExhausted = true;
    return false;
  }
  return true;
}

bool AdmitDecodedGlyphOutline(bool hasComplexity, const Path& outline,
                              const TextEngine::ShapedTextOutlineBudget& budget,
                              bool& budgetExhausted) {
  if (hasComplexity) {
    return true;
  }
  if (!ConsumeOutlineWork(outline.points().size(), budget, budgetExhausted)) {
    return false;
  }
  if (budget.admitOutline && !budget.admitOutline(outline)) {
    budgetExhausted = true;
    return false;
  }
  return true;
}

Path DecodeShapedGlyphOutline(const TextBackend& backend, FontHandle font, int glyphIndex,
                              float glyphScale, bool allowSyntheticOblique,
                              const FontVariationSettings* variations) {
  if (variations != nullptr && !variations->empty()) {
    return backend.glyphOutlineWithVariations(font, glyphIndex, glyphScale, allowSyntheticOblique,
                                              *variations);
  }
  return backend.glyphOutline(font, glyphIndex, glyphScale, allowSyntheticOblique);
}

bool AppendShapedGlyphOutline(const TextEngine& engine, const TextBackend& backend,
                              const FontManager& fontManager, FontHandle font, float baseScale,
                              const TextBackend::ShapedGlyph& glyph, double penX,
                              bool allowSyntheticOblique, const FontVariationSettings* variations,
                              const TextEngine::ShapedTextOutlineBudget& budget,
                              bool& budgetExhausted, PathBuilder& builder) {
  const float glyphScale = baseScale * glyph.fontSizeScale;
  if (glyph.glyphIndex == 0 || !(glyphScale > 0.0f) || !std::isfinite(glyphScale)) {
    return false;
  }
  bool hasComplexity = false;
  if (!AdmitShapedGlyphOutline(engine, fontManager, font, glyph.glyphIndex, variations, budget,
                               hasComplexity, budgetExhausted)) {
    return false;
  }
  const Path outline = DecodeShapedGlyphOutline(backend, font, glyph.glyphIndex, glyphScale,
                                                allowSyntheticOblique, variations);
  if (outline.empty() ||
      !AdmitDecodedGlyphOutline(hasComplexity, outline, budget, budgetExhausted)) {
    return false;
  }
  const double x = penX + glyph.xOffset;
  const double y = glyph.yOffset;
  if (!std::isfinite(x) || !std::isfinite(y)) {
    return false;
  }
  builder.addPath((x != 0.0 || y != 0.0) ? outline.transformed(Transform2d::Translate(x, y))
                                         : outline);
  return true;
}

bool IsValidTextOutlineRequest(const TextBackend* backend, FontHandle font, float pixelHeight,
                               std::string_view utf8) {
  return backend != nullptr && font && !utf8.empty() && utf8.size() <= kMaximumOutlineUtf8Bytes &&
         pixelHeight > 0.0f && std::isfinite(pixelHeight);
}

std::optional<TextBackend::ShapedRun> ShapeBoundedRun(
    const TextBackend& backend, FontHandle font, float pixelHeight, std::string_view utf8,
    FontVariant fontVariant, FontSynthesisSmallCaps fontSynthesisSmallCaps,
    const FontVariationSettings* variations, const TextEngine::ShapedTextOutlineBudget& budget,
    bool& budgetExhausted) {
  if (budgetExhausted ||
      !ConsumeOutlineWork(std::max<std::size_t>(1, utf8.size()), budget, budgetExhausted)) {
    return std::nullopt;
  }
  const FontVariant effectiveVariant =
      EffectiveSmallCapsVariant(backend, font, fontVariant, fontSynthesisSmallCaps, utf8, 0,
                                utf8.size(), false, TextOrientation::Mixed, nullptr);
  TextBackend::ShapedRun shaped =
      (variations != nullptr && !variations->empty())
          ? backend.shapeRunWithVariations(font, pixelHeight, utf8, 0, utf8.size(), false,
                                           TextOrientation::Mixed, effectiveVariant, false,
                                           TextBackend::VariationRequest(*variations))
          : backend.shapeRun(font, pixelHeight, utf8, 0, utf8.size(), false, effectiveVariant,
                             false);
  if (!ConsumeOutlineWork(std::max<std::size_t>(1, shaped.glyphs.size()), budget,
                          budgetExhausted)) {
    return std::nullopt;
  }
  if (shaped.glyphs.size() > kMaximumOutlineShapedGlyphs) {
    budgetExhausted = true;
    return std::nullopt;
  }
  return shaped;
}

FontVariationSettings ResolveAppliedOutlineVariations(const TextEngine& engine, FontHandle font,
                                                      const FontVariationSettings* variations) {
  if (variations == nullptr || variations->empty()) {
    return {};
  }
  return engine.appliedFontVariations(font, *variations);
}

Path BuildShapedRunOutline(const TextEngine& engine, const TextBackend& backend,
                           const FontManager& fontManager, FontHandle font, float scale,
                           std::span<const TextBackend::ShapedGlyph> glyphs,
                           bool allowSyntheticOblique,
                           const FontVariationSettings* effectiveVariations,
                           const TextEngine::ShapedTextOutlineBudget& budget, bool& hasMissingGlyph,
                           bool& budgetExhausted) {
  PathBuilder builder;
  double penX = 0.0;
  bool anyOutline = false;
  for (size_t i = 0; i < glyphs.size(); ++i) {
    const TextBackend::ShapedGlyph& glyph = glyphs[i];
    if (!IsFiniteShapedGlyph(glyph)) {
      return Path();
    }
    hasMissingGlyph = hasMissingGlyph || glyph.glyphIndex == 0;
    penX += (i != 0) ? glyph.xKern : 0.0;
    anyOutline = AppendShapedGlyphOutline(engine, backend, fontManager, font, scale, glyph, penX,
                                          allowSyntheticOblique, effectiveVariations, budget,
                                          budgetExhausted, builder) ||
                 anyOutline;
    if (budgetExhausted) {
      return Path();
    }
    penX += glyph.xAdvance;
  }
  return anyOutline ? builder.build() : Path();
}

Path TryShapeOutline(const TextEngine& engine, const TextBackend& backend,
                     const FontManager& fontManager, FontHandle font, float pixelHeight,
                     std::string_view utf8, FontVariant fontVariant,
                     FontSynthesisSmallCaps fontSynthesisSmallCaps, bool allowSyntheticOblique,
                     const FontVariationSettings* variations,
                     const TextEngine::ShapedTextOutlineBudget& budget, bool& hasMissingGlyph,
                     bool& budgetExhausted) {
  hasMissingGlyph = false;
  const FontVariationSettings applied = ResolveAppliedOutlineVariations(engine, font, variations);
  const FontVariationSettings* effectiveVariations = applied.empty() ? nullptr : &applied;
  const auto shaped =
      ShapeBoundedRun(backend, font, pixelHeight, utf8, fontVariant, fontSynthesisSmallCaps,
                      effectiveVariations, budget, budgetExhausted);
  const float scale = backend.scaleForPixelHeight(font, pixelHeight);
  if (!shaped || !(scale > 0.0f) || !std::isfinite(scale)) {
    return Path();
  }
  return BuildShapedRunOutline(engine, backend, fontManager, font, scale, shaped->glyphs,
                               allowSyntheticOblique, effectiveVariations, budget, hasMissingGlyph,
                               budgetExhausted);
}

void AppendDistinctFallbackFaces(FontManager& fontManager, FontHandle primaryFont,
                                 std::span<const RcString> families, int weight, int style,
                                 int stretch, std::vector<FontHandle>& out) {
  for (const RcString& family : families) {
    if (out.size() >= kMaximumOutlineFallbackFaces) {
      return;
    }
    if (!fontManager.hasFamily(family)) {
      continue;
    }
    for (const FontHandle face : fontManager.findFonts(family, weight, style, stretch)) {
      if (out.size() >= kMaximumOutlineFallbackFaces) {
        return;
      }
      if (!face || face == primaryFont || std::ranges::find(out, face) != out.end()) {
        continue;
      }
      out.push_back(face);
    }
  }
}

TextEngine::ShapedTextOutlineResult SearchFallbackTextOutline(
    const TextEngine& engine, const TextBackend& backend, FontManager& fontManager,
    std::span<const FontHandle> candidates, float pixelHeight, std::string_view utf8,
    FontVariant fontVariant, FontSynthesisSmallCaps fontSynthesisSmallCaps,
    bool allowSyntheticOblique, const FontVariationSettings* variations,
    const TextEngine::ShapedTextOutlineBudget& budget, Path firstNonEmpty,
    FontHandle firstNonEmptyFont) {
  bool hasMissing = false;
  bool budgetExhausted = false;
  for (const FontHandle face : candidates) {
    Path candidate = TryShapeOutline(engine, backend, fontManager, face, pixelHeight, utf8,
                                     fontVariant, fontSynthesisSmallCaps, allowSyntheticOblique,
                                     variations, budget, hasMissing, budgetExhausted);
    if (budgetExhausted) {
      return {};
    }
    if (!candidate.empty() && !hasMissing) {
      return {std::move(candidate), face};
    }
    if (firstNonEmpty.empty() && !candidate.empty()) {
      firstNonEmpty = std::move(candidate);
      firstNonEmptyFont = face;
    }
  }
  return {std::move(firstNonEmpty), firstNonEmptyFont};
}

}  // namespace

Path TextEngine::shapedTextOutline(FontHandle font, float pixelHeight,
                                   std::string_view utf8) const {
  return shapedTextOutlineResultWithFallback(font, pixelHeight, utf8, {}, 400, 0, 5, {}).outline;
}

Path TextEngine::shapedTextOutlineWithFallback(FontHandle primaryFont, float pixelHeight,
                                               std::string_view utf8,
                                               std::span<const RcString> families, int weight,
                                               int style, int stretch) const {
  return shapedTextOutlineResultWithFallback(primaryFont, pixelHeight, utf8, families, weight,
                                             style, stretch, {})
      .outline;
}

TextEngine::ShapedTextOutlineResult TextEngine::shapedTextOutlineResultWithFallback(
    FontHandle primaryFont, float pixelHeight, std::string_view utf8,
    std::span<const RcString> families, int weight, int style, int stretch,
    const ShapedTextOutlineBudget& budget, const FontVariationSettings* variations,
    bool allowSyntheticOblique, FontVariant fontVariant,
    FontSynthesisSmallCaps fontSynthesisSmallCaps) const {
  if (!IsValidTextOutlineRequest(backend_.get(), primaryFont, pixelHeight, utf8)) {
    return {};
  }
  bool hasMissing = false;
  bool budgetExhausted = false;
  Path firstNonEmpty =
      TryShapeOutline(*this, *backend_, fontManager_, primaryFont, pixelHeight, utf8, fontVariant,
                      fontSynthesisSmallCaps, allowSyntheticOblique, variations, budget, hasMissing,
                      budgetExhausted);
  FontHandle firstNonEmptyFont = firstNonEmpty.empty() ? FontHandle() : primaryFont;
  if (budgetExhausted) {
    return {};
  }
  if (!firstNonEmpty.empty() && !hasMissing) {
    return {std::move(firstNonEmpty), firstNonEmptyFont};
  }
  std::vector<FontHandle> candidates;
  AppendDistinctFallbackFaces(fontManager_, primaryFont, families, weight, style, stretch,
                              candidates);
  return SearchFallbackTextOutline(*this, *backend_, fontManager_, candidates, pixelHeight, utf8,
                                   fontVariant, fontSynthesisSmallCaps, allowSyntheticOblique,
                                   variations, budget, std::move(firstNonEmpty), firstNonEmptyFont);
}

FontVariationSettings TextEngine::appliedFontVariations(
    FontHandle font, const FontVariationSettings& requested) const {
  return AppliedFontVariations(fontManager_, font, requested);
}

std::optional<FontManager::GlyphOutlineComplexity> TextEngine::glyphOutlineComplexity(
    FontHandle font, int glyphIndex, const FontVariationSettings& variations) const {
  if (const auto variable =
          backend_->variableGlyphOutlineComplexity(font, glyphIndex, variations)) {
    return variable;
  }
  return fontManager_.glyphOutlineComplexity(font, glyphIndex);
}

bool TextEngine::isBitmapOnly(FontHandle font) const {
  return backend_->isBitmapOnly(font);
}

std::optional<TextBackend::BitmapGlyph> TextEngine::bitmapGlyph(FontHandle font, int glyphIndex,
                                                                float scale) const {
  return backend_->bitmapGlyph(font, glyphIndex, scale);
}

std::optional<TextBackend::BitmapGlyphMetrics> TextEngine::bitmapGlyphMetrics(FontHandle font,
                                                                              int glyphIndex,
                                                                              float scale) const {
  return backend_->bitmapGlyphMetrics(font, glyphIndex, scale);
}

std::optional<TextBackend::BitmapGlyph> TextEngine::bitmapGlyph(
    FontHandle font, int glyphIndex, float scale, const TextBackend::BitmapGlyphMetrics& admitted,
    std::size_t maximumRgbaBytes) const {
  return backend_->bitmapGlyph(font, glyphIndex, scale, admitted, maximumRgbaBytes);
}

void TextEngine::recordBitmapGlyphDecodeResult(const TextBackend::BitmapGlyphMetrics& metrics,
                                               BitmapGlyphDecodeResult result) {
  auto* existing = registry_.ctx().find<BitmapGlyphDecodeOutcomes>();
  auto& outcomes =
      existing != nullptr ? *existing : registry_.ctx().emplace<BitmapGlyphDecodeOutcomes>();
  const BitmapGlyphDecodeKey key = BitmapDecodeKey(metrics);
  if (auto found = outcomes.entries.find(key); found != outcomes.entries.end()) {
    if (found->second.metrics != metrics || found->second.result != result) {
      found->second = BitmapGlyphDecodeOutcome{metrics, result};
      ++outcomes.revision;
    }
    return;
  }
  if (outcomes.order.size() < kMaximumBitmapGlyphDecodeOutcomes) {
    outcomes.order.push_back(key);
  } else {
    outcomes.entries.erase(outcomes.order[outcomes.next]);
    outcomes.order[outcomes.next] = key;
    outcomes.next = (outcomes.next + 1) % outcomes.order.size();
  }
  outcomes.entries.emplace(key, BitmapGlyphDecodeOutcome{metrics, result});
  ++outcomes.revision;
}

std::optional<TextEngine::BitmapGlyphDecodeResult> TextEngine::bitmapGlyphDecodeResult(
    const TextBackend::BitmapGlyphMetrics& metrics) const {
  const auto* outcomes = registry_.ctx().find<BitmapGlyphDecodeOutcomes>();
  if (outcomes == nullptr) {
    return std::nullopt;
  }
  const auto found = outcomes->entries.find(BitmapDecodeKey(metrics));
  if (found == outcomes->entries.end() || found->second.metrics != metrics) {
    return std::nullopt;
  }
  return found->second.result;
}

std::uint64_t TextEngine::bitmapGlyphDecodeRevision() const {
  const auto* outcomes = registry_.ctx().find<BitmapGlyphDecodeOutcomes>();
  return outcomes != nullptr ? outcomes->revision : 0;
}

std::optional<double> TextEngine::measureChUnitInEm(std::span<const RcString> fontFamilies,
                                                    Entity geometryOwner) {
  std::vector<FontFaceDependency> dependencies;
  const auto measured = [&]() -> std::optional<double> {
    const auto capture = fontManager_.captureDependencies(dependencies);
    FontHandle font = FindFirstAvailableFont(fontManager_, fontFamilies);
    if (!font) {
      font = fontManager_.defaultFont();
    }

    TextBackendSimple measurementBackend(fontManager_, registry_);
    font = selectBackendSafeFont(measurementBackend, fontManager_, font);
    const auto shaped =
        measurementBackend.shapeRun(font, 1.0f, "0", 0, 1, false, FontVariant::Normal, false);
    if (shaped.glyphs.empty()) {
      return std::nullopt;
    }
    return shaped.glyphs.front().xAdvance;
  }();
  if (geometryOwner != entt::null) {
    if (dependencies.empty()) {
      registry_.remove<components::FontMetricDependenciesComponent>(geometryOwner);
    } else {
      registry_.emplace_or_replace<components::FontMetricDependenciesComponent>(
          geometryOwner, std::move(dependencies), fontManager_.fontResourceRevision(),
          fontManager_.hostFontKey());
    }
  }
  return measured;
}

components::GeometryPreparationResourceBudget& TextGeometryBudget(Registry& registry) {
  auto& context = registry.ctx();
  if (!context.contains<components::GeometryPreparationResourceBudget>()) {
    std::shared_ptr<components::DocumentResourceFamilyBudget> family;
    if (const auto* familyContext = context.find<components::DocumentResourceFamilyContext>()) {
      family = familyContext->budget;
    }
    context.emplace<components::GeometryPreparationResourceBudget>(std::move(family));
  }
  return context.get<components::GeometryPreparationResourceBudget>();
}

bool ReserveStretchedCacheOutline(const TextEngine& engine, Registry& registry, Entity owner,
                                  FontHandle font, int glyphIndex,
                                  const FontVariationSettings& variations,
                                  std::size_t& retainedBytes, bool persistReservation = true) {
  constexpr std::size_t kExpansion = kMaximumTextPathWarpExpansion;
  const auto complexity = engine.glyphOutlineComplexity(font, glyphIndex, variations);
  if (!complexity || complexity->maximumVertices > Path::kMaximumGeometryQueryWork / kExpansion ||
      complexity->work > Path::kMaximumGeometryQueryWork / kExpansion) {
    return false;
  }
  constexpr std::size_t kPerVertexBytes = sizeof(Vector2d) + sizeof(Path::Command);
  const std::size_t expandedVertices = complexity->maximumVertices * kExpansion;
  if (expandedVertices >
      (components::GeometryPreparationResourceBudget::kMaximumBytes - retainedBytes) /
          kPerVertexBytes) {
    return false;
  }
  retainedBytes += expandedVertices * kPerVertexBytes;
  return !persistReservation || TextGeometryBudget(registry).reserve(owner, retainedBytes);
}

/// Returns how far the character cells of \p run reach above and below its baseline.
std::pair<double, double> RunCellExtent(const TextEngine& engine, const TextRun& run) {
  const float scale = run.font ? engine.scaleForPixelHeight(run.font, run.usedFontSizePx) : 0.0f;
  if (!(scale > 0.0f)) {
    return {static_cast<double>(run.usedFontSizePx), 0.0};
  }
  const FontVMetrics metrics = engine.fontVMetrics(run.font);
  return {static_cast<double>(metrics.ascent) * scale,
          -static_cast<double>(metrics.descent) * scale};
}

/// Returns the area of \p glyph that receives pointer events, in glyph space: its character cell
/// and the letter and word spacing after it. The spacing turns with the glyph, as its advance does.
/// The glyph must not be on a stretched path.
///
/// On a path, layout reports a glyph that falls off the path with glyph index 0, which is also the
/// index of a missing glyph (`.notdef`). Nothing in the layout of a path with `method="align"`
/// tells them apart, so a missing glyph on such a path has no area either.
Box2d GlyphHitCell(const TextRun& run, const TextGlyph& glyph, double emTop, double emBottom) {
  // INVARIANT: A glyph that fell off its path was never placed, so its position is meaningless and
  // must not be tested.
  if (run.onPath && glyph.glyphIndex == 0) {
    return Box2d();
  }
  Box2d cell = GlyphCell(run, glyph, emTop, emBottom);
  if (glyph.trailingSpacing <= 0.0) {
    return cell;
  }
  if (IsUprightInVerticalText(run, glyph)) {
    cell.bottomRight.y += glyph.trailingSpacing;
    return cell;
  }
  const bool vertical = isVertical(run.writingMode);
  // INVARIANT: In a line that goes up, the advance and the offset are negative, but the glyph's own
  // axis goes up too, and the spacing is a distance.
  const double axis = run.writingMode == WritingMode::SidewaysLr && !run.onPath ? -1.0 : 1.0;
  const double advance = vertical && !run.onPath ? axis * glyph.yAdvance : glyph.xAdvance;
  const Vector2d penOffset = vertical
                                 ? Vector2d(axis * glyph.verticalInlineOffset.value_or(0.0), 0.0)
                                 : glyph.horizontalPenOffset;
  const double spacingStart = advance - penOffset.x;
  const double spacingEnd = spacingStart + glyph.trailingSpacing;
  if (advance == 0.0) {
    // INVARIANT: A mark has no cell, only spacing. The spacing is on the line, at the pen, so it
    // must not move along the line with a mark that is placed over a letter.
    return Box2d(Vector2d(spacingStart, cell.topLeft.y - penOffset.y),
                 Vector2d(spacingEnd, cell.bottomRight.y - penOffset.y));
  }
  cell.topLeft.x = std::min(cell.topLeft.x, spacingStart);
  cell.bottomRight.x = std::max(cell.bottomRight.x, spacingEnd);
  return cell;
}

/// Returns the union of the glyph cells of \p run. If the run is on a stretched path, also sets
/// \p outStretchedCellBounds to the bounds of each glyph's character cell.
std::optional<Box2d> CachedTextRunCellBounds(
    const TextRun& run, double emTop, double emBottom,
    std::vector<std::optional<Box2d>>& outStretchedCellBounds) {
  Box2d result;
  bool initialized = false;
  outStretchedCellBounds.assign(run.stretchedTextPath ? run.glyphs.size() : 0u, std::nullopt);
  for (std::size_t glyphIndex = 0; glyphIndex < run.glyphs.size(); ++glyphIndex) {
    const TextGlyph& glyph = run.glyphs[glyphIndex];
    const std::optional<Box2d> cell = PlacedGlyphCellBounds(run, glyph, emTop, emBottom);
    if (!cell) {
      continue;
    }
    if (run.stretchedTextPath && glyph.textPathOrigin) {
      outStretchedCellBounds[glyphIndex] = cell;
    }
    addBox(result, initialized, *cell);
  }
  return initialized ? std::optional(result) : std::nullopt;
}

/// Returns the bounds of the areas of \p run that receive pointer events, or `std::nullopt` if
/// there are none.
/// @param run Run to add. @param emTop Ascent of its cells. @param emBottom Descent of its cells.
/// @param stretchedCellBounds Bounds of the cells of a run on a stretched path.
std::optional<Box2d> CharacterHitBounds(const TextRun& run, double emTop, double emBottom,
                                        std::span<const std::optional<Box2d>> stretchedCellBounds) {
  bool initialized = false;
  Box2d result;
  for (const std::optional<Box2d>& cell : stretchedCellBounds) {
    if (cell) {
      addBox(result, initialized, *cell);
    }
  }
  if (!run.stretchedTextPath) {
    for (const TextGlyph& glyph : run.glyphs) {
      if (const Box2d cell = GlyphHitCell(run, glyph, emTop, emBottom); !cell.isEmpty()) {
        addBox(result, initialized, TextRootFromGlyph(glyph).transformBox(cell));
      }
    }
  }
  return initialized ? std::optional(result) : std::nullopt;
}

Path PlaceCachedGlyphOutline(Path outline, const TextRun& run, const TextGlyph& glyph) {
  if (glyph.stretchScaleX != 1.0f || glyph.stretchScaleY != 1.0f) {
    outline = transformPath(outline, Transform2d::Scale(glyph.stretchScaleX, glyph.stretchScaleY));
  }
  if (run.stretchedTextPath && glyph.textPathOrigin) {
    return PlaceStretchedTextPathOutline(std::move(outline), run, glyph);
  }
  Transform2d textElementFromGlyphLocal = Transform2d::Translate(glyph.xPosition, glyph.yPosition);
  if (glyph.rotateDegrees != 0.0) {
    textElementFromGlyphLocal =
        Transform2d::Rotate(glyph.rotateDegrees * MathConstants<double>::kPi / 180.0) *
        textElementFromGlyphLocal;
  }
  return transformPath(outline, textElementFromGlyphLocal);
}

/// Returns a canonical path advance in text-layout axes, including authored glyph rotation.
Vector2d CachedTextPathAdvance(const TextGlyph& glyph, bool vertical) {
  const double rotation = glyph.rotateDegrees + (vertical && !glyph.sideways ? 90.0 : 0.0);
  const double angle = rotation * MathConstants<double>::kDegToRad;
  const double cosine = std::cos(angle);
  const double sine = std::sin(angle);
  return Vector2d(glyph.xAdvance * cosine - glyph.yAdvance * sine,
                  glyph.xAdvance * sine + glyph.yAdvance * cosine);
}

/// Returns the alignment point of \p glyph, where its advance starts. In vertical text the origin
/// of the outline is offset from that point.
Vector2d GlyphAlignmentPoint(const TextRun& run, const TextGlyph& glyph) {
  const Vector2d position(glyph.xPosition, glyph.yPosition);
  const double across = isVertical(run.writingMode) ? glyph.verticalCrossOffset : 0.0;
  const double along = isVertical(run.writingMode)
                           ? glyph.verticalInlineOffset.value_or(glyph.verticalOriginOffset)
                           : 0.0;
  if (!run.onPath) {
    return position - Vector2d(across, along);
  }
  // INVARIANT: On a path, the offset turns with the glyph. The point must be found in glyph space,
  // or it would leave the path wherever the path is not vertical.
  const Vector2d glyphPoint = glyph.sideways ? Vector2d(-along, across) : Vector2d(-across, -along);
  if (run.stretchedTextPath) {
    const double rotation = glyph.textPathLocalRotateDegrees.value_or(0.0);
    return MapTextPathPoint(*run.stretchedTextPath, glyph,
                            Transform2d::Rotate(rotation * MathConstants<double>::kDegToRad)
                                .transformPosition(glyphPoint))
        .value_or(position);
  }
  return TextRootFromGlyph(glyph).transformPosition(glyphPoint);
}

void UpdateRtlCharacterEdges(
    const TextGlyph& glyph, const Vector2d& start,
    components::ComputedTextGeometryComponent::CharacterGeometry& character, bool vertical) {
  if ((vertical ? glyph.yAdvance : glyph.xAdvance) == 0) {
    return;
  }
  if (character.advance == 0) {
    character.startPosition = start + Vector2d(glyph.xAdvance, glyph.yAdvance);
    character.endPosition = start;
    return;
  }
  if (vertical && glyph.yAdvance < 0) {
    character.startPosition.y = std::min(character.startPosition.y, start.y + glyph.yAdvance);
    character.endPosition.y = std::max(character.endPosition.y, start.y);
  } else if (vertical) {
    character.startPosition.y = std::max(character.startPosition.y, start.y + glyph.yAdvance);
    character.endPosition.y = std::min(character.endPosition.y, start.y);
  } else {
    character.startPosition.x = std::max(character.startPosition.x, start.x + glyph.xAdvance);
    character.endPosition.x = std::min(character.endPosition.x, start.x);
  }
}

void UpdateCachedCharacterGeometry(
    const TextRun& run, const TextGlyph& glyph, bool vertical,
    components::ComputedTextGeometryComponent::CharacterGeometry& charGeom) {
  const Vector2d start = GlyphAlignmentPoint(run, glyph);
  if (!charGeom.rendered) {
    charGeom.startPosition =
        glyph.rightToLeft && !run.onPath ? start + Vector2d(glyph.xAdvance, glyph.yAdvance) : start;
    charGeom.endPosition = start;
    charGeom.rotation = glyph.rotateDegrees;
    charGeom.rendered = true;
  }
  if (run.onPath) {
    charGeom.endPosition += CachedTextPathAdvance(glyph, vertical);
  } else {
    if (glyph.rightToLeft) {
      UpdateRtlCharacterEdges(glyph, start, charGeom, vertical);
    } else {
      charGeom.endPosition = start + Vector2d(glyph.xAdvance, glyph.yAdvance);
    }
  }
  charGeom.advance += std::hypot(glyph.xAdvance, glyph.yAdvance);
}

#ifdef DONNER_TEXT_ENABLED
bool ReserveColrLayerWork(const TextEngine& engine, const FontManager& fonts, FontHandle font,
                          const ColrGlyphLayer& layer, const FontVariationSettings& variations,
                          TextGeometryWork& work) {
  if (work.colrLayerDecodesLeft == 0) {
    work.colrBudgetExhausted = true;
    return false;
  }
  const auto complexity = engine.colrLayerComplexity(font, layer, variations);
  if (complexity) {
    if (complexity->work > work.colrWorkLeft) {
      work.colrBudgetExhausted = true;
      return false;
    }
    work.colrWorkLeft -= complexity->work;
  } else if (!fonts.isTrustedFont(font)) {
    work.colrBudgetExhausted = true;
    return false;
  }
  --work.colrLayerDecodesLeft;
  return true;
}

void AddColrLayerExtent(TextEngine& engine, const FontManager& fonts, FontHandle font,
                        const TextRun& run, const TextGlyph& glyph, float glyphScale,
                        const ColrGlyphLayer& layer, TextGeometryWork& work,
                        components::ComputedTextGeometryComponent::CharacterGeometry& charGeom,
                        components::ComputedTextGeometryComponent& cache, bool& hasInkBounds) {
  if (!ReserveColrLayerWork(engine, fonts, font, layer, run.fontVariationSettings, work)) {
    return;
  }
  const auto admitClip = [&work](std::size_t clipWork) {
    if (clipWork > work.colrWorkLeft) {
      work.colrBudgetExhausted = true;
      return false;
    }
    work.colrWorkLeft -= clipWork;
    return true;
  };
  const Path placed = PlaceCachedGlyphOutline(
      engine.colrLayerOutline(font, layer, glyphScale, glyph.allowSyntheticOblique,
                              run.fontVariationSettings, admitClip),
      run, glyph);
  if (placed.empty()) {
    return;
  }
  const Box2d extent = placed.bounds();
  addBox(cache.inkBounds, hasInkBounds, extent);
  addBox(charGeom.extent, charGeom.hasExtent, extent);
}

/// Read the color layers of a glyph, charge the paints to the text, and remember the bounds.
std::optional<std::vector<ColrGlyphLayer>> ReadColrLayers(const FontManager& fonts, FontHandle font,
                                                          int glyphIndex, TextGeometryWork& work) {
  std::size_t paintsRead = 0;
  auto layers = QueryColrGlyphLayers(fonts, font, glyphIndex, &paintsRead);
  work.colrPaintsLeft -= std::min(paintsRead, work.colrPaintsLeft);
  const auto key = std::pair(font.entity(), glyphIndex);
  if ((layers || paintsRead > 0) && !work.colrGlyphBounds.contains(key)) {
    work.colrGlyphBounds.emplace(
        key, layers ? ColrGlyphBounds{.replacesOutline = true,
                                      .layerBounds =
                                          ColrLayersBounds(*layers, QueryFontBounds(fonts, font))}
                    : ColrGlyphBounds());
  }
  return layers;
}

ColrGlyphBounds FindColrGlyphBounds(const FontManager& fonts, FontHandle font, int glyphIndex,
                                    TextGeometryWork& work) {
  if (work.colrPaintsLeft == 0) {
    // INVARIANT: The unread paints may be refused, which brings back the plain outline. So the
    // extent must hold both.
    return {.replacesOutline = false,
            .paintsUnread = HasColrGlyphRecord(fonts, font, glyphIndex),
            .layerBounds = QueryColrGlyphBox(fonts, font, glyphIndex)};
  }
  return ReadColrLayers(fonts, font, glyphIndex, work)
             ? work.colrGlyphBounds.at(std::pair(font.entity(), glyphIndex))
             : ColrGlyphBounds();
}

/// Add a box around a color glyph to the extent instead of its layers, and report whether it
/// replaces the outline. See \ref ColrLayersBounds.
bool AddColrBoxExtent(TextEngine& engine, const FontManager& fonts, FontHandle font,
                      const TextRun& run, const TextGlyph& glyph, float glyphScale,
                      TextGeometryWork& work,
                      components::ComputedTextGeometryComponent::CharacterGeometry& charGeom,
                      components::ComputedTextGeometryComponent& cache, bool& hasInkBounds) {
  const auto key = std::pair(font.entity(), glyph.glyphIndex);
  auto known = work.colrGlyphBounds.find(key);
  if (known == work.colrGlyphBounds.end()) {
    const ColrGlyphBounds found = FindColrGlyphBounds(fonts, font, glyph.glyphIndex, work);
    known = work.colrGlyphBounds.insert_or_assign(key, found).first;
  }
  const ColrGlyphBounds& bounds = known->second;
  if (!bounds.layerBounds) {
    return bounds.replacesOutline;
  }
  const Box2d extent =
      PlaceCachedGlyphOutline(
          engine.colrBoxOutline(font, glyph.glyphIndex, *bounds.layerBounds, glyphScale,
                                glyph.allowSyntheticOblique, run.fontVariationSettings),
          run, glyph)
          .bounds();
  addBox(cache.inkBounds, hasInkBounds, extent);
  addBox(charGeom.extent, charGeom.hasExtent, extent);
  return bounds.replacesOutline;
}

/// Add the extent of the color layers of a glyph, and report whether it has any. They replace its
/// outline, also if they draw nothing.
bool CacheColrGlyphGeometry(TextEngine& engine, const FontManager& fonts, FontHandle font,
                            const TextRun& run, const TextGlyph& glyph, float scale,
                            TextGeometryWork& work,
                            components::ComputedTextGeometryComponent::CharacterGeometry& charGeom,
                            components::ComputedTextGeometryComponent& cache, bool& hasInkBounds) {
  if (glyph.glyphIndex == 0) {
    return false;
  }
  const float glyphScale = scale * glyph.fontSizeScale;
  work.colrBudgetExhausted = work.colrBudgetExhausted || work.colrPaintsLeft == 0;
  if (!work.colrBudgetExhausted) {
    // INVARIANT: Refused paints use up no other budget, so they are read only once.
    const auto known = work.colrGlyphBounds.find(std::pair(font.entity(), glyph.glyphIndex));
    if (known != work.colrGlyphBounds.end() && !known->second.replacesOutline) {
      return false;
    }
    const auto colrLayers = ReadColrLayers(fonts, font, glyph.glyphIndex, work);
    if (!colrLayers) {
      return false;
    }
    for (const ColrGlyphLayer& layer : *colrLayers) {
      AddColrLayerExtent(engine, fonts, font, run, glyph, glyphScale, layer, work, charGeom, cache,
                         hasInkBounds);
      if (work.colrBudgetExhausted) {
        break;
      }
    }
  }
  // INVARIANT: When the budget has ended, the extent must not be too small, as far as the boxes in
  // the font tell, because it decides what is painted again. This includes the glyph in which it
  // ended.
  return !work.colrBudgetExhausted || AddColrBoxExtent(engine, fonts, font, run, glyph, glyphScale,
                                                       work, charGeom, cache, hasInkBounds);
}
#endif

/// Add the extent of the glyph's SVG document, COLR layers, or bitmap, in the order the renderers
/// prefer them, and report whether it replaces the scalable outline.
bool CacheIntrinsicGlyphGeometry(
    TextEngine& engine, Registry& registry, FontManager& fonts, FontHandle font, const TextRun& run,
    const TextGlyph& glyph, float scale, [[maybe_unused]] float pixelEm, TextGeometryWork& work,
    components::ComputedTextGeometryComponent::CharacterGeometry& charGeom,
    components::ComputedTextGeometryComponent& cache, bool& hasInkBounds,
    std::optional<Box2d>& outStrokedExtent) {
  outStrokedExtent.reset();
#ifdef DONNER_TEXT_ENABLED
  if (glyph.glyphIndex != 0 && std::isfinite(pixelEm) && pixelEm > 0.0f) {
    if (const OpenTypeSvgGlyphResolution* svg =
            work.svgGlyphs.select(registry, fonts, font, glyph.glyphIndex)) {
      if (svg->inkBounds) {
        const Box2d extent = OpenTypeSvgGlyphExtent(*svg, *svg->inkBounds, glyph, pixelEm);
        addBox(cache.inkBounds, hasInkBounds, extent);
        addBox(charGeom.extent, charGeom.hasExtent, extent);
      }
      if (svg->strokedInkBounds) {
        outStrokedExtent = OpenTypeSvgGlyphExtent(*svg, *svg->strokedInkBounds, glyph, pixelEm);
      }
      return true;
    }
  }
  if (CacheColrGlyphGeometry(engine, fonts, font, run, glyph, scale, work, charGeom, cache,
                             hasInkBounds)) {
    return true;
  }
#endif
  const float glyphScale = scale * glyph.fontSizeScale;
  const auto metrics = engine.bitmapGlyphMetrics(font, glyph.glyphIndex, glyphScale);
  if (!metrics) {
    return false;
  }
  const auto result = ResolveBitmapGeometry(engine, registry, fonts, *metrics, work);
  if (result == TextEngine::BitmapGlyphDecodeResult::Unavailable) {
    return false;
  }
  const auto extent = BitmapGlyphExtent(glyph, metrics);
  if (!extent) {
    return false;
  }
  addBox(cache.inkBounds, hasInkBounds, *extent);
  addBox(charGeom.extent, charGeom.hasExtent, *extent);
  return result == TextEngine::BitmapGlyphDecodeResult::Decoded;
}

/// Only retained layouts own runs that clip and conversion queries can inspect later.
void RecordIntrinsicGlyph(components::ComputedTextGeometryComponent& cache, Entity source,
                          std::size_t runIndex, std::size_t glyphIndex,
                          const std::optional<Box2d>& strokedExtent, bool retainOutlines) {
  if (retainOutlines) {
    cache.intrinsicGlyphs.push_back({source, runIndex, glyphIndex, strokedExtent});
  }
}

/// Remembers a glyph without an outline, whose bitmap a clip query may decode. The renderers draw
/// neither \c .notdef nor bitmaps along a stretched text path.
void RecordOutlinelessGlyph(components::ComputedTextGeometryComponent& cache, Entity source,
                            const TextRun& run, std::size_t runIndex, std::size_t glyphIndex,
                            bool retainOutlines) {
  if (retainOutlines && !run.stretchedTextPath && run.glyphs[glyphIndex].glyphIndex != 0) {
    cache.outlinelessGlyphs.push_back({source, runIndex, glyphIndex});
  }
}

/// Remembers the span of a glyph that may be a color glyph, if a limit stopped the reading of its
/// paints.
void RecordUnreadColorGlyph(components::ComputedTextGeometryComponent& cache, Entity source,
                            const TextGeometryWork& work, FontHandle font, int glyphIndex,
                            bool retainOutlines) {
#ifdef DONNER_TEXT_ENABLED
  const auto known = work.colrGlyphBounds.find(std::pair(font.entity(), glyphIndex));
  auto& spans = cache.spansWithUnreadColorGlyphs;
  if (retainOutlines && known != work.colrGlyphBounds.end() && known->second.paintsUnread &&
      (spans.empty() || spans.back() != source)) {
    spans.push_back(source);
  }
#else
  (void)cache;
  (void)source;
  (void)work;
  (void)font;
  (void)glyphIndex;
  (void)retainOutlines;
#endif
}

void PopulateCachedGlyph(TextEngine& engine, Registry& registry, FontManager& fontManager,
                         Entity textRootEntity, const TextRun& run,
                         const components::ComputedTextComponent::TextSpan& span,
                         std::size_t runIndex, std::size_t glyphIndex, float runFontSizePx,
                         bool hasPaintedGlyphs, bool vertical,
                         components::ComputedTextGeometryComponent::CharacterGeometry& charGeom,
                         components::ComputedTextGeometryComponent& cache, bool& hasInkBounds,
                         TextGeometryWork& work, bool retainOutlines = true,
                         bool persistReservation = true) {
  const TextGlyph& glyph = run.glyphs[glyphIndex];
  UpdateCachedCharacterGeometry(run, glyph, vertical, charGeom);
  if (!hasPaintedGlyphs) {
    return;
  }

  const FontHandle font = GlyphFont(run, glyph);
  const float emScale = font ? engine.scaleForEmToPixels(font, runFontSizePx) : 0.0f;
  std::optional<Box2d> intrinsicStrokedExtent;
  if (!run.stretchedTextPath) {
    if (CacheIntrinsicGlyphGeometry(engine, registry, fontManager, font, run, glyph, emScale,
                                    runFontSizePx * glyph.fontSizeScale, work, charGeom, cache,
                                    hasInkBounds, intrinsicStrokedExtent)) {
      RecordIntrinsicGlyph(cache, span.sourceEntity, runIndex, glyphIndex, intrinsicStrokedExtent,
                           retainOutlines);
      return;
    }
    RecordUnreadColorGlyph(cache, span.sourceEntity, work, font, glyph.glyphIndex, retainOutlines);
  }
  const bool outlineAdmitted =
      !run.stretchedTextPath ||
      ReserveStretchedCacheOutline(engine, registry, textRootEntity, font, glyph.glyphIndex,
                                   run.fontVariationSettings, work.stretchedBytes,
                                   persistReservation);
  Path glyphPath = outlineAdmitted
                       ? engine.glyphOutline(font, glyph.glyphIndex, emScale * glyph.fontSizeScale,
                                             glyph.allowSyntheticOblique, run.fontVariationSettings)
                       : Path();
  if (!glyphPath.empty()) {
    Path transformed = PlaceCachedGlyphOutline(std::move(glyphPath), run, glyph);
    if (transformed.empty()) {
      return;
    }
    const Box2d extent = transformed.bounds();
    // INVARIANT: The renderers draw no `.notdef`, so its outline is not cached with the ones they
    // draw. Its extent still counts toward the ink bounds and the character's extent.
    if (retainOutlines && glyph.glyphIndex != 0) {
      cache.glyphs.push_back(
          {.sourceEntity = span.sourceEntity, .path = std::move(transformed), .extent = extent});
    }
    addBox(cache.inkBounds, hasInkBounds, extent);
    addBox(charGeom.extent, charGeom.hasExtent, extent);
  } else {
    RecordOutlinelessGlyph(cache, span.sourceEntity, run, runIndex, glyphIndex, retainOutlines);
  }
}

/**
 * Tags the cached outlines of one layout run with the run and the text chunk starts. Chunk starts
 * are noted as the renderer notes them: a glyph that starts a chunk splits the run's outlines
 * there once the run has an earlier outline, even when that glyph has none itself.
 */
class CachedRunOutlineTagger {
public:
  /// @param runIndex Index of the layout run whose outlines are tagged.
  explicit CachedRunOutlineTagger(std::size_t runIndex) : runIndex_(runIndex) {}

  /// Notes \p glyph before its outline, if any, is cached.
  void noteGlyph(const TextGlyph& glyph) {
    chunkStartPending_ = chunkStartPending_ || (glyph.startsTextChunk && runOutlines_ > 0);
  }

  /// Tags the outline cached since \p outlinesBefore, if one was.
  void tagNewOutline(components::ComputedTextGeometryComponent& cache, std::size_t outlinesBefore) {
    if (cache.glyphs.size() <= outlinesBefore) {
      return;
    }
    cache.glyphs.back().run = runIndex_;
    cache.glyphs.back().startsTextChunk = chunkStartPending_;
    chunkStartPending_ = false;
    ++runOutlines_;
  }

private:
  std::size_t runIndex_;
  std::size_t runOutlines_ = 0;
  bool chunkStartPending_ = false;
};

void AddInheritedClusterObjectBounds(components::ComputedTextGeometryComponent& cache,
                                     Entity sourceEntity,
                                     const ApiCharacterIndexMappings& apiMappings,
                                     std::optional<size_t> inheritedClusterUnit) {
  if (!inheritedClusterUnit || apiMappings.leadingInheritedUnits == 0) {
    return;
  }
  const auto& inherited = cache.characters[*inheritedClusterUnit];
  if (inherited.hasExtent) {
    AddTextObjectBounds(cache, sourceEntity, inherited.extent);
  }
}

/// Last glyph cluster of the runs so far, which the next run can continue.
struct PreviousCluster {
  std::size_t unit = 0;        ///< Index of its first UTF-16 unit in the cached characters.
  std::size_t run = 0;         ///< Run that has its glyphs.
  std::size_t start = 0;       ///< Byte offset in the text of that run.
  std::size_t characters = 0;  ///< Number of characters it has in that run.
};

/// Whether \p codepoint is a mark or joiner that has no advance of its own.
bool IsMarkOrJoiner(uint32_t codepoint) {
#ifdef DONNER_TEXT_ENABLED
  if (BidiParagraph::IsNonspacing(codepoint)) {
    return true;
  }
#endif
  return IsNonSpacingCodepoint(codepoint);
}

/// Returns the number of characters in \p text that take a part of a shared cluster's advance.
/// Combining marks and joiners have no advance. A blank is not counted, because layout can remove
/// its glyph without a ligature.
std::size_t CountClusterCharacters(std::string_view text) {
  std::size_t count = 0;
  for (std::size_t position = 0; position < text.size();) {
    const uint32_t codepoint = decodeUtf8(text, position);
    if (!BidiParagraph::IsControl(codepoint) && !IsMarkOrJoiner(codepoint) && codepoint != ' ' &&
        !IsBlankShapingControl(codepoint)) {
      ++count;
    }
  }
  return count;
}

/// Records which characters at the start of \p text belong to the cluster \p previous.
void AddSharedClusterPart(components::ComputedTextGeometryComponent& cache, std::size_t runIndex,
                          const TextRun& run, std::string_view text,
                          const ApiCharacterIndexMappings& apiMappings,
                          const std::optional<PreviousCluster>& previous) {
  if (!run.shapedWithPreviousRun || !previous || apiMappings.leadingInheritedUnits == 0) {
    return;
  }
  const auto end =
      std::ranges::find(apiMappings.byteToFirstUnit, apiMappings.leadingInheritedUnits);
  const std::size_t characters = CountClusterCharacters(
      text.substr(0, static_cast<std::size_t>(end - apiMappings.byteToFirstUnit.begin())));
  if (characters == 0) {
    return;
  }
  auto& parts = cache.sharedClusterParts;
  if (parts.empty() || parts.back().glyphRun != previous->run) {
    parts.push_back({previous->run, previous->start, previous->run, previous->characters,
                     run.joinedRightToLeft});
  }
  parts.push_back({previous->run, previous->start, runIndex, parts.back().endCharacter + characters,
                   run.joinedRightToLeft});
}

void UpdatePreviousCluster(std::optional<PreviousCluster>& previous, std::size_t charBaseIndex,
                           std::size_t runIndex, std::string_view text,
                           const ApiCharacterIndexMappings& apiMappings,
                           bool shapedWithPreviousRun) {
  const std::size_t localCharCount = apiMappings.firstUnitByUnit.size();
  if (localCharCount <= apiMappings.leadingInheritedUnits && shapedWithPreviousRun) {
    return;
  }
  if (localCharCount == 0) {
    previous.reset();
    return;
  }
  const std::size_t unit = apiMappings.firstUnitByUnit.back();
  const std::size_t start = static_cast<std::size_t>(
      std::ranges::find(apiMappings.byteToFirstUnit, unit) - apiMappings.byteToFirstUnit.begin());
  previous = PreviousCluster{.unit = charBaseIndex + unit,
                             .run = runIndex,
                             .start = start,
                             .characters = CountClusterCharacters(text.substr(start))};
}

void PopulateCachedTextRun(TextEngine& engine, Registry& registry, FontManager& fontManager,
                           Entity textRootEntity, std::size_t runIndex, const TextRun& run,
                           const components::ComputedTextComponent::TextSpan& span, bool vertical,
                           components::ComputedTextGeometryComponent& cache, bool& hasInkBounds,
                           bool& hasEmBoxBounds, std::size_t& objectBoundingBoxSpanVisits,
                           TextGeometryWork& work, std::optional<PreviousCluster>& previousCluster,
                           bool retainOutlines = true, bool persistReservation = true) {
  cache.sourceEntityByRun.resize(runIndex + 1, span.sourceEntity);
  const std::string_view spanText(span.text.data() + span.start, span.end - span.start);
  if (spanText.empty()) {
    return;
  }
  const float runFontSizePx = run.usedFontSizePx;
  const auto [emTop, emBottom] = RunCellExtent(engine, run);
  const ApiCharacterIndexMappings apiMappings =
      BuildApiCharacterIndexMappings(spanText, run.glyphs);
  const size_t localCharCount = apiMappings.firstUnitByUnit.size();
  const size_t charBaseIndex = cache.characters.size();
  cache.characters.resize(charBaseIndex + localCharCount);
  for (size_t i = 0; i < localCharCount; ++i) {
    cache.characters[charBaseIndex + i].sourceEntity = span.sourceEntity;
  }
  cache.stretchedCellBounds.resize(runIndex + 1);
  if (const auto runEmBounds =
          CachedTextRunCellBounds(run, emTop, emBottom, cache.stretchedCellBounds[runIndex])) {
    addBox(cache.emBoxBounds, hasEmBoxBounds, *runEmBounds);
    ++objectBoundingBoxSpanVisits;
    AddTextObjectBounds(cache, span.sourceEntity, *runEmBounds);
  }
  cache.characterHitBoundsByRun.resize(runIndex + 1);
  if (const auto hitBounds =
          CharacterHitBounds(run, emTop, emBottom, cache.stretchedCellBounds[runIndex])) {
    cache.characterHitBoundsByRun[runIndex] = hitBounds;
    cache.characterHitBounds =
        Box2d::Union(cache.characterHitBounds.value_or(*hitBounds), *hitBounds);
  }
  const bool hasPaintedGlyphs = HasPaintedTextGlyphs(span, run);
  CachedRunOutlineTagger tagger(runIndex);
  // INVARIANT: The cached outlines are the ones the renderers draw: every glyph of the run but
  // `.notdef` (see PopulateCachedGlyph), whether or not it maps to an addressable character. A
  // glyph that maps to none still gets its outline, against character geometry that is not kept.
  for (std::size_t glyphIndex = 0; glyphIndex < run.glyphs.size(); ++glyphIndex) {
    const auto& glyph = run.glyphs[glyphIndex];
    tagger.noteGlyph(glyph);
    const size_t localCharIndex = glyph.cluster < apiMappings.byteToFirstUnit.size()
                                      ? apiMappings.byteToFirstUnit[glyph.cluster]
                                      : 0;
    components::ComputedTextGeometryComponent::CharacterGeometry unaddressedScratch;
    components::ComputedTextGeometryComponent::CharacterGeometry* charGeom = &unaddressedScratch;
    if (localCharIndex < localCharCount) {
      charGeom = &cache.characters[charBaseIndex + localCharIndex];
    }
    const std::size_t outlinesBefore = cache.glyphs.size();
    PopulateCachedGlyph(engine, registry, fontManager, textRootEntity, run, span, runIndex,
                        glyphIndex, runFontSizePx, hasPaintedGlyphs, vertical, *charGeom, cache,
                        hasInkBounds, work, retainOutlines, persistReservation);
    tagger.tagNewOutline(cache, outlinesBefore);
  }
  const std::optional<size_t> inheritedClusterUnit = run.shapedWithPreviousRun && previousCluster
                                                         ? std::optional(previousCluster->unit)
                                                         : std::nullopt;
  ExpandApiCharacterGeometryAliases(cache, charBaseIndex, apiMappings, inheritedClusterUnit);
  AddInheritedClusterObjectBounds(cache, span.sourceEntity, apiMappings, inheritedClusterUnit);
  AddSharedClusterPart(cache, runIndex, run, spanText, apiMappings, previousCluster);
  UpdatePreviousCluster(previousCluster, charBaseIndex, runIndex, spanText, apiMappings,
                        run.shapedWithPreviousRun);
}

namespace {

class TextReferenceWork {
public:
  explicit TextReferenceWork(std::size_t& remaining) : remaining_(remaining) {}

  bool reserve(std::size_t count) {
    if (failed_ || count > remaining_) {
      failed_ = true;
      remaining_ = 0;
      return false;
    }
    remaining_ -= count;
    return true;
  }

  bool reserveProduct(std::size_t count, std::size_t factor) {
    if (factor != 0 && count > remaining_ / factor) {
      return reject();
    }
    return reserve(count * factor);
  }

  bool reject() {
    failed_ = true;
    remaining_ = 0;
    return false;
  }

  bool reservePath(const Path& path) {
    return reserve(path.commands().size()) && reserve(path.points().size());
  }

  bool failed() const { return failed_; }

private:
  std::size_t& remaining_;
  bool failed_ = false;
};

bool ReserveTextReferenceSpan(const components::ComputedTextComponent::TextSpan& span,
                              TextReferenceWork& work) {
  if (span.start > span.end || span.end > span.text.size()) {
    return work.reject();
  }
  const std::array counts{span.end - span.start,
                          span.fontFamilyList().size(),
                          span.fontVariationSettings.size(),
                          span.ancestorBaselineShifts.size(),
                          span.xList.size(),
                          span.yList.size(),
                          span.dxList.size(),
                          span.dyList.size(),
                          span.rotateList.size()};
  for (const std::size_t count : counts) {
    if (!work.reserve(count)) {
      return false;
    }
  }
  return !span.pathSpline || work.reservePath(*span.pathSpline);
}

bool ReserveTextReferenceInput(const components::ComputedTextComponent& text,
                               TextReferenceWork& work) {
  if (!work.reserve(text.spans.size()) || !work.reserve(text.ownerSpanRanges.size()) ||
      !work.reserve(text.textLengthOwnerFontSizes.size())) {
    return false;
  }
  for (const auto& span : text.spans) {
    if (!ReserveTextReferenceSpan(span, work)) {
      return false;
    }
  }
  return true;
}

bool ReferenceSpanIsInSubtree(Registry& registry, Entity source, Entity subtree,
                              TextReferenceWork& work) {
  while (source != entt::null) {
    if (!work.reserve(1)) {
      return false;
    }
    if (source == subtree) {
      return true;
    }
    const auto* tree = registry.try_get<donner::components::TreeComponent>(source);
    source = tree ? tree->parent() : entt::null;
  }
  return false;
}

bool AddReferenceGlyphCell(TextEngine::ReferenceGeometry& result, const TextRun& run,
                           const TextGlyph& glyph, double emTop, double emBottom,
                           TextReferenceWork& work) {
  const Box2d localCell = GlyphCell(run, glyph, emTop, emBottom);
  Box2d cell;
  if (run.stretchedTextPath && glyph.textPathOrigin) {
    constexpr std::size_t kCellCommandsAndPoints = 5u + 4u;
    if (!work.reserveProduct(kCellCommandsAndPoints, kMaximumTextPathWarpExpansion) ||
        !work.reserve(1u)) {
      return false;
    }
    const Path cellPath =
        PlaceStretchedTextPathOutline(PathBuilder().addRect(localCell).build(), run, glyph);
    if (cellPath.empty()) {
      return work.reject();
    }
    cell = cellPath.bounds();
  } else {
    cell = TextRootFromGlyph(glyph).transformBox(localCell);
  }
  if (!std::isfinite(cell.topLeft.x) || !std::isfinite(cell.topLeft.y) ||
      !std::isfinite(cell.bottomRight.x) || !std::isfinite(cell.bottomRight.y)) {
    return work.reject();
  }
  result.objectBounds = result.objectBounds ? Box2d::Union(*result.objectBounds, cell) : cell;
  return true;
}

bool AdmitReferenceOutline(const TextEngine& engine, FontManager& manager, FontHandle font,
                           int glyphIndex, const FontVariationSettings& variations, bool stretched,
                           TextReferenceWork& work) {
  auto complexity = engine.glyphOutlineComplexity(font, glyphIndex, variations);
  if (!complexity) {
    if (!manager.isTrustedFont(font)) {
      return work.reject();
    }
    // INVARIANT: Unknown trusted outlines use the global conservative ceiling, never a guessed
    // glyph size.
    complexity =
        FontManager::GlyphOutlineComplexity{.maximumVertices = fonts::kMaximumExpandedGlyphVertices,
                                            .work = fonts::kMaximumGlyphOutlineWork};
  }
  constexpr std::size_t kDecodedOutlineFactor = 15u;
  constexpr std::size_t kWarpedCommandAndPointFactor = 2u * 3u * kMaximumTextPathWarpExpansion;
  const std::size_t expansion =
      stretched ? kDecodedOutlineFactor + kWarpedCommandAndPointFactor : kDecodedOutlineFactor;
  return work.reserve(complexity->work) &&
         work.reserveProduct(complexity->maximumVertices, expansion);
}

bool AppendReferenceOutline(const TextEngine& engine, FontManager& manager, const TextRun& run,
                            const TextGlyph& glyph, Entity source,
                            const std::shared_ptr<const PropertyRegistry>& strokeProperties,
                            TextEngine::ReferenceGeometry& result, TextReferenceWork& work) {
  const FontHandle font = GlyphFont(run, glyph);
  if (engine.isBitmapOnly(font)) {
    return true;
  }
  if (!AdmitReferenceOutline(engine, manager, font, glyph.glyphIndex, run.fontVariationSettings,
                             static_cast<bool>(run.stretchedTextPath), work)) {
    return false;
  }
  const float scale = engine.scaleForEmToPixels(font, run.usedFontSizePx) * glyph.fontSizeScale;
  Path raw = engine.glyphOutline(font, glyph.glyphIndex, scale, glyph.allowSyntheticOblique,
                                 run.fontVariationSettings);
  if (raw.empty()) {
    return true;
  }
  if (!work.reservePath(raw) || !work.reserve(1)) {
    return false;
  }
  Path placed = PlaceCachedGlyphOutline(std::move(raw), run, glyph);
  if (placed.empty()) {
    return work.reject();
  }
  const Box2d bounds = placed.bounds();
  if (!IsFiniteTextPosition(bounds.topLeft) || !IsFiniteTextPosition(bounds.bottomRight)) {
    return work.reject();
  }
  result.outlines.push_back(
      TextEngine::GlyphOutline{std::move(placed), source, 0, false, strokeProperties});
  return true;
}

bool AppendTextReferenceRun(const TextEngine& engine, FontManager& manager, const TextRun& run,
                            Entity source,
                            const std::shared_ptr<const PropertyRegistry>& strokeProperties,
                            bool includeOutlines, TextEngine::ReferenceGeometry& result,
                            TextReferenceWork& work) {
  if (!work.reserve(run.glyphs.size())) {
    return false;
  }
  const float scale = run.font ? engine.scaleForPixelHeight(run.font, run.usedFontSizePx) : 0.0f;
  const FontVMetrics metrics = run.font ? engine.fontVMetrics(run.font) : FontVMetrics();
  const double emTop = scale > 0.0f ? metrics.ascent * scale : run.usedFontSizePx;
  const double emBottom = scale > 0.0f ? -metrics.descent * scale : 0.0;
  for (const auto& glyph : run.glyphs) {
    if (!AddReferenceGlyphCell(result, run, glyph, emTop, emBottom, work) ||
        (includeOutlines && !AppendReferenceOutline(engine, manager, run, glyph, source,
                                                    strokeProperties, result, work))) {
      return false;
    }
  }
  return true;
}

bool AppendTextReferenceRuns(
    const TextEngine& engine, FontManager& manager, Registry& registry,
    const components::ComputedTextComponent& text, const std::vector<TextRun>& runs,
    const std::vector<std::shared_ptr<const PropertyRegistry>>& effectiveSpanStyles, Entity subtree,
    bool includeOutlines, TextEngine::ReferenceGeometry& result, TextReferenceWork& work) {
  if (!work.reserve(runs.size())) {
    return false;
  }
  for (std::size_t index = 0; index < runs.size() && index < text.spans.size(); ++index) {
    const Entity source = text.spans[index].sourceEntity;
    const std::shared_ptr<const PropertyRegistry> strokeProperties =
        index < effectiveSpanStyles.size() ? effectiveSpanStyles[index] : nullptr;
    if (ReferenceSpanIsInSubtree(registry, source, subtree, work) &&
        !AppendTextReferenceRun(engine, manager, runs[index], source, strokeProperties,
                                includeOutlines, result, work)) {
      return false;
    }
    if (work.failed()) {
      return false;
    }
  }
  return true;
}

bool ReserveTextStyleAncestors(Registry& registry, Entity styleEntity,
                               const TextStyleContext& styleContext, TextReferenceWork& work) {
  std::size_t ancestors = 0;
  while (styleEntity != styleContext.rootEntity) {
    const auto* tree = registry.try_get<donner::components::TreeComponent>(styleEntity);
    if (!tree || ++ancestors > styleContext.entities.size() || !work.reserve(1u)) {
      return false;
    }
    styleEntity = tree->parent();
    if (styleEntity == entt::null) {
      return false;
    }
  }
  return true;
}

bool ReserveTextStyleContextExpansion(Registry& registry,
                                      const components::ComputedTextComponent& computed,
                                      const TextStyleContext* styleContext,
                                      TextReferenceWork& work) {
  if (!styleContext) {
    return true;
  }
  for (const auto& span : computed.spans) {
    if (span.sourceEntity == entt::null) {
      continue;
    }
    Entity styleEntity = styleContext->styleEntityFor(span.sourceEntity);
    const auto* spanStyle = registry.try_get<components::ComputedStyleComponent>(styleEntity);
    if (!spanStyle || !spanStyle->properties() ||
        !work.reserve(spanStyle->properties()->fontFamily.get().value().size())) {
      return false;
    }
    if (!ReserveTextStyleAncestors(registry, styleEntity, *styleContext, work)) {
      return false;
    }
  }
  return true;
}

bool RemapReferenceOutlineSources(const TextStyleContext* styleContext,
                                  TextEngine::ReferenceGeometry& result, TextReferenceWork& work) {
  if (!styleContext) {
    return true;
  }
  for (auto& glyph : result.outlines) {
    glyph.sourceEntity = styleContext->styleEntityFor(glyph.sourceEntity);
    if (glyph.sourceEntity == entt::null) {
      return work.reject();
    }
  }
  return true;
}

bool AdmitTextReferenceInput(const components::ComputedTextComponent& computed,
                             const components::ComputedStyleComponent& style,
                             TextReferenceWork& work) {
  if (!ReserveTextReferenceInput(computed, work) ||
      !work.reserve(style.properties()->fontFamily.get().value().size())) {
    return false;
  }
  if (isVertical(style.properties()->writingMode.get().value())) {
    // INVARIANT: The horizontal glyph-cell contract cannot stand in for upright or sideways
    // vertical cells.
    return work.reject();
  }
  return true;
}

}  // namespace

std::optional<TextEngine::ReferenceGeometry> TextEngine::referenceGeometry(
    EntityHandle handle, bool includeOutlines, std::size_t& remainingWork,
    const TextStyleContext* styleContext) const {
  const ScopedTextPathMeasurementWorkEpoch textPathWorkEpoch(registry_);
  TextReferenceWork work(remainingWork);
  const Entity root = findTextRootEntity(handle);
  const auto* computed = registry_.try_get<components::ComputedTextComponent>(root);
  const auto* text = registry_.try_get<components::TextComponent>(root);
  const Entity styleRootEntity = styleContext ? styleContext->rootEntity : root;
  const auto* style = registry_.try_get<components::ComputedStyleComponent>(styleRootEntity);
  if (!computed || !text || !style || !style->properties()) {
    return ReferenceGeometry();
  }
  if (!AdmitTextReferenceInput(*computed, *style, work) ||
      !ReserveTextStyleContextExpansion(registry_, *computed, styleContext, work)) {
    return std::nullopt;
  }
  ReferenceGeometry result;
  {
    const auto capture = fontManager_.captureDependencies(result.fontDependencies);
    auto styled = *computed;
    const TextLayoutParams params =
        buildTextLayoutParams(registry_, EntityHandle(registry_, styleRootEntity), *style, *text);
    syncPseudoFontCache();
    std::vector<std::shared_ptr<const PropertyRegistry>> effectiveSpanStyles;
    ResolvePerSpanLayoutStyles(registry_, root, styled, params.viewBox, params.fontMetrics,
                               styleContext, pseudoFontCache_.get(), &effectiveSpanStyles);
    TrimMeasuredFirstLinePseudoStyles(registry_, root, fontManager_, *backend_, styled, params,
                                      styleContext, variationWorkLimit_, pseudoFontCache_.get(),
                                      &effectiveSpanStyles);
    bool layoutResourceRejected = false;
    const auto runs = const_cast<TextEngine*>(this)->layoutWithResourceStatus(
        styled, params, layoutResourceRejected);
    if (layoutResourceRejected) {
      work.reject();
      return std::nullopt;
    }
    if (!AppendTextReferenceRuns(*this, fontManager_, registry_, styled, runs, effectiveSpanStyles,
                                 handle.entity(), includeOutlines, result, work)) {
      return std::nullopt;
    }
    if (!RemapReferenceOutlineSources(styleContext, result, work)) {
      return std::nullopt;
    }
  }
  return result;
}

namespace {

bool CanReuseGlyphGeometry(const components::ComputedTextGeometryComponent& existing,
                           Registry& registry, const FontManager& fonts,
                           std::uint64_t bitmapRevision) {
  const bool workCanRetry =
      !TextPathResourceFamily(registry)->securityStats().textPathMeasurementWorkRejected;
  return existing.hostFontKey == fonts.hostFontKey() &&
         existing.bitmapGlyphDecodeRevision == bitmapRevision &&
         (!existing.retryAfterTextPathWorkRejection || !workCanRetry);
}

/// Where layout of the text \p textRootEntity stores the style of each run, or null if the text has
/// no pseudo-element rules. A text has one layout run per span. The result points into \p geometry.
std::vector<std::shared_ptr<const PropertyRegistry>>* PseudoStyleByRunOutput(
    const Registry& registry, Entity textRootEntity,
    components::ComputedTextGeometryComponent& geometry UTILS_LIFETIME_BOUND) {
  return registry.all_of<components::ComputedTextPseudoStylesComponent>(textRootEntity)
             ? &geometry.pseudoStyleByRun
             : nullptr;
}

}  // namespace

const components::ComputedTextGeometryComponent& TextEngine::ensureComputedTextGeometryComponent(
    EntityHandle handle) const {
  const Entity textRootEntity = findTextRootEntity(handle);
  if (textRootEntity == entt::null) {
    static const components::ComputedTextGeometryComponent kNoGeometry;
    return kNoGeometry;
  }
  const ScopedTextPathMeasurementWorkEpoch textPathWorkEpoch(registry_);

  if (const auto* existing =
          registry_.try_get<components::ComputedTextGeometryComponent>(textRootEntity)) {
    if (CanReuseGlyphGeometry(*existing, registry_, fontManager_, bitmapGlyphDecodeRevision())) {
      fontManager_.recordDependencies(existing->fontDependencies);
      return *existing;
    }
    registry_.remove<components::ComputedTextGeometryComponent>(textRootEntity);
  }

  auto emptyAndReturn = [&]() -> const components::ComputedTextGeometryComponent& {
    auto& empty =
        registry_.emplace_or_replace<components::ComputedTextGeometryComponent>(textRootEntity);
    empty.bitmapGlyphDecodeRevision = bitmapGlyphDecodeRevision();
    return empty;
  };

  const auto* computedText = registry_.try_get<components::ComputedTextComponent>(textRootEntity);
  const auto* textComp = registry_.try_get<components::TextComponent>(textRootEntity);
  const auto* style = registry_.try_get<components::ComputedStyleComponent>(textRootEntity);
  if (!computedText || !textComp || !style || !style->properties()) {
    return emptyAndReturn();
  }

  components::ComputedTextComponent styledText = *computedText;
  const EntityHandle rootHandle(registry_, textRootEntity);
  const TextLayoutParams params = buildTextLayoutParams(registry_, rootHandle, *style, *textComp);
  syncPseudoFontCache();
  components::ComputedTextGeometryComponent cache;
  auto* pseudoStyleByRun = PseudoStyleByRunOutput(registry_, textRootEntity, cache);
  ResolvePerSpanLayoutStyles(registry_, textRootEntity, styledText, params.viewBox,
                             params.fontMetrics, /*styleContext=*/nullptr, pseudoFontCache_.get(),
                             pseudoStyleByRun);
  TrimWrappedFirstLinePseudoStyles(registry_, textRootEntity, fontManager_, *backend_, styledText,
                                   params, /*styleContext=*/nullptr, variationWorkLimit_,
                                   pseudoFontCache_.get(), pseudoStyleByRun);

  std::vector<TextRun> runs;
  {
    const auto capture = fontManager_.captureDependencies(cache.fontDependencies);
    runs = const_cast<TextEngine*>(this)->layout(styledText, params, &cache.layoutRefused);
  }
  cache.fontResourceRevision = fontManager_.fontResourceRevision();
  cache.hostFontKey = fontManager_.hostFontKey();
  bool hasInkBounds = false;
  bool hasEmBoxBounds = false;
  TextGeometryWork work;
  std::optional<PreviousCluster> previousCluster;
  for (size_t runIndex = 0; runIndex < runs.size() && runIndex < styledText.spans.size();
       ++runIndex) {
    PopulateCachedTextRun(const_cast<TextEngine&>(*this), registry_, fontManager_, textRootEntity,
                          runIndex, runs[runIndex], styledText.spans[runIndex],
                          isVertical(params.writingMode), cache, hasInkBounds, hasEmBoxBounds,
                          objectBoundingBoxSpanVisits_, work, previousCluster);
  }

  // INVARIANT: Read the revision after the geometry pass, which can itself resolve a previously
  // unseen scalable bitmap strike.
  cache.bitmapGlyphDecodeRevision = bitmapGlyphDecodeRevision();
  BuildTextObjectBoundsIndex(registry_, textRootEntity, cache);
  BuildFirstRunIndex(registry_, textRootEntity, cache);

  cache.runs = runs;
  cache.retryAfterTextPathWorkRejection =
      TextPathResourceFamily(registry_)->securityStats().textPathMeasurementWorkRejected;

  return registry_.emplace_or_replace<components::ComputedTextGeometryComponent>(textRootEntity,
                                                                                 std::move(cache));
}

namespace {

std::vector<Path> PaintedGlyphPaths(Registry& registry, Entity source,
                                    const components::ComputedTextGeometryComponent& cache) {
  std::vector<Path> result;
  for (const auto& glyph : cache.glyphs) {
    if (isDescendantOf(registry, glyph.sourceEntity, source)) {
      result.push_back(glyph.path);
    }
  }
  return result;
}

}  // namespace

std::vector<Path> TextEngine::computedGlyphPaths(EntityHandle handle) const {
  return PaintedGlyphPaths(registry_, handle.entity(), ensureComputedTextGeometryComponent(handle));
}

std::vector<Path> TextEngine::computedClipGlyphPaths(EntityHandle handle,
                                                     BitmapSilhouetteBudget& budget) const {
  const auto& cache = ensureComputedTextGeometryComponent(handle);
  auto paths = PaintedGlyphPaths(registry_, handle.entity(), cache);
  for (const auto& entry : cache.intrinsicGlyphs) {
    if (!isDescendantOf(registry_, entry.sourceEntity, handle.entity())) {
      continue;
    }
    const TextRun& run = cache.runs[entry.run];
    const TextGlyph& glyph = run.glyphs[entry.index];
    const FontHandle font = GlyphFont(run, glyph);
    if (!font || !glyph.glyphIndex) {
      continue;
    }
    const float scale = scaleForEmToPixels(font, run.usedFontSizePx) * glyph.fontSizeScale;
    Path outline = isBitmapOnly(font)
                       ? Path()
                       : glyphOutline(font, glyph.glyphIndex, scale, glyph.allowSyntheticOblique,
                                      run.fontVariationSettings);
    Path contour = outline.empty() ? PlacedBitmapSilhouette(*this, registry_, run, glyph, budget)
                                   : PlaceCachedGlyphOutline(std::move(outline), run, glyph);
    if (!contour.empty()) {
      paths.push_back(std::move(contour));
    }
  }
  for (const auto& entry : cache.outlinelessGlyphs) {
    if (!isDescendantOf(registry_, entry.sourceEntity, handle.entity())) {
      continue;
    }
    const TextRun& run = cache.runs[entry.run];
    const TextGlyph& glyph = run.glyphs[entry.index];
    Path silhouette = PlacedBitmapSilhouette(*this, registry_, run, glyph, budget);
    if (!silhouette.empty()) {
      paths.push_back(std::move(silhouette));
    }
  }
  return paths;
}

std::vector<TextEngine::GlyphOutline> TextEngine::computedGlyphOutlines(EntityHandle handle) const {
  const auto& cache = ensureComputedTextGeometryComponent(handle);
  const auto isInHandle = [&](Entity source) {
    return isDescendantOf(registry_, source, handle.entity());
  };
  if (std::ranges::any_of(
          cache.intrinsicGlyphs, isInHandle,
          &components::ComputedTextGeometryComponent::IntrinsicGlyph::sourceEntity) ||
      std::ranges::any_of(cache.spansWithUnreadColorGlyphs, isInHandle)) {
    return {};
  }
  std::vector<GlyphOutline> result;
  for (const auto& glyph : cache.glyphs) {
    if (isDescendantOf(registry_, glyph.sourceEntity, handle.entity())) {
      result.push_back(
          GlyphOutline{glyph.path, glyph.sourceEntity, glyph.run, glyph.startsTextChunk});
    }
  }
  return result;
}

Box2d TextEngine::computedInkBounds(EntityHandle handle) const {
  const auto& cache = ensureComputedTextGeometryComponent(handle);
  Box2d result;
  bool initialized = false;
  for (const auto& character : cache.characters) {
    if (character.hasExtent && isDescendantOf(registry_, character.sourceEntity, handle.entity())) {
      addBox(result, initialized, character.extent);
    }
  }
  return result;
}

Box2d TextEngine::computedInkBounds(EntityHandle handle,
                                    const TextStyleContext& styleContext) const {
  const components::ComputedTextGeometryComponent geometry =
      occurrenceGeometry(handle, styleContext);
  Box2d result;
  bool initialized = false;
  for (const auto& character : geometry.characters) {
    if (character.hasExtent && isDescendantOf(registry_, character.sourceEntity, handle.entity())) {
      addBox(result, initialized, character.extent);
    }
  }
  return result;
}

void PopulateOccurrenceLineMetrics(TextEngine& engine, std::span<const TextRun> runs,
                                   components::ComputedTextGeometryComponent& geometry) {
  if (runs.empty()) {
    return;
  }
  const TextRun& rootRun = runs.front();
  geometry.usedFontSizePx = rootRun.usedFontSizePx;
  const float scale =
      rootRun.font ? engine.scaleForPixelHeight(rootRun.font, rootRun.usedFontSizePx) : 0;
  if (rootRun.font && scale > 0.0f) {
    const FontVMetrics metrics = engine.fontVMetrics(rootRun.font);
    geometry.ascentPx = static_cast<double>(metrics.ascent) * scale;
    geometry.descentPx = -static_cast<double>(metrics.descent) * scale;
    geometry.lineHeightPx =
        static_cast<double>(metrics.ascent - metrics.descent + metrics.lineGap) * scale;
  }
  if (!(geometry.lineHeightPx > 0.0)) {
    geometry.lineHeightPx = geometry.usedFontSizePx * 1.2;
    geometry.ascentPx = geometry.usedFontSizePx * 0.8;
    geometry.descentPx = geometry.usedFontSizePx * 0.2;
  }
}

components::ComputedTextGeometryComponent TextEngine::occurrenceGeometry(
    EntityHandle handle, const TextStyleContext& styleContext, bool retainOutlines,
    std::vector<TextRun>* outRuns) const {
  const ScopedTextPathMeasurementWorkEpoch textPathWorkEpoch(registry_);
  const Entity textRootEntity = findTextRootEntity(handle);
  const auto* computedText = registry_.try_get<components::ComputedTextComponent>(textRootEntity);
  const auto* textComp = registry_.try_get<components::TextComponent>(textRootEntity);
  const EntityHandle styleRoot(registry_, styleContext.rootEntity);
  const auto* style = styleRoot.try_get<components::ComputedStyleComponent>();
  if (!computedText || !textComp || !style || !style->properties()) {
    return {};
  }

  components::ComputedTextComponent styledText = *computedText;
  const TextLayoutParams params = buildTextLayoutParams(registry_, styleRoot, *style, *textComp);
  syncPseudoFontCache();
  components::ComputedTextGeometryComponent geometry;
  auto* pseudoStyleByRun = PseudoStyleByRunOutput(registry_, textRootEntity, geometry);
  ResolvePerSpanLayoutStyles(registry_, textRootEntity, styledText, params.viewBox,
                             params.fontMetrics, &styleContext, pseudoFontCache_.get(),
                             pseudoStyleByRun);
  TrimMeasuredFirstLinePseudoStyles(registry_, textRootEntity, fontManager_, *backend_, styledText,
                                    params, &styleContext, variationWorkLimit_,
                                    pseudoFontCache_.get(), pseudoStyleByRun);
  std::vector<TextRun> runs = const_cast<TextEngine*>(this)->layout(styledText, params);

  bool hasInkBounds = false;
  bool hasEmBoxBounds = false;
  std::size_t objectBoundingBoxSpanVisits = 0;
  TextGeometryWork work;
  std::optional<PreviousCluster> previousCluster;
  for (std::size_t runIndex = 0; runIndex < runs.size() && runIndex < styledText.spans.size();
       ++runIndex) {
    PopulateCachedTextRun(const_cast<TextEngine&>(*this), registry_, fontManager_, textRootEntity,
                          runIndex, runs[runIndex], styledText.spans[runIndex],
                          isVertical(params.writingMode), geometry, hasInkBounds, hasEmBoxBounds,
                          objectBoundingBoxSpanVisits, work, previousCluster, retainOutlines,
                          /*persistReservation=*/false);
  }
  PopulateOccurrenceLineMetrics(const_cast<TextEngine&>(*this), runs, geometry);
  if (outRuns != nullptr) {
    *outRuns = std::move(runs);
  }

  return geometry;
}

Entity TextEngine::textRootEntity(EntityHandle handle) const {
  return findTextRootEntity(handle);
}

Box2d TextEngine::computedObjectBoundingBox(EntityHandle handle) const {
  const Entity rootEntity = findTextRootEntity(handle);
  const auto& cache = ensureComputedTextGeometryComponent(handle);
  if (handle.entity() == rootEntity) {
    return cache.emBoxBounds;
  }

  const auto bounds = cache.objectBoundsByEntity.find(handle.entity());
  return bounds != cache.objectBoundsByEntity.end() ? bounds->second : Box2d();
}

long TextEngine::getNumberOfChars(EntityHandle handle) const {
  const auto& cache = ensureComputedTextGeometryComponent(handle);
  return static_cast<long>(filteredCharacters(registry_, handle, cache).size());
}

double TextEngine::getComputedTextLength(EntityHandle handle) const {
  const auto& cache = ensureComputedTextGeometryComponent(handle);
  double total = 0.0;
  for (const auto* character : filteredCharacters(registry_, handle, cache)) {
    total += character->advance;
  }
  return total;
}

std::optional<double> TextEngine::getSubStringLength(EntityHandle handle, std::size_t charnum,
                                                     std::size_t nchars) const {
  const auto& cache = ensureComputedTextGeometryComponent(handle);
  const auto characters = filteredCharacters(registry_, handle, cache);
  if (charnum >= characters.size()) {
    return std::nullopt;
  }
  // INVARIANT: Clamp the range before adding, because charnum + nchars can overflow.
  const size_t end = charnum + std::min(nchars, characters.size() - charnum);
  double total = 0.0;
  for (size_t i = charnum; i < end; ++i) {
    total += characters[i]->advance;
  }
  return total;
}

std::optional<Vector2d> TextEngine::getStartPositionOfChar(EntityHandle handle,
                                                           std::size_t charnum) const {
  const auto& cache = ensureComputedTextGeometryComponent(handle);
  const auto characters = filteredCharacters(registry_, handle, cache);
  if (charnum >= characters.size()) {
    return std::nullopt;
  }
  return characters[charnum]->startPosition;
}

std::optional<Vector2d> TextEngine::getEndPositionOfChar(EntityHandle handle,
                                                         std::size_t charnum) const {
  const auto& cache = ensureComputedTextGeometryComponent(handle);
  const auto characters = filteredCharacters(registry_, handle, cache);
  if (charnum >= characters.size()) {
    return std::nullopt;
  }
  return characters[charnum]->endPosition;
}

std::optional<Box2d> TextEngine::getExtentOfChar(EntityHandle handle, std::size_t charnum) const {
  const auto& cache = ensureComputedTextGeometryComponent(handle);
  const auto characters = filteredCharacters(registry_, handle, cache);
  if (charnum >= characters.size()) {
    return std::nullopt;
  }
  return characters[charnum]->extent;
}

std::optional<double> TextEngine::getRotationOfChar(EntityHandle handle,
                                                    std::size_t charnum) const {
  const auto& cache = ensureComputedTextGeometryComponent(handle);
  const auto characters = filteredCharacters(registry_, handle, cache);
  if (charnum >= characters.size()) {
    return std::nullopt;
  }
  return characters[charnum]->rotation;
}

namespace {

/// Returns \p point, in text-local space, in the space of \p glyph if its character cell \p cell
/// contains the point. The glyph must not be on a stretched path.
std::optional<Vector2d> PointInGlyphCell(const TextGlyph& glyph, const Box2d& cell,
                                         const Vector2d& point) {
  if (cell.isEmpty()) {
    return std::nullopt;
  }
  const Vector2d glyphPoint = TextRootFromGlyph(glyph).inverse().transformPosition(point);
  return cell.contains(glyphPoint) ? std::optional(glyphPoint) : std::nullopt;
}

using SharedClusterPart = components::ComputedTextGeometryComponent::SharedClusterPart;

/// Returns the run whose characters in a shared cluster are at \p point, in text-local space. The
/// characters divide the advance of the cluster equally. The spacing after it belongs to the
/// character next to it.
/// @param engine Engine that laid out \p run.
/// @param run Run with the glyphs of the cluster. It must not be on a stretched path.
/// @param parts Parts of the cluster, in logical order.
/// @param point Point to look up.
std::optional<std::size_t> SharedClusterOwnerAt(const TextEngine& engine, const TextRun& run,
                                                std::span<const SharedClusterPart> parts,
                                                const Vector2d& point) {
  const auto [emTop, emBottom] = RunCellExtent(engine, run);
  double length = 0.0;
  std::optional<double> pointDistance;
  for (const TextGlyph& glyph : run.glyphs) {
    if (glyph.cluster < parts.front().clusterStart) {
      continue;
    }
    const Box2d cell = GlyphCell(run, glyph, emTop, emBottom);
    const bool upright = IsUprightInVerticalText(run, glyph);
    const double advance = upright ? cell.height() : cell.width();
    if (const auto glyphPoint =
            PointInGlyphCell(glyph, GlyphHitCell(run, glyph, emTop, emBottom), point)) {
      const Vector2d fromCellStart = *glyphPoint - cell.topLeft;
      pointDistance = length + std::min(advance, upright ? fromCellStart.y : fromCellStart.x);
    }
    length += advance;
  }
  if (!pointDistance || length <= 0.0) {
    return std::nullopt;
  }
  const double logicalDistance =
      parts.back().rightToLeft ? length - *pointDistance : *pointDistance;
  const std::size_t characterCount = parts.back().endCharacter;
  const std::size_t character =
      std::min(static_cast<std::size_t>(std::max(0.0, logicalDistance / length) *
                                        static_cast<double>(characterCount)),
               characterCount - 1);
  return std::ranges::upper_bound(parts, character, {}, &SharedClusterPart::endCharacter)->ownerRun;
}

/// Returns the parts of the cluster that run \p runIndex shares with later runs. Empty if it shares
/// none, and for a run on a stretched path, where the run with the glyphs owns the whole cells.
std::span<const SharedClusterPart> SharedClusterOfRun(
    const components::ComputedTextGeometryComponent& geometry UTILS_LIFETIME_BOUND,
    std::size_t runIndex) {
  if (geometry.runs[runIndex].stretchedTextPath) {
    return {};
  }
  const auto parts = std::ranges::equal_range(geometry.sharedClusterParts, runIndex, {},
                                              &SharedClusterPart::glyphRun);
  return {parts.begin(), parts.end()};
}

/// Finds the character cells that contain one point, within a limit on the work.
class CharacterCellHitTester {
public:
  /// @param engine Engine that laid out the runs.
  /// @param point Point in text-local space.
  /// @param budget Work left for the hit test. It must outlive this object.
  CharacterCellHitTester(const TextEngine& engine, const Vector2d& point,
                         TextEngine::CellHitBudget& budget UTILS_LIFETIME_BOUND)
      : engine_(engine), point_(point), budget_(budget) {}

  /// Charges the glyphs of \p run, which the search looks at a fixed number of times. Returns
  /// false, and sets \ref exhausted, if they are more than what is left. The run must then not be
  /// searched.
  bool chargeRun(const TextRun& run) {
    if (run.glyphs.size() > budget_.glyphs) {
      stop();
      return false;
    }
    budget_.glyphs -= run.glyphs.size();
    return true;
  }

  /// Returns whether a character cell of \p run contains the point. If this returns false and
  /// \ref exhausted is true, not every cell was examined.
  /// @param run Layout run to search.
  /// @param stretchedCellBounds The run's entry in
  ///   \ref components::ComputedTextGeometryComponent::stretchedCellBounds.
  /// @param clusterEnd Glyphs of clusters from this byte offset on are left out. Not used for a
  ///   stretched path.
  bool runContainsPoint(const TextRun& run,
                        std::span<const std::optional<Box2d>> stretchedCellBounds,
                        std::size_t clusterEnd) {
    const auto [emTop, emBottom] = RunCellExtent(engine_, run);
    if (!run.stretchedTextPath) {
      return std::ranges::any_of(
          run.glyphs, [&, top = emTop, bottom = emBottom](const auto& glyph) {
            return glyph.cluster < clusterEnd &&
                   PointInGlyphCell(glyph, GlyphHitCell(run, glyph, top, bottom), point_);
          });
    }
    const std::size_t count = std::min(run.glyphs.size(), stretchedCellBounds.size());
    for (std::size_t i = 0; i < count && !exhausted_; ++i) {
      if (stretchedCellBounds[i] && stretchedCellBounds[i]->contains(point_) &&
          stretchedCellContainsPoint(run, run.glyphs[i], emTop, emBottom)) {
        return true;
      }
    }
    return false;
  }

  /// Returns whether the search reached its work limit, so that its remaining cells are unknown.
  bool exhausted() const { return exhausted_; }

private:
  /// Ends the search here and in the texts below, because a cell that was not examined may cover
  /// them.
  void stop() {
    exhausted_ = true;
    budget_ = {.glyphs = 0, .warpCommands = 0};
  }

  bool stretchedCellContainsPoint(const TextRun& run, const TextGlyph& glyph, double emTop,
                                  double emBottom) {
    if (budget_.warpCommands == 0) {
      stop();
      return false;
    }
    const Path cell = PlaceStretchedTextPathCell(run, glyph, emTop, emBottom);
    const std::size_t work = cell.commands().size();
    // INVARIANT: The warper emits at most kMaximumTextPathWarpExpansion (256) lines for each of the
    // rectangle's 4 points, plus a move and a close. The one cell that is warped before this check
    // therefore exceeds the limit by fewer than 1,026 commands.
    if (work > budget_.warpCommands) {
      stop();
      return false;
    }
    budget_.warpCommands -= work;
    return cell.isInside(point_, FillRule::NonZero, /*boundaryTolerance=*/0.0);
  }

  const TextEngine& engine_;
  Vector2d point_;
  TextEngine::CellHitBudget& budget_;
  bool exhausted_ = false;
};

/// Returns whether \p point is in a character of \p run, and not only in the spacing after one.
/// @param engine Engine that laid out \p run. @param run Run with a cell at \p point.
/// @param point Point in text-local space.
bool IsInCharacterOfRun(const TextEngine& engine, const TextRun& run, const Vector2d& point) {
  // INVARIANT: Cells on a stretched path do not have the spacing.
  return run.stretchedTextPath ||
         std::ranges::any_of(
             run.glyphs, [&, extent = RunCellExtent(engine, run)](const TextGlyph& glyph) {
               const auto [top, bottom] = extent;
               return !GlyphHitCell(run, glyph, top, bottom).isEmpty() &&
                      PointInGlyphCell(glyph, GlyphCell(run, glyph, top, bottom), point);
             });
}

/// Returns the hit at \p point for the text of the layout run \p owner.
/// @param engine Engine that laid out the text. @param geometry Geometry of the text.
/// @param owner Index of the run that owns the characters. @param run Run with their glyphs.
/// @param point Point in text-local space.
TextEngine::TextHit TextHitOfRun(const TextEngine& engine,
                                 const components::ComputedTextGeometryComponent& geometry,
                                 std::size_t owner, const TextRun& run, const Vector2d& point) {
  return {.source = geometry.sourceEntityByRun[owner],
          .pseudoStyle =
              owner < geometry.pseudoStyleByRun.size() ? geometry.pseudoStyleByRun[owner] : nullptr,
          .onlyInSpacing = !IsInCharacterOfRun(engine, run, point),
          .run = owner};
}

/// Returns the elements of the text \p textRoot that have \p point in their object bounding box,
/// topmost first. An element is above its ancestors and the siblings before it.
std::vector<TextEngine::BoxHit> ObjectBoundsAt(
    EntityHandle textRoot, const components::ComputedTextGeometryComponent& geometry,
    const Vector2d& point) {
  std::vector<TextEngine::BoxHit> result;
  std::vector<Entity> pending{textRoot.entity()};
  while (!pending.empty()) {
    const Entity entity = pending.back();
    pending.pop_back();
    const auto bounds = geometry.objectBoundsByEntity.find(entity);
    // INVARIANT: The box of an element contains the boxes of its descendants.
    if (bounds == geometry.objectBoundsByEntity.end() || !bounds->second.contains(point)) {
      continue;
    }
    const auto firstRun = geometry.firstRunByEntity.find(entity);
    result.push_back({.element = entity,
                      .firstRun = firstRun != geometry.firstRunByEntity.end() ? firstRun->second
                                                                              : std::size_t(0)});
    const auto& registry = *textRoot.registry();
    for (Entity child = registry.get<donner::components::TreeComponent>(entity).lastChild();
         child != entt::null;
         child = registry.get<donner::components::TreeComponent>(child).previousSibling()) {
      pending.push_back(child);
    }
  }
  std::ranges::reverse(result);
  return result;
}

/// Returns the bounds of each cell of the layout run \p run if it is on a stretched path.
std::span<const std::optional<Box2d>> StretchedCellBoundsOfRun(
    const components::ComputedTextGeometryComponent& geometry UTILS_LIFETIME_BOUND,
    std::size_t run) {
  return run < geometry.stretchedCellBounds.size() ? std::span(geometry.stretchedCellBounds[run])
                                                   : std::span<const std::optional<Box2d>>();
}

/// Returns whether \p bounds exist and contain \p point.
bool Contains(const std::optional<Box2d>& bounds, const Vector2d& point) {
  return bounds && bounds->contains(point);
}

/// Returns the hit for each run of a text that has a cell at a point, topmost first.
/// @param engine Engine that laid out the text. @param geometry Geometry of the text.
/// @param point Point in text-local space.
/// @param budget Work left for the hit test.
/// @param[out] outComplete Whether every cell was examined.
std::vector<TextEngine::TextHit> FindTextHits(
    const TextEngine& engine, const components::ComputedTextGeometryComponent& geometry,
    const Vector2d& point, TextEngine::CellHitBudget& budget, bool& outComplete) {
  outComplete = true;
  std::vector<TextEngine::TextHit> result;
  if (!Contains(geometry.characterHitBounds, point)) {
    return result;
  }
  // INVARIANT: Layout runs are in paint order. Scanning from the last one reports the topmost text
  // first.
  CharacterCellHitTester tester(engine, point, budget);
  for (std::size_t i = std::min(geometry.runs.size(), geometry.characterHitBoundsByRun.size());
       i-- > 0;) {
    if (!Contains(geometry.characterHitBoundsByRun[i], point)) {
      continue;
    }
    const TextRun& run = geometry.runs[i];
    if (!tester.chargeRun(run)) {
      outComplete = false;
      break;
    }
    std::size_t clusterEnd = std::numeric_limits<std::size_t>::max();
    std::optional<std::size_t> sharedClusterOwner;
    if (const std::span<const SharedClusterPart> parts = SharedClusterOfRun(geometry, i);
        !parts.empty()) {
      clusterEnd = parts.front().clusterStart;
      sharedClusterOwner = SharedClusterOwnerAt(engine, run, parts, point);
    }
    if (sharedClusterOwner) {
      result.push_back(TextHitOfRun(engine, geometry, *sharedClusterOwner, run, point));
    }
    if (sharedClusterOwner != i &&
        tester.runContainsPoint(run, StretchedCellBoundsOfRun(geometry, i), clusterEnd)) {
      result.push_back(TextHitOfRun(engine, geometry, i, run, point));
    }
    // INVARIANT: A cell that was not examined may cover the text below it, so an incomplete search
    // reports nothing further.
    if (tester.exhausted()) {
      outComplete = false;
      break;
    }
  }
  return result;
}

}  // namespace

std::vector<TextEngine::TextHit> TextEngine::textSourcesAtPosition(
    EntityHandle handle, const Vector2d& point, const TextStyleContext* styleContext,
    CellHitBudget* budget, std::vector<BoxHit>* outBoxes) const {
  if (budget != nullptr && budget->glyphs == 0) {
    if (outBoxes != nullptr) {
      outBoxes->clear();
    }
    return {};
  }
  const EntityHandle textRoot(registry_, findTextRootEntity(handle));
  components::ComputedTextGeometryComponent occurrence;
  if (styleContext != nullptr) {
    std::vector<TextRun> runs;
    occurrence = occurrenceGeometry(handle, *styleContext, /*retainOutlines=*/false, &runs);
    occurrence.runs = std::move(runs);
    BuildTextObjectBoundsIndex(registry_, textRoot.entity(), occurrence);
    BuildFirstRunIndex(registry_, textRoot.entity(), occurrence);
  }
  const components::ComputedTextGeometryComponent& geometry =
      styleContext != nullptr ? occurrence : ensureComputedTextGeometryComponent(handle);
  bool complete = false;
  CellHitBudget ownBudget;
  std::vector<TextHit> result =
      FindTextHits(*this, geometry, point, budget != nullptr ? *budget : ownBudget, complete);
  if (outBoxes != nullptr) {
    *outBoxes = complete ? ObjectBoundsAt(textRoot, geometry, point) : std::vector<BoxHit>();
  }
  return result;
}

long TextEngine::getCharNumAtPosition(EntityHandle handle, const Vector2d& point) const {
  const auto& cache = ensureComputedTextGeometryComponent(handle);
  const auto characters = filteredCharacters(registry_, handle, cache);
  for (size_t i = 0; i < characters.size(); ++i) {
    if (characters[i]->hasExtent && characters[i]->extent.contains(point)) {
      return static_cast<long>(i);
    }
  }
  return -1;
}

}  // namespace donner::svg
