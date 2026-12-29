#include "donner/svg/components/animation/AnimationBaseValue.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <ostream>
#include <streambuf>
#include <tuple>
#include <type_traits>
#include <unordered_set>
#include <utility>

#include "donner/base/FormatNumber.h"
#include "donner/base/xml/components/AttributesComponent.h"
#include "donner/base/xml/components/TreeComponent.h"
#include "donner/base/xml/components/XMLNamespaceContext.h"
#include "donner/svg/components/ElementTypeComponent.h"
#include "donner/svg/components/SVGDocumentContext.h"
#include "donner/svg/components/animation/AnimatedValuesComponent.h"
#include "donner/svg/components/animation/AnimationNumericAttributes.h"
#include "donner/svg/components/animation/AnimationPathValue.h"
#include "donner/svg/components/animation/AnimationSystem.h"
#include "donner/svg/components/animation/AnimationValueSampler.h"
#include "donner/svg/components/filter/FilterComponent.h"
#include "donner/svg/components/filter/FilterPrimitiveComponent.h"
#include "donner/svg/components/layout/LayoutSystem.h"
#include "donner/svg/components/layout/SizedElementComponent.h"
#include "donner/svg/components/layout/SymbolComponent.h"
#include "donner/svg/components/layout/TransformComponent.h"
#include "donner/svg/components/layout/ViewBoxComponent.h"
#include "donner/svg/components/paint/GradientComponent.h"
#include "donner/svg/components/paint/LinearGradientComponent.h"
#include "donner/svg/components/paint/MarkerComponent.h"
#include "donner/svg/components/paint/MaskComponent.h"
#include "donner/svg/components/paint/PatternComponent.h"
#include "donner/svg/components/paint/RadialGradientComponent.h"
#include "donner/svg/components/paint/StopComponent.h"
#include "donner/svg/components/resources/ImageComponent.h"
#include "donner/svg/components/shadow/ShadowEntityComponent.h"
#include "donner/svg/components/shadow/ShadowTreeComponent.h"
#include "donner/svg/components/shape/CircleComponent.h"
#include "donner/svg/components/shape/EllipseComponent.h"
#include "donner/svg/components/shape/PathComponent.h"
#include "donner/svg/components/shape/RectComponent.h"
#include "donner/svg/components/style/ComputedStyleComponent.h"
#include "donner/svg/components/style/StyleSystem.h"
#include "donner/svg/components/text/TextComponent.h"
#include "donner/svg/components/text/TextPathComponent.h"
#include "donner/svg/components/text/TextPositioningComponent.h"
#include "donner/svg/core/FontMetricsProvider.h"
#include "donner/svg/properties/PropertyParsing.h"

namespace donner::svg::components {
namespace {

std::optional<std::string> SerializeReference(const Reference& reference,
                                              AnimationResourceBudget* budget) {
  const std::string_view href(reference.href);
  if (!budget || !reference.hasSafeRepresentation()) {
    return std::nullopt;
  }
  if (href.size() > (AnimationResourceBudget::kMaximumSourceBytes - 32) / 4 ||
      !budget->reserveSourceBytes(href.size() * 4 + 32)) {
    std::ignore = budget->reserveSourceBytes(AnimationResourceBudget::kMaximumSourceBytes + 1);
    return std::string{};
  }
  return SerializeAnimationUrl(href);
}

std::optional<std::string> SerializeDasharray(const StrokeDasharray& value,
                                              AnimationResourceBudget* budget) {
  if (value.empty()) {
    return "none";
  }
  if (!budget || value.size() > AnimationResourceBudget::kMaximumNumbersPerValue ||
      !budget->reserveSourceBytes(value.size() * 64)) {
    return std::string{};
  }
  std::string out;
  for (std::size_t i = 0; i < value.size(); ++i) {
    if (i > 0) {
      out += ", ";
    }
    out.append(std::string_view(value[i].toRcString()));
  }
  return out;
}

class StringAppendStreamBuf final : public std::streambuf {
public:
  explicit StringAppendStreamBuf(std::string& out) : out_(out) {}

protected:
  int_type overflow(int_type ch) override {
    if (ch != traits_type::eof()) {
      out_.push_back(static_cast<char>(ch));
    }
    return ch;
  }

  std::streamsize xsputn(const char* data, std::streamsize count) override {
    out_.append(data, static_cast<std::size_t>(count));
    return count;
  }

private:
  std::string& out_;
};

std::string StreamValueToString(void (*write)(std::ostream&, const void*), const void* value) {
  std::string out;
  StringAppendStreamBuf buf(out);
  std::ostream stream(&buf);
  write(stream, value);
  return out;
}

std::string SerializeMaskPosition(const MaskPosition& position) {
  std::string out = position.x.fromFarEdge ? "right " : "left ";
  out.append(std::string_view(position.x.offset.toRcString()));
  out += position.y.fromFarEdge ? " bottom " : " top ";
  out.append(std::string_view(position.y.offset.toRcString()));
  return out;
}

std::string SerializeMaskSize(const MaskSize& size) {
  if (size.mode == MaskSize::Mode::Cover) {
    return "cover";
  }
  if (size.mode == MaskSize::Mode::Contain) {
    return "contain";
  }
  std::string out = size.width ? std::string(std::string_view(size.width->toRcString())) : "auto";
  out += " ";
  out += size.height ? std::string(std::string_view(size.height->toRcString())) : "auto";
  return out;
}

std::optional<std::string> SerializeGradientStops(const std::vector<CssGradientStop>& stops,
                                                  const AnimationValueContext& context,
                                                  AnimationResourceBudget* budget) {
  if (!budget || stops.size() > kMaxCssGradientStops + 1 ||
      !budget->reserveSourceBytes(stops.size() * 64)) {
    return std::nullopt;
  }
  std::string out;
  for (std::size_t i = 0; i < stops.size(); ++i) {
    if (i > 0) {
      out += ", ";
    }
    if (stops[i].transitionHint.has_value()) {
      out.append(std::string_view(stops[i].transitionHint->toRcString()));
      out += ", ";
    }
    out += stops[i].color.resolve(context.currentColor, 1).toHexString();
    if (stops[i].position.has_value()) {
      out += " ";
      out.append(std::string_view(stops[i].position->toRcString()));
    }
  }
  return out;
}

std::string SerializeLinearDirection(const CssLinearGradient& lin) {
  if (lin.directionKind == CssLinearGradient::DirectionKind::Angle) {
    return donner::detail::FormatNumberForSVG(lin.angleDeg) + "deg";
  }
  std::string out = "to";
  if (lin.toX < 0) {
    out += " left";
  } else if (lin.toX > 0) {
    out += " right";
  }
  if (lin.toY < 0) {
    out += " top";
  } else if (lin.toY > 0) {
    out += " bottom";
  }
  return out;
}

std::string_view RadialExtentName(CssRadialGradient::Extent extent) {
  switch (extent) {
    case CssRadialGradient::Extent::ClosestSide: return "closest-side";
    case CssRadialGradient::Extent::FarthestSide: return "farthest-side";
    case CssRadialGradient::Extent::ClosestCorner: return "closest-corner";
    case CssRadialGradient::Extent::FarthestCorner:
    case CssRadialGradient::Extent::Explicit: return "farthest-corner";
  }
  return "farthest-corner";
}

std::string SerializeRadialPrelude(const CssRadialGradient& rad) {
  std::string out;
  if (rad.extent == CssRadialGradient::Extent::Explicit) {
    if (rad.shape == CssRadialGradient::Shape::Circle && rad.radiusX) {
      out = "circle ";
      out.append(std::string_view(rad.radiusX->toRcString()));
    } else if (rad.radiusX && rad.radiusY) {
      out = "ellipse ";
      out.append(std::string_view(rad.radiusX->toRcString()));
      out += " ";
      out.append(std::string_view(rad.radiusY->toRcString()));
    }
  } else {
    out = rad.shape == CssRadialGradient::Shape::Circle ? "circle " : "ellipse ";
    out.append(RadialExtentName(rad.extent));
  }
  out += " at ";
  out += SerializeMaskPosition(rad.center);
  return out;
}

std::optional<std::string> SerializeMaskImageSource(const MaskImageSource& source,
                                                    const AnimationValueContext& context,
                                                    AnimationResourceBudget* budget) {
  if (std::holds_alternative<MaskImageSource::None>(source.value)) {
    return std::string("none");
  }
  if (const auto* ref = std::get_if<Reference>(&source.value)) {
    return SerializeReference(*ref, budget);
  }
  if (const auto* lin = std::get_if<CssLinearGradient>(&source.value)) {
    auto stops = SerializeGradientStops(lin->stops, context, budget);
    if (!stops) {
      return std::nullopt;
    }
    return std::string(lin->repeating ? "repeating-linear-gradient(" : "linear-gradient(") +
           SerializeLinearDirection(*lin) + ", " + *stops + ")";
  }
  if (const auto* rad = std::get_if<CssRadialGradient>(&source.value)) {
    auto stops = SerializeGradientStops(rad->stops, context, budget);
    if (!stops) {
      return std::nullopt;
    }
    return std::string(rad->repeating ? "repeating-radial-gradient(" : "radial-gradient(") +
           SerializeRadialPrelude(*rad) + ", " + *stops + ")";
  }
  return std::nullopt;
}

template <typename Elem, typename Formatter>
std::optional<std::string> SerializeMaskVector(const std::vector<Elem>& values,
                                               AnimationResourceBudget* budget,
                                               Formatter&& formatElem) {
  if (values.empty()) {
    return std::nullopt;
  }
  if (!budget || values.size() > kMaxRetainedMaskLayers ||
      !budget->reserveSourceBytes(values.size() * 64)) {
    return std::string{};
  }
  std::string out;
  for (std::size_t i = 0; i < values.size(); ++i) {
    if (i > 0) {
      out += ", ";
    }
    const std::optional<std::string> item = formatElem(values[i]);
    if (!item.has_value()) {
      return std::nullopt;
    }
    out += *item;
  }
  return out;
}

/// Serialize a `mask-position` list, omitting default `left`/`top` edge keywords for a single
/// layer so numeric base values remain interpolatable by `ParseAnimationOperandLengths()`.
std::optional<std::string> SerializeMaskPositionList(const std::vector<MaskPosition>& value,
                                                     AnimationResourceBudget* budget) {
  return SerializeMaskVector(value, budget, [single = value.size() == 1](const MaskPosition& item) {
    if (single && !item.x.fromFarEdge && !item.y.fromFarEdge) {
      std::string out(std::string_view(item.x.offset.toRcString()));
      out += " ";
      out.append(std::string_view(item.y.offset.toRcString()));
      return std::optional<std::string>(std::move(out));
    }
    return std::optional<std::string>(SerializeMaskPosition(item));
  });
}

/// Serialize a `mask-size` list, omitting implicit trailing `auto` for a single layer so
/// single-value numeric bases remain interpolatable by `ParseAnimationOperandLengths()`.
std::optional<std::string> SerializeMaskSizeList(const std::vector<MaskSize>& value,
                                                 AnimationResourceBudget* budget) {
  return SerializeMaskVector(value, budget, [single = value.size() == 1](const MaskSize& item) {
    if (single && item.mode == MaskSize::Mode::Lengths && item.width.has_value() &&
        !item.height.has_value()) {
      return std::optional<std::string>(std::string(std::string_view(item.width->toRcString())));
    }
    return std::optional<std::string>(SerializeMaskSize(item));
  });
}

template <typename T>
std::optional<std::string> SerializeValue(const T& value, const AnimationValueContext& context,
                                          AnimationResourceBudget* budget = nullptr) {
  if constexpr (std::is_arithmetic_v<T>) {
    if constexpr (std::is_floating_point_v<T>) {
      return donner::detail::FormatNumberForSVG(static_cast<double>(value));
    } else {
      return std::to_string(value);
    }
  } else if constexpr (std::is_same_v<T, Lengthd>) {
    return std::string(std::string_view(value.toRcString()));
  } else if constexpr (std::is_enum_v<T> || std::is_same_v<T, FontStyleValue>) {
    return StreamValueToString(
        [](std::ostream& out, const void* ptr) { out << *static_cast<const T*>(ptr); }, &value);
  } else if constexpr (std::is_same_v<T, css::Color>) {
    return value.resolve(context.currentColor, 1).toHexString();
  } else if constexpr (std::is_same_v<T, PaintServer>) {
    if (value.template is<PaintServer::Solid>()) {
      return value.template get<PaintServer::Solid>()
          .color.resolve(context.currentColor, 1)
          .toHexString();
    }
    if (value.template is<PaintServer::None>()) {
      return "none";
    }
    if (value.template is<PaintServer::ContextFill>()) {
      return "context-fill";
    }
    if (value.template is<PaintServer::ContextStroke>()) {
      return "context-stroke";
    }
    const auto& paint = value.template get<PaintServer::ElementReference>();
    auto result = SerializeReference(paint.reference, budget);
    if (result && paint.fallback) {
      *result += " " + paint.fallback->resolve(context.currentColor, 1).toHexString();
    }
    return result;
  } else if constexpr (std::is_same_v<T, Reference>) {
    return SerializeReference(value, budget);
  } else if constexpr (std::is_same_v<T, StrokeDasharray>) {
    return SerializeDasharray(value, budget);
  } else if constexpr (std::is_same_v<T, std::vector<MaskImageSource>>) {
    return SerializeMaskVector(value, budget, [&](const MaskImageSource& item) {
      return SerializeMaskImageSource(item, context, budget);
    });
  } else if constexpr (std::is_same_v<T, std::vector<MaskMode>> ||
                       std::is_same_v<T, std::vector<MaskRepeat>> ||
                       std::is_same_v<T, std::vector<MaskGeometryBox>> ||
                       std::is_same_v<T, std::vector<MaskComposite>>) {
    using Elem = typename T::value_type;
    return SerializeMaskVector(value, budget, [](const Elem& item) -> std::optional<std::string> {
      return StreamValueToString(
          [](std::ostream& out, const void* ptr) { out << *static_cast<const Elem*>(ptr); }, &item);
    });
  } else if constexpr (std::is_same_v<T, std::vector<MaskPosition>>) {
    return SerializeMaskPositionList(value, budget);
  } else if constexpr (std::is_same_v<T, std::vector<MaskSize>>) {
    return SerializeMaskSizeList(value, budget);
  }
  return std::nullopt;
}

template <typename Properties>
std::optional<std::string> PropertyValue(Properties& properties, std::string_view attribute,
                                         const AnimationValueContext& context,
                                         bool overridesOnly = false) {
  std::optional<std::string> result;
  auto inspect = [&](const auto& property) {
    if (property.name == attribute &&
        (!overridesOnly || property.specificity == css::Specificity::Override())) {
      if (const auto value = property.get()) {
        result = SerializeValue(*value, context);
      }
    }
  };
  std::apply([&](const auto&... property) { (inspect(property), ...); },
             properties.allProperties());
  if constexpr (requires { properties.calculateRx(context.viewBox, context.fontMetrics); }) {
    if (!result && !overridesOnly && attribute == "rx") {
      result = SerializeValue(
          std::get<0>(properties.calculateRx(context.viewBox, context.fontMetrics)), context);
    }
    if (!result && !overridesOnly && attribute == "ry") {
      result = SerializeValue(
          std::get<0>(properties.calculateRy(context.viewBox, context.fontMetrics)), context);
    }
  }
  return result;
}

template <typename Component, typename Computed>
std::optional<std::string> GeometryPropertyValue(Registry& registry, Entity target,
                                                 std::string_view attribute,
                                                 const AnimationValueContext& context,
                                                 AnimationResourceBudget& budget) {
  auto* component = registry.try_get<Component>(target);
  if (!component) {
    return std::nullopt;
  }
  const auto* style = registry.try_get<ComputedStyleComponent>(target);
  if (!style || !style->properties()) {
    return PropertyValue(component->properties, attribute, context);
  }
  const auto bytes = style->properties()->complexPropertyBytes();
  if (bytes > AnimationResourceBudget::kMaximumSourceBytes / 6 ||
      !budget.reserveSourceBytes(bytes * 6)) {
    return std::string{};
  }
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  Computed computed(component->properties, style->properties()->unparsedProperties, warnings);
  return PropertyValue(computed.properties, attribute, context);
}

std::optional<std::string> GeometryBaseValue(Registry& registry, Entity target,
                                             std::string_view attribute,
                                             const AnimationValueContext& context,
                                             AnimationResourceBudget& budget) {
  static constexpr std::array<std::string_view, 9> names = {"x",  "y", "width", "height", "cx",
                                                            "cy", "r", "rx",    "ry"};
  if (std::find(names.begin(), names.end(), attribute) == names.end()) {
    return std::nullopt;
  }
  if (auto result = GeometryPropertyValue<RectComponent, ComputedRectComponent>(
          registry, target, attribute, context, budget)) {
    return result;
  }
  if (auto result = GeometryPropertyValue<CircleComponent, ComputedCircleComponent>(
          registry, target, attribute, context, budget)) {
    return result;
  }
  return GeometryPropertyValue<EllipseComponent, ComputedEllipseComponent>(
      registry, target, attribute, context, budget);
}

std::optional<bool> SampledBoundingBoxUnits(Registry& registry, Entity target,
                                            std::string_view attribute) {
  const auto* values = registry.try_get<AnimatedValuesComponent>(target);
  if (!values) {
    return std::nullopt;
  }
  const auto it = values->overrides.find(std::string(attribute));
  if (it == values->overrides.end()) {
    return std::nullopt;
  }
  if (it->second == "userSpaceOnUse") {
    return false;
  }
  if (it->second == "objectBoundingBox") {
    return true;
  }
  return std::nullopt;
}

std::optional<RcString> InheritanceReference(Registry& registry, Entity target,
                                             AnimationResourceBudget& budget) {
  if (const auto* values = registry.try_get<AnimatedValuesComponent>(target)) {
    auto it = values->overrides.find("href");
    const auto* attributes = registry.try_get<donner::components::AttributesComponent>(target);
    if (it == values->overrides.end() && (!attributes || !attributes->getAttribute("href"))) {
      it = values->overrides.find("xlink:href");
    }
    if (it != values->overrides.end()) {
      if (!budget.reserveSourceBytes(it->second.size())) {
        return std::nullopt;
      }
      RcString href(it->second);
      if (Reference(href).hasSafeRepresentation()) {
        return href;
      }
    }
  }
  const auto href = AnimationReferenceValue(registry, target);
  return href && budget.reserveSourceBytes(href->size()) ? href : std::nullopt;
}

template <typename Component, typename Value, typename Reader>
std::optional<Value> InheritedResourceValue(Registry& registry, Entity target,
                                            AnimationResourceBudget& budget, Reader read) {
  std::unordered_set<Entity> visited;
  while (budget.reserveGeometryWork(1) && visited.insert(target).second) {
    const auto* component = registry.try_get<Component>(target);
    if (!component || !IsAnimationInSvgNamespace(registry, target)) {
      return std::nullopt;
    }
    if (auto value = read(*component, target)) {
      return value;
    }
    const auto href = InheritanceReference(registry, target, budget);
    if (!href) {
      return std::nullopt;
    }
    const auto reference = Reference(*href).resolve(registry);
    if (!reference) {
      return std::nullopt;
    }
    target = reference->handle.entity();
  }
  return std::nullopt;
}

template <typename Component, typename Value>
std::optional<Value> InheritedResourceField(Registry& registry, Entity target,
                                            std::optional<Value> Component::* field,
                                            AnimationResourceBudget& budget,
                                            std::string_view unitAttribute = {}) {
  return InheritedResourceValue<Component, Value>(
      registry, target, budget,
      [&](const Component& component, Entity entity) -> std::optional<Value> {
        if constexpr (requires {
                        Value::ObjectBoundingBox;
                        Value::UserSpaceOnUse;
                      }) {
          if (const auto boxUnits = SampledBoundingBoxUnits(registry, entity, unitAttribute)) {
            return *boxUnits ? Value::ObjectBoundingBox : Value::UserSpaceOnUse;
          }
        }
        return component.*field;
      });
}

std::optional<Lengthd> LinearGradientBaseLength(Registry& registry, Entity target,
                                                std::string_view name,
                                                AnimationResourceBudget& budget) {
  if (!registry.all_of<LinearGradientComponent>(target)) {
    return std::nullopt;
  }
  using Field = std::optional<Lengthd> LinearGradientComponent::*;
  struct Attribute {
    std::string_view name;
    Field field;
    Lengthd fallback;
  };
  const ComputedLinearGradientComponent defaults;
  const Attribute attributes[] = {{"x1", &LinearGradientComponent::x1, defaults.x1},
                                  {"y1", &LinearGradientComponent::y1, defaults.y1},
                                  {"x2", &LinearGradientComponent::x2, defaults.x2},
                                  {"y2", &LinearGradientComponent::y2, defaults.y2}};
  for (const auto& item : attributes) {
    if (item.name == name) {
      return InheritedResourceField(registry, target, item.field, budget).value_or(item.fallback);
    }
  }
  return std::nullopt;
}

std::optional<Lengthd> RadialGradientBaseLength(Registry& registry, Entity target,
                                                std::string_view name,
                                                AnimationResourceBudget& budget) {
  if (!registry.all_of<RadialGradientComponent>(target)) {
    return std::nullopt;
  }
  const ComputedRadialGradientComponent defaults;
  using Field = std::optional<Lengthd> RadialGradientComponent::*;
  struct Attribute {
    std::string_view name;
    Field field;
    Lengthd fallback;
  };
  const Attribute attributes[] = {{"cx", &RadialGradientComponent::cx, defaults.cx},
                                  {"cy", &RadialGradientComponent::cy, defaults.cy},
                                  {"r", &RadialGradientComponent::r, defaults.r},
                                  {"fr", &RadialGradientComponent::fr, defaults.fr}};
  for (const auto& item : attributes) {
    if (item.name == name) {
      return InheritedResourceField(registry, target, item.field, budget).value_or(item.fallback);
    }
  }
  if (name == "fx" || name == "fy") {
    const auto field = name == "fx" ? &RadialGradientComponent::fx : &RadialGradientComponent::fy;
    if (auto value = InheritedResourceField(registry, target, field, budget)) {
      return value;
    }
    return RadialGradientBaseLength(registry, target, name == "fx" ? "cx" : "cy", budget);
  }
  return std::nullopt;
}

std::optional<std::string> GradientBaseValue(Registry& registry, Entity target,
                                             std::string_view attribute,
                                             const AnimationValueContext& context,
                                             AnimationResourceBudget& budget) {
  auto length = LinearGradientBaseLength(registry, target, attribute, budget);
  if (!length) {
    length = RadialGradientBaseLength(registry, target, attribute, budget);
  }
  return length ? SerializeValue(*length, context) : std::nullopt;
}

std::optional<std::string> PatternBaseValue(Registry& registry, Entity target,
                                            std::string_view name,
                                            const AnimationValueContext& context,
                                            AnimationResourceBudget& budget) {
  if (!registry.all_of<PatternComponent>(target)) {
    return std::nullopt;
  }
  using Field = Property<Lengthd> SizedElementProperties::*;
  const std::pair<std::string_view, Field> fields[] = {{"x", &SizedElementProperties::x},
                                                       {"y", &SizedElementProperties::y},
                                                       {"width", &SizedElementProperties::width},
                                                       {"height", &SizedElementProperties::height}};
  for (const auto& [attribute, field] : fields) {
    if (attribute != name) {
      continue;
    }
    SizedElementProperties properties;
    const auto value = InheritedResourceValue<PatternComponent, Property<Lengthd>>(
        registry, target, budget,
        [field, &budget](const PatternComponent& pattern,
                         Entity) -> std::optional<Property<Lengthd>> {
          const auto& property = pattern.sizeProperties.*field;
          if (!property.isSpecified() || !budget.reserveSourceBytes(sizeof(property))) {
            return std::nullopt;
          }
          return property;
        });
    if (value) {
      properties.*field = *value;
    }
    if (const auto* style = registry.try_get<ComputedStyleComponent>(target);
        style && style->properties()) {
      const auto bytes = style->properties()->complexPropertyBytes();
      if (bytes > AnimationResourceBudget::kMaximumSourceBytes / 6 ||
          !budget.reserveSourceBytes(bytes * 6)) {
        return std::string{};
      }
      ParseWarningSink warnings = ParseWarningSink::Disabled();
      properties = LayoutSystem().resolveSizeProperties(
          properties, style->properties()->unparsedProperties, warnings);
    }
    return SerializeValue((properties.*field).get().value_or(Lengthd()), context);
  }
  return std::nullopt;
}

std::optional<std::string> FilterRegionBaseValue(Registry& registry, Entity target,
                                                 std::string_view name,
                                                 const AnimationValueContext& context,
                                                 AnimationResourceBudget& budget) {
  if (!registry.all_of<FilterComponent>(target)) {
    return std::nullopt;
  }
  using Field = std::optional<Lengthd> FilterComponent::*;
  const std::pair<std::string_view, Field> fields[] = {{"x", &FilterComponent::x},
                                                       {"y", &FilterComponent::y},
                                                       {"width", &FilterComponent::width},
                                                       {"height", &FilterComponent::height}};
  for (const auto& [attribute, field] : fields) {
    if (attribute == name) {
      const Lengthd fallback(name == "x" || name == "y" ? -10 : 120, Lengthd::Unit::Percent);
      return SerializeValue(
          InheritedResourceField(registry, target, field, budget).value_or(fallback), context);
    }
  }
  return std::nullopt;
}

bool ResourceUsesBoundingBoxUnits(Registry& registry, Entity target,
                                  AnimationResourceBudget& budget) {
  if (registry.all_of<GradientComponent>(target)) {
    return InheritedResourceField(registry, target, &GradientComponent::gradientUnits, budget,
                                  "gradientUnits")
               .value_or(GradientUnits::Default) == GradientUnits::ObjectBoundingBox;
  }
  if (registry.all_of<PatternComponent>(target)) {
    return InheritedResourceField(registry, target, &PatternComponent::patternUnits, budget,
                                  "patternUnits")
               .value_or(PatternUnits::Default) == PatternUnits::ObjectBoundingBox;
  }
  if (registry.all_of<FilterComponent>(target)) {
    return InheritedResourceField(registry, target, &FilterComponent::filterUnits, budget,
                                  "filterUnits")
               .value_or(FilterUnits::Default) == FilterUnits::ObjectBoundingBox;
  }
  if (registry.all_of<FilterPrimitiveComponent>(target)) {
    const auto* tree = registry.try_get<donner::components::TreeComponent>(target);
    if (tree && registry.all_of<FilterComponent>(tree->parent())) {
      return InheritedResourceField(registry, tree->parent(), &FilterComponent::primitiveUnits,
                                    budget, "primitiveUnits")
                 .value_or(PrimitiveUnits::Default) == PrimitiveUnits::ObjectBoundingBox;
    }
  }
  if (const auto* mask = registry.try_get<MaskComponent>(target)) {
    return SampledBoundingBoxUnits(registry, target, "maskUnits")
        .value_or(mask->maskUnits == MaskUnits::ObjectBoundingBox);
  }
  return false;
}

std::string NumberPair(double first, double second) {
  return donner::detail::FormatNumberForSVG(first) + " " +
         donner::detail::FormatNumberForSVG(second);
}

template <typename Component>
std::optional<std::string> LayoutLengthBaseValue(
    Registry& registry, Entity target, std::string_view name,
    std::initializer_list<std::pair<std::string_view, Lengthd Component::*>> fields,
    const AnimationValueContext& context) {
  const auto* component = registry.try_get<Component>(target);
  if (!component) {
    return std::nullopt;
  }
  for (const auto& [attribute, field] : fields) {
    if (attribute == name) {
      return SerializeValue(component->*field, context);
    }
  }
  return std::nullopt;
}

template <typename Values>
std::string SerializeTextPositionBase(const Values& values, AnimationResourceBudget& budget) {
  if (values.empty()) {
    return {};
  }
  if (values.size() > AnimationResourceBudget::kMaximumNumbersPerValue ||
      !budget.reserveSourceBytes(values.size() * 64)) {
    return {};
  }
  std::string output;
  bool first = true;
  for (const auto& value : values) {
    if (!first) {
      output.push_back(' ');
    }
    if constexpr (std::is_same_v<std::decay_t<decltype(value)>, Lengthd>) {
      output.append(std::string_view(value.toRcString()));
    } else {
      output.append(donner::detail::FormatNumberForSVG(static_cast<double>(value)));
    }
    first = false;
  }
  return output;
}

template <typename Field>
auto InheritedTextPositionValues(Registry& registry, Entity target, Field field,
                                 AnimationResourceBudget& budget) {
  using Values = std::remove_reference_t<decltype(std::declval<TextPositioningComponent>().*field)>;
  Entity current = target;
  while (current != entt::null && registry.valid(current)) {
    if (!budget.reserveReferenceWork(1)) {
      break;
    }
    if (const auto* component = registry.try_get<TextPositioningComponent>(current);
        component && !(component->*field).empty()) {
      const auto& values = component->*field;
      return current == target || values.size() == 1 ? &values
                                                     : static_cast<const Values*>(nullptr);
    }
    const auto* tree = registry.try_get<donner::components::TreeComponent>(current);
    current = tree ? tree->parent() : entt::null;
  }
  return static_cast<const Values*>(nullptr);
}

std::optional<std::string> TextPositionBaseValue(Registry& registry, Entity target,
                                                 std::string_view name,
                                                 const AnimationValueContext& context,
                                                 AnimationResourceBudget& budget) {
  const auto* text = registry.try_get<TextPositioningComponent>(target);
  if (!text) {
    return std::nullopt;
  }
  if (name == "rotate") {
    const auto* values = InheritedTextPositionValues(
        registry, target, &TextPositioningComponent::rotateDegrees, budget);
    return values ? SerializeTextPositionBase(*values, budget) : std::string{};
  }
  using Field = SmallVector<Lengthd, 1> TextPositioningComponent::*;
  const std::pair<std::string_view, Field> fields[] = {{"x", &TextPositioningComponent::x},
                                                       {"y", &TextPositioningComponent::y},
                                                       {"dx", &TextPositioningComponent::dx},
                                                       {"dy", &TextPositioningComponent::dy}};
  for (const auto& [attribute, field] : fields) {
    if (name == attribute) {
      const auto* values = InheritedTextPositionValues(registry, target, field, budget);
      if (!values) {
        return std::string{};
      }
      if (name == "x" || name == "y") {
        return SerializeValue(values->front(), context);
      }
      return SerializeTextPositionBase(*values, budget);
    }
  }
  return std::nullopt;
}

std::optional<std::string> TypedPresentationBaseValue(Registry& registry, Entity target,
                                                      std::string_view name,
                                                      const AnimationValueContext& context) {
  if (const auto* box = registry.try_get<ViewBoxComponent>(target);
      box && box->viewBox && name == "viewBox") {
    return donner::detail::FormatNumberForSVG(box->viewBox->topLeft.x) + " " +
           donner::detail::FormatNumberForSVG(box->viewBox->topLeft.y) + " " +
           donner::detail::FormatNumberForSVG(box->viewBox->width()) + " " +
           donner::detail::FormatNumberForSVG(box->viewBox->height());
  }
  if (const auto* text = registry.try_get<TextComponent>(target);
      text && text->textLength && name == "textLength") {
    return SerializeValue(*text->textLength, context);
  }
  return std::nullopt;
}

std::optional<std::string> MarkerOrientBaseValue(Registry& registry, Entity target,
                                                 std::string_view name,
                                                 const AnimationValueContext& context) {
  const auto* marker = registry.try_get<MarkerComponent>(target);
  if (!marker || name != "orient") {
    return std::nullopt;
  }
  if (marker->orient.type() == MarkerOrient::Type::Auto) {
    return "auto";
  }
  if (marker->orient.type() == MarkerOrient::Type::AutoStartReverse) {
    return "auto-start-reverse";
  }
  return SerializeValue(marker->orient.computeAngleRadians(Vector2d(1, 0)), context).value() +
         "rad";
}

std::optional<std::string> LayoutBaseValue(Registry& registry, Entity target, std::string_view name,
                                           const AnimationValueContext& context) {
  if (const auto* textPath = registry.try_get<TextPathComponent>(target);
      textPath && name == "startOffset") {
    return SerializeValue(textPath->startOffset.value_or(Lengthd()), context);
  }
  if (const auto* primitive = registry.try_get<FilterPrimitiveComponent>(target)) {
    using Field = std::optional<Lengthd> FilterPrimitiveComponent::*;
    const std::pair<std::string_view, Field> fields[] = {
        {"x", &FilterPrimitiveComponent::x},
        {"y", &FilterPrimitiveComponent::y},
        {"width", &FilterPrimitiveComponent::width},
        {"height", &FilterPrimitiveComponent::height}};
    for (const auto& [attribute, field] : fields) {
      if (attribute == name && (primitive->*field).has_value()) {
        return SerializeValue(*(primitive->*field), context);
      }
    }
  }
  if (auto value =
          LayoutLengthBaseValue<MarkerComponent>(registry, target, name,
                                                 {{"markerWidth", &MarkerComponent::markerWidth},
                                                  {"markerHeight", &MarkerComponent::markerHeight},
                                                  {"refX", &MarkerComponent::refX},
                                                  {"refY", &MarkerComponent::refY}},
                                                 context)) {
    return value;
  }
  if (auto value = LayoutLengthBaseValue<SymbolComponent>(
          registry, target, name,
          {{"refX", &SymbolComponent::refX}, {"refY", &SymbolComponent::refY}}, context)) {
    return value;
  }
  if (const auto* mask = registry.try_get<MaskComponent>(target)) {
    using Field = std::optional<Lengthd> MaskComponent::*;
    const std::pair<std::string_view, Field> fields[] = {{"x", &MaskComponent::x},
                                                         {"y", &MaskComponent::y},
                                                         {"width", &MaskComponent::width},
                                                         {"height", &MaskComponent::height}};
    for (const auto& [attribute, field] : fields) {
      if (attribute == name) {
        const Lengthd fallback(name == "x" || name == "y" ? -10 : 120, Lengthd::Unit::Percent);
        return SerializeValue((mask->*field).value_or(fallback), context);
      }
    }
  }
  return std::nullopt;
}

std::string FilterInputBaseValue(const std::optional<FilterInput>& input,
                                 AnimationResourceBudget& budget) {
  if (!input || std::holds_alternative<FilterInput::Previous>(input->value)) {
    // An empty underlying sample leaves the implicit previous-input binding untouched.
    return {};
  }
  if (const auto* named = std::get_if<FilterInput::Named>(&input->value)) {
    return budget.reserveSourceBytes(named->name.size()) ? named->name.str() : std::string{};
  }
  switch (std::get<FilterStandardInput>(input->value)) {
    case FilterStandardInput::SourceGraphic: return "SourceGraphic";
    case FilterStandardInput::SourceAlpha: return "SourceAlpha";
    case FilterStandardInput::FillPaint: return "FillPaint";
    case FilterStandardInput::StrokePaint: return "StrokePaint";
    case FilterStandardInput::BackgroundImage: return "BackgroundImage";
    case FilterStandardInput::BackgroundAlpha: return "BackgroundAlpha";
  }
  return {};
}

std::optional<std::string> FilterReferenceBaseValue(Registry& registry, Entity target,
                                                    std::string_view name,
                                                    AnimationResourceBudget& budget) {
  if (const auto* primitive = registry.try_get<FilterPrimitiveComponent>(target)) {
    if (name == "in" || name == "in2") {
      return FilterInputBaseValue(name == "in" ? primitive->in : primitive->in2, budget);
    }
    if (name == "result") {
      return primitive->result && budget.reserveSourceBytes(primitive->result->size())
                 ? primitive->result->str()
                 : std::string{};
    }
  }
  if (name == "in") {
    if (const auto* merge = registry.try_get<FEMergeNodeComponent>(target)) {
      return FilterInputBaseValue(merge->in, budget);
    }
  }
  return std::nullopt;
}

std::optional<std::string> FilterPairBaseValue(Registry& registry, Entity target,
                                               std::string_view name) {
  if (name == "stdDeviation") {
    if (const auto* blur = registry.try_get<FEGaussianBlurComponent>(target)) {
      return NumberPair(blur->stdDeviationX, blur->stdDeviationY);
    }
    if (const auto* shadow = registry.try_get<FEDropShadowComponent>(target)) {
      return NumberPair(shadow->stdDeviationX, shadow->stdDeviationY);
    }
  }
  if (name == "radius") {
    if (const auto* morph = registry.try_get<FEMorphologyComponent>(target)) {
      return NumberPair(morph->radiusX, morph->radiusY);
    }
  }
  if (name == "baseFrequency") {
    if (const auto* noise = registry.try_get<FETurbulenceComponent>(target)) {
      return NumberPair(noise->baseFrequencyX, noise->baseFrequencyY);
    }
  }
  if (name == "order") {
    if (const auto* convolution = registry.try_get<FEConvolveMatrixComponent>(target)) {
      return NumberPair(convolution->orderX, convolution->orderY);
    }
  }
  return std::nullopt;
}

std::optional<std::string> FilterIntegerBaseValue(Registry& registry, Entity target,
                                                  std::string_view name,
                                                  const AnimationValueContext& context) {
  if (name == "numOctaves") {
    if (const auto* noise = registry.try_get<FETurbulenceComponent>(target)) {
      return SerializeValue(noise->numOctaves, context);
    }
  }
  const auto* convolution = registry.try_get<FEConvolveMatrixComponent>(target);
  if (!convolution) {
    return std::nullopt;
  }
  if (name == "targetX") {
    return SerializeValue(convolution->targetX.value_or(convolution->orderX / 2), context);
  }
  if (name == "targetY") {
    return SerializeValue(convolution->targetY.value_or(convolution->orderY / 2), context);
  }
  return std::nullopt;
}

std::optional<std::string> FilterNumberBaseValue(Registry& registry, Entity target,
                                                 std::string_view name,
                                                 const AnimationValueContext& context,
                                                 AnimationResourceBudget& budget) {
  if (auto pair = FilterPairBaseValue(registry, target, name)) {
    return pair;
  }
  if (auto integer = FilterIntegerBaseValue(registry, target, name, context)) {
    return integer;
  }
  if (name == "divisor") {
    if (const auto* convolution = registry.try_get<FEConvolveMatrixComponent>(target);
        convolution && !convolution->divisor) {
      if (!budget.reserveGeometryWork(convolution->kernelMatrix.size())) {
        return std::string{};
      }
      double sum = 0;
      for (double value : convolution->kernelMatrix) {
        sum += value;
      }
      return SerializeValue(sum == 0 ? 1 : sum, context);
    }
  }
  std::optional<std::string> result;
  VisitAnimationNumberAttribute(
      registry, target, name, [&](const auto& component, auto field, auto) {
        const auto& value = component.*field;
        if constexpr (requires { value.has_value(); }) {
          result = value ? SerializeValue(*value, context) : std::optional(std::string{});
        } else {
          result = SerializeValue(value, context);
        }
      });
  return result;
}

enum class AttributeTrait : uint16_t {
  None = 0,
  Reference = 1 << 0,
  NumberPair = 1 << 1,
  Integer = 1 << 2,
  MarkerAngle = 1 << 3,
  StopPercentage = 1 << 4,
  ColorMatrixList = 1 << 5,
  ConvolveList = 1 << 6,
  FunctionList = 1 << 7,
};

constexpr AttributeTrait operator|(AttributeTrait lhs, AttributeTrait rhs) {
  return static_cast<AttributeTrait>(static_cast<uint16_t>(lhs) | static_cast<uint16_t>(rhs));
}

struct AnimationAttributeTraits {
  std::string_view name;
  Lengthd::Extent extent = Lengthd::Extent::Mixed;
  AttributeTrait flags = AttributeTrait::None;
};

constexpr bool HasTrait(const AnimationAttributeTraits& traits, AttributeTrait flag) {
  return (static_cast<uint16_t>(traits.flags) & static_cast<uint16_t>(flag)) != 0;
}

const AnimationAttributeTraits& LookupAnimationAttributeTraits(std::string_view name) {
  static constexpr std::array kTraits = {
      AnimationAttributeTraits{"x", Lengthd::Extent::X},
      AnimationAttributeTraits{"dx", Lengthd::Extent::X},
      AnimationAttributeTraits{"x1", Lengthd::Extent::X},
      AnimationAttributeTraits{"x2", Lengthd::Extent::X},
      AnimationAttributeTraits{"cx", Lengthd::Extent::X},
      AnimationAttributeTraits{"rx", Lengthd::Extent::X},
      AnimationAttributeTraits{"width", Lengthd::Extent::X},
      AnimationAttributeTraits{"fx", Lengthd::Extent::X},
      AnimationAttributeTraits{"refX", Lengthd::Extent::X},
      AnimationAttributeTraits{"markerWidth", Lengthd::Extent::X},
      AnimationAttributeTraits{"y", Lengthd::Extent::Y},
      AnimationAttributeTraits{"dy", Lengthd::Extent::Y},
      AnimationAttributeTraits{"y1", Lengthd::Extent::Y},
      AnimationAttributeTraits{"y2", Lengthd::Extent::Y},
      AnimationAttributeTraits{"cy", Lengthd::Extent::Y},
      AnimationAttributeTraits{"ry", Lengthd::Extent::Y},
      AnimationAttributeTraits{"height", Lengthd::Extent::Y},
      AnimationAttributeTraits{"fy", Lengthd::Extent::Y},
      AnimationAttributeTraits{"refY", Lengthd::Extent::Y},
      AnimationAttributeTraits{"markerHeight", Lengthd::Extent::Y},
      AnimationAttributeTraits{"href", Lengthd::Extent::Mixed, AttributeTrait::Reference},
      AnimationAttributeTraits{"xlink:href", Lengthd::Extent::Mixed, AttributeTrait::Reference},
      AnimationAttributeTraits{"in", Lengthd::Extent::Mixed, AttributeTrait::Reference},
      AnimationAttributeTraits{"in2", Lengthd::Extent::Mixed, AttributeTrait::Reference},
      AnimationAttributeTraits{"result", Lengthd::Extent::Mixed, AttributeTrait::Reference},
      AnimationAttributeTraits{"stdDeviation", Lengthd::Extent::Mixed, AttributeTrait::NumberPair},
      AnimationAttributeTraits{"radius", Lengthd::Extent::Mixed, AttributeTrait::NumberPair},
      AnimationAttributeTraits{"baseFrequency", Lengthd::Extent::Mixed, AttributeTrait::NumberPair},
      AnimationAttributeTraits{"order", Lengthd::Extent::Mixed,
                               AttributeTrait::NumberPair | AttributeTrait::Integer},
      AnimationAttributeTraits{"numOctaves", Lengthd::Extent::Mixed, AttributeTrait::Integer},
      AnimationAttributeTraits{"targetX", Lengthd::Extent::Mixed, AttributeTrait::Integer},
      AnimationAttributeTraits{"targetY", Lengthd::Extent::Mixed, AttributeTrait::Integer},
      AnimationAttributeTraits{"orient", Lengthd::Extent::Mixed, AttributeTrait::MarkerAngle},
      AnimationAttributeTraits{"offset", Lengthd::Extent::Mixed, AttributeTrait::StopPercentage},
      AnimationAttributeTraits{"values", Lengthd::Extent::Mixed, AttributeTrait::ColorMatrixList},
      AnimationAttributeTraits{"kernelMatrix", Lengthd::Extent::Mixed,
                               AttributeTrait::ConvolveList},
      AnimationAttributeTraits{"tableValues", Lengthd::Extent::Mixed, AttributeTrait::FunctionList},
  };
  static constexpr AnimationAttributeTraits kDefault{""};
  const auto found = std::find_if(kTraits.begin(), kTraits.end(),
                                  [name](const auto& item) { return item.name == name; });
  return found == kTraits.end() ? kDefault : *found;
}

void ConfigureNumericContext(Registry& registry, Entity target, std::string_view name,
                             const AnimationAttributeTraits& traits,
                             AnimationValueContext& context) {
  context.percentageNumbers =
      HasTrait(traits, AttributeTrait::StopPercentage) && registry.all_of<StopComponent>(target);
  const bool scalar =
      context.percentageNumbers || context.integerValue ||
      VisitAnimationNumberAttribute(registry, target, name, [](const auto&, auto, auto) {});
  if (scalar || context.numberPair) {
    context.maximumNumbers = context.numberPair ? 2 : 1;
  }
  if ((HasTrait(traits, AttributeTrait::ColorMatrixList) &&
       registry.all_of<FEColorMatrixComponent>(target)) ||
      (HasTrait(traits, AttributeTrait::ConvolveList) &&
       registry.all_of<FEConvolveMatrixComponent>(target)) ||
      (HasTrait(traits, AttributeTrait::FunctionList) &&
       registry.all_of<FEFuncComponent>(target))) {
    context.maximumNumbers = AnimatedFilterListCapacity(name);
    context.keepLeadingNumbers = true;
  }
}

/// Share readers for repeated property types across the expanded registry tuple.
template <typename PropertyType>
[[gnu::noinline]] void ReadStyleProperty(const PropertyType& property,
                                         const AnimationValueContext& context,
                                         AnimationResourceBudget& budget,
                                         std::optional<std::string>& result) {
  if (const auto* value = property.getStoredValue()) {
    result = SerializeValue(*value, context, &budget);
  } else if (const auto value = property.get()) {
    result = SerializeValue(*value, context, &budget);
  } else {
    using Value = std::remove_cvref_t<decltype(*property.getStoredValue())>;
    if constexpr (std::is_same_v<Value, StrokeDasharray> || std::is_same_v<Value, Reference>) {
      result = "none";
    }
  }
}

template <typename T>
std::string SerializeMaskToken(const T& item) {
  return StreamValueToString(
      [](std::ostream& out, const void* ptr) { out << *static_cast<const T*>(ptr); }, &item);
}

template <typename T>
const T& MaskLayerOrDefault(const std::optional<std::vector<T>>& list, std::size_t index,
                            const T& fallback) {
  return (list.has_value() && !list->empty()) ? (*list)[index % list->size()] : fallback;
}

std::optional<std::string> SerializeMaskShorthandLayer(
    const MaskImageSource& image, MaskMode mode, const MaskRepeat& repeat,
    const MaskPosition& position, MaskGeometryBox origin, MaskGeometryBox clip,
    const MaskSize& size, MaskComposite composite, const AnimationValueContext& context,
    AnimationResourceBudget* budget) {
  const std::optional<std::string> serializedImage =
      SerializeMaskImageSource(image, context, budget);
  if (!serializedImage) {
    return std::nullopt;
  }
  std::string out = *serializedImage;
  out += " ";
  out += SerializeMaskPosition(position);
  out += " / ";
  out += SerializeMaskSize(size);
  out += " ";
  out += SerializeMaskToken(repeat);
  out += " ";
  out += SerializeMaskToken(origin);
  if (clip != origin) {
    out += " ";
    out += SerializeMaskToken(clip);
  }
  out += " ";
  out += SerializeMaskToken(composite);
  out += " ";
  out += SerializeMaskToken(mode);
  return out;
}

/// Serialize all mask shorthand layers and their eight longhands so discrete/to-only `mask`
/// animations preserve `mask-mode`, `mask-position`, `mask-size`, and additional layers.
std::optional<std::string> SerializeMaskShorthand(const PropertyRegistry& properties,
                                                  const AnimationValueContext& context,
                                                  AnimationResourceBudget* budget) {
  const auto images = properties.maskImage.get();
  const std::size_t layerCount = (images.has_value() && !images->empty()) ? images->size() : 1u;
  if (!budget || layerCount > kMaxRetainedMaskLayers ||
      !budget->reserveSourceBytes(layerCount * 128)) {
    return std::nullopt;
  }
  const auto modes = properties.maskMode.get();
  const auto repeats = properties.maskRepeat.get();
  const auto positions = properties.maskPosition.get();
  const auto origins = properties.maskOrigin.get();
  const auto clips = properties.maskClip.get();
  const auto sizes = properties.maskSize.get();
  const auto composites = properties.maskComposite.get();
  const MaskImageSource defaultImage{};
  const MaskMode defaultMode = MaskMode::MatchSource;
  const MaskRepeat defaultRepeat{};
  const MaskPosition defaultPosition{};
  const MaskGeometryBox defaultBox = MaskGeometryBox::BorderBox;
  const MaskSize defaultSize{};
  const MaskComposite defaultComposite = MaskComposite::Add;

  std::string out;
  for (std::size_t i = 0; i < layerCount; ++i) {
    if (i > 0) {
      out += ", ";
    }
    const std::optional<std::string> layer = SerializeMaskShorthandLayer(
        MaskLayerOrDefault(images, i, defaultImage), MaskLayerOrDefault(modes, i, defaultMode),
        MaskLayerOrDefault(repeats, i, defaultRepeat),
        MaskLayerOrDefault(positions, i, defaultPosition),
        MaskLayerOrDefault(origins, i, defaultBox), MaskLayerOrDefault(clips, i, defaultBox),
        MaskLayerOrDefault(sizes, i, defaultSize),
        MaskLayerOrDefault(composites, i, defaultComposite), context, budget);
    if (!layer) {
      return std::nullopt;
    }
    out += *layer;
  }
  return out;
}

// Keep registry expansion out of the caller to bound browser function-body complexity.
[[gnu::noinline]] std::optional<std::string> StyleValue(const PropertyRegistry& properties,
                                                        std::string_view attribute,
                                                        const AnimationValueContext& context,
                                                        AnimationResourceBudget& budget) {
  if (attribute == "mask") {
    return SerializeMaskShorthand(properties, context, &budget);
  }
  std::optional<std::string> result;
  const auto all = properties.allProperties();
  PropertyRegistry::forEachProperty<0, PropertyRegistry::numProperties()>([&](auto index) {
    const auto& property = std::get<index>(all);
    if (property.name != attribute) {
      return;
    }
    ReadStyleProperty(property, context, budget, result);
  });
  return result;
}

template <typename Component>
std::optional<RcString> ReadReference(Registry& registry, Entity entity) {
  const auto* component = registry.try_get<Component>(entity);
  if (!component) {
    return std::nullopt;
  }
  if constexpr (std::is_same_v<decltype(component->href), RcString>) {
    return component->href;
  } else {
    return component->href ? std::optional(component->href->href) : std::nullopt;
  }
}

}  // namespace

std::optional<RcString> AnimationReferenceValue(Registry& registry, Entity entity) {
  const auto* type = registry.try_get<ElementTypeComponent>(entity);
  switch (type ? type->type() : ElementType::Unknown) {
    case ElementType::Use: {
      const auto* shadow = registry.try_get<ShadowTreeComponent>(entity);
      return shadow ? shadow->mainHref() : std::nullopt;
    }
    case ElementType::LinearGradient:
    case ElementType::RadialGradient: return ReadReference<GradientComponent>(registry, entity);
    case ElementType::Pattern: return ReadReference<PatternComponent>(registry, entity);
    case ElementType::Filter: return ReadReference<FilterComponent>(registry, entity);
    case ElementType::Image: return ReadReference<ImageComponent>(registry, entity);
    case ElementType::FeImage: return ReadReference<FEImageComponent>(registry, entity);
    case ElementType::TextPath: return ReadReference<TextPathComponent>(registry, entity);
    default: {
      const auto* attributes = registry.try_get<donner::components::AttributesComponent>(entity);
      if (!attributes) {
        return std::nullopt;
      }
      if (auto href = attributes->getAttribute("href")) {
        return href;
      }
      return xml::components::FindXLinkAttribute(registry, entity, *attributes, "href");
    }
  }
}

void ConfigureAnimationStyleContext(Registry& registry, Entity target,
                                    AnimationValueContext& context) {
  if (const auto* style = registry.try_get<ComputedStyleComponent>(target);
      style && style->properties()) {
    context.linearRgb = style->properties()->colorInterpolation.getOr(ColorInterpolation::SRGB) ==
                        ColorInterpolation::LinearRGB;
    if (const auto color = style->properties()->color.get()) {
      context.currentColor = color->resolve(context.currentColor, 1);
    }
  }
  const std::optional<Vector2d> viewportSize = context.fontMetrics.viewportSize;
  if (!registry.ctx().contains<FontMetricsProvider>()) {
    auto* fallback = registry.ctx().find<AnimationFallbackFontMetricsState>();
    if (!fallback) {
      fallback = &registry.ctx().emplace<AnimationFallbackFontMetricsState>();
    }
    context.usedFallbackFontMetrics = &fallback->used;
  }
  context.fontMetrics = LayoutSystem::resolveFontMetrics(registry, target, context.viewBox,
                                                         /*needsFontTableMetrics=*/true);
  if (viewportSize && !context.fontMetrics.viewportSize) {
    context.fontMetrics.viewportSize = viewportSize;
  }
}

void ConfigureValueKinds(Registry& registry, Entity target, std::string_view attribute,
                         const AnimationAttributeTraits& traits, AnimationValueContext& context) {
  context.angleValue =
      HasTrait(traits, AttributeTrait::MarkerAngle) && registry.all_of<MarkerComponent>(target);
  context.referenceValue = HasTrait(traits, AttributeTrait::Reference);
  const bool isMaskLengthList = attribute == "mask-size" || attribute == "mask-position";
  context.preserveCalcPercentage = attribute == "stroke-width" || attribute == "stroke-dasharray" ||
                                   attribute == "stroke-dashoffset" || isMaskLengthList;
  context.emitPxForMixedLengths = isMaskLengthList;
  context.preserveCommaLayers = isMaskLengthList;
  context.numberPair = HasTrait(traits, AttributeTrait::NumberPair);
  context.integerValue = HasTrait(traits, AttributeTrait::Integer);
  if (traits.name == "order") {
    // An order above the limit stays unrounded, so it fails closed as an authored one does.
    context.maximumInteger = kMaximumFilterConvolveOrder;
  }
}

/// Whether the animated value of \p attribute is read by a parser that takes `calc()`, so that its
/// font-relative units can be converted there.
bool ReadsAnimatedMath(Registry& registry, Entity target, std::string_view attribute) {
  static constexpr std::array<std::string_view, 5> kStyle = {
      "stroke-width", "stroke-dasharray", "stroke-dashoffset", "letter-spacing", "word-spacing"};
  static constexpr std::array<std::string_view, 4> kSize = {"x", "y", "width", "height"};
  return std::find(kStyle.begin(), kStyle.end(), attribute) != kStyle.end() ||
         (std::find(kSize.begin(), kSize.end(), attribute) != kSize.end() &&
          registry.all_of<SizedElementComponent>(target));
}

AnimationValueContext AnimationContextFor(Registry& registry, Entity target,
                                          std::string_view attribute,
                                          AnimationResourceBudget& budget) {
  AnimationValueContext result;
  const AnimationAttributeTraits& traits = LookupAnimationAttributeTraits(attribute);
  ConfigureValueKinds(registry, target, attribute, traits, result);
  ConfigureNumericContext(registry, target, attribute, traits, result);
  const EntityHandle handle(registry, target);
  // Percentages on a pattern, gradient, marker or mask resolve against the viewport around its
  // definition (not its own `viewBox` or any enclosing `<symbol>` definition).
  const bool usesDefinitionViewport =
      registry.any_of<PatternComponent, GradientComponent, MarkerComponent, MaskComponent>(target);
  result.viewBox = usesDefinitionViewport ? LayoutSystem().getViewBoxAround(handle)
                                          : LayoutSystem().getViewBox(handle);
  if (ResourceUsesBoundingBoxUnits(registry, target, budget)) {
    result.viewBox = Box2d{{0, 0}, {1, 1}};
  }
  result.extent = traits.extent;
  result.keepFontUnits = ReadsAnimatedMath(registry, target, attribute);
  const auto& document = registry.ctx().get<SVGDocumentContext>();
  if (document.canvasSize) {
    result.fontMetrics.viewportSize = Vector2d(*document.canvasSize);
  }
  ConfigureAnimationStyleContext(registry, target, result);
  return result;
}

static std::optional<RcString> AnimationPathData(Registry& registry, Entity target,
                                                 AnimationResourceBudget& budget,
                                                 bool includeAnimationOverride) {
  Property<RcString> data("d");
  if (const auto* path = registry.try_get<PathComponent>(target)) {
    data = path->d;
  }
  if (includeAnimationOverride) {
    if (const auto* animated = registry.try_get<AnimatedValuesComponent>(target);
        animated && animated->overrides.contains("d")) {
      const auto& value = registry.get<AnimatedValuesComponent>(target).overrides.at("d");
      if (value.size() > AnimationResourceBudget::kMaximumPathValueBytes ||
          !budget.reserveSourceBytes(value.size())) {
        return std::nullopt;
      }
      data.substitute(RcString(value));
      data.specificity = css::Specificity::Animation();
    }
  }
  if (const auto* style = registry.try_get<ComputedStyleComponent>(target);
      style && style->properties()) {
    const auto it = style->properties()->unparsedProperties.find("d");
    if (it != style->properties()->unparsedProperties.end()) {
      if (!budget.reserveSourceBytes(style->properties()->complexPropertyBytes())) {
        return std::nullopt;
      }
      const auto params =
          parser::PropertyParseFnParams::Create(it->second.declaration, it->second.specificity,
                                                parser::PropertyParseBehavior::AllowUserUnits);
      if (parser::Parse(
              params,
              [](const auto& params) { return parser::ParsePathDataProperty(params.components()); },
              &data)) {
        return std::nullopt;
      }
    }
  }
  return data.get();
}

std::optional<RcString> CascadedAnimationPathData(Registry& registry, Entity target,
                                                  AnimationResourceBudget& budget) {
  return AnimationPathData(registry, target, budget, true);
}

Lengthd ResolvePreservedBaseLength(const Lengthd& base, std::string_view attribute,
                                   const AnimationValueContext& context) {
  const bool nonNegative = AnimationValueIsNonNegative(attribute);
  if (!base.hasMathExpr()) {
    return (nonNegative && base.value < 0.0) ? Lengthd(0.0, Lengthd::Unit::Px) : base;
  }
  const double evaluated =
      base.mathExpr->evaluate(context.viewBox, context.fontMetrics, context.extent);
  // Treat 0.0 as clamped too: mathExpr may already have minClamp_ = 0.0 from property parsing.
  if (nonNegative && !(evaluated > 0.0)) {
    return Lengthd(0.0, Lengthd::Unit::Px);
  }
  if (!CanParseAnimationLengthSum(base.toRcString())) {
    return std::isfinite(evaluated) ? Lengthd(evaluated, Lengthd::Unit::Px) : base;
  }
  return base;
}

std::optional<std::string> UnresolvedAnimationBaseValue(const UnresolvedStrokeAndSpacing& bases,
                                                        std::string_view attribute,
                                                        const AnimationValueContext& context,
                                                        AnimationResourceBudget& budget) {
  const auto serializeLength = [&](const std::optional<Lengthd>& base) {
    if (!base) {
      return std::optional<std::string>{};
    }
    return SerializeValue(ResolvePreservedBaseLength(*base, attribute, context), context, &budget);
  };
  if (attribute == "stroke-width") {
    return serializeLength(bases.strokeWidth);
  }
  if (attribute == "stroke-dashoffset") {
    return serializeLength(bases.strokeDashoffset);
  }
  if (attribute == "stroke-dasharray") {
    if (!bases.strokeDasharray) {
      return std::nullopt;
    }
    StrokeDasharray resolved;
    resolved.reserve(bases.strokeDasharray->size());
    for (const Lengthd& dash : *bases.strokeDasharray) {
      resolved.push_back(ResolvePreservedBaseLength(dash, attribute, context));
    }
    return SerializeValue(resolved, context, &budget);
  }
  if (attribute == "letter-spacing") {
    return serializeLength(bases.letterSpacing);
  }
  if (attribute == "word-spacing") {
    return serializeLength(bases.wordSpacing);
  }
  return std::nullopt;
}

static std::optional<std::string> CascadedStyleBaseValue(Registry& registry, Entity target,
                                                         std::string_view attribute,
                                                         const AnimationValueContext& context,
                                                         AnimationResourceBudget& budget) {
  const auto* style = registry.try_get<ComputedStyleComponent>(target);
  if (!style || !style->properties()) {
    return std::nullopt;
  }
  if (style->style->unresolvedAnimationBases) {
    if (const auto value = UnresolvedAnimationBaseValue(*style->style->unresolvedAnimationBases,
                                                        attribute, context, budget)) {
      return value;
    }
  }
  if (const auto value = StyleValue(*style->properties(), attribute, context, budget)) {
    return value;
  }
  const auto it = style->properties()->unparsedProperties.find(RcString(attribute));
  if (it == style->properties()->unparsedProperties.end() ||
      !StyleSystem::acceptsSizedElementDeclaration(registry, target, attribute, it->second)) {
    return std::nullopt;
  }
  const std::size_t bytes = style->properties()->complexPropertyBytes();
  if (bytes > AnimationResourceBudget::kMaximumSourceBytes / 6 ||
      !budget.reserveSourceBytes(bytes * 6)) {
    return std::string{};
  }
  std::string value;
  for (const auto& component : it->second.declaration.values) {
    value += component.toCssText();
  }
  return value;
}

static std::optional<std::string> AnimationBaseOrUnderlyingValue(
    Registry& registry, Entity target, std::string_view attribute,
    const AnimationValueContext& context, AnimationResourceBudget& budget,
    bool includeAnimationOverride) {
  if (includeAnimationOverride) {
    const auto* animated = registry.try_get<AnimatedValuesComponent>(target);
    if (animated) {
      if (const auto it = animated->overrides.find(std::string(attribute));
          it != animated->overrides.end()) {
        return budget.reserveSourceBytes(it->second.size()) ? it->second : std::string{};
      }
    }
  }

  if (attribute == "d") {
    if (const auto* path = registry.try_get<PathComponent>(target); path && path->splineOverride) {
      return SerializeAnimationPathGeometry(*path->splineOverride, budget);
    }
    const auto data = AnimationPathData(registry, target, budget, includeAnimationOverride);
    if (!data || data->size() > AnimationResourceBudget::kMaximumPathValueBytes ||
        !budget.reserveSourceBytes(data->size())) {
      return std::nullopt;
    }
    return data->str();
  }
  if (attribute == "offset") {
    if (const auto* stop = registry.try_get<StopComponent>(target)) {
      return SerializeValue(stop->properties.offset, context).value();
    }
  }
  if (auto value = TextPositionBaseValue(registry, target, attribute, context, budget)) {
    return *value;
  }
  if (auto value = TypedPresentationBaseValue(registry, target, attribute, context)) {
    return *value;
  }
  if (auto value = MarkerOrientBaseValue(registry, target, attribute, context)) {
    return *value;
  }
  if (auto value = GeometryBaseValue(registry, target, attribute, context, budget)) {
    return *value;
  }
  if (auto value = LayoutBaseValue(registry, target, attribute, context)) {
    return *value;
  }
  if (auto value = GradientBaseValue(registry, target, attribute, context, budget)) {
    return *value;
  }
  if (auto value = PatternBaseValue(registry, target, attribute, context, budget)) {
    return *value;
  }
  if (auto value = FilterRegionBaseValue(registry, target, attribute, context, budget)) {
    return *value;
  }
  if (auto* sized = registry.try_get<SizedElementComponent>(target)) {
    if (auto value = PropertyValue(sized->properties, attribute, context, true)) {
      return *value;
    }
  }
  if (auto value = FilterReferenceBaseValue(registry, target, attribute, budget)) {
    return *value;
  }
  if (auto value = FilterNumberBaseValue(registry, target, attribute, context, budget)) {
    return *value;
  }
  if (attribute == "href" || attribute == "xlink:href") {
    const auto value = AnimationReferenceValue(registry, target);
    return value && budget.reserveSourceBytes(value->size()) ? value->str() : std::string{};
  }
  if (attribute == "transform" || attribute == "gradientTransform" ||
      attribute == "patternTransform") {
    if (const auto* transform = registry.try_get<TransformComponent>(target);
        transform && transform->transform.specificity == css::Specificity::Override()) {
      if (const auto* value = transform->transform.getStoredValue()) {
        return toSVGTransformString(value->compute(context.viewBox, context.fontMetrics)).str();
      }
    }
  }
  if (auto value = CascadedStyleBaseValue(registry, target, attribute, context, budget)) {
    return *value;
  }
  if (auto* sized = registry.try_get<SizedElementComponent>(target)) {
    if (auto value = PropertyValue(sized->properties, attribute, context)) {
      return *value;
    }
  }
  if (const auto* attributes = registry.try_get<donner::components::AttributesComponent>(target)) {
    if (const auto value = attributes->getAttribute(xml::XMLQualifiedNameRef(attribute))) {
      return budget.reserveSourceBytes(value->size()) ? value->str() : std::string{};
    }
  }
  if (attribute == "transform" || attribute == "gradientTransform" ||
      attribute == "patternTransform") {
    return std::string{};
  }
  if (attribute == "fill" || attribute == "color") {
    return "black";
  }
  if (attribute == "stroke") {
    return "none";
  }
  return "0";
}

std::optional<std::string> UnderlyingAnimationValue(Registry& registry, Entity target,
                                                    std::string_view attribute,
                                                    const AnimationValueContext& context,
                                                    AnimationResourceBudget& budget) {
  return AnimationBaseOrUnderlyingValue(registry, target, attribute, context, budget, true);
}

std::optional<std::string> BaseAnimationValue(Registry& registry, Entity target,
                                              std::string_view attribute,
                                              const AnimationValueContext& context,
                                              AnimationResourceBudget& budget) {
  return AnimationBaseOrUnderlyingValue(registry, target, attribute, context, budget, false);
}

std::shared_ptr<const ContextualLengthRecipe> ContextualLengthFor(Registry& registry, Entity target,
                                                                  std::string_view attribute) {
  if (const auto* shadow = registry.try_get<ShadowEntityComponent>(target)) {
    target = shadow->lightEntity;
  }
  const auto* values = registry.try_get<AnimatedValuesComponent>(target);
  if (!values) {
    return nullptr;
  }
  const auto found = values->contextualLengths.find(std::string(attribute));
  return found == values->contextualLengths.end() ? nullptr : found->second;
}

std::optional<Lengthd> ResolveContextualLength(Registry& registry, Entity target,
                                               std::string_view attribute, Lengthd underlying,
                                               const AnimationValueContext& context) {
  const auto recipe = ContextualLengthFor(registry, target, attribute);
  auto* budget = registry.ctx().find<AnimationResourceBudget>();
  if (!recipe || !budget || !budget->reserveContextualWork(recipe->evaluationWork)) {
    return std::nullopt;
  }
  return SampleContextualLengthRecipe(*recipe, underlying, context);
}

}  // namespace donner::svg::components
