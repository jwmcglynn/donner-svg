#include "donner/script/DomFunctions.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

#include "donner/base/StringUtils.h"
#include "donner/base/xml/XMLQualifiedName.h"
#include "donner/script/ClassBuilder.h"
#include "donner/script/DomCall.h"
#include "donner/script/DomEvents.h"
#include "donner/script/DomStyle.h"
#include "donner/script/ScriptTimers.h"
#include "donner/svg/SVGSVGElement.h"

namespace donner::script {

namespace {

using svg::SVGElement;
using xml::XMLQualifiedName;
using xml::XMLQualifiedNameRef;

using Elements = std::vector<SVGElement>;

constexpr std::string_view kSvgNamespaceUri = "http://www.w3.org/2000/svg";
constexpr std::string_view kXmlNamespaceUri = "http://www.w3.org/XML/1998/namespace";
constexpr std::string_view kXmlnsNamespaceUri = "http://www.w3.org/2000/xmlns/";

/// Split a qualified name at its colon. A name that is not valid stays whole, so that the DOM
/// functions refuse it.
XMLQualifiedName SplitName(std::string_view name) {
  const std::size_t colon = name.find(':');
  if (colon == std::string_view::npos || colon == 0 || colon + 1 == name.size()) {
    return XMLQualifiedName(name);
  }
  return XMLQualifiedName(RcString(name.substr(0, colon)), RcString(name.substr(colon + 1)));
}

std::string JoinName(const XMLQualifiedNameRef& name) {
  std::string result(std::string_view(name.namespacePrefix));
  if (!result.empty()) {
    result += ':';
  }
  result += std::string_view(name.name);
  return result;
}

constexpr std::string_view kWhitespace = " \t\n\f\r";

/// Call \p visit with each name in a list with spaces, until it returns false.
void ForEachName(std::string_view text, const auto& visit) {
  while (true) {
    text.remove_prefix(std::min(text.find_first_not_of(kWhitespace), text.size()));
    const std::size_t length = std::min(text.find_first_of(kWhitespace), text.size());
    if (text.empty() || !visit(text.substr(0, length))) {
      return;
    }
    text.remove_prefix(length);
  }
}

/// Finds the elements that have all classes of a list. The time grows with the length of the list
/// plus the length of all `class` attributes, and not with their product.
class ClassMatcher {
public:
  /// Constructor. \p names is a list with spaces.
  ClassMatcher(ScriptEngine& engine, std::string_view names) : engine_(engine) {
    ForEachName(names, [this](std::string_view name) {
      names_.emplace(name, 0);
      return canGoOn();
    });
  }

  /// Whether an element has all classes. False if the script reached a limit.
  bool matches(const SVGElement& element) {
    if (names_.empty() || stopped_) {
      return false;
    }
    ++elementCount_;
    std::size_t found = 0;
    const RcString classes = element.className();
    ForEachName(std::string_view(classes), [&](std::string_view name) {
      const auto it = names_.find(name);
      if (it != names_.end() && it->second != elementCount_) {
        it->second = elementCount_;
        ++found;
      }
      return found < names_.size() && canGoOn();
    });
    return found == names_.size();
  }

private:
  /// Count one name, and check the limits from time to time.
  bool canGoOn() {
    constexpr std::size_t kNamesPerCheck = 1024;
    stopped_ = stopped_ || (++nameCount_ % kNamesPerCheck == 0 && !engine_.checkLimits());
    return !stopped_;
  }

  ScriptEngine& engine_;
  /// The names, each with the number of the last element that has it. This is not a hash table,
  /// because a script could choose names with the same hash.
  std::map<std::string_view, std::size_t> names_;
  std::size_t elementCount_ = 0;
  std::size_t nameCount_ = 0;
  bool stopped_ = false;
};

/// Get the namespace that \p prefix has on \p element, or an empty string if it is not declared.
std::string NamespaceOf(const SVGElement& element, std::string_view prefix) {
  return std::string(std::string_view(element.lookupNamespaceUri(prefix).value_or(RcString())));
}

/// Get the name of the attribute with a namespace and a local name. An empty namespace stands for
/// none. Finds nothing if the script reaches a limit.
std::optional<XMLQualifiedName> FindAttribute(DomCall& call, const SVGElement& element,
                                              std::string_view uri, std::string_view localName) {
  for (const XMLQualifiedNameRef& name : element.attributes()) {
    if (std::string_view(name.name) != localName) {
      continue;
    }
    // INVARIANT: The time to look up a prefix grows with the number of declarations.
    if (!call.objects().engine().checkLimits()) {
      break;
    }
    const std::string_view prefix(name.namespacePrefix);
    // SPEC: Namespaces in XML 1.0, section 6.2: the default namespace does not apply to attributes.
    // Section 3: `xmlns` itself is in the namespace of the declarations.
    const std::string attributeUri = !prefix.empty()        ? NamespaceOf(element, prefix)
                                     : localName == "xmlns" ? std::string(kXmlnsNamespaceUri)
                                                            : std::string();
    if (attributeUri == uri) {
      return XMLQualifiedName(name);
    }
  }
  return std::nullopt;
}

/// Get the elements below \p root in document order for which \p matches returns true. Stops early
/// if the script reaches a limit.
Elements FindDescendants(DomCall& call, const SVGElement& root, const auto& matches) {
  constexpr std::size_t kElementsPerCheck = 1024;
  Elements result;
  const svg::DocumentReadAccess access = call.document().readAccess();
  std::size_t count = 0;
  std::optional<SVGElement> current = root.firstChild();
  while (current) {
    if (++count % kElementsPerCheck == 0 && !call.objects().engine().checkLimits()) {
      break;
    }
    if (matches(*current)) {
      result.push_back(*current);
    }
    std::optional<SVGElement> next = current->firstChild();
    while (!next && current && *current != root) {
      next = current->nextSibling();
      current = next ? current : current->parentElement();
    }
    current = std::move(next);
  }
  return result;
}

/// Root for the functions that search below an element or in the whole document.
struct SearchRoot {
  SVGElement element;
  bool isDocument;
};

std::optional<SearchRoot> ThisSearchRoot(DomCall& call) {
  if (call.objects().isDocumentObject(call.context(), call.self())) {
    return SearchRoot{call.document().svgElement(), true};
  }
  if (std::optional<SVGElement> element = call.thisElement()) {
    return SearchRoot{*std::move(element), false};
  }
  return std::nullopt;
}

Elements Search(DomCall& call, const SearchRoot& root, const auto& matches) {
  Elements result = FindDescendants(call, root.element, matches);
  if (root.isDocument && matches(root.element)) {
    result.insert(result.begin(), root.element);
  }
  return result;
}

JSValue GetElementsByTagName(DomCall& call) {
  const std::optional<SearchRoot> root = ThisSearchRoot(call);
  const std::optional<std::string> name = root ? call.text(0) : std::nullopt;
  if (!name) {
    return JS_EXCEPTION;
  }
  return call.result(Search(call, *root, [&name](const SVGElement& element) {
    return *name == "*" || JoinName(element.tagName()) == *name;
  }));
}

JSValue GetElementsByTagNameNS(DomCall& call) {
  const std::optional<SearchRoot> root = ThisSearchRoot(call);
  const std::optional<std::string> uri = root ? call.textOrEmpty(0) : std::nullopt;
  const std::optional<std::string> name = uri ? call.text(1) : std::nullopt;
  if (!name) {
    return JS_EXCEPTION;
  }
  return call.result(Search(call, *root, [&](const SVGElement& element) {
    return (*name == "*" || std::string_view(element.tagName().name) == *name) &&
           (*uri == "*" || std::string_view(element.namespaceUri().value_or(RcString())) == *uri);
  }));
}

JSValue GetElementsByClassName(DomCall& call) {
  const std::optional<SearchRoot> root = ThisSearchRoot(call);
  const std::optional<std::string> text = root ? call.text(0) : std::nullopt;
  if (!text) {
    return JS_EXCEPTION;
  }
  ClassMatcher matcher(call.objects().engine(), *text);
  return call.result(Search(
      call, *root, [&matcher](const SVGElement& element) { return matcher.matches(element); }));
}

JSValue QuerySelector(DomCall& call) {
  std::optional<SearchRoot> root = ThisSearchRoot(call);
  const std::optional<std::string> selector = root ? call.text(0) : std::nullopt;
  if (!selector) {
    return JS_EXCEPTION;
  }
  return call.result(root->isDocument ? call.document().tryQuerySelector(*selector)
                                      : root->element.tryQuerySelector(*selector));
}

JSValue QuerySelectorAll(DomCall& call) {
  std::optional<SearchRoot> root = ThisSearchRoot(call);
  const std::optional<std::string> selector = root ? call.text(0) : std::nullopt;
  if (!selector) {
    return JS_EXCEPTION;
  }
  return call.result(root->isDocument ? call.document().tryQuerySelectorAll(*selector)
                                      : root->element.tryQuerySelectorAll(*selector));
}

template <auto kGetter>
JSValue GetFromElement(DomCall& call) {
  const std::optional<SVGElement> element = call.thisElement();
  return element ? call.result(kGetter(*element)) : JS_EXCEPTION;
}

std::optional<SVGElement> ParentOf(const SVGElement& element) {
  return element.parentElement();
}

std::optional<SVGElement> FirstChildOf(const SVGElement& element) {
  return element.firstChild();
}

std::optional<SVGElement> LastChildOf(const SVGElement& element) {
  return element.lastChild();
}

std::optional<SVGElement> PreviousSiblingOf(const SVGElement& element) {
  return element.previousSibling();
}

std::optional<SVGElement> NextSiblingOf(const SVGElement& element) {
  return element.nextSibling();
}

std::optional<SVGElement> OwnerSvgOf(const SVGElement& element) {
  return element.ownerSVGElement();
}

std::optional<SVGElement> ViewportOf(const SVGElement& element) {
  return element.viewportElement();
}

Elements ChildrenOf(const SVGElement& element) {
  Elements result;
  for (std::optional<SVGElement> child = element.firstChild(); child;
       child = child->nextSibling()) {
    result.push_back(*child);
  }
  return result;
}

std::string QualifiedNameOf(const SVGElement& element) {
  return JoinName(element.tagName());
}

std::string LocalNameOf(const SVGElement& element) {
  return std::string(std::string_view(element.tagName().name));
}

std::optional<RcString> PrefixOf(const SVGElement& element) {
  const XMLQualifiedName name = element.tagName();
  return name.namespacePrefix.empty() ? std::nullopt : std::make_optional(name.namespacePrefix);
}

std::optional<RcString> NamespaceUriOf(const SVGElement& element) {
  return element.namespaceUri();
}

std::string IdOf(const SVGElement& element) {
  return std::string(std::string_view(element.id()));
}

std::string TextContentOf(const SVGElement& element) {
  return std::string(std::string_view(element.textContent()));
}

bool HasAttributes(const SVGElement& element) {
  return !element.attributes().empty();
}

std::vector<RcString> AttributeNamesOf(const SVGElement& element) {
  std::vector<RcString> result;
  for (const XMLQualifiedNameRef& name : element.attributes()) {
    result.emplace_back(JoinName(name));
  }
  return result;
}

/// Number of elements above \p element.
std::size_t DepthOf(const SVGElement& element) {
  std::size_t depth = 0;
  for (std::optional<SVGElement> parent = element.parentElement(); parent;
       parent = parent->parentElement()) {
    ++depth;
  }
  return depth;
}

JSValue ParentNode(DomCall& call) {
  const std::optional<SVGElement> element = call.thisElement();
  if (!element) {
    return JS_EXCEPTION;
  }
  // INVARIANT: A script can move the root element of the document into another element.
  const std::optional<SVGElement> parent = element->parentElement();
  return !parent && *element == call.document().svgElement()
             ? call.objects().documentObject(call.context())
             : call.result(parent);
}

JSValue OwnerDocument(DomCall& call) {
  return call.thisElement() ? call.objects().documentObject(call.context()) : JS_EXCEPTION;
}

JSValue IsConnected(DomCall& call) {
  const std::optional<SVGElement> element = call.thisElement();
  if (!element) {
    return JS_EXCEPTION;
  }
  std::optional<SVGElement> root = element;
  while (const std::optional<SVGElement> parent = root->parentElement()) {
    root = parent;
  }
  return call.result(*root == call.document().svgElement());
}

JSValue Contains(DomCall& call) {
  const std::optional<SVGElement> element = call.thisElement();
  std::optional<SVGElement> other;
  if (!element || (!call.objects().isDocumentObject(call.context(), call.argument(0)) &&
                   !call.optionalElement(0, other))) {
    return JS_EXCEPTION;
  }
  while (other && *other != *element) {
    other = other->parentElement();
  }
  return call.result(other.has_value());
}

JSValue SetId(DomCall& call) {
  std::optional<SVGElement> element = call.thisElement();
  const std::optional<std::string> value = element ? call.text(0) : std::nullopt;
  return value ? call.writeAttribute(*element, "id", *value) : JS_EXCEPTION;
}

/// Parses an integer as HTML does, which ignores what follows the digits. Returns nothing if there
/// is no number, or if it does not fit.
std::optional<std::int32_t> ParseHtmlInteger(std::string_view text) {
  text = StringUtils::TrimWhitespace(text);
  if (text.starts_with('+') && !text.starts_with("+-")) {
    text.remove_prefix(1);
  }
  std::int32_t result = 0;
  const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), result);
  return error == std::errc() ? std::make_optional(result) : std::nullopt;
}

/// Getter of `tabIndex`. https://html.spec.whatwg.org/multipage/interaction.html#dom-tabindex
JSValue GetTabIndex(DomCall& call) {
  const std::optional<SVGElement> element = call.thisElement();
  if (!element) {
    return JS_EXCEPTION;
  }
  const std::optional<RcString> attribute = element->getAttribute("tabindex");
  const std::optional<std::int32_t> number =
      attribute ? ParseHtmlInteger(*attribute) : std::nullopt;
  // SPEC: HTML 6.6.3, tabIndex getter: 0 for every SVG `a` element, with or without a link.
  const std::int32_t defaultNumber = element->type() == svg::ElementType::A ? 0 : -1;
  return JS_NewInt32(call.context(), number.value_or(defaultNumber));
}

JSValue SetTabIndex(DomCall& call) {
  std::optional<SVGElement> element = call.thisElement();
  std::int32_t number = 0;
  if (!element || JS_ToInt32(call.context(), &number, call.argument(0)) != 0) {
    return JS_EXCEPTION;
  }
  return call.writeAttribute(*element, "tabindex", std::to_string(number));
}

JSValue GetAttribute(DomCall& call) {
  const std::optional<SVGElement> element = call.thisElement();
  const std::optional<std::string> name = element ? call.text(0) : std::nullopt;
  return name ? call.result(element->getAttribute(SplitName(*name))) : JS_EXCEPTION;
}

JSValue HasAttribute(DomCall& call) {
  const std::optional<SVGElement> element = call.thisElement();
  const std::optional<std::string> name = element ? call.text(0) : std::nullopt;
  return name ? call.result(element->hasAttribute(SplitName(*name))) : JS_EXCEPTION;
}

JSValue SetAttribute(DomCall& call) {
  std::optional<SVGElement> element = call.thisElement();
  const std::optional<std::string> name = element ? call.text(0) : std::nullopt;
  const std::optional<std::string> value = name ? call.text(1) : std::nullopt;
  return value ? call.writeAttribute(*element, SplitName(*name), *value) : JS_EXCEPTION;
}

JSValue RemoveAttribute(DomCall& call) {
  std::optional<SVGElement> element = call.thisElement();
  const std::optional<std::string> name = element ? call.text(0) : std::nullopt;
  if (!name) {
    return JS_EXCEPTION;
  }
  element->removeAttribute(SplitName(*name));
  return JS_UNDEFINED;
}

/// Get the second argument of a function that turns something on or off, if the script gave it.
std::optional<bool> ForceArgument(const DomCall& call) {
  const JSValueConst value = call.argument(1);
  return JS_IsUndefined(value) ? std::nullopt
                               : std::make_optional(JS_ToBool(call.context(), value) != 0);
}

std::optional<DomError> ValidateAttributeName(const XMLQualifiedNameRef& name) {
  if (SVGElement::IsValidAttributeName(name)) {
    return std::nullopt;
  }
  return DomError{DomErrorType::InvalidCharacterError, "Invalid attribute name"};
}

JSValue ToggleAttribute(DomCall& call) {
  std::optional<SVGElement> element = call.thisElement();
  const std::optional<std::string> name = element ? call.text(0) : std::nullopt;
  if (!name) {
    return JS_EXCEPTION;
  }
  const XMLQualifiedName qualifiedName = SplitName(*name);
  if (const std::optional<DomError> error = ValidateAttributeName(qualifiedName)) {
    return call.fail(*error);
  }
  const bool isPresent = element->hasAttribute(qualifiedName);
  const bool isWanted = ForceArgument(call).value_or(!isPresent);
  if (isWanted && !isPresent) {
    const JSValue result = call.writeAttribute(*element, qualifiedName, "");
    if (JS_IsException(result)) {
      return result;
    }
  } else if (!isWanted && isPresent) {
    element->removeAttribute(qualifiedName);
  }
  return call.result(isWanted);
}

/// Arguments that name an attribute by its namespace and local name.
struct AttributeArguments {
  SVGElement element;
  std::optional<XMLQualifiedName> name;  ///< Name on the element, if it has the attribute.
};

std::optional<AttributeArguments> ReadAttributeArguments(DomCall& call) {
  std::optional<SVGElement> element = call.thisElement();
  const std::optional<std::string> uri = element ? call.textOrEmpty(0) : std::nullopt;
  const std::optional<std::string> localName = uri ? call.text(1) : std::nullopt;
  if (!localName) {
    return std::nullopt;
  }
  std::optional<XMLQualifiedName> name = FindAttribute(call, *element, *uri, *localName);
  return AttributeArguments{*std::move(element), std::move(name)};
}

JSValue GetAttributeNS(DomCall& call) {
  const std::optional<AttributeArguments> arguments = ReadAttributeArguments(call);
  if (!arguments) {
    return JS_EXCEPTION;
  }
  return arguments->name ? call.result(arguments->element.getAttribute(*arguments->name)) : JS_NULL;
}

JSValue HasAttributeNS(DomCall& call) {
  const std::optional<AttributeArguments> arguments = ReadAttributeArguments(call);
  return arguments ? call.result(arguments->name.has_value()) : JS_EXCEPTION;
}

JSValue RemoveAttributeNS(DomCall& call) {
  std::optional<AttributeArguments> arguments = ReadAttributeArguments(call);
  if (!arguments) {
    return JS_EXCEPTION;
  }
  if (arguments->name) {
    arguments->element.removeAttribute(*arguments->name);
  }
  return JS_UNDEFINED;
}

/// Check a namespace and a qualified name together.
std::optional<DomError> ValidateNamespace(std::string_view uri, const XMLQualifiedNameRef& name) {
  const std::string_view prefix(name.namespacePrefix);
  const bool isXmlns =
      prefix == "xmlns" || (prefix.empty() && std::string_view(name.name) == "xmlns");
  // SPEC: DOM, "validate and extract": a prefix needs a namespace, and the names `xml` and `xmlns`
  // belong to their own namespaces.
  if ((!prefix.empty() && uri.empty()) || (prefix == "xml" && uri != kXmlNamespaceUri) ||
      isXmlns != (uri == kXmlnsNamespaceUri)) {
    return DomError{DomErrorType::NamespaceError, "The namespace does not allow this name"};
  }
  return std::nullopt;
}

/// Set an attribute that \p element does not have yet.
JSValue AddAttributeNS(DomCall& call, SVGElement& element, std::string_view uri,
                       const XMLQualifiedName& name, std::string_view value) {
  const std::string_view prefix(name.namespacePrefix);
  if (prefix.empty() && !uri.empty() && uri != kXmlnsNamespaceUri) {
    return call.fail({DomErrorType::NotSupportedError,
                      "An attribute in a namespace needs a name with a prefix"});
  }
  // INVARIANT: Donner stores the prefix and not the namespace. So the element declares the prefix
  // itself if nothing else does. A prefix that already has another meaning stays as it is, because
  // the element and those below it can use it.
  const std::string currentUri = prefix.empty() ? std::string() : NamespaceOf(element, prefix);
  if (!currentUri.empty() && currentUri != uri) {
    return call.fail(
        {DomErrorType::NotSupportedError, "The prefix already stands for another namespace"});
  }
  if (!prefix.empty() && currentUri.empty()) {
    const JSValue result = call.writeAttribute(element, {"xmlns", prefix}, uri);
    if (JS_IsException(result)) {
      return result;
    }
  }
  return call.writeAttribute(element, name, value);
}

JSValue SetAttributeNS(DomCall& call) {
  std::optional<SVGElement> element = call.thisElement();
  const std::optional<std::string> uri = element ? call.textOrEmpty(0) : std::nullopt;
  const std::optional<std::string> qualifiedName = uri ? call.text(1) : std::nullopt;
  const std::optional<std::string> value = qualifiedName ? call.text(2) : std::nullopt;
  if (!value) {
    return JS_EXCEPTION;
  }
  const XMLQualifiedName name = SplitName(*qualifiedName);
  std::optional<DomError> error = ValidateAttributeName(name);
  if (!error) {
    error = ValidateNamespace(*uri, name);
  }
  if (error) {
    return call.fail(*error);
  }
  if (const std::optional<XMLQualifiedName> existing =
          FindAttribute(call, *element, *uri, std::string_view(name.name))) {
    return call.writeAttribute(*element, *existing, *value);
  }
  return AddAttributeNS(call, *element, *uri, name, *value);
}

JSValue SetTextContent(DomCall& call) {
  std::optional<SVGElement> element = call.thisElement();
  const std::optional<std::string> text = element ? call.textOrEmpty(0) : std::nullopt;
  if (!text) {
    return JS_EXCEPTION;
  }
  // INVARIANT: The new text takes the place of the old one, so only the first text is a new node.
  const std::size_t nodes = text->empty() || element->directTextSize().nodes > 0 ? 0 : 1;
  return call.countWritten(text->size()) &&
                 call.objects().reserveNodes(call.context(), call.document(), nodes)
             ? call.result(element->setTextContent(*text))
             : DomCall::limitReached();
}

JSValue Matches(DomCall& call) {
  const std::optional<SVGElement> element = call.thisElement();
  const std::optional<std::string> selector = element ? call.text(0) : std::nullopt;
  return selector ? call.result(element->tryMatches(*selector)) : JS_EXCEPTION;
}

JSValue Closest(DomCall& call) {
  const std::optional<SVGElement> element = call.thisElement();
  const std::optional<std::string> selector = element ? call.text(0) : std::nullopt;
  return selector ? call.result(element->tryClosest(*selector)) : JS_EXCEPTION;
}

/// Size of an element with everything below it.
struct TreeSize {
  std::size_t nodes = 0;       ///< Number of elements and texts.
  std::size_t attributes = 0;  ///< Number of attributes.
  std::size_t bytes = 0;       ///< Length of the names, values and text.
  std::size_t height = 0;      ///< Number of levels below the element.
};

/// Add an element without its content to \p size.
void AddElement(TreeSize& size, const SVGElement& element) {
  ++size.nodes;
  size.bytes += JoinName(element.tagName()).size();
  for (const XMLQualifiedNameRef& name : element.attributes()) {
    ++size.attributes;
    size.bytes += name.namespacePrefix.size() + name.name.size() +
                  element.getAttribute(name).value_or(RcString()).size();
  }
}

/// Add an element and its text to \p size.
void AddElementWithText(TreeSize& size, const SVGElement& element) {
  AddElement(size, element);
  const SVGElement::TextSize text = element.directTextSize();
  size.nodes += text.nodes;
  size.bytes += text.bytes;
}

/// Measure a tree. The result is too small if the script reaches a limit.
TreeSize MeasureTree(DomCall& call, const SVGElement& root) {
  TreeSize result;
  AddElementWithText(result, root);
  const std::size_t rootDepth = DepthOf(root);
  std::ignore = FindDescendants(call, root, [&](const SVGElement& element) {
    AddElementWithText(result, element);
    if (!element.firstChild()) {
      result.height = std::max(result.height, DepthOf(element) - rootDepth);
    }
    return false;
  });
  return result;
}

JSValue CloneNode(DomCall& call) {
  const std::optional<SVGElement> element = call.thisElement();
  if (!element) {
    return JS_EXCEPTION;
  }
  const bool isDeep = JS_ToBool(call.context(), call.argument(0)) != 0;
  TreeSize size;
  if (isDeep) {
    size = MeasureTree(call, *element);
  } else {
    AddElement(size, *element);
  }
  if (!call.countWritten(size.bytes, size.attributes) ||
      !call.objects().reserveNodes(call.context(), call.document(), size.nodes)) {
    return DomCall::limitReached();
  }
  return call.result(std::make_optional(element->cloneNode(isDeep)));
}

/// Finish a function that changed the tree. Its result is the argument \p index.
JSValue ReturnArgument(DomCall& call, const Expected<void, DomError>& change, std::size_t index) {
  return change.has_value() ? JS_DupValue(call.context(), call.argument(index))
                            : call.fail(change.error());
}

/**
 * Insert an element, unless the tree gets deeper than a parsed one, for which all of Donner is
 * made.
 *
 * @param call The call.
 * @param parent New parent of the element.
 * @param child The element.
 * @param resultIndex Index of the argument that is the result.
 * @param insert Inserts the element.
 */
JSValue Insert(DomCall& call, const SVGElement& parent, const SVGElement& child,
               std::size_t resultIndex, const auto& insert) {
  const std::size_t height = MeasureTree(call, child).height;
  if (!call.objects().engine().checkLimits()) {
    return DomCall::limitReached();
  }
  if (DepthOf(parent) + 1 + height >= call.document().maximumTreeDepth()) {
    return call.fail({DomErrorType::OperationError, "The elements are nested too deeply"});
  }
  return ReturnArgument(call, insert(), resultIndex);
}

JSValue AppendChild(DomCall& call) {
  std::optional<SVGElement> element = call.thisElement();
  const std::optional<SVGElement> child = element ? call.element(0) : std::nullopt;
  return child ? Insert(call, *element, *child, 0, [&] { return element->appendChild(*child); })
               : JS_EXCEPTION;
}

JSValue InsertBefore(DomCall& call) {
  std::optional<SVGElement> element = call.thisElement();
  const std::optional<SVGElement> child = element ? call.element(0) : std::nullopt;
  std::optional<SVGElement> reference;
  if (!child || !call.optionalElement(1, reference)) {
    return JS_EXCEPTION;
  }
  return Insert(call, *element, *child, 0,
                [&] { return element->insertBefore(*child, reference); });
}

JSValue ReplaceChild(DomCall& call) {
  std::optional<SVGElement> element = call.thisElement();
  const std::optional<SVGElement> child = element ? call.element(0) : std::nullopt;
  const std::optional<SVGElement> oldChild = child ? call.element(1) : std::nullopt;
  if (!oldChild) {
    return JS_EXCEPTION;
  }
  return Insert(call, *element, *child, 1,
                [&] { return element->replaceChild(*child, *oldChild); });
}

JSValue RemoveChild(DomCall& call) {
  std::optional<SVGElement> element = call.thisElement();
  const std::optional<SVGElement> child = element ? call.element(0) : std::nullopt;
  return child ? ReturnArgument(call, element->removeChild(*child), 0) : JS_EXCEPTION;
}

JSValue Remove(DomCall& call) {
  std::optional<SVGElement> element = call.thisElement();
  if (!element) {
    return JS_EXCEPTION;
  }
  element->remove();
  return JS_UNDEFINED;
}

JSValue GetClassList(DomCall& call) {
  return call.thisElement()
             ? call.objects().view(call.context(), call.self(), ElementView::ClassList)
             : JS_EXCEPTION;
}

JSValue SetClassList(DomCall& call) {
  // SPEC: DOM: `classList` has `[PutForwards=value]`, so this sets the attribute.
  std::optional<SVGElement> element = call.thisElement();
  const std::optional<std::string> value = element ? call.text(0) : std::nullopt;
  return value ? call.writeAttribute(*element, "class", *value) : JS_EXCEPTION;
}

std::optional<DomError> ValidateClassName(std::string_view name) {
  if (name.empty()) {
    return DomError{DomErrorType::SyntaxError, "The class name is empty"};
  }
  if (name.find_first_of(kWhitespace) != std::string_view::npos) {
    return DomError{DomErrorType::InvalidCharacterError, "The class name contains whitespace"};
  }
  return std::nullopt;
}

/// Add or remove all classes that are arguments.
JSValue ChangeClasses(DomCall& call,
                      Expected<void, DomError> (SVGElement::*change)(std::string_view)) {
  std::optional<SVGElement> element = call.thisView(ElementView::ClassList);
  if (!element) {
    return JS_EXCEPTION;
  }
  std::vector<std::string> names;
  std::optional<DomError> error;
  for (std::size_t i = 0; i < call.argumentCount(); ++i) {
    std::optional<std::string> name = call.text(i);
    if (!name) {
      return JS_EXCEPTION;
    }
    if (!error) {
      error = ValidateClassName(*name);
    }
    names.push_back(*std::move(name));
  }
  // SPEC: DOM, DOMTokenList `add` and `remove`: a wrong name keeps the others from being used.
  if (error) {
    return call.fail(*error);
  }
  for (const std::string& name : names) {
    if (!call.countWritten(element->className().size() + name.size(), /*attributes=*/1)) {
      return DomCall::limitReached();
    }
    const Expected<void, DomError> result = ((*element).*change)(name);
    if (!result.has_value()) {
      return call.fail(result.error());
    }
  }
  return JS_UNDEFINED;
}

JSValue AddClasses(DomCall& call) {
  return ChangeClasses(call, &SVGElement::addClass);
}

JSValue RemoveClasses(DomCall& call) {
  return ChangeClasses(call, &SVGElement::removeClass);
}

JSValue ToggleClass(DomCall& call) {
  std::optional<SVGElement> element = call.thisView(ElementView::ClassList);
  const std::optional<std::string> name = element ? call.text(0) : std::nullopt;
  if (!name) {
    return JS_EXCEPTION;
  }
  return call.countWritten(element->className().size() + name->size(), /*attributes=*/1)
             ? call.result(element->toggleClass(*name, ForceArgument(call)))
             : DomCall::limitReached();
}

JSValue ContainsClass(DomCall& call) {
  const std::optional<SVGElement> element = call.thisView(ElementView::ClassList);
  const std::optional<std::string> name = element ? call.text(0) : std::nullopt;
  return name ? call.result(element->hasClass(*name)) : JS_EXCEPTION;
}

JSValue ClassAt(DomCall& call) {
  const std::optional<SVGElement> element = call.thisView(ElementView::ClassList);
  std::uint32_t index = 0;
  if (!element || JS_ToUint32(call.context(), &index, call.argument(0)) < 0) {
    return JS_EXCEPTION;
  }
  const Expected<std::vector<RcString>, DomError> classes = element->classList();
  if (!classes.has_value()) {
    return call.fail(classes.error());
  }
  return index < classes.value().size() ? call.result(std::string_view(classes.value()[index]))
                                        : JS_NULL;
}

JSValue ClassCount(DomCall& call) {
  const std::optional<SVGElement> element = call.thisView(ElementView::ClassList);
  if (!element) {
    return JS_EXCEPTION;
  }
  const Expected<std::vector<RcString>, DomError> classes = element->classList();
  return classes.has_value()
             ? JS_NewUint32(call.context(), static_cast<std::uint32_t>(classes.value().size()))
             : call.fail(classes.error());
}

JSValue GetClassText(DomCall& call) {
  const std::optional<SVGElement> element = call.thisView(ElementView::ClassList);
  return element ? call.result(std::string_view(element->className())) : JS_EXCEPTION;
}

JSValue SetClassText(DomCall& call) {
  std::optional<SVGElement> element = call.thisView(ElementView::ClassList);
  const std::optional<std::string> value = element ? call.text(0) : std::nullopt;
  return value ? call.writeAttribute(*element, "class", *value) : JS_EXCEPTION;
}

JSValue DocumentElement(DomCall& call) {
  return call.isThisDocument()
             ? call.result(std::make_optional<SVGElement>(call.document().svgElement()))
             : JS_EXCEPTION;
}

JSValue GetElementById(DomCall& call) {
  const std::optional<std::string> id = call.isThisDocument() ? call.text(0) : std::nullopt;
  return id ? call.result(call.document().getElementById(*id)) : JS_EXCEPTION;
}

JSValue CreateElementNS(DomCall& call) {
  const std::optional<std::string> uri = call.isThisDocument() ? call.textOrEmpty(0) : std::nullopt;
  const std::optional<std::string> name = uri ? call.text(1) : std::nullopt;
  if (!name) {
    return JS_EXCEPTION;
  }
  if (*uri != kSvgNamespaceUri) {
    return call.fail(
        {DomErrorType::NotSupportedError, "Only elements in the SVG namespace can be created"});
  }
  if (!call.countWritten(name->size()) ||
      !call.objects().reserveNodes(call.context(), call.document(), 1)) {
    return DomCall::limitReached();
  }
  return call.result(SVGElement::CreateElement(call.document(), SplitName(*name)));
}

template <int kType>
JSValue NodeType(DomCall& call) {
  return JS_NewInt32(call.context(), kType);
}

JSValue DocumentNodeName(DomCall& call) {
  return call.result(std::string_view("#document"));
}

constexpr std::array kSearchMembers = {
    Method<&GetElementsByClassName, 1>("getElementsByClassName"),
    Method<&GetElementsByTagName, 1>("getElementsByTagName"),
    Method<&GetElementsByTagNameNS, 2>("getElementsByTagNameNS"),
    Method<&QuerySelector, 1>("querySelector"),
    Method<&QuerySelectorAll, 1>("querySelectorAll"),
};

constexpr std::array kElementMembers = {
    Property<&GetFromElement<&ChildrenOf>>("children"),
    Property<&GetFromElement<&FirstChildOf>>("firstElementChild"),
    Property<&GetFromElement<&LastChildOf>>("lastElementChild"),
    Property<&GetFromElement<&LocalNameOf>>("localName"),
    Property<&GetFromElement<&NamespaceUriOf>>("namespaceURI"),
    Property<&GetFromElement<&NextSiblingOf>>("nextElementSibling"),
    Property<&GetFromElement<&ParentOf>>("parentElement"),
    Property<&GetFromElement<&PrefixOf>>("prefix"),
    Property<&GetFromElement<&PreviousSiblingOf>>("previousElementSibling"),
    Property<&GetFromElement<&QualifiedNameOf>>("nodeName"),
    Property<&GetFromElement<&QualifiedNameOf>>("tagName"),
    Property<&IsConnected>("isConnected"),
    Property<&NodeType<1>>("nodeType"),
    Property<&OwnerDocument>("ownerDocument"),
    Property<&ParentNode>("parentNode"),
    WritableProperty<&GetClassList, &SetClassList>("classList"),
    WritableProperty<&GetFromElement<&IdOf>, &SetId>("id"),
    WritableProperty<&GetFromElement<&TextContentOf>, &SetTextContent>("textContent"),
    Method<&AppendChild, 1>("appendChild"),
    Method<&CloneNode, 0>("cloneNode"),
    Method<&Closest, 1>("closest"),
    Method<&Contains, 1>("contains"),
    Method<&GetAttribute, 1>("getAttribute"),
    Method<&GetAttributeNS, 2>("getAttributeNS"),
    Method<&GetFromElement<&AttributeNamesOf>, 0>("getAttributeNames"),
    Method<&GetFromElement<&HasAttributes>, 0>("hasAttributes"),
    Method<&HasAttribute, 1>("hasAttribute"),
    Method<&HasAttributeNS, 2>("hasAttributeNS"),
    Method<&InsertBefore, 2>("insertBefore"),
    Method<&Matches, 1>("matches"),
    Method<&Remove, 0>("remove"),
    Method<&RemoveAttribute, 1>("removeAttribute"),
    Method<&RemoveAttributeNS, 2>("removeAttributeNS"),
    Method<&RemoveChild, 1>("removeChild"),
    Method<&ReplaceChild, 2>("replaceChild"),
    Method<&SetAttribute, 2>("setAttribute"),
    Method<&SetAttributeNS, 3>("setAttributeNS"),
    Method<&ToggleAttribute, 1>("toggleAttribute"),
};

constexpr std::array kSvgElementMembers = {
    Property<&GetFromElement<&OwnerSvgOf>>("ownerSVGElement"),
    Property<&GetFromElement<&ViewportOf>>("viewportElement"),
    WritableProperty<&GetTabIndex, &SetTabIndex>("tabIndex"),
};

constexpr std::array kClassListMembers = {
    Property<&ClassCount>("length"),       WritableProperty<&GetClassText, &SetClassText>("value"),
    Method<&AddClasses, 0>("add"),         Method<&ClassAt, 1>("item"),
    Method<&ContainsClass, 1>("contains"), Method<&GetClassText, 0>("toString"),
    Method<&RemoveClasses, 0>("remove"),   Method<&ToggleClass, 1>("toggle"),
};

constexpr std::array kDocumentMembers = {
    Property<&DocumentElement>("documentElement"),  Property<&DocumentElement>("rootElement"),
    Property<&DocumentNodeName>("nodeName"),        Property<&NodeType<9>>("nodeType"),
    Method<&CreateElementNS, 2>("createElementNS"), Method<&GetElementById, 1>("getElementById"),
};

}  // namespace

bool AddDomFunctions(JSContext* context) {
  if (JS_AddIntrinsicDOMException(context) != 0) {
    return false;
  }
  DomObjects& objects = DomObjects::Of(context);
  ClassBuilder builder(context);
  const JSValue eventTarget = builder.addClass("EventTarget", JS_NULL);
  const JSValue node = builder.addClass("Node", eventTarget);
  const JSValue element = builder.addClass("Element", node);
  const JSValue svgElement = builder.addClass("SVGElement", element);
  const JSValue document = builder.addClass("Document", node);
  const JSValue classList = builder.addClass("DOMTokenList", JS_NULL);
  builder.addMembers(element, kSearchMembers);
  builder.addMembers(element, kElementMembers);
  builder.addMembers(svgElement, kSvgElementMembers);
  builder.addMembers(document, kSearchMembers);
  builder.addMembers(document, kDocumentMembers);
  builder.addMembers(classList, kClassListMembers);

  const JSValue documentObject = JS_NewObjectProto(context, document);
  objects.setDocumentObject(documentObject);
  builder.addGlobal("document", JS_DupValue(context, documentObject));
  objects.setViewPrototype(context, ElementView::ClassList, classList);
  AddStyleFunctions(builder, element);
  AddEventFunctions(builder, eventTarget);
  const JSValue global = JS_GetGlobalObject(context);
  objects.setFunctionConstructor(JS_GetPropertyStr(context, global, "Function"));
  JS_FreeValue(context, global);
  AddTimerFunctions(builder);
  objects.setElementPrototype(context, svgElement);
  JS_FreeValue(context, document);
  JS_FreeValue(context, element);
  JS_FreeValue(context, node);
  JS_FreeValue(context, eventTarget);
  return builder.succeeded() && !JS_IsException(documentObject);
}

}  // namespace donner::script
