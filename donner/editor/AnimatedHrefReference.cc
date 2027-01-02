#include "donner/editor/AnimatedHrefReference.h"

#include <algorithm>
#include <optional>
#include <unordered_set>

#include "donner/base/RcString.h"
#include "donner/svg/graph/Reference.h"

namespace donner::editor {

namespace {

constexpr std::string_view kSvgNamespace = "http://www.w3.org/2000/svg";
constexpr std::string_view kXLinkNamespace = "http://www.w3.org/1999/xlink";
constexpr std::string_view kWhitespace = " \t\n\r\f";

/// Whether \p name separates its entries with `;`.
bool IsList(const xml::XMLQualifiedNameRef& name) {
  return name.name == "values";
}

/// Visit the reference in the entry [\p start, \p end) of \p value, if there is one.
bool VisitEntry(const Registry& registry, std::string_view value, std::size_t start,
                std::size_t end, const std::function<bool(const AnimatedHrefReference&)>& visit) {
  const std::string_view entry = value.substr(start, end - start);
  const std::size_t first = entry.find_first_not_of(kWhitespace);
  if (first == std::string_view::npos) {
    return true;
  }
  const std::string_view url =
      entry.substr(first, entry.find_last_not_of(kWhitespace) + 1u - first);
  if (url.size() > svg::Reference::kMaximumHrefBytes) {
    return true;
  }
  const RcString id = svg::Reference(RcString(url)).sameDocumentId(registry);
  return id.empty() || visit({.id = id, .start = start + first, .end = start + first + url.size()});
}

/// Whether an SVG element \p tag reads \p name as a value of its animation.
bool HoldsAnimationValue(const xml::XMLQualifiedNameRef& tag,
                         const xml::XMLQualifiedNameRef& name) {
  if (name.name == "to") {
    return tag.name == "animate" || tag.name == "set";
  }
  return tag.name == "animate" &&
         (name.name == "values" || name.name == "from" || name.name == "by");
}

/// Whether \p attributeName of the animation \p element is `href`, or `href` in the XLink namespace
/// with any prefix. `xlink` needs no declaration.
bool IsHrefTarget(const xml::XMLNode& element, std::string_view attributeName) {
  const std::size_t colon = attributeName.find(':');
  if (colon == std::string_view::npos) {
    return attributeName == "href";
  }
  const std::string_view prefix = attributeName.substr(0, colon);
  const std::optional<RcString> uri = element.getNamespaceUri(RcString(prefix));
  return attributeName.substr(colon + 1) == "href" &&
         (uri ? *uri == kXLinkNamespace : prefix == "xlink");
}

}  // namespace

bool IsAnimatedHrefAttribute(const xml::XMLNode& element, const xml::XMLQualifiedNameRef& name) {
  if (!name.namespacePrefix.empty() || element.type() != xml::XMLNode::Type::Element) {
    return false;
  }
  const xml::XMLQualifiedNameRef tag = element.tagName();
  if (!HoldsAnimationValue(tag, name)) {
    return false;
  }
  const std::optional<RcString> target = element.getAttribute("attributeName");
  return target.has_value() && IsHrefTarget(element, *target) &&
         element.getNamespaceUri(tag.namespacePrefix) == kSvgNamespace;
}

bool VisitAnimatedHrefReferences(const Registry& registry, const xml::XMLQualifiedNameRef& name,
                                 std::string_view value,
                                 const std::function<bool(const AnimatedHrefReference&)>& visit) {
  if (!IsList(name)) {
    return VisitEntry(registry, value, 0, value.size(), visit);
  }
  for (std::size_t start = 0; start <= value.size();) {
    const std::size_t end = std::min(value.find(';', start), value.size());
    if (!VisitEntry(registry, value, start, end, visit)) {
      return false;
    }
    start = end + 1u;
  }
  return true;
}

bool VisitAnimatedHrefTargets(const Registry& registry, const xml::XMLQualifiedNameRef& name,
                              std::string_view value,
                              const std::function<bool(const AnimatedHrefReference&)>& visit) {
  std::unordered_set<std::string> seen;
  return VisitAnimatedHrefReferences(
      registry, name, value, [&](const AnimatedHrefReference& reference) {
        return !seen.emplace(reference.id).second || visit(reference);
      });
}

std::string AnimatedHrefListEntry(std::string_view url) {
  std::string entry;
  entry.reserve(url.size());
  for (const char c : url) {
    if (c == ';') {
      entry += "%3B";
    } else {
      entry += c;
    }
  }
  return entry;
}

std::string AnimatedHrefWithId(const xml::XMLQualifiedNameRef& name, std::string_view url,
                               std::string_view id) {
  const RcString result = svg::Reference(RcString(url)).withId(id);
  return IsList(name) ? AnimatedHrefListEntry(result) : result.str();
}

}  // namespace donner::editor
