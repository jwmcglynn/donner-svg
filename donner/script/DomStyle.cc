#include "donner/script/DomStyle.h"

#include <array>
#include <optional>
#include <string>
#include <string_view>

#include "donner/base/StringUtils.h"
#include "donner/script/DomCall.h"
#include "donner/script/DomObjects.h"
#include "donner/script/InlineStyle.h"
#include "donner/svg/properties/PropertyRegistry.h"

namespace donner::script {

namespace {

using svg::SVGElement;

InlineStyle StyleOf(const SVGElement& element) {
  return InlineStyle(std::string_view(element.getAttribute("style").value_or(RcString())));
}

std::string_view ValueOf(const InlineStyle& style, std::string_view name) {
  const InlineStyle::Declaration* declaration = style.find(name);
  return declaration != nullptr ? std::string_view(declaration->text) : std::string_view();
}

JSValue GetStyle(DomCall& call) {
  return call.thisElement() ? call.objects().view(call.context(), call.self(), ElementView::Style)
                            : JS_EXCEPTION;
}

/// Replace all declarations of \p element with the first argument.
JSValue ReplaceStyle(DomCall& call, std::optional<SVGElement> element) {
  const std::optional<std::string> text = element ? call.text(0) : std::nullopt;
  return text ? call.writeAttribute(*element, "style", InlineStyle(*text).toText()) : JS_EXCEPTION;
}

JSValue SetStyle(DomCall& call) {
  // SPEC: CSSOM, section 6.7: `style` has `[PutForwards=cssText]`.
  return ReplaceStyle(call, call.thisElement());
}

JSValue GetCssText(DomCall& call) {
  const std::optional<SVGElement> element = call.thisView(ElementView::Style);
  return element ? call.result(std::string_view(StyleOf(*element).toText())) : JS_EXCEPTION;
}

JSValue SetCssText(DomCall& call) {
  return ReplaceStyle(call, call.thisView(ElementView::Style));
}

JSValue DeclarationCount(DomCall& call) {
  const std::optional<SVGElement> element = call.thisView(ElementView::Style);
  return element ? JS_NewInt64(call.context(),
                               static_cast<std::int64_t>(StyleOf(*element).declarations().size()))
                 : JS_EXCEPTION;
}

JSValue DeclarationAt(DomCall& call) {
  const std::optional<SVGElement> element = call.thisView(ElementView::Style);
  std::uint32_t index = 0;
  if (!element || JS_ToUint32(call.context(), &index, call.argument(0)) != 0) {
    return JS_EXCEPTION;
  }
  const InlineStyle style = StyleOf(*element);
  return call.result(index < style.declarations().size()
                         ? std::string_view(style.declarations()[index].name)
                         : std::string_view());
}

JSValue GetPropertyValue(DomCall& call) {
  const std::optional<SVGElement> element = call.thisView(ElementView::Style);
  const std::optional<std::string> name = element ? call.text(0) : std::nullopt;
  return name ? call.result(ValueOf(StyleOf(*element), *name)) : JS_EXCEPTION;
}

JSValue GetPropertyPriority(DomCall& call) {
  const std::optional<SVGElement> element = call.thisView(ElementView::Style);
  const std::optional<std::string> name = element ? call.text(0) : std::nullopt;
  if (!name) {
    return JS_EXCEPTION;
  }
  const InlineStyle style = StyleOf(*element);
  const InlineStyle::Declaration* declaration = style.find(*name);
  const bool isImportant = declaration != nullptr && declaration->isImportant;
  return call.result(std::string_view(isImportant ? "important" : ""));
}

/// Set a property and write the attribute, unless nothing changes.
JSValue ChangeProperty(DomCall& call, SVGElement& element, std::string_view name,
                       std::string_view value, bool isImportant) {
  InlineStyle style = StyleOf(element);
  return style.set(name, value, isImportant) ? call.writeAttribute(element, "style", style.toText())
                                             : JS_UNDEFINED;
}

JSValue SetProperty(DomCall& call) {
  std::optional<SVGElement> element = call.thisView(ElementView::Style);
  const std::optional<std::string> name = element ? call.text(0) : std::nullopt;
  const std::optional<std::string> value = name ? call.textOrEmptyForNull(1) : std::nullopt;
  const std::optional<std::string> priority = value ? call.textOrEmpty(2) : std::nullopt;
  if (!priority) {
    return JS_EXCEPTION;
  }
  const bool isImportant = StringUtils::EqualsLowercase(*priority, std::string_view("important"));
  // SPEC: CSSOM, section 6.6.1, setProperty(): the empty value comes before the check of the
  // priority.
  if (!value->empty() && !isImportant && !priority->empty()) {
    return JS_UNDEFINED;
  }
  return ChangeProperty(call, *element, *name, *value, isImportant);
}

JSValue RemoveProperty(DomCall& call) {
  std::optional<SVGElement> element = call.thisView(ElementView::Style);
  const std::optional<std::string> name = element ? call.text(0) : std::nullopt;
  if (!name) {
    return JS_EXCEPTION;
  }
  InlineStyle style = StyleOf(*element);
  const std::string value(ValueOf(style, *name));
  if (style.remove(*name)) {
    const JSValue result = call.writeAttribute(*element, "style", style.toText());
    if (JS_IsException(result)) {
      return result;
    }
  }
  return call.result(std::string_view(value));
}

std::string_view NameOfProperty(const DomCall& call) {
  return svg::PropertyRegistry::supportedPropertyNames()[static_cast<std::size_t>(
      call.functionIndex())];
}

/// Getter of a property such as `strokeWidth`.
JSValue GetNamedProperty(DomCall& call) {
  const std::optional<SVGElement> element = call.thisView(ElementView::Style);
  return element ? call.result(ValueOf(StyleOf(*element), NameOfProperty(call))) : JS_EXCEPTION;
}

/// Setter of a property such as `strokeWidth`.
JSValue SetNamedProperty(DomCall& call) {
  std::optional<SVGElement> element = call.thisView(ElementView::Style);
  const std::optional<std::string> value = element ? call.textOrEmptyForNull(0) : std::nullopt;
  return value ? ChangeProperty(call, *element, NameOfProperty(call), *value, false) : JS_EXCEPTION;
}

constexpr std::array kElementStyleMembers = {
    WritableProperty<&GetStyle, &SetStyle>("style"),
};

constexpr std::array kStyleMembers = {
    Property<&DeclarationCount>("length"),
    WritableProperty<&GetCssText, &SetCssText>("cssText"),
    Method<&DeclarationAt, 1>("item"),
    Method<&GetPropertyPriority, 1>("getPropertyPriority"),
    Method<&GetPropertyValue, 1>("getPropertyValue"),
    Method<&RemoveProperty, 1>("removeProperty"),
    Method<&SetProperty, 2>("setProperty"),
};

void AddNamedProperty(ClassBuilder& builder, JSValueConst prototype, const std::string& name,
                      int index) {
  JSContext* const context = builder.context();
  builder.addProperty(prototype, name.c_str(),
                      JS_NewCFunctionMagic(context, &DomCall::InvokeIndexed<&GetNamedProperty>,
                                           name.c_str(), 0, JS_CFUNC_generic_magic, index),
                      JS_NewCFunctionMagic(context, &DomCall::InvokeIndexed<&SetNamedProperty>,
                                           name.c_str(), 1, JS_CFUNC_generic_magic, index));
}

}  // namespace

void AddStyleFunctions(ClassBuilder& builder, JSValueConst element) {
  const JSValue style = builder.addClass("CSSStyleDeclaration", JS_NULL);
  builder.addMembers(element, kElementStyleMembers);
  builder.addMembers(style, kStyleMembers);

  int index = 0;
  for (const std::string_view name : svg::PropertyRegistry::supportedPropertyNames()) {
    const std::string scriptName = ScriptNameOfProperty(name);
    AddNamedProperty(builder, style, scriptName, index);
    if (scriptName != name) {
      AddNamedProperty(builder, style, std::string(name), index);
    }
    ++index;
  }
  DomObjects::Of(builder.context()).setViewPrototype(builder.context(), ElementView::Style, style);
}

}  // namespace donner::script
