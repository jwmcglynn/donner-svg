// @file
#include "donner/svg/components/text/TextSystem.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

#include "donner/base/Utf8.h"
#include "donner/base/xml/components/AttributesComponent.h"
#include "donner/base/xml/components/TreeComponent.h"
#include "donner/svg/components/AttributePayload.h"
#include "donner/svg/components/ConditionalProcessingComponent.h"
#include "donner/svg/components/ElementTypeComponent.h"
#include "donner/svg/components/ParsedPayloadResourceBudget.h"
#include "donner/svg/components/PathLengthComponent.h"
#include "donner/svg/components/SVGDocumentContext.h"
#include "donner/svg/components/animation/AnimationBaseValue.h"
#include "donner/svg/components/animation/AnimationValueSampler.h"
#include "donner/svg/components/layout/LayoutSystem.h"
#include "donner/svg/components/shape/ComputedPathComponent.h"
#include "donner/svg/components/shape/PathComponent.h"
#include "donner/svg/components/shape/StrokeGeometry.h"
#include "donner/svg/components/style/ComputedStyleComponent.h"
#include "donner/svg/components/style/StyleComponent.h"
#include "donner/svg/components/text/TextComponent.h"
#include "donner/svg/components/text/TextContentProjection.h"
#include "donner/svg/components/text/TextPositioningComponent.h"
#include "donner/svg/components/text/TextRootComponent.h"
#include "donner/svg/core/Display.h"
#include "donner/svg/graph/Reference.h"
#include "donner/svg/parser/PathParser.h"
#include "donner/svg/text/BidiControl.h"
#include "donner/svg/text/GraphemeBreak.h"

namespace donner::svg::components {

namespace {

struct CodepointRange {
  char32_t first;
  char32_t last;
};

// Complete Unicode 16.0.0 general categories Ps, Pe, Pi, Pf, Po (818 codepoints in 202 inclusive
// ranges, excluding Pd, Pc, and symbol categories), per CSS Pseudo-Elements 4 Section 2.2.1.
constexpr std::array<CodepointRange, 202> kFirstLetterPunctuationRanges = {{
    {0x0021, 0x0023},   {0x0025, 0x002A},   {0x002C, 0x002C},   {0x002E, 0x002F},
    {0x003A, 0x003B},   {0x003F, 0x0040},   {0x005B, 0x005D},   {0x007B, 0x007B},
    {0x007D, 0x007D},   {0x00A1, 0x00A1},   {0x00A7, 0x00A7},   {0x00AB, 0x00AB},
    {0x00B6, 0x00B7},   {0x00BB, 0x00BB},   {0x00BF, 0x00BF},   {0x037E, 0x037E},
    {0x0387, 0x0387},   {0x055A, 0x055F},   {0x0589, 0x0589},   {0x05C0, 0x05C0},
    {0x05C3, 0x05C3},   {0x05C6, 0x05C6},   {0x05F3, 0x05F4},   {0x0609, 0x060A},
    {0x060C, 0x060D},   {0x061B, 0x061B},   {0x061D, 0x061F},   {0x066A, 0x066D},
    {0x06D4, 0x06D4},   {0x0700, 0x070D},   {0x07F7, 0x07F9},   {0x0830, 0x083E},
    {0x085E, 0x085E},   {0x0964, 0x0965},   {0x0970, 0x0970},   {0x09FD, 0x09FD},
    {0x0A76, 0x0A76},   {0x0AF0, 0x0AF0},   {0x0C77, 0x0C77},   {0x0C84, 0x0C84},
    {0x0DF4, 0x0DF4},   {0x0E4F, 0x0E4F},   {0x0E5A, 0x0E5B},   {0x0F04, 0x0F12},
    {0x0F14, 0x0F14},   {0x0F3A, 0x0F3D},   {0x0F85, 0x0F85},   {0x0FD0, 0x0FD4},
    {0x0FD9, 0x0FDA},   {0x104A, 0x104F},   {0x10FB, 0x10FB},   {0x1360, 0x1368},
    {0x166E, 0x166E},   {0x169B, 0x169C},   {0x16EB, 0x16ED},   {0x1735, 0x1736},
    {0x17D4, 0x17D6},   {0x17D8, 0x17DA},   {0x1800, 0x1805},   {0x1807, 0x180A},
    {0x1944, 0x1945},   {0x1A1E, 0x1A1F},   {0x1AA0, 0x1AA6},   {0x1AA8, 0x1AAD},
    {0x1B4E, 0x1B4F},   {0x1B5A, 0x1B60},   {0x1B7D, 0x1B7F},   {0x1BFC, 0x1BFF},
    {0x1C3B, 0x1C3F},   {0x1C7E, 0x1C7F},   {0x1CC0, 0x1CC7},   {0x1CD3, 0x1CD3},
    {0x2016, 0x2027},   {0x2030, 0x203E},   {0x2041, 0x2043},   {0x2045, 0x2051},
    {0x2053, 0x2053},   {0x2055, 0x205E},   {0x207D, 0x207E},   {0x208D, 0x208E},
    {0x2308, 0x230B},   {0x2329, 0x232A},   {0x2768, 0x2775},   {0x27C5, 0x27C6},
    {0x27E6, 0x27EF},   {0x2983, 0x2998},   {0x29D8, 0x29DB},   {0x29FC, 0x29FD},
    {0x2CF9, 0x2CFC},   {0x2CFE, 0x2CFF},   {0x2D70, 0x2D70},   {0x2E00, 0x2E16},
    {0x2E18, 0x2E19},   {0x2E1B, 0x2E2E},   {0x2E30, 0x2E39},   {0x2E3C, 0x2E3F},
    {0x2E41, 0x2E4F},   {0x2E52, 0x2E5C},   {0x3001, 0x3003},   {0x3008, 0x3011},
    {0x3014, 0x301B},   {0x301D, 0x301F},   {0x303D, 0x303D},   {0x30FB, 0x30FB},
    {0xA4FE, 0xA4FF},   {0xA60D, 0xA60F},   {0xA673, 0xA673},   {0xA67E, 0xA67E},
    {0xA6F2, 0xA6F7},   {0xA874, 0xA877},   {0xA8CE, 0xA8CF},   {0xA8F8, 0xA8FA},
    {0xA8FC, 0xA8FC},   {0xA92E, 0xA92F},   {0xA95F, 0xA95F},   {0xA9C1, 0xA9CD},
    {0xA9DE, 0xA9DF},   {0xAA5C, 0xAA5F},   {0xAADE, 0xAADF},   {0xAAF0, 0xAAF1},
    {0xABEB, 0xABEB},   {0xFD3E, 0xFD3F},   {0xFE10, 0xFE19},   {0xFE30, 0xFE30},
    {0xFE35, 0xFE4C},   {0xFE50, 0xFE52},   {0xFE54, 0xFE57},   {0xFE59, 0xFE61},
    {0xFE68, 0xFE68},   {0xFE6A, 0xFE6B},   {0xFF01, 0xFF03},   {0xFF05, 0xFF0A},
    {0xFF0C, 0xFF0C},   {0xFF0E, 0xFF0F},   {0xFF1A, 0xFF1B},   {0xFF1F, 0xFF20},
    {0xFF3B, 0xFF3D},   {0xFF5B, 0xFF5B},   {0xFF5D, 0xFF5D},   {0xFF5F, 0xFF65},
    {0x10100, 0x10102}, {0x1039F, 0x1039F}, {0x103D0, 0x103D0}, {0x1056F, 0x1056F},
    {0x10857, 0x10857}, {0x1091F, 0x1091F}, {0x1093F, 0x1093F}, {0x10A50, 0x10A58},
    {0x10A7F, 0x10A7F}, {0x10AF0, 0x10AF6}, {0x10B39, 0x10B3F}, {0x10B99, 0x10B9C},
    {0x10F55, 0x10F59}, {0x10F86, 0x10F89}, {0x11047, 0x1104D}, {0x110BB, 0x110BC},
    {0x110BE, 0x110C1}, {0x11140, 0x11143}, {0x11174, 0x11175}, {0x111C5, 0x111C8},
    {0x111CD, 0x111CD}, {0x111DB, 0x111DB}, {0x111DD, 0x111DF}, {0x11238, 0x1123D},
    {0x112A9, 0x112A9}, {0x113D4, 0x113D5}, {0x113D7, 0x113D8}, {0x1144B, 0x1144F},
    {0x1145A, 0x1145B}, {0x1145D, 0x1145D}, {0x114C6, 0x114C6}, {0x115C1, 0x115D7},
    {0x11641, 0x11643}, {0x11660, 0x1166C}, {0x116B9, 0x116B9}, {0x1173C, 0x1173E},
    {0x1183B, 0x1183B}, {0x11944, 0x11946}, {0x119E2, 0x119E2}, {0x11A3F, 0x11A46},
    {0x11A9A, 0x11A9C}, {0x11A9E, 0x11AA2}, {0x11B00, 0x11B09}, {0x11BE1, 0x11BE1},
    {0x11C41, 0x11C45}, {0x11C70, 0x11C71}, {0x11EF7, 0x11EF8}, {0x11F43, 0x11F4F},
    {0x11FFF, 0x11FFF}, {0x12470, 0x12474}, {0x12FF1, 0x12FF2}, {0x16A6E, 0x16A6F},
    {0x16AF5, 0x16AF5}, {0x16B37, 0x16B3B}, {0x16B44, 0x16B44}, {0x16D6D, 0x16D6F},
    {0x16E97, 0x16E9A}, {0x16FE2, 0x16FE2}, {0x1BC9F, 0x1BC9F}, {0x1DA87, 0x1DA8B},
    {0x1E5FF, 0x1E5FF}, {0x1E95E, 0x1E95F},
}};

using LanguageTags = std::array<uint32_t, 3>;

constexpr bool IsAsciiLetter(char ch) {
  return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z');
}

constexpr bool IsAsciiAlnum(char ch) {
  return IsAsciiLetter(ch) || (ch >= '0' && ch <= '9');
}

constexpr uint32_t PackTag(std::string_view text) {
  uint32_t tag = 0;
  for (size_t i = 0; i < 4; ++i) {
    tag = (tag << 8) | static_cast<uint8_t>(i < text.size() ? text[i] : ' ');
  }
  return tag;
}

bool SubtagMatches(const char* start, const char* limit, const char* tag, size_t size) {
  if (start > limit) {
    return false;
  }
  std::string_view text(start, limit - start);
  for (size_t i = text.find(std::string_view(tag, size)); i != std::string_view::npos;
       i = text.find(std::string_view(tag, size), i + size)) {
    if (i + size == text.size() || text[i + size] == '-') {
      return true;
    }
  }
  return false;
}

bool LanguageMatches(const char* start, const char* limit, const char* tag, size_t size) {
  if (start > limit) {
    return false;
  }
  const std::string_view text(start, limit - start);
  return text.starts_with(std::string_view(tag, size)) &&
         (text.size() == size || text[size] == '-');
}

struct LangTag {
  uint32_t language;
  uint32_t tag;
};
struct LangTagRange {
  uint32_t language;
  uint16_t offset;
  uint8_t count;
};

#include "third_party/harfbuzz-language-data/OpenTypeLanguageData.inc"

std::string_view PrimaryOrExtendedSubtag(std::string_view language) {
  const size_t firstEnd = language.find('-');
  const auto primary = language.substr(0, firstEnd);
  if (firstEnd != std::string_view::npos && primary.size() <= 3) {
    const auto remaining = language.substr(firstEnd + 1);
    const auto extended = remaining.substr(0, remaining.find('-'));
    if (extended.size() == 3 && std::all_of(extended.begin(), extended.end(), IsAsciiLetter)) {
      return extended;
    }
  }
  return primary;
}

/// Find the registered OpenType language candidates for a primary or extended subtag.
LanguageTags PrimaryLanguageTags(std::string_view language) {
  const auto primary = PrimaryOrExtendedSubtag(language);
  LanguageTags tags{};
  if (primary.size() != 2 && primary.size() != 3) {
    return tags;
  }
  const uint32_t key = PackTag(primary);
  const auto less = [key](const auto& value) { return value.language < key; };
  const auto matches = primary.size() == 2 ? std::span<const LangTag>(ot_languages2)
                                           : std::span<const LangTag>(ot_languages3);
  auto it = std::partition_point(matches.begin(), matches.end(), less);
  for (size_t i = 0; i < tags.size() && it != matches.end() && it->language == key; ++i, ++it) {
    tags[i] = it->tag;
  }
  if (primary.size() == 3 && tags.front() == 0) {
    const auto* range =
        std::partition_point(std::begin(ot_languages3_multi), std::end(ot_languages3_multi), less);
    if (range != std::end(ot_languages3_multi) && range->language == key) {
      std::copy_n(ot_languages3_multi_values + range->offset,
                  std::min(static_cast<size_t>(range->count), tags.size()), tags.begin());
    }
  }
  return tags;
}

std::optional<size_t> NormalizeLanguageTag(std::string_view value, std::span<char> normalized) {
  size_t length = 0;
  while (!value.empty()) {
    const size_t separator = value.find('-');
    const auto subtag = value.substr(0, separator);
    if (subtag.empty() || subtag.size() > 8 ||
        !std::all_of(subtag.begin(), subtag.end(), IsAsciiAlnum)) {
      return std::nullopt;
    }
    if (subtag.size() == 1) {
      break;  // Extensions and private-use subtags do not choose a GSUB language.
    }
    if (length != 0) {
      normalized[length++] = '-';
    }
    for (const char ch : subtag) {
      normalized[length++] = ch >= 'A' && ch <= 'Z' ? ch + ('a' - 'A') : ch;
    }
    if (separator == std::string_view::npos) {
      break;
    }
    value.remove_prefix(separator + 1);
  }
  return length;
}

/// A bounded BCP 47 tag maps to a finite set of registered OpenType language-system tags.
LanguageTags AuthoredLanguageTags(std::string_view value) {
  constexpr size_t kMaxLanguageBytes = 255;
  if (value.empty() || value.size() > kMaxLanguageBytes) {
    return {};
  }
  // The generated rules inspect short subtag prefixes. Keep trailing zero padding.
  std::array<char, kMaxLanguageBytes + 5> normalized{};
  const auto length = NormalizeLanguageTag(value, normalized);
  if (!length) {
    return {};
  }
  const char* start = normalized.data();
  if (const auto index = ComplexLanguageIndex(start, start + *length)) {
    return kComplexLanguageOutcomes[index];
  }
  return PrimaryLanguageTags(std::string_view(start, *length));
}

std::optional<LanguageTags> AuthoredLanguage(Registry& registry, Entity entity) {
  if (const auto* attrs = registry.try_get<donner::components::AttributesComponent>(entity)) {
    if (auto value =
            attrs->getAttribute(xml::XMLQualifiedNameRef(RcString("xml"), RcString("lang")))) {
      return AuthoredLanguageTags(*value);
    }
  }
  return std::nullopt;
}

LanguageTags InheritedLanguage(Registry& registry, Entity entity) {
  while (entity != entt::null) {
    if (auto language = AuthoredLanguage(registry, entity)) {
      return *language;
    }
    const auto* tree = registry.try_get<donner::components::TreeComponent>(entity);
    entity = tree ? tree->parent() : entt::null;
  }
  return {};
}

size_t countCodepoints(std::string_view utf8) {
  size_t count = 0;
  while (!utf8.empty()) {
    const auto [codepoint, length] = Utf8::NextCodepoint(utf8);
    utf8.remove_prefix(static_cast<size_t>(length));
    count += !IsBidiControlCodepoint(codepoint);
  }
  return count;
}

bool hasXmlSpacePreserve(Registry& registry, Entity entity) {
  while (entity != entt::null) {
    if (const auto* attrs = registry.try_get<donner::components::AttributesComponent>(entity)) {
      if (auto v =
              attrs->getAttribute(xml::XMLQualifiedNameRef(RcString("xml"), RcString("space")));
          v.has_value()) {
        return v.value() == "preserve";
      }
    }
    const auto* tree = registry.try_get<donner::components::TreeComponent>(entity);
    if (!tree) {
      break;
    }
    entity = tree->parent();
  }
  return false;
}

std::string NormalizeSegmentBreaks(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  bool previousCarriageReturn = false;
  for (char c : text) {
    if (c != '\n' || !previousCarriageReturn) {
      out.push_back(c == '\r' ? '\n' : c);
    }
    previousCarriageReturn = c == '\r';
  }
  return out;
}

/// Replaces the characters that force a line break whatever the `white-space` value.
std::string ReplaceForcedBreaks(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  while (!text.empty()) {
    const auto [codepoint, length] = Utf8::NextCodepoint(text);
    const std::string_view source = text.substr(0, static_cast<size_t>(length));
    if (const char control = ForcedBreakControl(codepoint)) {
      out.push_back(control);
    } else {
      out.append(source);
    }
    text.remove_prefix(source.size());
  }
  return out;
}

RcString CollapseSpaces(std::string_view text, WhiteSpace mode) {
  std::string out;
  out.reserve(text.size());
  bool previousSpace = false;
  for (char c : text) {
    if (ForcesLineBreak(c, mode)) {
      if (!out.empty() && out.back() == ' ') {
        out.pop_back();
      }
      out.push_back(c);
      previousSpace = true;
    } else if (c == '\t' || c == '\n' || c == ' ') {
      if (!previousSpace) {
        out.push_back(' ');
      }
      previousSpace = true;
    } else {
      out.push_back(c);
      previousSpace = false;
    }
  }
  return RcString(out);
}

RcString collapseTextWhitespace(std::string_view text, WhiteSpace mode, bool legacyPreserve) {
  if (legacyPreserve) {
    std::string out = ReplaceForcedBreaks(text);
    for (char& c : out) {
      if (c == '\t' || c == '\n' || c == '\r') {
        c = ' ';
      }
    }
    return RcString(out);
  }
  const std::string normalized = ReplaceForcedBreaks(NormalizeSegmentBreaks(text));
  return PreservesSpaces(mode) ? RcString(normalized) : CollapseSpaces(normalized, mode);
}

void removeLeadingSpace(RcString& text) {
  if (!text.empty() && text.data()[0] == ' ') {
    text = RcString(text.data() + 1, text.size() - 1);
  }
}

void removeTrailingSpace(RcString& text) {
  if (!text.empty() && text.data()[text.size() - 1] == ' ') {
    text = RcString(text.data(), text.size() - 1);
  }
}

/// Returns true when the element declares somewhere for its glyphs to be placed, either inline
/// geometry from `path` or a reference through `href`. An element declaring neither renders
/// nothing.
bool hasTextPathGeometrySource(const TextPathComponent& textPath, const Path* inlinePath) {
  return inlinePath != nullptr || !textPath.href.empty();
}

/// Resolves the effective authored `path-length` on a `<textPath>` target geometry element.
std::optional<double> resolveTargetPathLength(EntityHandle targetHandle) {
  if (!targetHandle) {
    return std::nullopt;
  }
  if (const auto* style = targetHandle.try_get<ComputedStyleComponent>();
      style && style->properties()) {
    return ResolveAuthorPathLength(targetHandle, targetHandle, *style->properties());
  }
  return AuthoredPathLength(*targetHandle.registry(), targetHandle.entity());
}

/// Scales a non-percentage `startOffset` by `actualLength / authoredPathLength` per SVG 2 §9.6.2.
double applyPathLengthToStartOffset(double offsetPx, bool usesPercentage,
                                    std::optional<double> authoredPathLength, double actualLength) {
  // Zero stays zero, also when the scale below overflows.
  if (!authoredPathLength.has_value() || usesPercentage || actualLength <= 0.0 || offsetPx == 0.0) {
    return offsetPx;
  }
  if (*authoredPathLength > 0.0) {
    return offsetPx * (actualLength / *authoredPathLength);
  }
  // No text is placed at an infinite offset. A finite one past the end would wrap on a closed path,
  // and long text could reach back onto an open one.
  return std::copysign(std::numeric_limits<double>::infinity(), offsetPx);
}

/// Resolves `startOffset` against the span's already-resolved path, where a percentage is a
/// fraction of that path's total length and non-percentage lengths are calibrated by
/// \p authoredPathLength.
void applyStartOffset(Registry& registry, Entity textPathEntity, const TextPathComponent& textPath,
                      std::optional<double> authoredPathLength,
                      ComputedTextComponent::TextSpan& span) {
  const auto recipe = ContextualLengthFor(registry, textPathEntity, "startOffset");
  auto* budget = registry.ctx().find<AnimationResourceBudget>();
  if (recipe && budget && budget->reserveContextualWork(recipe->evaluationWork)) {
    const auto measured = span.pathSpline->measure(budget->remainingContextualWork());
    if (budget->reserveContextualWork(measured.measurementWorkUnits()) && measured.valid()) {
      AnimationValueContext context;
      context.viewBox = Box2d::FromXYWH(0, 0, measured.pathLength(), measured.pathLength());
      context.extent = Lengthd::Extent::X;
      const Lengthd offset =
          SampleContextualLengthRecipe(*recipe, textPath.startOffset.value_or(Lengthd()), context)
              .value_or(textPath.startOffset.value_or(Lengthd()));
      const double rawPx = offset.toPixels(context.viewBox, context.fontMetrics, context.extent);
      span.pathStartOffset = applyPathLengthToStartOffset(
          rawPx, offset.usesPercentage(), authoredPathLength, measured.pathLength());
      return;
    }
  }
  if (!textPath.startOffset) {
    return;
  }

  const double actualLength = span.pathSpline->pathLength();
  if (textPath.startOffset->usesPercentage()) {
    span.pathStartOffset = textPath.startOffset->toPixels(
        Box2d::FromXYWH(0, 0, actualLength, actualLength), FontMetrics(), Lengthd::Extent::X);
  } else {
    const double rawPx =
        textPath.startOffset->toPixels(Box2d({0, 0}, {0, 0}), FontMetrics(), Lengthd::Extent::X);
    span.pathStartOffset = applyPathLengthToStartOffset(rawPx, /*usesPercentage=*/false,
                                                        authoredPathLength, actualLength);
  }
}

const Path* ResolveReferencedTextPathSpline(EntityHandle handle, Path& parsedScratch) {
  if (const auto* computedPath = handle.try_get<ComputedPathComponent>()) {
    return &computedPath->spline;
  }
  const auto* pathComponent = handle.try_get<PathComponent>();
  if (!pathComponent) {
    return nullptr;
  }
  const auto* animatedPath = handle.try_get<AnimatedPathComponent>();
  if (pathComponent->splineOverride.has_value() && !animatedPath) {
    parsedScratch = *pathComponent->splineOverride;
    return &parsedScratch;
  }
  const std::optional<RcString> actualD =
      animatedPath ? std::optional<RcString>(animatedPath->d) : pathComponent->d.get();
  if (!actualD.has_value() || actualD->empty()) {
    return nullptr;
  }
  auto maybePath = parser::PathParser::Parse(*actualD);
  if (!maybePath.hasResult()) {
    return nullptr;
  }
  parsedScratch = std::move(maybePath.result());
  return &parsedScratch;
}

Path TransformTextPathSpline(const Path& spline, const Transform2d& textRootFromPath) {
  const auto& srcPoints = spline.points();
  const auto& srcCommands = spline.commands();
  PathBuilder builder;
  for (const auto& cmd : srcCommands) {
    switch (cmd.verb) {
      case Path::Verb::MoveTo:
        builder.moveTo(textRootFromPath.transformPosition(srcPoints[cmd.pointIndex]));
        break;
      case Path::Verb::LineTo:
        builder.lineTo(textRootFromPath.transformPosition(srcPoints[cmd.pointIndex]));
        break;
      case Path::Verb::QuadTo:
        builder.quadTo(textRootFromPath.transformPosition(srcPoints[cmd.pointIndex]),
                       textRootFromPath.transformPosition(srcPoints[cmd.pointIndex + 1]));
        break;
      case Path::Verb::CurveTo:
        builder.curveTo(textRootFromPath.transformPosition(srcPoints[cmd.pointIndex]),
                        textRootFromPath.transformPosition(srcPoints[cmd.pointIndex + 1]),
                        textRootFromPath.transformPosition(srcPoints[cmd.pointIndex + 2]));
        break;
      case Path::Verb::ClosePath: builder.closePath(); break;
    }
  }
  return builder.build();
}

/// Resolves the geometry a \ref xml_textPath places glyphs on, in the textPath element's own user
/// space, or an empty result when the element names no usable geometry.
std::optional<Path> resolveTextPathGeometry(Registry& registry, const TextPathComponent& textPath,
                                            const Path* inlinePath) {
  // The `path` attribute wins over `href` when it parsed to geometry; its coordinates are already
  // in the textPath element's user space, so no referenced-element transform applies.
  if (inlinePath != nullptr) {
    return *inlinePath;
  }

  if (textPath.href.empty()) {
    return std::nullopt;
  }

  const auto resolved = Reference(textPath.href).resolve(registry);
  if (!resolved || !resolved->handle) {
    return std::nullopt;
  }

  // TODO(jwm): Resolve dependency cycle with ShapeSystem so that we don't need to re-parse the path
  // data here.
  Path parsedSpline;
  const Path* spline = ResolveReferencedTextPathSpline(resolved->handle, parsedSpline);
  if (!spline || spline->empty()) {
    return std::nullopt;
  }

  // The referenced path is treated as if it were defined in the textPath user space. Its own
  // pivoted transform applies there, while transforms on its original ancestors do not.
  const Transform2d textRootFromPath =
      LayoutSystem().getEntityFromParentTransform(resolved->handle);
  if (!textRootFromPath.isIdentity()) {
    return TransformTextPathSpline(*spline, textRootFromPath);
  }

  return *spline;
}

/// Resolves the geometry and start offset a \ref xml_textPath places glyphs on, leaving \p span
/// unchanged when no usable geometry exists.
void resolveTextPath(Registry& registry, Entity textPathEntity, const TextPathComponent& textPath,
                     ComputedTextComponent::TextSpan& span) {
  const Path* inlinePath = PresentedTextPathInlinePath(registry, textPathEntity, textPath);
  EntityHandle targetHandle;
  if (inlinePath != nullptr) {
    registry.remove<TextPathLaidOutTargetComponent>(textPathEntity);
  } else {
    const std::optional<ResolvedReference> target =
        textPath.href.empty() ? std::nullopt : Reference(textPath.href).resolve(registry);
    if (target) {
      targetHandle = target->handle;
    }
    registry.emplace_or_replace<TextPathLaidOutTargetComponent>(
        textPathEntity, target ? target->handle.entity() : Entity(entt::null));
  }
  std::optional<Path> geometry = resolveTextPathGeometry(registry, textPath, inlinePath);
  if (!geometry) {
    span.textPathRefused = targetHandle ? targetHandle.all_of<RefusedComputedPathComponent>()
                                        : !textPath.href.empty() &&
                                              IsReferenceLost(registry, Reference(textPath.href));
    return;
  }

  // SPEC: SVG 2, section 11.8.2: `side="right"` puts the glyphs on the other side of the path,
  // which reverses the path. The glyphs face the opposite way, and `startOffset` counts from the
  // old end.
  const TextPathSide side = PresentedTextPathSide(registry, textPathEntity, textPath);
  span.pathSpline = side == TextPathSide::Right ? geometry->reversed() : std::move(*geometry);
  span.textPathMethod = PresentedTextPathMethod(registry, textPathEntity, textPath);
  applyStartOffset(registry, textPathEntity, textPath, resolveTargetPathLength(targetHandle), span);
}

/// Find the textPath entity that applies to the given entity.
/// Sets \p outInvalidNesting to true if the entity is inside a nested (invalid) textPath
/// whose content should be hidden.
Entity findApplicableTextPathEntity(Registry& registry, Entity entity, bool& outInvalidNesting) {
  outInvalidNesting = false;
  Entity current = entity;
  while (current != entt::null) {
    if (registry.any_of<TextPathComponent>(current)) {
      const auto* tree = registry.try_get<donner::components::TreeComponent>(current);
      if (tree && tree->parent() != entt::null &&
          registry.any_of<TextRootComponent>(tree->parent())) {
        return current;
      }
      // Found a textPath but it's not a direct child of <text> - invalid nesting.
      // Content inside should be hidden per SVG spec.
      outInvalidNesting = true;
      return entt::null;
    }

    const auto* tree = registry.try_get<donner::components::TreeComponent>(current);
    if (!tree) {
      break;
    }
    current = tree->parent();
  }

  return entt::null;
}

}  // namespace

namespace {

bool CanCollectTextSpan(EntityHandle handle) {
  return handle.all_of<TextComponent, TextPositioningComponent>() &&
         HasSvgNamespace(*handle.registry(), handle.entity());
}

struct PendingTextSpan {
  EntityHandle handle;
  RcString text;
  bool applyElementPositioning;
  size_t depth;
  bool preserveSpaces;
  WhiteSpace whiteSpace;
  bool hidden = false;
  LanguageTags languageTags{};
};

// INVARIANT: An element that lost its whole style lost its mask and opacity too, so do not show it.
bool IsHiddenByStyle(EntityHandle handle) {
  const auto* style = handle.try_get<ComputedStyleComponent>();
  return style && style->style &&
         (style->style->hasOnlyInitialValues ||
          style->properties()->display.get().value() == Display::None);
}

/// Whether a limit refused the attributes of \p handle or a part of its style.
bool LacksTextValues(EntityHandle handle) {
  const auto* style = handle.try_get<ComputedStyleComponent>();
  return handle.all_of<NoAttributeRoomComponent>() || (style && style->isRefused());
}

/// Whether a limit refused the characters of \p handle, not those of the elements in it.
bool LacksCharacters(EntityHandle handle) {
  const auto* budget = handle.registry()->ctx().find<ParsedPayloadResourceBudget>();
  return handle.all_of<TextPartsOverLimitComponent>() ||
         (budget && budget->refusedContents().contains(handle.entity()));
}

bool IsHiddenByConditionalProcessing(EntityHandle handle,
                                     const ConditionalProcessingContext& context) {
  const auto* conditional = handle.try_get<ConditionalProcessingComponent>();
  return conditional && !EvaluateConditionalProcessing(*conditional, context);
}

bool IsHiddenTextPath(EntityHandle handle) {
  const auto* textPath = handle.try_get<TextPathComponent>();
  if (!textPath) {
    return false;
  }

  const Path* inlinePath =
      PresentedTextPathInlinePath(*handle.registry(), handle.entity(), *textPath);
  if (!hasTextPathGeometrySource(*textPath, inlinePath)) {
    return true;
  }

  const auto* tree = handle.try_get<donner::components::TreeComponent>();
  return !tree || tree->parent() == entt::null ||
         !handle.registry()->any_of<TextRootComponent>(tree->parent());
}

}  // namespace

bool IsFirstLetterPunctuation(char32_t cp) {
  const auto it =
      std::ranges::upper_bound(kFirstLetterPunctuationRanges, cp, {}, &CodepointRange::first);
  return it != kFirstLetterPunctuationRanges.begin() && cp <= (it - 1)->last;
}

bool IsTextHidden(EntityHandle handle, bool parentHidden,
                  const ConditionalProcessingContext& context) {
  if (parentHidden || IsHiddenByStyle(handle)) {
    return true;
  }

  if (IsHiddenByConditionalProcessing(handle, context)) {
    return true;
  }

  return IsHiddenTextPath(handle);
}

namespace {

void TrimLeadingPendingSpace(std::vector<PendingTextSpan>& pendingSpans) {
  for (PendingTextSpan& span : pendingSpans) {
    if (span.text.empty()) {
      continue;
    }

    if (span.preserveSpaces) {
      break;
    }

    removeLeadingSpace(span.text);
    if (!span.text.empty()) {
      break;
    }
  }
}

void TrimTrailingPendingSpace(std::vector<PendingTextSpan>& pendingSpans) {
  for (auto it = pendingSpans.rbegin(); it != pendingSpans.rend(); ++it) {
    if (it->text.empty()) {
      continue;
    }

    if (it->preserveSpaces) {
      break;
    }

    removeTrailingSpace(it->text);
    if (!it->text.empty()) {
      break;
    }
  }
}

void UpdateLastVisibleSpan(const PendingTextSpan& span, size_t index,
                           std::optional<size_t>& lastNonEmpty) {
  if (span.hidden) {
    lastNonEmpty = std::nullopt;
  } else if (!span.text.empty()) {
    lastNonEmpty = index;
  }
}

bool HasCollapsibleBoundary(const PendingTextSpan& current, const PendingTextSpan& next) {
  if (next.text.empty() || next.hidden || next.preserveSpaces) {
    return false;
  }

  const bool currentEndsWithSpace =
      !current.text.empty() && current.text.data()[current.text.size() - 1] == ' ';
  const bool nextStartsWithSpace = next.text.data()[0] == ' ';
  return currentEndsWithSpace && nextStartsWithSpace;
}

void CollapsePendingBoundary(PendingTextSpan& current, PendingTextSpan& next) {
  if (!HasCollapsibleBoundary(current, next)) {
    return;
  }

  // CSS Text 3 section 4.1.1: a collapsible space that follows another one is removed, even
  // across element boundaries. At a textPath end this keeps the textPath's trailing space on the
  // path, so the text after it starts at the path's end point, as Chrome renders it.
  removeLeadingSpace(next.text);
}

void CollapseAdjacentPendingSpaces(std::vector<PendingTextSpan>& pendingSpans) {
  std::optional<size_t> lastNonEmpty;
  for (size_t i = 0; i + 1 < pendingSpans.size(); ++i) {
    UpdateLastVisibleSpan(pendingSpans[i], i, lastNonEmpty);
    if (!lastNonEmpty) {
      continue;
    }

    CollapsePendingBoundary(pendingSpans[*lastNonEmpty], pendingSpans[i + 1]);
  }
}

void TrimBeforeBreak(std::vector<PendingTextSpan>& spans, size_t index) {
  for (size_t j = index; j > 0;) {
    auto& previous = spans[--j];
    if (previous.hidden || previous.preserveSpaces) {
      break;
    }
    removeTrailingSpace(previous.text);
    if (!previous.text.empty()) {
      break;
    }
  }
}

void TrimAfterBreak(std::vector<PendingTextSpan>& spans, size_t index) {
  for (size_t j = index + 1; j < spans.size(); ++j) {
    auto& next = spans[j];
    if (next.hidden || next.preserveSpaces) {
      break;
    }
    removeLeadingSpace(next.text);
    if (!next.text.empty()) {
      break;
    }
  }
}

/// Whether \p c of collapsed text forces a new line. A line feed that is not preserved is a space
/// by now.
bool IsComputedLineBreak(char c) {
  return ForcesLineBreak(c, WhiteSpace::Pre);
}

void NormalizePendingSpaces(std::vector<PendingTextSpan>& pendingSpans) {
  for (size_t i = 0; i < pendingSpans.size(); ++i) {
    const auto& span = pendingSpans[i];
    if (span.text.empty() || span.hidden) {
      continue;
    }
    if (IsComputedLineBreak(span.text.data()[0])) {
      TrimBeforeBreak(pendingSpans, i);
    }
    if (IsComputedLineBreak(span.text.data()[span.text.size() - 1])) {
      TrimAfterBreak(pendingSpans, i);
    }
  }
  TrimLeadingPendingSpace(pendingSpans);
  CollapseAdjacentPendingSpaces(pendingSpans);
  TrimTrailingPendingSpace(pendingSpans);
}

Entity TextParent(Registry& registry, Entity entity) {
  const auto* tree = registry.try_get<donner::components::TreeComponent>(entity);
  return tree ? tree->parent() : entt::null;
}

size_t TextDepth(Registry& registry, Entity entity, size_t& steps) {
  size_t depth = 0;
  for (; entity != entt::null; entity = TextParent(registry, entity)) {
    ++depth;
    ++steps;
  }
  return depth;
}

/// White-space policy of the nearest common ancestor of \p first and \p second, found by lifting
/// the deeper entity to the other's depth and then stepping both up together.
WhiteSpace CommonAncestorWhiteSpace(Registry& registry, Entity first, Entity second,
                                    size_t& steps) {
  size_t firstDepth = TextDepth(registry, first, steps);
  size_t secondDepth = TextDepth(registry, second, steps);
  for (; firstDepth > secondDepth; --firstDepth, ++steps) {
    first = TextParent(registry, first);
  }
  for (; secondDepth > firstDepth; --secondDepth, ++steps) {
    second = TextParent(registry, second);
  }
  while (first != second) {
    first = TextParent(registry, first);
    second = TextParent(registry, second);
    ++steps;
  }
  if (first == entt::null) {
    return WhiteSpace::Normal;
  }
  const auto* style = registry.try_get<ComputedStyleComponent>(first);
  return style && style->properties() ? style->properties()->whiteSpace.getOr(WhiteSpace::Normal)
                                      : WhiteSpace::Normal;
}

void ResolveSpanWhitespaceBoundaries(Registry& registry, ComputedTextComponent& text) {
  text.boundaryAncestorSteps = 0;
  std::optional<size_t> previous;
  for (size_t i = 0; i < text.spans.size(); ++i) {
    auto& span = text.spans[i];
    if (span.text.empty() || span.hidden) {
      continue;
    }
    if (previous) {
      auto& before = text.spans[*previous];
      before.boundaryWhiteSpace = CommonAncestorWhiteSpace(
          registry, before.sourceEntity, span.sourceEntity, text.boundaryAncestorSteps);
    }
    previous = i;
  }
}

class ComputedTextBuilder {
public:
  ComputedTextBuilder(EntityHandle rootHandle, ComputedTextComponent& computed)
      : registry_(*rootHandle.registry()), rootHandle_(rootHandle), computed_(computed) {}

  void build() {
    computed_.spans.clear();
    computed_.firstLineRootBox.reset();
    computed_.textLengthOwnerFontSizes.clear();
    computed_.ownerSpanRanges.clear();
    computed_.lacksContent = false;
    computed_.positioningListProbes = 0;
    computed_.hasAuthoredPositionLists = false;

    collectConditionalProcessingContext();
    collectSpans(rootHandle_, 0, false, InheritedLanguage(registry_, rootHandle_.entity()));
    NormalizePendingSpaces(pendingSpans_);
    materializeSpans();
    applyTextPseudoElementStyles();
    ResolveSpanWhitespaceBoundaries(registry_, computed_);
  }

private:
  using LengthList = SmallVector<Lengthd, 1>;
  using LengthListMember = LengthList TextPositioningComponent::*;

  void collectConditionalProcessingContext() {
    userLanguages_ = {RcString("en")};
    supportedExtensions_.clear();
    if (registry_.ctx().contains<SVGDocumentContext>()) {
      const auto& documentContext = registry_.ctx().get<SVGDocumentContext>();
      userLanguages_ = documentContext.userLanguages;
      supportedExtensions_ = documentContext.supportedExtensions;
    }
  }

  struct CollectFrame {
    EntityHandle handle;
    size_t depth = 0;
    bool isHidden = false;
    LanguageTags language;
    size_t firstSpan = 0;
    WhiteSpace mode = WhiteSpace::Normal;
    bool legacyPreserve = false;
    bool preserveSpaces = false;
    size_t chunkBegin = 0;
    bool emittedFirstChunk = false;
    Entity nextChild = entt::null;
  };

  void emitFrameChunk(CollectFrame& frame, const RcString& chunk) {
    if (!frame.emittedFirstChunk || !chunk.empty()) {
      pendingSpans_.push_back(PendingTextSpan{
          frame.handle, collapseTextWhitespace(chunk, frame.mode, frame.legacyPreserve),
          !frame.emittedFirstChunk, frame.depth, frame.preserveSpaces, frame.mode, frame.isHidden,
          frame.language});
      frame.emittedFirstChunk = true;
    }
  }

  /// Marks the text if a limit refused something of \p handle that could be seen. What \p handle
  /// lost can be the reason that it is hidden itself.
  void noteLostContent(EntityHandle handle, bool parentHidden, bool isHidden) {
    computed_.lacksContent |=
        (!parentHidden && LacksTextValues(handle)) || (!isHidden && LacksCharacters(handle));
  }

  std::optional<CollectFrame> prepareCollectFrame(EntityHandle handle, size_t depth,
                                                  bool parentHidden,
                                                  LanguageTags inheritedLanguage) {
    if (!CanCollectTextSpan(handle) || (depth > 0 && handle.all_of<TextRootComponent>())) {
      return std::nullopt;
    }
    recordOwnerFontSize(handle);
    const auto* style = handle.try_get<ComputedStyleComponent>();
    const auto* property =
        style && style->properties() ? &style->properties()->whiteSpace : nullptr;
    const WhiteSpace mode = property ? property->getOr(WhiteSpace::Normal) : WhiteSpace::Normal;
    const bool legacyPreserve =
        (!property || !property->isSpecified()) && hasXmlSpacePreserve(registry_, handle.entity());
    CollectFrame frame{
        .handle = handle,
        .depth = depth,
        .isHidden = IsTextHidden(handle, parentHidden,
                                 ConditionalProcessingContext{
                                     .userLanguages = userLanguages_,
                                     .supportedExtensions = supportedExtensions_,
                                 }),
        .language = AuthoredLanguage(registry_, handle.entity()).value_or(inheritedLanguage),
        .firstSpan = pendingSpans_.size(),
        .mode = mode,
        .legacyPreserve = legacyPreserve,
        .preserveSpaces = legacyPreserve || PreservesSpaces(mode),
        .nextChild = NextChildSplittingText(registry_, handle.entity(), /*fromParent=*/true),
    };
    noteLostContent(handle, parentHidden, frame.isHidden);
    const auto& text = handle.get<TextComponent>();
    if (text.textChunks.empty()) {
      emitFrameChunk(frame, text.text);
    }
    return frame;
  }

  void collectSpans(EntityHandle rootHandle, size_t rootDepth, bool rootHidden,
                    LanguageTags rootLanguage) {
    std::vector<CollectFrame> stack;
    if (std::optional<CollectFrame> root =
            prepareCollectFrame(rootHandle, rootDepth, rootHidden, rootLanguage)) {
      stack.push_back(std::move(*root));
    }

    while (!stack.empty()) {
      CollectFrame& frame = stack.back();
      const auto& text = frame.handle.get<TextComponent>();
      if (frame.nextChild != entt::null) {
        const EntityHandle child(registry_, frame.nextChild);
        frame.nextChild = NextChildSplittingText(registry_, frame.nextChild, /*fromParent=*/false);
        const size_t chunkEnd = FirstChunkAfterChild(text, child, frame.chunkBegin);
        emitFrameChunk(frame, JoinTextChunks(text, frame.chunkBegin, chunkEnd));
        frame.chunkBegin = chunkEnd;
        const size_t childDepth = frame.depth + 1;
        const bool childParentHidden = frame.isHidden;
        const LanguageTags childLanguage = frame.language;
        if (std::optional<CollectFrame> childFrame =
                prepareCollectFrame(child, childDepth, childParentHidden, childLanguage)) {
          stack.push_back(std::move(*childFrame));
        }
        continue;
      }

      emitFrameChunk(frame, JoinTextChunks(text, frame.chunkBegin, text.textChunks.size()));
      computed_.ownerSpanRanges[frame.handle.entity()] = {frame.firstSpan, pendingSpans_.size()};
      stack.pop_back();
    }
  }

  void recordOwnerFontSize(EntityHandle handle) {
    const auto* style = handle.try_get<ComputedStyleComponent>();
    if (style && style->properties()) {
      computed_.textLengthOwnerFontSizes.try_emplace(handle.entity(),
                                                     style->properties()->fontSize.get().value());
    }
  }

  /// One element on the path from the text root to the span being materialized.
  struct SpanAncestor {
    Entity entity;
    /// Characters already emitted by visible spans inside this element's subtree.
    size_t charOffset = 0;
  };

  /// Makes \ref spanAncestors_ the path from the text root to \p handle, keeping the character
  /// offsets of the elements both paths share. Spans arrive in document order, so an element that
  /// leaves the path is never entered again and its offset can be dropped.
  void enterSpanAncestors(EntityHandle handle) {
    leafFirstScratch_.clear();
    Entity current = handle.entity();
    while (current != entt::null) {
      leafFirstScratch_.push_back(current);
      if (registry_.any_of<TextRootComponent>(current)) {
        break;
      }
      const auto* tree = registry_.try_get<donner::components::TreeComponent>(current);
      if (!tree) {
        break;
      }
      current = tree->parent();
    }

    const size_t depth = leafFirstScratch_.size();
    size_t shared = 0;
    while (shared < spanAncestors_.size() && shared < depth &&
           spanAncestors_[shared].entity == leafFirstScratch_[depth - 1 - shared]) {
      ++shared;
    }
    spanAncestors_.erase(spanAncestors_.begin() + static_cast<std::ptrdiff_t>(shared),
                         spanAncestors_.end());
    for (size_t i = shared; i < depth; ++i) {
      spanAncestors_.push_back(SpanAncestor{leafFirstScratch_[depth - 1 - i]});
    }
    computed_.positioningListProbes += depth;
  }

  /// Positioning lists authored on \p entity, or null for a `<textPath>`, which has none, and for
  /// `display: contents`, where they have no effect.
  const TextPositioningComponent* authoredPositioning(Entity entity) const {
    return registry_.any_of<TextPathComponent>(entity) || HasDisplayContents(registry_, entity)
               ? nullptr
               : registry_.try_get<TextPositioningComponent>(entity);
  }

  /// Fills one positioning list for the current span. Each character takes its value from the
  /// nearest ancestor whose authored list still has an entry for it. An ancestor's list covers a
  /// prefix of the span, so one pass over the ancestors visits each character once.
  void fillPositionList(LengthListMember member, SmallVector<std::optional<Lengthd>, 1>& values,
                        SmallVector<Entity, 1>& owners) const {
    const size_t charCount = values.size();
    size_t filled = 0;
    for (auto it = spanAncestors_.rbegin(); it != spanAncestors_.rend() && filled < charCount;
         ++it) {
      ++computed_.positioningListProbes;
      const TextPositioningComponent* positioning = authoredPositioning(it->entity);
      if (!positioning) {
        continue;
      }
      const auto& authored = positioning->*member;
      if (it->charOffset >= authored.size()) {
        continue;
      }
      const size_t covered = std::min(charCount, authored.size() - it->charOffset);
      if (covered > filled) {
        computed_.hasAuthoredPositionLists = true;
      }
      for (size_t charIndex = filled; charIndex < covered; ++charIndex) {
        values[charIndex] = authored[it->charOffset + charIndex];
        owners[charIndex] = it->entity;
      }
      filled = std::max(filled, covered);
    }
  }

  void populatePositionLists(size_t charCount, ComputedTextComponent::TextSpan& span) const {
    span.xList.resize(charCount);
    span.yList.resize(charCount);
    span.dxList.resize(charCount);
    span.dyList.resize(charCount);
    span.xListOwners.resize(charCount);
    span.yListOwners.resize(charCount);
    span.dxListOwners.resize(charCount);
    span.dyListOwners.resize(charCount);
    std::fill(span.xListOwners.begin(), span.xListOwners.end(), entt::null);
    std::fill(span.yListOwners.begin(), span.yListOwners.end(), entt::null);
    std::fill(span.dxListOwners.begin(), span.dxListOwners.end(), entt::null);
    std::fill(span.dyListOwners.begin(), span.dyListOwners.end(), entt::null);
    fillPositionList(&TextPositioningComponent::x, span.xList, span.xListOwners);
    fillPositionList(&TextPositioningComponent::y, span.yList, span.yListOwners);
    fillPositionList(&TextPositioningComponent::dx, span.dxList, span.dxListOwners);
    fillPositionList(&TextPositioningComponent::dy, span.dyList, span.dyListOwners);
  }

  /// Resolves rotations from the nearest authored list, indexed across that element's subtree.
  void resolveInheritedRotations(size_t charCount, SmallVector<double, 1>& rotations) const {
    for (auto it = spanAncestors_.rbegin(); it != spanAncestors_.rend(); ++it) {
      const TextPositioningComponent* positioning = authoredPositioning(it->entity);
      if (!positioning || positioning->rotateDegrees.empty()) {
        continue;
      }
      const auto& values = positioning->rotateDegrees;
      const size_t startIndex = std::min(it->charOffset, values.size() - 1);
      const size_t valueCount = std::min(charCount, values.size() - startIndex);
      for (size_t ci = 0; ci < valueCount; ++ci) {
        rotations.push_back(values[startIndex + ci]);
      }
      return;
    }
  }

  void populateRotations(const TextPositioningComponent& positioning, bool applyPositioning,
                         size_t charCount, ComputedTextComponent::TextSpan& span) const {
    if (applyPositioning && !positioning.rotateDegrees.empty()) {
      span.rotateList.assign(positioning.rotateDegrees.begin(), positioning.rotateDegrees.end());
      return;
    }

    resolveInheritedRotations(charCount, span.rotateList);
  }

  void advanceSubtreeOffsets(size_t charCount) {
    for (SpanAncestor& ancestor : spanAncestors_) {
      ancestor.charOffset += charCount;
    }
  }

  void populateTextPath(EntityHandle handle, ComputedTextComponent::TextSpan& span) {
    bool invalidTextPathNesting = false;
    const Entity textPathEntity =
        findApplicableTextPathEntity(registry_, handle.entity(), invalidTextPathNesting);
    if (textPathEntity != entt::null) {
      const auto& textPath = registry_.get<TextPathComponent>(textPathEntity);
      resolveTextPath(registry_, textPathEntity, textPath, span);
      if (!span.pathSpline) {
        // textPath href could not be resolved - mark as failed so glyphs are hidden.
        span.textPathFailed = true;
      } else {
        span.textPathSourceEntity = textPathEntity;
      }
    } else if (invalidTextPathNesting) {
      // Content inside a nested (invalid) textPath - hide glyphs.
      span.textPathFailed = true;
    }
  }

  void appendVisibleSpan(const PendingTextSpan& pending) {
    ComputedTextComponent::TextSpan span;
    span.text = pending.text;
    span.openTypeLanguageTags = pending.languageTags;
    span.whiteSpace = pending.whiteSpace;
    span.preservesSpaces = pending.preserveSpaces;
    span.start = 0;
    span.end = static_cast<std::size_t>(pending.text.size());

    const bool isTextPath = pending.handle.all_of<TextPathComponent>();
    const bool applyPositioning = pending.applyElementPositioning && !isTextPath &&
                                  !HasDisplayContents(registry_, pending.handle.entity());
    const size_t charCount = countCodepoints(pending.text);
    enterSpanAncestors(pending.handle);
    populatePositionLists(charCount, span);
    span.startsNewChunk = !isTextPath && !span.xList.empty() &&
                          (span.xList.front().has_value() || span.yList.front().has_value());

    const auto& positioning = pending.handle.get<TextPositioningComponent>();
    populateRotations(positioning, applyPositioning, charCount, span);
    advanceSubtreeOffsets(charCount);

    span.sourceEntity = pending.handle.entity();
    populateTextPath(pending.handle, span);
    computed_.spans.push_back(std::move(span));
  }

  void appendHiddenSpan(const PendingTextSpan& pending) {
    ComputedTextComponent::TextSpan span;
    span.text = pending.text;
    span.start = 0;
    span.end = static_cast<std::size_t>(pending.text.size());
    span.sourceEntity = pending.handle.entity();
    span.hidden = true;
    computed_.spans.push_back(std::move(span));
  }

  void materializeSpans() {
    for (const PendingTextSpan& pending : pendingSpans_) {
      if (pending.hidden) {
        appendHiddenSpan(pending);
      } else {
        appendVisibleSpan(pending);
      }
    }
  }

  static bool IsFirstLetterWhitespace(char32_t cp) {
    return cp == U' ' || cp == U'\t' || cp == U'\r' || cp == U'\f' || cp == U'\v';
  }

  template <typename Prop>
  static bool IsConcretePropertyOverride(const Prop& prop) {
    return prop.isSpecified() && !prop.inherited && prop.state != PropertyState::Inherit &&
           prop.state != PropertyState::ExplicitUnset;
  }

  ComputedTextComponent::TextSpan::PseudoPropertyMask localConcreteOverrideMask(
      Entity entity) const {
    ComputedTextComponent::TextSpan::PseudoPropertyMask mask;
    const PropertyRegistry* props = nullptr;
    if (const auto* style = registry_.try_get<ComputedStyleComponent>(entity);
        style && style->properties()) {
      props = style->properties();
    } else if (const auto* authored = registry_.try_get<StyleComponent>(entity)) {
      props = &authored->properties();
    }
    if (!props) {
      return mask;
    }
    const auto tuple = props->allProperties();
    PropertyRegistry::forEachProperty<0, PropertyRegistry::numProperties()>([&](auto index) {
      if (IsConcretePropertyOverride(std::get<index.value>(tuple))) {
        mask.set(index.value);
      }
    });
    return mask;
  }

  const ComputedTextComponent::TextSpan::PseudoPropertyMask& descendantOverrideMask(
      Entity spanEntity) const {
    static const ComputedTextComponent::TextSpan::PseudoPropertyMask kEmptyMask;
    if (spanEntity == entt::null || spanEntity == rootHandle_.entity()) {
      return kEmptyMask;
    }
    if (const auto it = descendantOverrideMasks_.find(spanEntity);
        it != descendantOverrideMasks_.end()) {
      return it->second;
    }
    std::vector<Entity> pending;
    ComputedTextComponent::TextSpan::PseudoPropertyMask inheritedMask;
    for (Entity cur = spanEntity; cur != entt::null && cur != rootHandle_.entity();) {
      if (const auto it = descendantOverrideMasks_.find(cur);
          it != descendantOverrideMasks_.end()) {
        inheritedMask = it->second;
        break;
      }
      pending.push_back(cur);
      const auto* tree = registry_.try_get<donner::components::TreeComponent>(cur);
      cur = tree ? tree->parent() : entt::null;
    }
    for (auto it = pending.rbegin(); it != pending.rend(); ++it) {
      inheritedMask |= localConcreteOverrideMask(*it);
      descendantOverrideMasks_.emplace(*it, inheritedMask);
    }
    return descendantOverrideMasks_.at(spanEntity);
  }

  const PropertyRegistry* resolveBasePropertiesForSpan(
      const ComputedTextComponent::TextSpan& span) const {
    if (span.pseudoStyle) {
      return span.pseudoStyle.get();
    }
    const auto* style = registry_.try_get<ComputedStyleComponent>(span.sourceEntity);
    if (!style || !style->properties()) {
      style = rootHandle_.try_get<ComputedStyleComponent>();
    }
    return (style && style->properties()) ? style->properties() : nullptr;
  }

  template <typename PropType>
  static void RecordPseudoPaintOverride(bool& overridesFill, bool& overridesStroke,
                                        const PropertyRegistry& pseudoProps, const PropType& src) {
    if constexpr (std::is_same_v<PropType, decltype(pseudoProps.fill)>) {
      if (&src == &pseudoProps.fill) {
        overridesFill = true;
      } else if (&src == &pseudoProps.stroke) {
        overridesStroke = true;
      }
    }
  }

  static void CommitPseudoSpanMetadata(
      ComputedTextComponent::TextSpan& span, bool isFirstLine,
      const ComputedTextComponent::TextSpan::PseudoPropertyMask& appliedMask, bool overridesFill,
      bool overridesStroke) {
    if (overridesFill) {
      span.pseudoOverridesFill = true;
    }
    if (overridesStroke) {
      span.pseudoOverridesStroke = true;
    }
    if (isFirstLine) {
      span.firstLineOverrideMask |= appliedMask;
    } else {
      span.firstLetterOverrideMask |= appliedMask;
    }
  }

  struct MergedPseudoCacheKey {
    const PropertyRegistry* baseProps = nullptr;
    const PropertyRegistry* pseudoProps = nullptr;
    bool isFirstLine = false;
    ComputedTextComponent::TextSpan::PseudoPropertyMask appliedMask;
    bool operator==(const MergedPseudoCacheKey&) const = default;
  };

  struct MergedPseudoCacheKeyHash {
    std::size_t operator()(const MergedPseudoCacheKey& key) const {
      std::size_t h = std::hash<const PropertyRegistry*>()(key.baseProps);
      const auto combine = [&h](std::size_t v) { h ^= v + 0x9e3779b9u + (h << 6) + (h >> 2); };
      combine(std::hash<const PropertyRegistry*>()(key.pseudoProps));
      combine(std::hash<bool>()(key.isFirstLine));
      combine(std::hash<ComputedTextComponent::TextSpan::PseudoPropertyMask>()(key.appliedMask));
      return h;
    }
  };

  std::shared_ptr<const PropertyRegistry> allocateMergedPseudoStyle(
      PropertyRegistry&& merged) const {
    const std::size_t bytes = sizeof(PropertyRegistry) + merged.complexPropertyBytes();
    const std::shared_ptr<RetainedStyleBytes> account = retainedStyleBytes_;
    if (account && !account->reserve(bytes)) {
      pseudoStyleBudgetRejected_ = true;
      return nullptr;
    }
    auto* heapProps = new PropertyRegistry(std::move(merged));
    auto deleter = [account, bytes](const PropertyRegistry* ptr) {
      delete ptr;
      if (account) {
        account->release(bytes);
      }
    };
    return std::shared_ptr<const PropertyRegistry>(heapProps, std::move(deleter));
  }

  std::shared_ptr<const PropertyRegistry> findCachedPseudoStyle(
      const MergedPseudoCacheKey& key) const {
    const auto it = pseudoStyleCache_.find(key);
    return it != pseudoStyleCache_.end() ? it->second : nullptr;
  }

  const ComputedTextComponent::TextSpan::PseudoPropertyMask* firstLineDescendantMask(
      Entity spanEntity, bool isFirstLine) const {
    if (!isFirstLine || spanEntity == entt::null || spanEntity == rootHandle_.entity()) {
      return nullptr;
    }
    return &descendantOverrideMask(spanEntity);
  }

  std::shared_ptr<const PropertyRegistry> mergeSpanPseudoStyle(
      ComputedTextComponent::TextSpan& span, const PropertyRegistry& pseudoProps,
      bool isFirstLine) const {
    if (pseudoStyleBudgetRejected_) {
      return nullptr;
    }
    const PropertyRegistry* baseProps = resolveBasePropertiesForSpan(span);
    if (!baseProps) {
      return nullptr;
    }

    ComputedTextComponent::TextSpan::PseudoPropertyMask appliedMask;
    bool overridesFill = false;
    bool overridesStroke = false;
    const auto srcTuple = pseudoProps.allProperties();
    const ComputedTextComponent::TextSpan::PseudoPropertyMask* descendantMask =
        firstLineDescendantMask(span.sourceEntity, isFirstLine);
    PropertyRegistry::forEachProperty<0, PropertyRegistry::numProperties()>([&](auto index) {
      const auto& src = std::get<index.value>(srcTuple);
      if (!src.isSpecified()) {
        return;
      }
      using PropType = std::decay_t<decltype(src)>;
      if (descendantMask != nullptr) {
        if constexpr (PropType::kCascadeMode == PropertyCascade::None) {
          return;
        } else if (descendantMask->test(index.value)) {
          return;
        }
      }
      RecordPseudoPaintOverride(overridesFill, overridesStroke, pseudoProps, src);
      appliedMask.set(index.value);
    });

    const MergedPseudoCacheKey cacheKey{baseProps, &pseudoProps, isFirstLine, appliedMask};
    std::shared_ptr<const PropertyRegistry> result = findCachedPseudoStyle(cacheKey);
    if (!result) {
      PropertyRegistry merged = *baseProps;
      auto dstTuple = merged.allPropertiesMutable();
      PropertyRegistry::forEachProperty<0, PropertyRegistry::numProperties()>([&](auto index) {
        if (appliedMask.test(index.value)) {
          std::get<index.value>(dstTuple) = std::get<index.value>(srcTuple);
        }
      });
      result = allocateMergedPseudoStyle(std::move(merged));
      if (!result) {
        return nullptr;
      }
      pseudoStyleCache_.emplace(cacheKey, result);
    }

    CommitPseudoSpanMetadata(span, isFirstLine, appliedMask, overridesFill, overridesStroke);
    return result;
  }

  void splitSpanAtByte(std::size_t spanIndex, std::size_t splitByte) {
    ComputedTextComponent::TextSpan& original = computed_.spans[spanIndex];
    const RcString savedText = original.text;
    const std::string_view fullText(savedText);
    if (splitByte == 0 || splitByte >= fullText.size()) {
      return;
    }

    const std::size_t splitCodepoints = countCodepoints(fullText.substr(0, splitByte));
    ComputedTextComponent::TextSpan right = original;

    original.text = RcString(fullText.substr(0, splitByte));
    original.start = 0;
    original.end = original.text.size();

    right.text = RcString(fullText.substr(splitByte));
    right.start = 0;
    right.end = right.text.size();

    auto sliceVec = [splitCodepoints](auto& leftVec, auto& rightVec) {
      const std::size_t cut = std::min(splitCodepoints, leftVec.size());
      rightVec.assign(leftVec.begin() + static_cast<std::ptrdiff_t>(cut), leftVec.end());
      leftVec.resize(cut);
    };
    sliceVec(original.xList, right.xList);
    sliceVec(original.yList, right.yList);
    sliceVec(original.dxList, right.dxList);
    sliceVec(original.dyList, right.dyList);
    sliceVec(original.xListOwners, right.xListOwners);
    sliceVec(original.yListOwners, right.yListOwners);
    sliceVec(original.dxListOwners, right.dxListOwners);
    sliceVec(original.dyListOwners, right.dyListOwners);

    if (!original.rotateList.empty()) {
      if (splitCodepoints < original.rotateList.size()) {
        right.rotateList.assign(
            original.rotateList.begin() + static_cast<std::ptrdiff_t>(splitCodepoints),
            original.rotateList.end());
        original.rotateList.resize(splitCodepoints);
      } else {
        right.rotateList.clear();
        right.rotateList.push_back(original.rotateList.back());
      }
    }

    const bool isTextPath = registry_.all_of<TextPathComponent>(original.sourceEntity);
    right.startsNewChunk = !isTextPath && !right.xList.empty() &&
                           (right.xList.front().has_value() || right.yList.front().has_value());

    computed_.spans.insert(computed_.spans.begin() + static_cast<std::ptrdiff_t>(spanIndex + 1),
                           std::move(right));
    for (auto& [owner, range] : computed_.ownerSpanRanges) {
      (void)owner;
      if (range.begin > spanIndex) {
        ++range.begin;
      }
      if (range.end > spanIndex) {
        ++range.end;
      }
    }
  }

  /// The box of the text element on the first line, or null if its style exceeds the budget.
  std::shared_ptr<const ComputedTextComponent::TextSpan> buildFirstLineRootBox(
      const PropertyRegistry& firstLineProps) const {
    auto rootBox = std::make_shared<ComputedTextComponent::TextSpan>();
    rootBox->sourceEntity = rootHandle_.entity();
    applyPseudoStyleToSpan(*rootBox, firstLineProps, /*isFirstLine=*/true);
    return rootBox->pseudoStyle ? rootBox : nullptr;
  }

  static ComputedTextComponent::TextSpan::PseudoDecorationStyle firstLineDecorationStyle(
      const ComputedTextComponent::TextSpan* rootBox, const PropertyRegistry& firstLineProps) {
    if (!rootBox || !firstLineProps.textDecoration.isSpecified() ||
        firstLineProps.textDecoration.get().value() == TextDecoration::None) {
      return {};
    }
    return {rootBox->pseudoStyle, rootBox->firstLineOverrideMask, rootBox->pseudoOverridesFill,
            rootBox->pseudoOverridesStroke};
  }

  void applyPseudoStyleToSpan(ComputedTextComponent::TextSpan& span,
                              const PropertyRegistry& pseudoProps, bool isFirstLine) const {
    auto merged = mergeSpanPseudoStyle(span, pseudoProps, isFirstLine);
    if (!merged) {
      return;
    }
    span.pseudoStyle = std::move(merged);
    if (isFirstLine) {
      span.hasFirstLinePseudoStyle = true;
    } else {
      span.hasFirstLetterPseudoStyle = true;
    }
    if (pseudoProps.opacity.isSpecified()) {
      const double pseudoAlpha = pseudoProps.opacity.get().value();
      span.pseudoOpacity = span.pseudoOpacity ? (*span.pseudoOpacity * pseudoAlpha) : pseudoAlpha;
    }
    if (!isFirstLine && pseudoProps.textDecoration.isSpecified() &&
        pseudoProps.textDecoration.get().value() != TextDecoration::None) {
      span.firstLetterDecorationStyle = {span.pseudoStyle, span.firstLetterOverrideMask,
                                         span.pseudoOverridesFill, span.pseudoOverridesStroke};
    }
  }

  static bool isSpanRendered(const ComputedTextComponent::TextSpan& span) {
    return !span.hidden && !span.textPathFailed;
  }

  void applyFirstLinePseudoStyle(const PropertyRegistry& firstLineProps) {
    computed_.firstLineRootBox = buildFirstLineRootBox(firstLineProps);
    const auto firstLineDecoration =
        firstLineDecorationStyle(computed_.firstLineRootBox.get(), firstLineProps);
    for (std::size_t i = 0; i < computed_.spans.size(); ++i) {
      if (pseudoStyleBudgetRejected_) {
        return;
      }
      if (!isSpanRendered(computed_.spans[i])) {
        continue;
      }
      // SPEC: SVG 2 section 11.8: text on a path is like a single line of pre-formatted text, so a
      // forced break in it does not end the first line.
      const std::size_t newlinePos =
          computed_.spans[i].pathSpline
              ? std::string_view::npos
              : std::string_view(computed_.spans[i].text).find_first_of("\n\v\f");
      if (newlinePos != std::string_view::npos) {
        if (newlinePos > 0) {
          splitSpanAtByte(i, newlinePos);
          applyPseudoStyleToSpan(computed_.spans[i], firstLineProps, /*isFirstLine=*/true);
          if (!pseudoStyleBudgetRejected_) {
            computed_.spans[i].firstLineDecorationStyle = firstLineDecoration;
          }
        }
        return;
      }
      applyPseudoStyleToSpan(computed_.spans[i], firstLineProps, /*isFirstLine=*/true);
      if (!pseudoStyleBudgetRejected_) {
        computed_.spans[i].firstLineDecorationStyle = firstLineDecoration;
      }
    }
  }

  struct FirstLetterScanState {
    struct CharPos {
      std::size_t spanIndex = 0;
      std::size_t byteOffset = 0;
    };

    enum class StepResult : uint8_t { Continue, Done, Abort };

    bool foundStart = false;
    bool foundLetter = false;
    bool inLeadingPunctuation = false;
    CharPos startPos{};
    CharPos endPos{};
    GraphemeBreaker graphemeBreaker;

    StepResult stepBeforeLetter(char32_t cp, std::size_t spanIndex, std::size_t offset,
                                std::size_t step) {
      if (IsFirstLetterWhitespace(cp)) {
        return foundStart ? StepResult::Abort : StepResult::Continue;
      }
      if (!foundStart) {
        foundStart = true;
        startPos = {spanIndex, offset};
      }
      const bool breaks = graphemeBreaker.breakBefore(cp);
      if (inLeadingPunctuation && !breaks) {
        return StepResult::Continue;
      }
      if (IsFirstLetterPunctuation(cp)) {
        inLeadingPunctuation = true;
        return StepResult::Continue;
      }
      inLeadingPunctuation = false;
      foundLetter = true;
      endPos = {spanIndex, offset + step};
      return StepResult::Continue;
    }

    StepResult stepAfterLetter(char32_t cp, std::size_t spanIndex, std::size_t offset,
                               std::size_t step) {
      if (!graphemeBreaker.breakBefore(cp)) {
        endPos = {spanIndex, offset + step};
        return StepResult::Continue;
      }
      if (IsFirstLetterPunctuation(cp)) {
        endPos = {spanIndex, offset + step};
        return StepResult::Continue;
      }
      return StepResult::Done;
    }

    StepResult step(char32_t cp, std::size_t spanIndex, std::size_t offset, std::size_t step) {
      if (ForcesLineBreak(cp, WhiteSpace::Pre)) {
        return StepResult::Done;
      }
      if (IsBidiControlCodepoint(cp)) {
        return StepResult::Continue;
      }
      return foundLetter ? stepAfterLetter(cp, spanIndex, offset, step)
                         : stepBeforeLetter(cp, spanIndex, offset, step);
    }
  };

  FirstLetterScanState::StepResult scanSpanForFirstLetter(std::size_t spanIndex,
                                                          FirstLetterScanState& scan) const {
    const std::string_view text(computed_.spans[spanIndex].text);
    for (std::size_t offset = 0; offset < text.size();) {
      const auto [cp, len] = Utf8::NextCodepoint(text.substr(offset));
      const std::size_t step = static_cast<std::size_t>(len);
      const auto status = scan.step(cp, spanIndex, offset, step);
      if (status != FirstLetterScanState::StepResult::Continue) {
        return status;
      }
      offset += step;
    }
    return FirstLetterScanState::StepResult::Continue;
  }

  void applyFirstLetterPseudoStyle(const PropertyRegistry& firstLetterProps) {
    FirstLetterScanState scan;
    for (std::size_t i = 0; i < computed_.spans.size(); ++i) {
      if (!isSpanRendered(computed_.spans[i])) {
        continue;
      }
      const auto status = scanSpanForFirstLetter(i, scan);
      if (status == FirstLetterScanState::StepResult::Abort) {
        return;
      }
      if (status == FirstLetterScanState::StepResult::Done) {
        break;
      }
    }

    if (!scan.foundLetter) {
      return;
    }

    // Split the end first so startPos indices remain valid.
    if (scan.endPos.byteOffset < computed_.spans[scan.endPos.spanIndex].text.size()) {
      splitSpanAtByte(scan.endPos.spanIndex, scan.endPos.byteOffset);
    }
    std::size_t firstSpan = scan.startPos.spanIndex;
    std::size_t lastSpan = scan.endPos.spanIndex;
    if (scan.startPos.byteOffset > 0) {
      splitSpanAtByte(scan.startPos.spanIndex, scan.startPos.byteOffset);
      ++firstSpan;
      ++lastSpan;
    }

    for (std::size_t i = firstSpan; i <= lastSpan; ++i) {
      if (isSpanRendered(computed_.spans[i])) {
        applyPseudoStyleToSpan(computed_.spans[i], firstLetterProps, /*isFirstLine=*/false);
      }
    }
  }

  void applyTextPseudoElementStyles() {
    computed_.needsWrappedFirstLineTrim = false;
    const auto* pseudoStyles = rootHandle_.try_get<ComputedTextPseudoStylesComponent>();
    if (!pseudoStyles) {
      return;
    }
    retainedStyleBytes_ = pseudoStyles->retainedStyleBytes;
    if (pseudoStyles->firstLine) {
      applyFirstLinePseudoStyle(*pseudoStyles->firstLine);
      computed_.needsWrappedFirstLineTrim = true;
    }
    if (pseudoStyles->firstLetter && !pseudoStyleBudgetRejected_) {
      applyFirstLetterPseudoStyle(*pseudoStyles->firstLetter);
    }
  }

  Registry& registry_;
  EntityHandle rootHandle_;
  ComputedTextComponent& computed_;
  std::vector<SpanAncestor> spanAncestors_;  //!< Text root first, current span's element last.
  std::vector<Entity> leafFirstScratch_;     //!< Reused by \ref enterSpanAncestors.
  std::vector<PendingTextSpan> pendingSpans_;
  std::vector<RcString> userLanguages_;
  std::vector<RcString> supportedExtensions_;
  std::shared_ptr<RetainedStyleBytes> retainedStyleBytes_;
  mutable bool pseudoStyleBudgetRejected_ = false;
  mutable std::unordered_map<Entity, ComputedTextComponent::TextSpan::PseudoPropertyMask>
      descendantOverrideMasks_;
  mutable std::unordered_map<MergedPseudoCacheKey, std::shared_ptr<const PropertyRegistry>,
                             MergedPseudoCacheKeyHash>
      pseudoStyleCache_;
};

}  // namespace

void TextSystem::instantiateAllComputedComponents(Registry& registry,
                                                  ParseWarningSink& warningSink) {
  auto view = registry.view<TextRootComponent, TextComponent, TextPositioningComponent>();
  for (auto entity : view) {
    instantiateComputedComponent(EntityHandle(registry, entity), warningSink);
  }
}

void TextSystem::instantiateComputedComponent(EntityHandle rootHandle,
                                              ParseWarningSink& warningSink) {
  Registry& registry = *rootHandle.registry();
  UTILS_RELEASE_ASSERT(
      (rootHandle.all_of<TextRootComponent, TextComponent, TextPositioningComponent>()));

  auto& computed = registry.get_or_emplace<ComputedTextComponent>(rootHandle.entity());
  ComputedTextBuilder(rootHandle, computed).build();
}

}  // namespace donner::svg::components
