#include "donner/script/DomStyle.h"

#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "donner/base/StringUtils.h"
#include "donner/script/DomCall.h"
#include "donner/script/DomObjects.h"
#include "donner/script/DomStyleSheets.h"
#include "donner/script/InlineStyle.h"
#include "donner/svg/properties/PropertyRegistry.h"

namespace donner::script {

namespace {

using svg::SVGElement;

/// What a `CSSStyleDeclaration` shows: the `style` attribute of an element, or a rule.
class StyleSource {
public:
  /// Get the source of the object that the function was called on. If it is something else, throws
  /// and returns nothing.
  static std::optional<StyleSource> Of(DomCall& call) {
    const JSValueConst rule = call.objects().styleSheets().ruleOfStyle(call.self());
    if (!JS_IsUndefined(rule)) {
      return StyleSource(std::nullopt, rule);
    }
    std::optional<SVGElement> element = call.thisView(ElementView::Style);
    return element ? std::make_optional(StyleSource(std::move(element), JS_UNDEFINED))
                   : std::nullopt;
  }

  /// Get the source for the `style` attribute of an element.
  static StyleSource OfElement(SVGElement element) {
    return StyleSource(std::move(element), JS_UNDEFINED);
  }

  /// Where the declarations come from.
  InlineStyle::Origin origin() const {
    return element_ ? InlineStyle::Origin::Attribute : InlineStyle::Origin::StyleSheet;
  }

  /// Get the declarations.
  InlineStyle read(DomCall& call) const {
    if (element_) {
      return InlineStyle(std::string_view(element_->getAttribute("style").value_or(RcString())));
    }
    // INVARIANT: The text of a rule object can always be parsed, because canBeReadAgain() checks it
    // before the object gets it. So ReadRule() cannot fail here or in write().
    return ReadRule(call, rule_)->declarations();
  }

  /// Replace the declarations. Returns the result of the function.
  JSValue write(DomCall& call, const InlineStyle& style) {
    if (element_) {
      return call.writeAttribute(*element_, "style", style.toText());
    }
    StyleSheetRule rule = *ReadRule(call, rule_);
    rule.setDeclarations(style);
    return WriteRule(call, rule_, rule);
  }

private:
  StyleSource(std::optional<SVGElement> element, JSValueConst rule)
      : element_(std::move(element)), rule_(rule) {}

  std::optional<SVGElement> element_;
  JSValueConst rule_;  ///< Object of the rule. The object of the style owns it.
};

JSValue GetStyle(DomCall& call) {
  return call.thisElement() ? call.objects().view(call.context(), call.self(), ElementView::Style)
                            : JS_EXCEPTION;
}

/// Replace all declarations with the first argument.
JSValue ReplaceStyle(DomCall& call, std::optional<StyleSource> source) {
  const std::optional<std::string> text = source ? call.text(0) : std::nullopt;
  return text ? source->write(call, InlineStyle(*text, source->origin())) : JS_EXCEPTION;
}

JSValue SetStyle(DomCall& call) {
  // SPEC: CSSOM, section 6.7: `style` has `[PutForwards=cssText]`.
  std::optional<SVGElement> element = call.thisElement();
  return element ? ReplaceStyle(call, StyleSource::OfElement(*std::move(element))) : JS_EXCEPTION;
}

JSValue GetCssText(DomCall& call) {
  const std::optional<StyleSource> source = StyleSource::Of(call);
  return source ? call.result(std::string_view(source->read(call).toText())) : JS_EXCEPTION;
}

JSValue SetCssText(DomCall& call) {
  return ReplaceStyle(call, StyleSource::Of(call));
}

JSValue DeclarationCount(DomCall& call) {
  const std::optional<StyleSource> source = StyleSource::Of(call);
  return source ? JS_NewInt64(call.context(),
                              static_cast<std::int64_t>(source->read(call).declarations().size()))
                : JS_EXCEPTION;
}

JSValue DeclarationAt(DomCall& call) {
  const std::optional<StyleSource> source = StyleSource::Of(call);
  std::uint32_t index = 0;
  if (!source || JS_ToUint32(call.context(), &index, call.argument(0)) != 0) {
    return JS_EXCEPTION;
  }
  const InlineStyle style = source->read(call);
  return call.result(index < style.declarations().size()
                         ? std::string_view(style.declarations()[index].name)
                         : std::string_view());
}

JSValue GetPropertyValue(DomCall& call) {
  const std::optional<StyleSource> source = StyleSource::Of(call);
  const std::optional<std::string> name = source ? call.text(0) : std::nullopt;
  return name ? call.result(std::string_view(source->read(call).valueOf(*name))) : JS_EXCEPTION;
}

JSValue GetPropertyPriority(DomCall& call) {
  const std::optional<StyleSource> source = StyleSource::Of(call);
  const std::optional<std::string> name = source ? call.text(0) : std::nullopt;
  if (!name) {
    return JS_EXCEPTION;
  }
  const InlineStyle style = source->read(call);
  const css::Declaration* declaration = style.find(*name);
  const bool isImportant = declaration != nullptr && declaration->important;
  return call.result(std::string_view(isImportant ? "important" : ""));
}

/// Set a property and write the attribute, unless nothing changes.
JSValue ChangeProperty(DomCall& call, StyleSource& source, std::string_view name,
                       std::string_view value, bool isImportant) {
  InlineStyle style = source.read(call);
  return style.set(name, value, isImportant) ? source.write(call, style) : JS_UNDEFINED;
}

JSValue SetProperty(DomCall& call) {
  std::optional<StyleSource> source = StyleSource::Of(call);
  const std::optional<std::string> name = source ? call.text(0) : std::nullopt;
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
  return ChangeProperty(call, *source, *name, *value, isImportant);
}

JSValue RemoveProperty(DomCall& call) {
  std::optional<StyleSource> source = StyleSource::Of(call);
  const std::optional<std::string> name = source ? call.text(0) : std::nullopt;
  if (!name) {
    return JS_EXCEPTION;
  }
  InlineStyle style = source->read(call);
  const std::string value = style.valueOf(*name);
  if (style.remove(*name)) {
    const JSValue result = source->write(call, style);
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
  const std::optional<StyleSource> source = StyleSource::Of(call);
  return source ? call.result(std::string_view(source->read(call).valueOf(NameOfProperty(call))))
                : JS_EXCEPTION;
}

/// Setter of a property such as `strokeWidth`.
JSValue SetNamedProperty(DomCall& call) {
  std::optional<StyleSource> source = StyleSource::Of(call);
  const std::optional<std::string> value = source ? call.textOrEmptyForNull(0) : std::nullopt;
  return value ? ChangeProperty(call, *source, NameOfProperty(call), *value, false) : JS_EXCEPTION;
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
  DomObjects& objects = DomObjects::Of(builder.context());
  objects.styleSheets().setPrototype(ScriptStyleSheets::Prototype::RuleStyle,
                                     JS_DupValue(builder.context(), style));
  objects.setViewPrototype(builder.context(), ElementView::Style, style);
}

}  // namespace donner::script
