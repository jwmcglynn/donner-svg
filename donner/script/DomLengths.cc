#include "donner/script/DomLengths.h"

#include <algorithm>
#include <array>
#include <limits>
#include <optional>
#include <string>
#include <string_view>

#include "donner/base/Box.h"
#include "donner/base/Length.h"
#include "donner/base/RelativeLengthMetrics.h"
#include "donner/script/DomLists.h"
#include "donner/svg/SVGLength.h"
#include "donner/svg/SVGTextContentElement.h"
#include "donner/svg/core/WritingMode.h"
#include "donner/svg/parser/CssAttributeValue.h"
#include "donner/svg/properties/PropertyRegistry.h"

namespace donner::script {

namespace {

using svg::SVGElement;
using Unit = Lengthd::Unit;
using Extent = Lengthd::Extent;

/// How an attribute shows a length.
struct LengthInfo {
  LengthAttribute attribute;
  const char* name;
  Extent extent;    ///< See \ref ExtentOf.
  Lengthd initial;  ///< Value of a missing or invalid attribute.
  bool canBeNegative = true;
};

const LengthInfo& InfoOf(LengthAttribute attribute) {
  using enum LengthAttribute;
  static const auto kInfos = std::to_array<LengthInfo>({
      {X, "x", Extent::X, Lengthd(0)},
      {Y, "y", Extent::Y, Lengthd(0)},
      {Width, "width", Extent::X, Lengthd(0), false},
      {Height, "height", Extent::Y, Lengthd(0), false},
      {Cx, "cx", Extent::X, Lengthd(0)},
      {Cy, "cy", Extent::Y, Lengthd(0)},
      {R, "r", Extent::Mixed, Lengthd(0), false},
      {Rx, "rx", Extent::X, Lengthd(0), false},
      {Ry, "ry", Extent::Y, Lengthd(0), false},
      {X1, "x1", Extent::X, Lengthd(0)},
      {Y1, "y1", Extent::Y, Lengthd(0)},
      {X2, "x2", Extent::X, Lengthd(0)},
      {Y2, "y2", Extent::Y, Lengthd(0)},
      {RefX, "refX", Extent::X, Lengthd(0)},
      {RefY, "refY", Extent::Y, Lengthd(0)},
      {MarkerWidth, "markerWidth", Extent::X, Lengthd(3), false},
      {MarkerHeight, "markerHeight", Extent::Y, Lengthd(3), false},
      {StartOffset, "startOffset", Extent::Mixed, Lengthd(0)},
      {TextLength, "textLength", Extent::X, Lengthd(0), false},
      {RootWidth, "width", Extent::X, Lengthd(100, Unit::Percent), false},
      {RootHeight, "height", Extent::Y, Lengthd(100, Unit::Percent), false},
      {RegionX, "x", Extent::X, Lengthd(-10, Unit::Percent)},
      {RegionY, "y", Extent::Y, Lengthd(-10, Unit::Percent)},
      {RegionWidth, "width", Extent::X, Lengthd(120, Unit::Percent), false},
      {RegionHeight, "height", Extent::Y, Lengthd(120, Unit::Percent), false},
      {PrimitiveX, "x", Extent::X, Lengthd(0, Unit::Percent)},
      {PrimitiveY, "y", Extent::Y, Lengthd(0, Unit::Percent)},
      {PrimitiveWidth, "width", Extent::X, Lengthd(100, Unit::Percent), false},
      {PrimitiveHeight, "height", Extent::Y, Lengthd(100, Unit::Percent), false},
      {LinearX1, "x1", Extent::X, Lengthd(0, Unit::Percent)},
      {LinearY1, "y1", Extent::Y, Lengthd(0, Unit::Percent)},
      {LinearX2, "x2", Extent::X, Lengthd(100, Unit::Percent)},
      {LinearY2, "y2", Extent::Y, Lengthd(0, Unit::Percent)},
      {RadialCx, "cx", Extent::X, Lengthd(50, Unit::Percent)},
      {RadialCy, "cy", Extent::Y, Lengthd(50, Unit::Percent)},
      {RadialR, "r", Extent::Mixed, Lengthd(50, Unit::Percent), false},
      {RadialFx, "fx", Extent::X, Lengthd(50, Unit::Percent)},
      {RadialFy, "fy", Extent::Y, Lengthd(50, Unit::Percent)},
      {RadialFr, "fr", Extent::Mixed, Lengthd(0, Unit::Percent), false},
  });
  return *std::ranges::find(kInfos, attribute, &LengthInfo::attribute);
}

/// A constant of `SVGLength` for a unit. The value of the constant is its index in \ref kUnits.
struct UnitConstant {
  const char* name;
  Unit unit;
};

constexpr std::size_t kUnknownUnit = 0;

// SPEC: SVG 2, section 4.5.2. The first entry stands for all units without a constant.
constexpr std::array kUnits = std::to_array<UnitConstant>({
    {"SVG_LENGTHTYPE_UNKNOWN", Unit::None},
    {"SVG_LENGTHTYPE_NUMBER", Unit::None},
    {"SVG_LENGTHTYPE_PERCENTAGE", Unit::Percent},
    {"SVG_LENGTHTYPE_EMS", Unit::Em},
    {"SVG_LENGTHTYPE_EXS", Unit::Ex},
    {"SVG_LENGTHTYPE_PX", Unit::Px},
    {"SVG_LENGTHTYPE_CM", Unit::Cm},
    {"SVG_LENGTHTYPE_MM", Unit::Mm},
    {"SVG_LENGTHTYPE_IN", Unit::In},
    {"SVG_LENGTHTYPE_PT", Unit::Pt},
    {"SVG_LENGTHTYPE_PC", Unit::Pc},
});

/// Parse the value of a length attribute.
std::optional<Lengthd> ParseLength(std::string_view text, bool canBeNegative) {
  const double minimum = canBeNegative ? -std::numeric_limits<double>::infinity() : 0.0;
  const ParseResult<Lengthd> length = svg::parser::ParseLengthAttributeValue(text, minimum);
  if (!length.hasResult() || (!length.result().hasMathExpr() && length.result().value < minimum)) {
    return std::nullopt;
  }
  return length.result();
}

/// The `SVGLength` that a function was called on.
struct ThisLength {
  std::optional<SVGElement> element;  ///< Nothing for a detached item of a list.
  const LengthInfo& info;             ///< For an item of a list, only its extent counts.
  bool isReadOnly;                    ///< Whether this is `animVal`.
  ScriptListItem* item = nullptr;     ///< The item, if this is one.
};

/// Number of an `SVGLength` for \ref DomObjects::view.
std::size_t LengthIndex(std::size_t attribute, bool isReadOnly) {
  return attribute * 2 + (isReadOnly ? 1 : 0);
}

std::optional<ThisLength> GetThisLength(DomCall& call) {
  if (ScriptListItem* const item = ThisListItem(call, ListItemKind::Length)) {
    const bool isVertical = item->list != nullptr && (item->list->attribute() == ListAttribute::Y ||
                                                      item->list->attribute() == ListAttribute::Dy);
    return ThisLength{ElementOfItem(call, *item),
                      InfoOf(isVertical ? LengthAttribute::Y : LengthAttribute::X),
                      IsReadOnly(*item), item};
  }
  std::optional<SVGElement> element = call.thisView(ElementView::Length);
  if (!element) {
    return std::nullopt;
  }
  const std::size_t index = call.objects().viewAttribute(call.self(), ElementView::Length);
  return ThisLength{*std::move(element), InfoOf(static_cast<LengthAttribute>(index / 2)),
                    index % 2 == 1};
}

/// Same as \ref GetThisLength, for a function that changes the length.
std::optional<ThisLength> GetThisWritableLength(DomCall& call) {
  std::optional<ThisLength> length = GetThisLength(call);
  if (length && length->isReadOnly) {
    call.fail({DomErrorType::NoModificationAllowedError, "The animated value is read-only"});
    return std::nullopt;
  }
  return length;
}

Lengthd ValueOf(const ThisLength& length) {
  if (length.item != nullptr) {
    return length.item->value;
  }
  const std::optional<RcString> text = length.element->getAttribute(length.info.name);
  const std::optional<Lengthd> value =
      text ? ParseLength(*text, length.info.canBeNegative) : std::nullopt;
  if (value) {
    return *value;
  }
  // SPEC: SVG 2, section 14.2.3: without `fx` or `fy`, the focal point follows `cx` or `cy`.
  if (length.info.attribute == LengthAttribute::RadialFx) {
    return ValueOf({length.element, InfoOf(LengthAttribute::RadialCx), length.isReadOnly});
  }
  if (length.info.attribute == LengthAttribute::RadialFy) {
    return ValueOf({length.element, InfoOf(LengthAttribute::RadialCy), length.isReadOnly});
  }
  // SPEC: SVG 2, section 11.10.1: without the attribute, `textLength` is the computed length.
  if (length.info.attribute == LengthAttribute::TextLength) {
    if (const auto content = length.element->tryCast<svg::SVGTextContentElement>()) {
      return Lengthd(content->getComputedTextLength());
    }
  }
  return length.info.initial;
}

/// Get what a percentage of \p length refers to.
Extent ExtentOf(DomCall& call, const ThisLength& length) {
  if (length.info.attribute != LengthAttribute::TextLength) {
    return length.info.extent;
  }
  // INVARIANT: The layout uses the writing mode of the `<text>` for all of its content.
  std::optional<SVGElement> root = length.element;
  while (root && root->type() != svg::ElementType::Text) {
    root = root->parentElement();
  }
  // INVARIANT: The style is valid only while this thread has access to the document.
  const svg::DocumentWriteAccess access = call.document().writeAccess();
  const std::optional<svg::WritingMode> mode =
      root.value_or(*length.element).getComputedStyle().writingMode.get();
  return svg::isVertical(mode.value_or(svg::WritingMode::HorizontalTb)) ? Extent::Y : Extent::X;
}

// SPEC: SVG 2, section 4.5.2, `value`: without an element, percentages refer to 100, and the font
// has its initial size.
double DetachedToUserUnits(const Lengthd& length) {
  return length.toPixels(Box2d({0, 0}, {100, 100}), FontMetrics(), Extent::X);
}

/// Convert \p length to user units.
Expected<double, DomError> ToUserUnits(DomCall& call, const ThisLength& length) {
  const Lengthd value = ValueOf(length);
  return length.element ? svg::LengthToUserUnits(*length.element, value, ExtentOf(call, length))
                        : Expected<double, DomError>(DetachedToUserUnits(value));
}

/// Convert \p length to another unit.
Expected<Lengthd, DomError> ToUnit(DomCall& call, const ThisLength& length, Unit unit) {
  const Lengthd value = ValueOf(length);
  return length.element
             ? svg::ConvertLengthToUnit(*length.element, value, unit, ExtentOf(call, length))
             : Expected<Lengthd, DomError>(Lengthd(
                   DetachedToUserUnits(value) / DetachedToUserUnits(Lengthd(1, unit)), unit));
}

JSValue Write(DomCall& call, ThisLength& length, const Lengthd& value) {
  return length.item != nullptr
             ? WriteListItem(call, *length.item, value)
             : call.writeAttribute(*length.element, length.info.name, value.toRcString());
}

template <bool kReadOnly>
JSValue GetLength(DomCall& call) {
  return GetPartOfView(call, ElementView::AnimatedLength, ElementView::Length,
                       [](std::size_t attribute) { return LengthIndex(attribute, kReadOnly); });
}

JSValue GetUnitType(DomCall& call) {
  const std::optional<ThisLength> length = GetThisLength(call);
  if (!length) {
    return JS_EXCEPTION;
  }
  const Lengthd value = ValueOf(*length);
  const auto it = std::find_if(kUnits.begin() + 1, kUnits.end(), [&](const UnitConstant& unit) {
    return !value.hasMathExpr() && unit.unit == value.unit;
  });
  return JS_NewUint32(call.context(), it != kUnits.end()
                                          ? static_cast<std::uint32_t>(it - kUnits.begin())
                                          : static_cast<std::uint32_t>(kUnknownUnit));
}

JSValue GetValue(DomCall& call) {
  const std::optional<ThisLength> length = GetThisLength(call);
  if (!length) {
    return JS_EXCEPTION;
  }
  const Expected<double, DomError> value = ToUserUnits(call, *length);
  return value.has_value() ? JS_NewFloat64(call.context(), value.value())
                           : call.fail(value.error());
}

JSValue SetValue(DomCall& call) {
  std::optional<ThisLength> length = GetThisWritableLength(call);
  const std::optional<double> value = length ? call.number(0) : std::nullopt;
  return value ? Write(call, *length, Lengthd(*value)) : JS_EXCEPTION;
}

JSValue GetValueInUnits(DomCall& call) {
  const std::optional<ThisLength> length = GetThisLength(call);
  return length ? JS_NewFloat64(call.context(), ValueOf(*length).value) : JS_EXCEPTION;
}

JSValue SetValueInUnits(DomCall& call) {
  std::optional<ThisLength> length = GetThisWritableLength(call);
  const std::optional<double> value = length ? call.number(0) : std::nullopt;
  if (!value) {
    return JS_EXCEPTION;
  }
  // SPEC: SVG 2, section 4.5.2, valueInSpecifiedUnits: a value such as `calc()` becomes a number.
  const Lengthd current = ValueOf(*length);
  return Write(call, *length, Lengthd(*value, current.hasMathExpr() ? Unit::None : current.unit));
}

JSValue GetValueAsString(DomCall& call) {
  const std::optional<ThisLength> length = GetThisLength(call);
  return length ? call.result(std::string_view(ValueOf(*length).toRcString())) : JS_EXCEPTION;
}

JSValue SetValueAsString(DomCall& call) {
  std::optional<ThisLength> length = GetThisWritableLength(call);
  const std::optional<std::string> text = length ? call.text(0) : std::nullopt;
  if (!text) {
    return JS_EXCEPTION;
  }
  const std::optional<Lengthd> value = ParseLength(*text, /*canBeNegative=*/true);
  return value ? Write(call, *length, *value)
               : call.fail({DomErrorType::SyntaxError, "The text is not a length"});
}

/// Get the unit for a constant in the first argument. Throws and returns nothing if there is none.
std::optional<Unit> UnitArgument(DomCall& call) {
  std::uint32_t index = 0;
  if (JS_ToUint32(call.context(), &index, call.argument(0)) < 0) {
    return std::nullopt;
  }
  // SPEC: Web IDL, section 3.2.4: the type of the argument is `unsigned short`.
  index &= std::numeric_limits<std::uint16_t>::max();
  if (index == kUnknownUnit || index >= kUnits.size()) {
    call.fail({DomErrorType::NotSupportedError, "There is no such unit"});
    return std::nullopt;
  }
  return kUnits[index].unit;
}

JSValue NewValueSpecifiedUnits(DomCall& call) {
  std::optional<ThisLength> length = GetThisWritableLength(call);
  const std::optional<Unit> unit = length ? UnitArgument(call) : std::nullopt;
  const std::optional<double> value = unit ? call.number(1) : std::nullopt;
  return value ? Write(call, *length, Lengthd(*value, *unit)) : JS_EXCEPTION;
}

JSValue ConvertToSpecifiedUnits(DomCall& call) {
  const std::optional<Unit> unit = GetThisWritableLength(call) ? UnitArgument(call) : std::nullopt;
  // INVARIANT: Get the length again after the argument. Reading the argument can run a script that
  // takes an item out of its list, and then the item has no element any more.
  std::optional<ThisLength> length = unit ? GetThisWritableLength(call) : std::nullopt;
  if (!length) {
    return JS_EXCEPTION;
  }
  const Expected<Lengthd, DomError> value = ToUnit(call, *length, *unit);
  return value.has_value() ? Write(call, *length, value.value()) : call.fail(value.error());
}

constexpr std::array kAnimatedLengthMembers = {
    Property<&GetLength<true>>("animVal"),
    Property<&GetLength<false>>("baseVal"),
};

constexpr std::array kLengthMembers = {
    Property<&GetUnitType>("unitType"),
    WritableProperty<&GetValue, &SetValue>("value"),
    WritableProperty<&GetValueAsString, &SetValueAsString>("valueAsString"),
    WritableProperty<&GetValueInUnits, &SetValueInUnits>("valueInSpecifiedUnits"),
    Method<&ConvertToSpecifiedUnits, 1>("convertToSpecifiedUnits"),
    Method<&NewValueSpecifiedUnits, 2>("newValueSpecifiedUnits"),
};

}  // namespace

void AddLengthClasses(ClassBuilder& builder) {
  DomObjects& objects = DomObjects::Of(builder.context());
  const JSValue animatedLength = builder.addClass("SVGAnimatedLength", JS_NULL);
  builder.addMembers(animatedLength, kAnimatedLengthMembers);
  const JSValue length = builder.addClass("SVGLength", JS_NULL);
  builder.addMembers(length, kLengthMembers);
  for (std::size_t i = 0; i < kUnits.size(); ++i) {
    builder.addConstant(length, kUnits[i].name, static_cast<int>(i));
  }
  objects.setViewPrototype(builder.context(), ElementView::AnimatedLength, animatedLength);
  objects.listItems().setPrototype(builder.context(), ListItemKind::Length,
                                   JS_DupValue(builder.context(), length));
  objects.setViewPrototype(builder.context(), ElementView::Length, length);
}

}  // namespace donner::script
