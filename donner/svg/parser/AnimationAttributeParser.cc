#include "donner/svg/parser/AnimationAttributeParser.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <string>
#include <vector>

#include "donner/base/StringUtils.h"
#include "donner/base/parser/NumberParser.h"
#include "donner/base/xml/components/AttributesComponent.h"
#include "donner/base/xml/components/XMLNamespaceContext.h"
#include "donner/svg/components/animation/AnimateMotionComponent.h"
#include "donner/svg/components/animation/AnimateTransformComponent.h"
#include "donner/svg/components/animation/AnimateValueComponent.h"
#include "donner/svg/components/animation/AnimationResourceBudget.h"
#include "donner/svg/components/animation/AnimationTimingComponent.h"
#include "donner/svg/components/animation/SetAnimationComponent.h"
#include "donner/svg/parser/ClockValueParser.h"
#include "donner/svg/parser/ListParser.h"

namespace donner::svg::parser {
namespace {
using xml::XMLQualifiedNameRef;

std::optional<double> ParseNumberNoSuffix(std::string_view value) {
  const auto parsed = donner::parser::NumberParser::Parse(value);
  if (parsed.hasError() || parsed.result().consumedChars != value.size() ||
      !std::isfinite(parsed.result().number)) {
    return std::nullopt;
  }
  return parsed.result().number;
}

struct AnimationParseContext {
  std::optional<ParseDiagnostic> diagnostic;
};

template <typename Href>
bool ParseAnimationHref(EntityHandle handle, Href& href, const XMLQualifiedNameRef& name,
                        std::string_view value) {
  if (name == XMLQualifiedNameRef("href")) {
    href = std::string(value);
    return true;
  }
  if (!xml::components::IsXLinkAttribute(*handle.registry(), handle.entity(), name, "href")) {
    return false;
  }
  const auto* attributes = handle.try_get<donner::components::AttributesComponent>();
  if (!attributes || !attributes->hasAttribute("href")) {
    href = std::string(value);
  }
  return true;
}

/// What \ref parseSemicolonList does with an empty item that is not the last one.
enum class EmptyItems {
  Skip,  ///< Leave it out of the result.
  Keep,  ///< Add it to the result as an empty string.
};

/// Parse a semicolon-separated list of values, trimming whitespace. The last item is left out if it
/// is empty, so the list can end with a semicolon.
ParseResult<std::vector<std::string>> parseSemicolonList(std::string_view str,
                                                         EmptyItems emptyItems) {
  std::vector<std::string> result;
  size_t consumed = 0;
  while (!str.empty()) {
    const auto pos = str.find(';');
    const bool isLast = pos == std::string_view::npos;
    const std::string_view item = StringUtils::TrimWhitespace(str.substr(0, pos));
    if (!item.empty() || (!isLast && emptyItems == EmptyItems::Keep)) {
      if (result.size() >= ListParser::kMaximumItems) {
        return ParseDiagnostic::Error("Animation list item limit exceeded",
                                      FileOffset::Offset(consumed));
      }
      result.emplace_back(item);
    }
    if (isLast) {
      break;
    }
    str.remove_prefix(pos + 1);
    consumed += pos + 1;
  }
  return result;
}

bool SkipAsciiWhitespace(std::string_view& view) {
  bool skipped = false;
  while (!view.empty() && StringUtils::IsAsciiWhitespace(view.front())) {
    view.remove_prefix(1);
    skipped = true;
  }
  return skipped;
}

/// Skip one separator (whitespace, a single comma, or both) between numbers in a group.
bool SkipNumberSeparator(std::string_view& view) {
  const bool skippedWhitespace = SkipAsciiWhitespace(view);
  bool skippedComma = false;
  if (!view.empty() && view.front() == ',') {
    view.remove_prefix(1);
    skippedComma = true;
    SkipAsciiWhitespace(view);
  }
  return skippedWhitespace || skippedComma;
}

/// Parse \p expectedCount numbers from one trimmed semicolon-list item and append them to
/// \p result.
std::optional<ParseDiagnostic> AppendDoubles(std::string_view item, size_t itemOffset,
                                             size_t expectedCount, std::vector<double>& result) {
  if (item.empty()) {
    return ParseDiagnostic::Error("Wrong number count in animation list item",
                                  FileOffset::Offset(itemOffset));
  }

  std::string_view remaining = item;
  for (size_t index = 0; index < expectedCount; ++index) {
    if (index > 0 && !SkipNumberSeparator(remaining)) {
      return ParseDiagnostic::Error(
          remaining.empty() ? "Wrong number count in animation list item"
                            : "Invalid animation numeric list",
          FileOffset::Offset(itemOffset + item.size() - remaining.size()));
    }
    if (remaining.empty()) {
      return ParseDiagnostic::Error("Invalid animation numeric list",
                                    FileOffset::Offset(itemOffset + item.size()));
    }

    const size_t numberOffset = itemOffset + item.size() - remaining.size();
    const auto maybeNumber = donner::parser::NumberParser::Parse(remaining);
    if (maybeNumber.hasError()) {
      return ParseDiagnostic::Error("Invalid animation numeric list",
                                    FileOffset::Offset(numberOffset));
    }
    if (result.size() >= ListParser::kMaximumItems) {
      return ParseDiagnostic::Error("Animation numeric list item limit exceeded",
                                    FileOffset::Offset(numberOffset));
    }
    result.push_back(maybeNumber.result().number);
    remaining.remove_prefix(maybeNumber.result().consumedChars);
  }

  if (!remaining.empty()) {
    return ParseDiagnostic::Error("Invalid animation numeric list",
                                  FileOffset::Offset(itemOffset + item.size() - remaining.size()));
  }
  return std::nullopt;
}

/// Parse a semicolon-separated list of doubles, with \p numbersPerItem numbers in each group.
ParseResult<std::vector<double>> parseDoubleList(std::string_view str, size_t numbersPerItem) {
  auto itemResult = parseSemicolonList(str, EmptyItems::Keep);
  if (itemResult.hasError()) {
    return std::move(itemResult.error());
  }

  std::vector<double> result;
  size_t searchOffset = 0;
  for (const std::string& item : itemResult.result()) {
    size_t itemOffset = str.find(item, searchOffset);
    if (itemOffset == std::string_view::npos) {
      itemOffset = searchOffset;
    }
    searchOffset = std::min(str.size(), itemOffset + item.size());
    if (auto error = AppendDoubles(item, itemOffset, numbersPerItem, result)) {
      return std::move(*error);
    }
  }
  return result;
}

void ParseCalculationMode(components::AnimationInterpolation& options, std::string_view value) {
  if (value == "linear") {
    options.calcMode = components::CalcMode::Linear;
  } else if (value == "discrete") {
    options.calcMode = components::CalcMode::Discrete;
  } else if (value == "paced") {
    options.calcMode = components::CalcMode::Paced;
  } else if (value == "spline") {
    options.calcMode = components::CalcMode::Spline;
  } else {
    options.valid = false;
  }
}

void ParseInterpolationList(AnimationParseContext& context,
                            components::AnimationInterpolation& options,
                            const XMLQualifiedNameRef& name, std::string_view value) {
  constexpr size_t kNumbersPerKeyTime = 1;
  constexpr size_t kNumbersPerSpline = 4;
  const bool isKeyTimes = name == XMLQualifiedNameRef("keyTimes");
  auto result = parseDoubleList(value, isKeyTimes ? kNumbersPerKeyTime : kNumbersPerSpline);
  auto& destination = isKeyTimes ? options.keyTimes : options.keySplines;
  if (result.hasResult() && !result.result().empty()) {
    destination = std::move(result.result());
  } else {
    destination.clear();
    (isKeyTimes ? options.valid : options.keySplinesValid) = false;
    if (result.hasError()) {
      context.diagnostic = std::move(result.error());
    }
  }
}

void ParseAnimationComposition(components::AnimationInterpolation& options,
                               const XMLQualifiedNameRef& name, std::string_view value) {
  bool& destination =
      name == XMLQualifiedNameRef("additive") ? options.additive : options.accumulate;
  destination = value == "sum";
  const auto defaultValue = name == XMLQualifiedNameRef("additive") ? "replace" : "none";
  options.valid &= destination || value == defaultValue;
}

/// Parse attributes shared by value, transform, and motion interpolation.
bool ParseAnimationInterpolation(AnimationParseContext& context,
                                 components::AnimationInterpolation& options,
                                 const XMLQualifiedNameRef& name, std::string_view value) {
  if (name == XMLQualifiedNameRef("calcMode")) {
    ParseCalculationMode(options, value);
  } else if (name == XMLQualifiedNameRef("keyTimes") || name == XMLQualifiedNameRef("keySplines")) {
    ParseInterpolationList(context, options, name, value);
  } else if (name == XMLQualifiedNameRef("additive") || name == XMLQualifiedNameRef("accumulate")) {
    ParseAnimationComposition(options, name, value);
  } else {
    return false;
  }
  return true;
}

ParseResult<std::optional<components::ClockValue>> ParseEarliestOffset(std::string_view listValue) {
  std::optional<components::ClockValue> bestOffset;
  auto itemResult = parseSemicolonList(listValue, EmptyItems::Skip);
  if (itemResult.hasError()) {
    return std::move(itemResult.error());
  }
  for (const std::string& item : itemResult.result()) {
    if (item == "indefinite") {
      continue;
    }
    auto result = ClockValueParser::Parse(item);
    if (result.hasResult()) {
      if (!bestOffset.has_value() || result.result().seconds() < bestOffset->seconds()) {
        bestOffset = result.result();
      }
    }
  }
  return bestOffset;
}

void ParseTimingOffset(AnimationParseContext& context, std::optional<std::string>& rawValue,
                       std::optional<components::ClockValue>& destination, std::string_view value) {
  rawValue = std::string(value);
  auto offset = ParseEarliestOffset(value);
  destination.reset();
  if (offset.hasResult()) {
    destination = std::move(offset.result());
  } else {
    context.diagnostic = std::move(offset.error());
  }
}

bool ParseTimingDuration(components::AnimationTimingComponent& timing,
                         const XMLQualifiedNameRef& name, std::string_view value) {
  std::optional<components::ClockValue>* destination;
  if (name == XMLQualifiedNameRef("dur")) {
    destination = &timing.dur;
  } else if (name == XMLQualifiedNameRef("repeatDur")) {
    destination = &timing.repeatDur;
  } else if (name == XMLQualifiedNameRef("min")) {
    destination = &timing.min;
  } else if (name == XMLQualifiedNameRef("max")) {
    destination = &timing.max;
  } else {
    return false;
  }
  auto result = ClockValueParser::Parse(value);
  // WORKAROUND: The specifications do not say what a `repeatDur` of zero means. Chrome ignores it,
  // and so does this parser. See SVGAnimationElementTests.DurationAttributesNotAboveZeroAreIgnored;
  // remove this rule for `repeatDur` when a specification defines it.
  const bool mustBePositive = name != XMLQualifiedNameRef("min");
  if (result.hasResult() && (!mustBePositive || result.result().seconds() > 0)) {
    *destination = result.result();
  }
  return true;
}

void ParseRepeatCount(components::AnimationTimingComponent& timing, std::string_view value) {
  if (value == "indefinite") {
    timing.repeatCount = std::numeric_limits<double>::infinity();
  } else if (auto maybeNumber = ParseNumberNoSuffix(value); maybeNumber && *maybeNumber > 0) {
    timing.repeatCount = maybeNumber;
  }
}

void ParseRestartMode(components::AnimationTimingComponent& timing, std::string_view value) {
  if (value == "whenNotActive") {
    timing.restart = components::AnimationRestart::WhenNotActive;
  } else if (value == "never") {
    timing.restart = components::AnimationRestart::Never;
  } else {
    timing.restart = components::AnimationRestart::Always;
  }
}

/// Retain complete timing lists for interval resolution; earliest offsets support inspection.
void parseAnimationTimingAttribute(AnimationParseContext& context,
                                   components::AnimationTimingComponent& timing,
                                   const XMLQualifiedNameRef& name, std::string_view value) {
  if (ParseTimingDuration(timing, name, value)) {
    return;
  }
  if (name == XMLQualifiedNameRef("begin")) {
    ParseTimingOffset(context, timing.beginValue, timing.beginOffset, value);
  } else if (name == XMLQualifiedNameRef("end")) {
    ParseTimingOffset(context, timing.endValue, timing.endOffset, value);
  } else if (name == XMLQualifiedNameRef("fill")) {
    timing.fill =
        value == "freeze" ? components::AnimationFill::Freeze : components::AnimationFill::Remove;
  } else if (name == XMLQualifiedNameRef("repeatCount")) {
    ParseRepeatCount(timing, value);
  } else if (name == XMLQualifiedNameRef("restart")) {
    ParseRestartMode(timing, value);
  }
}

/// Returns true if the given name is one of the shared SMIL timing attributes.
bool IsAnimationTimingAttribute(const XMLQualifiedNameRef& name) {
  return name == XMLQualifiedNameRef("begin") || name == XMLQualifiedNameRef("dur") ||
         name == XMLQualifiedNameRef("end") || name == XMLQualifiedNameRef("fill") ||
         name == XMLQualifiedNameRef("repeatCount") || name == XMLQualifiedNameRef("repeatDur") ||
         name == XMLQualifiedNameRef("restart") || name == XMLQualifiedNameRef("min") ||
         name == XMLQualifiedNameRef("max");
}

template <typename Component>
bool ParseAnimationValues(EntityHandle handle, AnimationParseContext& context, Component& component,
                          const XMLQualifiedNameRef& name, std::string_view value) {
  if (name == XMLQualifiedNameRef("from")) {
    component.from = std::string(value);
  } else if (name == XMLQualifiedNameRef("to")) {
    component.to = std::string(value);
  } else if (name == XMLQualifiedNameRef("by")) {
    component.by = std::string(value);
  } else if (ParseAnimationHref(handle, component.href, name, value)) {
    return true;
  } else if (name == XMLQualifiedNameRef("values")) {
    auto parsed = parseSemicolonList(value, EmptyItems::Keep);
    if (parsed.hasResult()) {
      component.values = std::move(parsed.result());
    } else {
      component.values.clear();
      component.valid = false;
      context.diagnostic = std::move(parsed.error());
    }
  } else {
    return ParseAnimationInterpolation(context, component, name, value);
  }
  return true;
}

bool ParseTransformType(components::AnimateTransformComponent& component, std::string_view value) {
  using Type = components::TransformAnimationType;
  if (value == "translate") {
    component.type = Type::Translate;
  } else if (value == "scale") {
    component.type = Type::Scale;
  } else if (value == "rotate") {
    component.type = Type::Rotate;
  } else if (value == "skewX") {
    component.type = Type::SkewX;
  } else if (value == "skewY") {
    component.type = Type::SkewY;
  } else {
    component.valid = false;
  }
  return true;
}

bool ParseMotionAttribute(EntityHandle handle, AnimationParseContext& context,
                          components::AnimateMotionComponent& motion,
                          const XMLQualifiedNameRef& name, std::string_view value) {
  if (name == XMLQualifiedNameRef("path")) {
    motion.path = std::string(value);
  } else if (name == XMLQualifiedNameRef("rotate")) {
    motion.rotate = std::string(value);
  } else if (name == XMLQualifiedNameRef("keyPoints")) {
    constexpr size_t kNumbersPerKeyPoint = 1;
    auto parsed = parseDoubleList(value, kNumbersPerKeyPoint);
    if (parsed.hasResult() && !parsed.result().empty()) {
      motion.keyPoints = std::move(parsed.result());
    } else {
      motion.valid = false;
      if (parsed.hasError()) {
        context.diagnostic = std::move(parsed.error());
      }
    }
  } else {
    return ParseAnimationValues(handle, context, motion, name, value);
  }
  return true;
}

std::optional<RcString> ResolveNamespacePrefix(const Registry& registry, Entity entity,
                                               const xml::components::XMLNamespaceContext* nsCtx,
                                               std::string_view prefix) {
  if (prefix.empty() || nsCtx == nullptr) {
    return std::nullopt;
  }
  return nsCtx->getNamespaceUri(registry, entity, RcString(prefix));
}

/// The part of \p name before its first colon, or an empty string if it has no colon.
std::string_view QualifiedNamePrefix(std::string_view name) {
  const std::size_t colon = name.find(':');
  return colon == std::string_view::npos ? std::string_view() : name.substr(0, colon);
}

/// Resolve the prefix in the `attributeName` of the animation \p handle.
/// @return `xlink:href` for `href` in the XLink namespace with any prefix, and \p value for other
///   names. Empty if \p value is `xlink:href` with a prefix of another namespace.
std::string ResolveAnimatedAttributeName(EntityHandle handle, std::string_view value) {
  constexpr std::string_view kCanonicalXLinkHref = "xlink:href";
  const std::string_view prefix = QualifiedNamePrefix(value);
  if (prefix.empty()) {
    return std::string(value);
  }
  const Registry& registry = *handle.registry();
  const XMLQualifiedNameRef name(prefix, value.substr(prefix.size() + 1));
  if (xml::components::IsXLinkAttribute(registry, handle.entity(), name, "href")) {
    return std::string(kCanonicalXLinkHref);
  }
  const auto* nsCtx = registry.ctx().find<xml::components::XMLNamespaceContext>();
  const bool isForeign =
      value == kCanonicalXLinkHref &&
      ResolveNamespacePrefix(registry, handle.entity(), nsCtx, prefix).has_value();
  return isForeign ? std::string() : std::string(value);
}

bool ParseSpecificAnimationAttribute(EntityHandle handle, AnimationParseContext& context,
                                     const XMLQualifiedNameRef& name, std::string_view value) {
  if (auto* component = handle.try_get<components::AnimateValueComponent>()) {
    if (name == XMLQualifiedNameRef("attributeName")) {
      component->attributeName = ResolveAnimatedAttributeName(handle, value);
      return true;
    }
    return ParseAnimationValues(handle, context, *component, name, value);
  }
  if (auto* component = handle.try_get<components::AnimateTransformComponent>()) {
    if (name == XMLQualifiedNameRef("attributeName")) {
      component->attributeName = std::string(value);
      return true;
    }
    return name == XMLQualifiedNameRef("type")
               ? ParseTransformType(*component, value)
               : ParseAnimationValues(handle, context, *component, name, value);
  }
  if (auto* component = handle.try_get<components::AnimateMotionComponent>()) {
    return ParseMotionAttribute(handle, context, *component, name, value);
  }
  if (auto* component = handle.try_get<components::SetAnimationComponent>()) {
    if (name == XMLQualifiedNameRef("attributeName")) {
      component->attributeName = ResolveAnimatedAttributeName(handle, value);
    } else if (name == XMLQualifiedNameRef("to")) {
      component->to = std::string(value);
    } else if (ParseAnimationHref(handle, component->href, name, value)) {
      return true;
    } else {
      return false;
    }
    return true;
  }
  if (auto* component = handle.try_get<components::MPathComponent>()) {
    if (!ParseAnimationHref(handle, component->href, name, value)) {
      return false;
    }
    return true;
  }
  return false;
}

/// Make an `<animate>` invalid if its `values` list has an empty item that is not a value of the
/// target attribute. The other animation elements check this when they parse their values.
void RejectEmptyAnimationValues(EntityHandle handle) {
  auto* animate = handle.try_get<components::AnimateValueComponent>();
  if (animate && !components::AcceptsEmptyAnimationValue(animate->attributeName) &&
      std::ranges::any_of(animate->values,
                          [](const std::string& value) { return value.empty(); })) {
    animate->valid = false;
  }
}

/// Make an animation invalid if its `keySplines` are malformed and its `calcMode` uses them.
template <typename Component>
void RejectMalformedKeySplines(EntityHandle handle) {
  auto* component = handle.try_get<Component>();
  if (component && component->calcMode == components::CalcMode::Spline) {
    component->valid &= component->keySplinesValid;
  }
}

/// Check the rules that depend on more than one attribute.
void ValidateAnimationElement(EntityHandle handle) {
  RejectEmptyAnimationValues(handle);
  RejectMalformedKeySplines<components::AnimateValueComponent>(handle);
  RejectMalformedKeySplines<components::AnimateTransformComponent>(handle);
  RejectMalformedKeySplines<components::AnimateMotionComponent>(handle);
}

struct AnimationAttributeRevision {
  uint64_t hash = 0;
  bool initialized = false;
};

template <typename Component>
void ResetAnimationComponent(EntityHandle handle) {
  if (auto* component = handle.try_get<Component>()) {
    *component = Component{};
  }
}

}  // namespace

ParseResult<bool> ParseAnimationAttribute(EntityHandle handle, const XMLQualifiedNameRef& name,
                                          std::string_view value) {
  AnimationParseContext context;
  bool recognized = false;
  if (auto* timing = handle.try_get<components::AnimationTimingComponent>();
      timing && IsAnimationTimingAttribute(name)) {
    parseAnimationTimingAttribute(context, *timing, name, value);
    recognized = true;
  } else {
    recognized = ParseSpecificAnimationAttribute(handle, context, name, value);
  }
  if (context.diagnostic) {
    return std::move(*context.diagnostic);
  }
  return recognized;
}

void MixHashBytes(uint64_t& hash, std::string_view value) {
  for (unsigned char byte : value) {
    hash ^= byte;
    hash *= 1099511628211ULL;
  }
  hash ^= 255;
  hash *= 1099511628211ULL;
}

/// Returns the namespace URI of the prefix in the value of `attributeName`, and std::nullopt for
/// other attributes.
std::optional<RcString> ResolveAnimatedAttributeNamespaceUri(
    const Registry& registry, Entity entity, const xml::components::XMLNamespaceContext* nsCtx,
    const XMLQualifiedNameRef& name, const std::optional<RcString>& value) {
  if (!value || name != XMLQualifiedNameRef("attributeName")) {
    return std::nullopt;
  }
  return ResolveNamespacePrefix(registry, entity, nsCtx,
                                QualifiedNamePrefix(std::string_view(*value)));
}

void MixHashOptional(uint64_t& hash, const std::optional<RcString>& value) {
  MixHashBytes(hash, value ? "1" : "0");
  MixHashBytes(hash, value ? std::string_view(*value) : std::string_view());
}

bool HashAnimationAttribute(const Registry& registry, Entity entity,
                            const donner::components::AttributesComponent& attributes,
                            const xml::components::XMLNamespaceContext* nsCtx,
                            const XMLQualifiedNameRef& name, std::size_t& total, uint64_t& hash) {
  const auto value = attributes.getAttribute(name);
  const auto nsUri = ResolveNamespacePrefix(registry, entity, nsCtx, name.namespacePrefix);
  const auto valueNsUri =
      ResolveAnimatedAttributeNamespaceUri(registry, entity, nsCtx, name, value);
  const std::size_t bytes = name.name.size() + name.namespacePrefix.size() +
                            (value ? value->size() : 0) + (nsUri ? nsUri->size() : 0) +
                            (valueNsUri ? valueNsUri->size() : 0);
  if (bytes > components::AnimationResourceBudget::kMaximumSourceBytes - total) {
    return false;
  }
  total += bytes;
  MixHashBytes(hash, name.namespacePrefix);
  MixHashBytes(hash, name.name);
  MixHashOptional(hash, nsUri);
  MixHashOptional(hash, valueNsUri);
  MixHashBytes(hash, value ? std::string_view(*value) : std::string_view());
  return true;
}

void ReparseAnimationElement(EntityHandle handle,
                             const donner::components::AttributesComponent& attributes,
                             std::span<const XMLQualifiedNameRef> names) {
  ResetAnimationComponent<components::AnimationTimingComponent>(handle);
  ResetAnimationComponent<components::AnimateValueComponent>(handle);
  ResetAnimationComponent<components::AnimateTransformComponent>(handle);
  ResetAnimationComponent<components::AnimateMotionComponent>(handle);
  ResetAnimationComponent<components::SetAnimationComponent>(handle);
  for (const auto& name : names) {
    if (const auto value = attributes.getAttribute(name)) {
      (void)ParseAnimationAttribute(handle, name, std::string_view(*value));
    }
  }
  ValidateAnimationElement(handle);
}

bool RefreshAnimationAttributes(Registry& registry, std::span<const Entity> animations) {
  std::size_t total = 0;
  const auto* nsCtx = registry.ctx().find<xml::components::XMLNamespaceContext>();
  for (Entity entity : animations) {
    const auto* attributes = registry.try_get<donner::components::AttributesComponent>(entity);
    if (!attributes) {
      continue;
    }
    uint64_t hash = 14695981039346656037ULL;
    const auto names = attributes->attributes();
    for (const auto& name : names) {
      if (!HashAnimationAttribute(registry, entity, *attributes, nsCtx, name, total, hash)) {
        return false;
      }
    }
    auto& revision = registry.get_or_emplace<AnimationAttributeRevision>(entity);
    if (revision.initialized && revision.hash == hash) {
      continue;
    }
    revision = {hash, true};
    ReparseAnimationElement(EntityHandle(registry, entity), *attributes, names);
  }
  return true;
}

}  // namespace donner::svg::parser
