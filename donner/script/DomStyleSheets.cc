#include "donner/script/DomStyleSheets.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "donner/base/parser/Url.h"
#include "donner/script/DomObjects.h"
#include "donner/script/ScriptStyleSheets.h"
#include "donner/svg/SVGStyleElement.h"

namespace donner::script {

namespace {

using svg::SVGElement;
using svg::SVGStyleElement;

using Order = StyleSheetRule::Order;
using Prototype = ScriptStyleSheets::Prototype;

bool IsConnected(DomCall& call, const SVGElement& element) {
  SVGElement root = element;
  while (const std::optional<SVGElement> parent = root.parentElement()) {
    root = *parent;
  }
  return root == call.document().svgElement();
}

/// Get \p element as a `<style>` element if it has a sheet.
std::optional<SVGStyleElement> CssStyleOf(DomCall& call, const SVGElement& element) {
  const svg::DocumentReadAccess access = call.document().readAccess();
  std::optional<SVGStyleElement> style = element.tryCast<SVGStyleElement>();
  return style && style->isCssType() && IsConnected(call, element) ? style : std::nullopt;
}

/// Get the `<style>` element of a sheet, if the element still uses it. If not, the sheet gives up
/// the element.
std::optional<SVGStyleElement> OwnerOf(DomCall& call, ScriptSheet& sheet) {
  if (JS_IsNull(sheet.ownerNode)) {
    return std::nullopt;
  }
  const svg::DocumentReadAccess access = call.document().readAccess();
  const std::optional<SVGElement> element =
      call.objects().element(call.document(), sheet.ownerNode);
  const std::optional<SVGStyleElement> style = element ? CssStyleOf(call, *element) : std::nullopt;
  // SPEC: HTML, "update a style block": the element gets a new sheet when its text changes.
  if (style && style->rules().version == sheet.version) {
    return style;
  }
  JS_FreeValue(call.context(), std::exchange(sheet.ownerNode, JS_NULL));
  return std::nullopt;
}

/// Get the sheet that the function was called on, or throw and return null.
ScriptSheet* ThisSheet(DomCall& call) {
  ScriptSheet* const sheet = call.objects().styleSheets().sheet(call.self());
  if (sheet == nullptr) {
    JS_ThrowTypeError(call.context(), "Illegal invocation");
  }
  return sheet;
}

/// Same as \ref ThisSheet, for a function that uses the rules. Throws for the sheet of an `@import`
/// rule.
ScriptSheet* ThisSheetWithRules(DomCall& call) {
  ScriptSheet* const sheet = ThisSheet(call);
  if (sheet != nullptr && !JS_IsNull(sheet->ownerRule)) {
    // SPEC: CSSOM, section 6.1.2: this is the error for a sheet that the script may not read.
    call.fail(DomError{DomErrorType::SecurityError, "The rules of an import are not available"});
    return nullptr;
  }
  return sheet;
}

/// Get the rule that the function was called on, or throw and return null.
ScriptRule* ThisRule(DomCall& call) {
  ScriptRule* const rule = call.objects().styleSheets().rule(call.self());
  if (rule == nullptr) {
    JS_ThrowTypeError(call.context(), "Illegal invocation");
  }
  return rule;
}

void FreeValues(JSContext* context, std::span<const JSValue> values) {
  for (const JSValue value : values) {
    JS_FreeValue(context, value);
  }
}

std::vector<JSValueConst> RulesOf(const ScriptSheet& sheet) {
  return {sheet.rules, sheet.rules + sheet.ruleCount};
}

/**
 * Use rules for the element of a sheet, if there is one.
 *
 * @param call The call.
 * @param sheet The sheet.
 * @param rules Objects of the new rules.
 * @param changed Object of a rule whose text is \p changedText instead of its own, or `undefined`.
 * @param changedText Text of the rule.
 * @return False after throwing, or if the script reached a limit. Nothing changes then.
 */
bool ApplyRules(DomCall& call, ScriptSheet& sheet, std::span<const JSValueConst> rules,
                JSValueConst changed = JS_UNDEFINED, std::string_view changedText = {}) {
  ScriptStyleSheets& styleSheets = call.objects().styleSheets();
  const svg::DocumentWriteAccess access = call.document().writeAccess();
  std::optional<SVGStyleElement> element = OwnerOf(call, sheet);
  if (!element) {
    return true;
  }
  std::string text;
  const ScriptRule* const changedRule = styleSheets.rule(changed);
  for (const JSValueConst object : rules) {
    const ScriptRule* const rule = styleSheets.rule(object);
    text += rule == changedRule ? changedText : std::string_view(rule->text);
  }
  if (!call.objects().engine().countWritten(text.size())) {
    return false;
  }
  const std::optional<std::uint64_t> version = element->setRules(text);
  if (!version) {
    call.fail(DomError{DomErrorType::OperationError, "The style sheets are too large"});
    return false;
  }
  sheet.version = *version;
  return true;
}

/// Create the sheet of an element.
JSValue CreateSheet(DomCall& call, JSValueConst elementObject, const SVGStyleElement& element) {
  JSContext* const context = call.context();
  const ScriptStyleSheets& styleSheets = call.objects().styleSheets();
  const SVGStyleElement::Rules contents = element.rules();
  const std::vector<StyleSheetRule> rules =
      StyleSheetRule::ParseAll(std::string_view(contents.text));

  const JSValue object = styleSheets.createSheet(context);
  if (JS_IsException(object)) {
    return object;
  }
  std::vector<JSValue> created;
  bool succeeded =
      ScriptStyleSheets::ReserveRules(context, *styleSheets.sheet(object), rules.size());
  for (auto it = rules.begin(); succeeded && it != rules.end(); ++it) {
    created.push_back(styleSheets.createRule(context, *it));
    succeeded = !JS_IsException(created.back());
  }
  const std::vector<JSValueConst> owned(created.begin(), created.end());
  succeeded = succeeded && styleSheets.setRules(context, object, owned);
  FreeValues(context, created);
  if (!succeeded) {
    JS_FreeValue(context, object);
    return JS_EXCEPTION;
  }
  ScriptSheet& sheet = *styleSheets.sheet(object);
  sheet.ownerNode = JS_DupValue(context, elementObject);
  sheet.version = contents.version;
  return object;
}

/// Get the sheet of an element, or `null` if it has none.
JSValue SheetOf(DomCall& call, JSValueConst elementObject, const SVGElement& element) {
  DomObjects& objects = call.objects();
  const std::optional<SVGStyleElement> style = CssStyleOf(call, element);
  if (!style) {
    return JS_NULL;
  }
  const JSValueConst current = objects.styleSheetOf(elementObject);
  ScriptSheet* const sheet = objects.styleSheets().sheet(current);
  if (sheet != nullptr && OwnerOf(call, *sheet)) {
    return JS_DupValue(call.context(), current);
  }
  const JSValue created = CreateSheet(call, elementObject, *style);
  if (!JS_IsException(created)) {
    objects.setStyleSheetOf(call.context(), elementObject, JS_DupValue(call.context(), created));
  }
  return created;
}

JSValue CreateMediaList(DomCall& call, std::string_view media) {
  JSContext* const context = call.context();
  std::vector<JSValue> values;
  std::string text;
  for (const std::string& query : SplitMediaQueries(media)) {
    const JSValue value = call.result(std::string_view(query));
    if (JS_IsException(value)) {
      FreeValues(context, values);
      return value;
    }
    text += (values.empty() ? "" : ", ") + query;
    values.push_back(value);
  }
  const JSValue list =
      call.objects().styleSheets().createList(context, Prototype::MediaList, values);
  const JSValue mediaText = JS_IsException(list) ? list : call.result(std::string_view(text));
  // INVARIANT: The text belongs to the list. A function that joins the queries would run for as
  // long as the script says, because the script can change the array.
  if (JS_IsException(mediaText) ||
      JS_DefinePropertyValueStr(context, list, "mediaText", mediaText, 0) < 0) {
    JS_FreeValue(context, list);
    return JS_EXCEPTION;
  }
  return list;
}

JSValue GetType(DomCall& call) {
  return ThisSheet(call) != nullptr ? call.result(std::string_view("text/css")) : JS_EXCEPTION;
}

/// Read the rule of the sheet of an `@import` rule.
std::optional<StyleSheetRule> OwnerRuleOf(DomCall& call, const ScriptSheet& sheet) {
  return JS_IsNull(sheet.ownerRule) ? std::nullopt : ReadRule(call, sheet.ownerRule);
}

JSValue GetHref(DomCall& call) {
  const ScriptSheet* const sheet = ThisSheet(call);
  if (sheet == nullptr) {
    return JS_EXCEPTION;
  }
  const std::optional<StyleSheetRule> rule = OwnerRuleOf(call, *sheet);
  if (!rule) {
    return JS_NULL;
  }
  const std::optional<parser::Url> base = parser::Url::Parse(call.document().documentUrl());
  const std::optional<parser::Url> url =
      parser::Url::Parse(rule->importUrl(), base ? &*base : nullptr);
  return call.result(std::string_view(url ? url->href() : rule->importUrl()));
}

JSValue GetOwnerNode(DomCall& call) {
  ScriptSheet* const sheet = ThisSheet(call);
  if (sheet == nullptr) {
    return JS_EXCEPTION;
  }
  return OwnerOf(call, *sheet) ? JS_DupValue(call.context(), sheet->ownerNode) : JS_NULL;
}

JSValue GetOwnerRule(DomCall& call) {
  const ScriptSheet* const sheet = ThisSheet(call);
  return sheet != nullptr ? JS_DupValue(call.context(), sheet->ownerRule) : JS_EXCEPTION;
}

JSValue GetParentStyleSheet(DomCall& call) {
  const ScriptSheet* const sheet = ThisSheet(call);
  if (sheet == nullptr) {
    return JS_EXCEPTION;
  }
  const ScriptRule* const rule = call.objects().styleSheets().rule(sheet->ownerRule);
  return rule != nullptr ? JS_DupValue(call.context(), rule->sheet) : JS_NULL;
}

JSValue GetTitle(DomCall& call) {
  ScriptSheet* const sheet = ThisSheet(call);
  if (sheet == nullptr) {
    return JS_EXCEPTION;
  }
  const std::optional<SVGStyleElement> element = OwnerOf(call, *sheet);
  const RcString title = element ? element->title() : RcString();
  // SPEC: CSSOM, section 6.2: the title is null if it is the empty string.
  return title.empty() ? JS_NULL : call.result(std::string_view(title));
}

JSValue GetSheetMedia(DomCall& call) {
  ScriptSheet* const sheet = ThisSheet(call);
  if (sheet == nullptr) {
    return JS_EXCEPTION;
  }
  if (const std::optional<StyleSheetRule> rule = OwnerRuleOf(call, *sheet)) {
    return CreateMediaList(call, rule->importMedia());
  }
  const std::optional<SVGStyleElement> element = OwnerOf(call, *sheet);
  return CreateMediaList(call, std::string_view(element ? element->media() : RcString()));
}

JSValue GetDisabled(DomCall& call) {
  ScriptSheet* const sheet = ThisSheet(call);
  if (sheet == nullptr) {
    return JS_EXCEPTION;
  }
  const std::optional<SVGStyleElement> element = OwnerOf(call, *sheet);
  return call.result(element && element->disabled());
}

JSValue SetDisabled(DomCall& call) {
  const bool isDisabled = JS_ToBool(call.context(), call.argument(0)) != 0;
  ScriptSheet* const sheet = ThisSheet(call);
  if (sheet == nullptr) {
    return JS_EXCEPTION;
  }
  if (!JS_IsNull(sheet->ownerRule)) {
    return call.fail(
        DomError{DomErrorType::NotSupportedError, "An imported sheet cannot be disabled"});
  }
  if (std::optional<SVGStyleElement> element = OwnerOf(call, *sheet)) {
    element->setDisabled(isDisabled);
  }
  return JS_UNDEFINED;
}

JSValue GetCssRules(DomCall& call) {
  const ScriptSheet* const sheet = ThisSheetWithRules(call);
  return sheet != nullptr ? JS_DupValue(call.context(), sheet->ruleList) : JS_EXCEPTION;
}

/// Whether an `@namespace` rule can be inserted or removed while there is a rule of this kind.
bool CanBeWithNamespaces(Order order) {
  return order == Order::Import || order == Order::Namespace;
}

/// Check that a rule can be inserted, and return the error if not.
std::optional<DomError> CheckInsertion(const DomCall& call, const ScriptSheet& sheet,
                                       const std::optional<StyleSheetRule>& rule,
                                       std::uint32_t index) {
  if (index > sheet.ruleCount) {
    return DomError{DomErrorType::IndexSizeError, "There are fewer rules"};
  }
  if (!rule || !rule->canBeReadAgain()) {
    return DomError{DomErrorType::SyntaxError, "The text is not one valid rule"};
  }
  std::vector<Order> orders;
  for (const JSValueConst object : RulesOf(sheet)) {
    orders.push_back(call.objects().styleSheets().rule(object)->order);
  }
  const bool hasOtherRules = !std::ranges::all_of(orders, CanBeWithNamespaces);
  orders.insert(orders.begin() + index, rule->order());
  if (!IsValidOrder(orders)) {
    return DomError{DomErrorType::HierarchyRequestError, "The rule cannot be at this place"};
  }
  // SPEC: CSSOM, section 6.4, "insert a CSS rule", step 7.
  if (rule->order() == Order::Namespace && hasOtherRules) {
    return DomError{DomErrorType::InvalidStateError, "The sheet has rules that use namespaces"};
  }
  return std::nullopt;
}

/// Insert a rule for which \ref CheckInsertion returned no error.
JSValue InsertCheckedRule(DomCall& call, ScriptSheet& sheet, const StyleSheetRule& rule,
                          std::uint32_t index) {
  JSContext* const context = call.context();
  const ScriptStyleSheets& styleSheets = call.objects().styleSheets();
  const JSValue object = styleSheets.createRule(context, rule);
  if (JS_IsException(object)) {
    return object;
  }
  std::vector<JSValueConst> rules = RulesOf(sheet);
  rules.insert(rules.begin() + index, object);
  const bool succeeded = ScriptStyleSheets::ReserveRules(context, sheet, rules.size()) &&
                         ApplyRules(call, sheet, rules) &&
                         styleSheets.setRules(context, call.self(), rules);
  JS_FreeValue(context, object);
  return succeeded ? JS_NewUint32(context, index) : JS_EXCEPTION;
}

JSValue InsertRule(DomCall& call) {
  const std::optional<std::string> text = call.text(0);
  std::uint32_t index = 0;
  if (!text || (!JS_IsUndefined(call.argument(1)) &&
                JS_ToUint32(call.context(), &index, call.argument(1)) != 0)) {
    return JS_EXCEPTION;
  }
  ScriptSheet* const sheet = ThisSheetWithRules(call);
  if (sheet == nullptr) {
    return JS_EXCEPTION;
  }
  const std::optional<StyleSheetRule> rule = StyleSheetRule::Parse(*text);
  const std::optional<DomError> error = CheckInsertion(call, *sheet, rule, index);
  return error ? call.fail(*error) : InsertCheckedRule(call, *sheet, *rule, index);
}

JSValue DeleteRule(DomCall& call) {
  JSContext* const context = call.context();
  std::uint32_t index = 0;
  if (JS_ToUint32(context, &index, call.argument(0)) != 0) {
    return JS_EXCEPTION;
  }
  ScriptSheet* const sheet = ThisSheetWithRules(call);
  if (sheet == nullptr) {
    return JS_EXCEPTION;
  }
  if (index >= sheet->ruleCount) {
    return call.fail(DomError{DomErrorType::IndexSizeError, "There is no rule with this index"});
  }
  const ScriptStyleSheets& styleSheets = call.objects().styleSheets();
  std::vector<JSValueConst> rules = RulesOf(*sheet);
  // SPEC: CSSOM, section 6.4, "remove a CSS rule", step 4.
  if (styleSheets.rule(rules[index])->order == Order::Namespace &&
      !std::ranges::all_of(rules, [&styleSheets](JSValueConst object) {
        return CanBeWithNamespaces(styleSheets.rule(object)->order);
      })) {
    return call.fail(
        DomError{DomErrorType::InvalidStateError, "The sheet has rules that use namespaces"});
  }
  rules.erase(rules.begin() + index);
  return ApplyRules(call, *sheet, rules) && styleSheets.setRules(context, call.self(), rules)
             ? JS_UNDEFINED
             : JS_EXCEPTION;
}

JSValue GetRuleType(DomCall& call) {
  if (ThisRule(call) == nullptr) {
    return JS_EXCEPTION;
  }
  const std::optional<StyleSheetRule> rule = ReadRule(call, call.self());
  return rule ? JS_NewInt32(call.context(), static_cast<int>(rule->type())) : JS_EXCEPTION;
}

JSValue GetRuleText(DomCall& call) {
  const std::optional<StyleSheetRule> rule = ReadRule(call, call.self());
  return rule ? call.result(std::string_view(rule->cssText())) : JS_EXCEPTION;
}

JSValue IgnoreRuleText(DomCall& call) {
  // SPEC: CSSOM, section 6.4.2: setting `cssText` does nothing.
  return ThisRule(call) != nullptr ? JS_UNDEFINED : JS_EXCEPTION;
}

JSValue GetParentRule(DomCall& call) {
  return ThisRule(call) != nullptr ? JS_NULL : JS_EXCEPTION;
}

JSValue GetRuleSheet(DomCall& call) {
  const ScriptRule* const rule = ThisRule(call);
  return rule != nullptr ? JS_DupValue(call.context(), rule->sheet) : JS_EXCEPTION;
}

/// Read the rule that the function was called on. Throws and returns nothing if it is of another
/// type.
std::optional<StyleSheetRule> ThisRuleOfType(DomCall& call, StyleSheetRule::Type type) {
  std::optional<StyleSheetRule> rule = ReadRule(call, call.self());
  if (rule && rule->type() != type) {
    JS_ThrowTypeError(call.context(), "Illegal invocation");
    return std::nullopt;
  }
  return rule;
}

JSValue GetSelectorText(DomCall& call) {
  const std::optional<StyleSheetRule> rule = ThisRuleOfType(call, StyleSheetRule::Type::Style);
  return rule ? call.result(std::string_view(rule->selector())) : JS_EXCEPTION;
}

JSValue SetSelectorText(DomCall& call) {
  const std::optional<std::string> text = call.text(0);
  std::optional<StyleSheetRule> rule =
      text ? ThisRuleOfType(call, StyleSheetRule::Type::Style) : std::nullopt;
  if (!rule) {
    return JS_EXCEPTION;
  }
  // SPEC: CSSOM, section 6.4.3: a selector that is not valid changes nothing.
  return rule->setSelector(*text) ? WriteRule(call, call.self(), *rule) : JS_UNDEFINED;
}

JSValue GetRuleStyle(DomCall& call) {
  return ThisRuleOfType(call, StyleSheetRule::Type::Style)
             ? call.objects().styleSheets().style(call.context(), call.self())
             : JS_EXCEPTION;
}

JSValue SetRuleStyle(DomCall& call) {
  // SPEC: CSSOM, section 6.4.3: `style` has `[PutForwards=cssText]`.
  const std::optional<std::string> text = call.text(0);
  std::optional<StyleSheetRule> rule =
      text ? ThisRuleOfType(call, StyleSheetRule::Type::Style) : std::nullopt;
  if (!rule) {
    return JS_EXCEPTION;
  }
  rule->setDeclarations(InlineStyle(*text, InlineStyle::Origin::StyleSheet));
  return WriteRule(call, call.self(), *rule);
}

JSValue GetImportHref(DomCall& call) {
  const std::optional<StyleSheetRule> rule = ThisRuleOfType(call, StyleSheetRule::Type::Import);
  return rule ? call.result(std::string_view(rule->importUrl())) : JS_EXCEPTION;
}

JSValue GetImportMedia(DomCall& call) {
  const std::optional<StyleSheetRule> rule = ThisRuleOfType(call, StyleSheetRule::Type::Import);
  return rule ? CreateMediaList(call, rule->importMedia()) : JS_EXCEPTION;
}

JSValue GetImportSheet(DomCall& call) {
  if (!ThisRuleOfType(call, StyleSheetRule::Type::Import)) {
    return JS_EXCEPTION;
  }
  JSContext* const context = call.context();
  const ScriptStyleSheets& styleSheets = call.objects().styleSheets();
  ScriptRule& rule = *styleSheets.rule(call.self());
  if (JS_IsUndefined(rule.imported)) {
    const JSValue sheet = styleSheets.createSheet(context);
    if (JS_IsException(sheet)) {
      return sheet;
    }
    styleSheets.sheet(sheet)->ownerRule = JS_DupValue(context, call.self());
    rule.imported = sheet;
  }
  return JS_DupValue(context, rule.imported);
}

JSValue ItemOfList(DomCall& call) {
  std::uint32_t index = 0;
  if (JS_ToUint32(call.context(), &index, call.argument(0)) != 0) {
    return JS_EXCEPTION;
  }
  const JSValue value = JS_GetPropertyUint32(call.context(), call.self(), index);
  return JS_IsUndefined(value) ? JS_NULL : value;
}

constexpr std::array kStyleSheetMembers = {
    WritableProperty<&GetDisabled, &SetDisabled>("disabled"),
    Property<&GetHref>("href"),
    Property<&GetSheetMedia>("media"),
    Property<&GetOwnerNode>("ownerNode"),
    Property<&GetParentStyleSheet>("parentStyleSheet"),
    Property<&GetTitle>("title"),
    Property<&GetType>("type"),
};

constexpr std::array kCssStyleSheetMembers = {
    Property<&GetCssRules>("cssRules"),
    Property<&GetOwnerRule>("ownerRule"),
    Method<&DeleteRule, 1>("deleteRule"),
    Method<&InsertRule, 1>("insertRule"),
};

constexpr std::array kRuleMembers = {
    WritableProperty<&GetRuleText, &IgnoreRuleText>("cssText"),
    Property<&GetParentRule>("parentRule"),
    Property<&GetRuleSheet>("parentStyleSheet"),
    Property<&GetRuleType>("type"),
};

constexpr std::array kStyleRuleMembers = {
    WritableProperty<&GetSelectorText, &SetSelectorText>("selectorText"),
    WritableProperty<&GetRuleStyle, &SetRuleStyle>("style"),
};

constexpr std::array kImportRuleMembers = {
    Property<&GetImportHref>("href"),
    Property<&GetImportMedia>("media"),
    Property<&GetImportSheet>("styleSheet"),
};

constexpr std::array kListMembers = {Method<&ItemOfList, 1>("item")};

struct RuleTypeName {
  const char* name;
  int value;
};

// SPEC: CSSOM, section 6.4.2, CSS Animations, section 6.2, CSS Counter Styles, section 9.1, and CSS
// Conditional Rules, section 6.1.
constexpr std::array kRuleTypeNames = {
    RuleTypeName{"STYLE_RULE", 1},          RuleTypeName{"CHARSET_RULE", 2},
    RuleTypeName{"IMPORT_RULE", 3},         RuleTypeName{"MEDIA_RULE", 4},
    RuleTypeName{"FONT_FACE_RULE", 5},      RuleTypeName{"PAGE_RULE", 6},
    RuleTypeName{"KEYFRAMES_RULE", 7},      RuleTypeName{"KEYFRAME_RULE", 8},
    RuleTypeName{"MARGIN_RULE", 9},         RuleTypeName{"NAMESPACE_RULE", 10},
    RuleTypeName{"COUNTER_STYLE_RULE", 11}, RuleTypeName{"SUPPORTS_RULE", 12},
};

}  // namespace

std::optional<StyleSheetRule> ReadRule(DomCall& call, JSValueConst ruleObject) {
  const ScriptRule* const rule = call.objects().styleSheets().rule(ruleObject);
  std::optional<StyleSheetRule> result =
      rule != nullptr ? StyleSheetRule::Parse(rule->text) : std::nullopt;
  if (!result) {
    JS_ThrowTypeError(call.context(), "Illegal invocation");
  }
  return result;
}

JSValue WriteRule(DomCall& call, JSValueConst ruleObject, const StyleSheetRule& rule) {
  ScriptStyleSheets& styleSheets = call.objects().styleSheets();
  ScriptRule& changed = *styleSheets.rule(ruleObject);
  // INVARIANT: The text of a rule object can always be parsed.
  if (!rule.canBeReadAgain()) {
    return call.fail(DomError{DomErrorType::OperationError, "The rule is too large"});
  }
  const std::string text = rule.toText();
  // INVARIANT: Get all memory before the sheet of the element changes, so that both stay the same.
  char* const copy = js_strndup(call.context(), text.data(), text.size());
  if (copy == nullptr) {
    return JS_EXCEPTION;
  }
  ScriptSheet* const sheet = styleSheets.sheet(changed.sheet);
  if (sheet != nullptr && !ApplyRules(call, *sheet, RulesOf(*sheet), ruleObject, text)) {
    js_free(call.context(), copy);
    return JS_EXCEPTION;
  }
  js_free(call.context(), std::exchange(changed.text, copy));
  return JS_UNDEFINED;
}

JSValue GetSheet(DomCall& call) {
  const std::optional<SVGElement> element = call.thisElement();
  return element ? SheetOf(call, call.self(), *element) : JS_EXCEPTION;
}

JSValue StyleSheetsOf(DomCall& call, const std::vector<SVGElement>& elements) {
  JSContext* const context = call.context();
  std::vector<JSValue> sheets;
  for (const SVGElement& element : elements) {
    const JSValue object = call.objects().wrap(context, element);
    const JSValue sheet = JS_IsException(object) ? JS_EXCEPTION : SheetOf(call, object, element);
    JS_FreeValue(context, object);
    if (JS_IsException(sheet)) {
      FreeValues(context, sheets);
      return JS_EXCEPTION;
    }
    if (!JS_IsNull(sheet)) {
      sheets.push_back(sheet);
    }
  }
  return call.objects().styleSheets().createList(context, Prototype::SheetList, sheets);
}

void AddStyleSheetFunctions(ClassBuilder& builder) {
  JSContext* const context = builder.context();
  ScriptStyleSheets& styleSheets = DomObjects::Of(context).styleSheets();

  const JSValue styleSheet = builder.addClass("StyleSheet", JS_NULL);
  const JSValue cssStyleSheet = builder.addClass("CSSStyleSheet", styleSheet);
  builder.addMembers(styleSheet, kStyleSheetMembers);
  builder.addMembers(cssStyleSheet, kCssStyleSheetMembers);
  styleSheets.setPrototype(Prototype::Sheet, cssStyleSheet);
  JS_FreeValue(context, styleSheet);

  const JSValue rule = builder.addClass("CSSRule", JS_NULL);
  const JSValue styleRule = builder.addClass("CSSStyleRule", rule);
  const JSValue importRule = builder.addClass("CSSImportRule", rule);
  builder.addMembers(rule, kRuleMembers);
  builder.addMembers(styleRule, kStyleRuleMembers);
  builder.addMembers(importRule, kImportRuleMembers);
  for (const RuleTypeName& type : kRuleTypeNames) {
    builder.addConstant(rule, type.name, type.value);
  }
  styleSheets.setPrototype(Prototype::Rule, rule);
  styleSheets.setPrototype(Prototype::StyleRule, styleRule);
  styleSheets.setPrototype(Prototype::ImportRule, importRule);

  const JSValue array = JS_NewArray(context);
  const JSValue arrayPrototype = JS_GetPrototype(context, array);
  JS_FreeValue(context, array);
  const auto addList = [&](const char* name, Prototype kind, std::span<const Member> members) {
    const JSValue list = builder.addClass(name, arrayPrototype);
    builder.addMembers(list, members);
    styleSheets.setPrototype(kind, list);
  };
  addList("CSSRuleList", Prototype::RuleList, kListMembers);
  addList("MediaList", Prototype::MediaList, kListMembers);
  addList("StyleSheetList", Prototype::SheetList, kListMembers);
  JS_FreeValue(context, arrayPrototype);
}

}  // namespace donner::script
