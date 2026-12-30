#include "donner/svg/AttributeTokenList.h"

#include <algorithm>
#include <cstddef>
#include <limits>
#include <string>
#include <unordered_set>

#include "donner/base/StringUtils.h"
#include "donner/svg/components/ParsedPayloadResourceBudget.h"

namespace donner::svg {

namespace {

/// WHATWG ASCII whitespace, which excludes vertical tab, matching \ref
/// StringUtils::SplitAsciiWhitespace.
constexpr std::string_view kAsciiWhitespace = " \t\n\f\r";

std::size_t MaximumRetainedAttributeBytes(const ElementAnchor& handle) {
  using Budget = components::ParsedPayloadResourceBudget;
  [[maybe_unused]] DocumentReadAccess access = handle.readAccess();
  return handle.registry()->ctx().get<Budget>().maximumRetainedBytes();
}

/// Whether an attribute with a value of \p valueSize bytes can fit the document's limit for parsed
/// values. The estimate allows for more memory than building a list of the entries takes. It does
/// not depend on what else the document holds, so a value that a setter wrote can be read again.
bool AttributeSizeFits(std::string_view name, std::size_t valueSize,
                       std::size_t maximumRetainedBytes) {
  using Budget = components::ParsedPayloadResourceBudget;
  if (valueSize > std::numeric_limits<std::size_t>::max() - name.size()) {
    return false;
  }
  const std::optional<std::size_t> bytes =
      Budget::estimateAttributeBytes(name.size() + valueSize, /*attributeCount=*/1);
  return bytes && *bytes <= maximumRetainedBytes;
}

DomError ListTooLargeError() {
  return DomError{DomErrorType::OperationError,
                  "The list exceeds the document's limit for parsed values"};
}

/// Scans \p value token-by-token without allocating a list.
bool ContainsToken(std::string_view value, std::string_view token) {
  if (token.empty()) {
    return false;
  }
  for (std::size_t start = value.find_first_not_of(kAsciiWhitespace);
       start != std::string_view::npos;) {
    const std::size_t end = value.find_first_of(kAsciiWhitespace, start);
    if (value.substr(start, end == std::string_view::npos ? end : end - start) == token) {
      return true;
    }
    start = end == std::string_view::npos ? end : value.find_first_not_of(kAsciiWhitespace, end);
  }
  return false;
}

/// Write \p tokens to \p attribute of \p element, following the update steps of
/// https://dom.spec.whatwg.org/#concept-dtl-update.
Expected<void, DomError> WriteTokens(const ElementAnchor& handle, SVGElement& element,
                                     std::string_view attribute,
                                     const std::vector<RcString>& tokens) {
  const std::optional<RcString> previous = element.getAttribute(attribute);
  if (tokens.empty() && !previous.has_value()) {
    return {};
  }

  const std::size_t maximumRetainedBytes = MaximumRetainedAttributeBytes(handle);
  std::string value;
  for (const RcString& token : tokens) {
    const std::size_t separatorSize = value.empty() ? 0 : 1;
    if (separatorSize > std::numeric_limits<std::size_t>::max() - value.size() ||
        token.size() > std::numeric_limits<std::size_t>::max() - value.size() - separatorSize ||
        !AttributeSizeFits(attribute, value.size() + separatorSize + token.size(),
                           maximumRetainedBytes)) {
      return Unexpected(ListTooLargeError());
    }
    if (separatorSize != 0) {
      value += ' ';
    }
    value += token;
  }
  if (previous == std::string_view(value)) {
    return {};
  }
  return element.setAttribute(attribute, value);
}

}  // namespace

RcString AttributeTokenList::text() const {
  return element_.getAttribute(attribute_).value_or(RcString());
}

Expected<std::vector<RcString>, DomError> AttributeTokenList::tokens() const {
  const std::optional<RcString> value = element_.getAttribute(attribute_);
  if (!value) {
    return std::vector<RcString>{};
  }
  if (!AttributeSizeFits(attribute_, value->size(),
                         MaximumRetainedAttributeBytes(element_.handle_))) {
    return Unexpected(ListTooLargeError());
  }
  std::vector<RcString> result;
  std::unordered_set<std::string_view> seen;
  for (const std::string_view token : StringUtils::SplitAsciiWhitespace(*value)) {
    if (seen.insert(token).second) {
      result.emplace_back(token);
    }
  }
  return result;
}

bool AttributeTokenList::contains(std::string_view token) const {
  const std::optional<RcString> value = element_.getAttribute(attribute_);
  return value.has_value() && ContainsToken(*value, token);
}

Expected<void, DomError> AttributeTokenList::CheckToken(std::string_view token) {
  if (token.empty()) {
    return Unexpected(DomError{DomErrorType::SyntaxError, "The name is empty"});
  }
  if (token.find_first_of(kAsciiWhitespace) != std::string_view::npos) {
    return Unexpected(
        DomError{DomErrorType::InvalidCharacterError, "The name contains whitespace"});
  }
  return {};
}

Expected<void, DomError> AttributeTokenList::add(std::string_view token) {
  if (Expected<void, DomError> check = CheckToken(token); !check) {
    return check;
  }

  DocumentMutationBatch mutation = element_.handle_.mutationBatch(false);
  Expected<std::vector<RcString>, DomError> list = tokens();
  if (!list) {
    return Unexpected(list.error());
  }
  if (std::ranges::find(*list, token) == list->end()) {
    list->emplace_back(token);
  }
  return WriteTokens(element_.handle_, element_, attribute_, *list);
}

Expected<void, DomError> AttributeTokenList::remove(std::string_view token) {
  if (Expected<void, DomError> check = CheckToken(token); !check) {
    return check;
  }

  DocumentMutationBatch mutation = element_.handle_.mutationBatch(false);
  Expected<std::vector<RcString>, DomError> list = tokens();
  if (!list) {
    return Unexpected(list.error());
  }
  std::erase(*list, token);
  return WriteTokens(element_.handle_, element_, attribute_, *list);
}

Expected<bool, DomError> AttributeTokenList::toggle(std::string_view token,
                                                    std::optional<bool> force) {
  if (Expected<void, DomError> check = CheckToken(token); !check) {
    return Unexpected(check.error());
  }

  DocumentMutationBatch mutation = element_.handle_.mutationBatch(false);
  const bool present = contains(token);
  if (force.value_or(!present) == present) {
    return present;
  }
  if (Expected<void, DomError> change = present ? remove(token) : add(token); !change) {
    return Unexpected(change.error());
  }
  return !present;
}

Expected<bool, DomError> AttributeTokenList::replace(std::string_view token,
                                                     std::string_view newToken) {
  // SPEC: https://dom.spec.whatwg.org/#dom-domtokenlist-replace: an empty name is reported before
  // whitespace in the other one.
  for (const std::string_view text : {newToken.empty() ? newToken : token, newToken}) {
    if (Expected<void, DomError> check = CheckToken(text); !check) {
      return Unexpected(check.error());
    }
  }

  DocumentMutationBatch mutation = element_.handle_.mutationBatch(false);
  Expected<std::vector<RcString>, DomError> list = tokens();
  if (!list) {
    return Unexpected(list.error());
  }
  if (std::ranges::find(*list, token) == list->end()) {
    return false;
  }
  // SPEC: https://infra.spec.whatwg.org/#set-replace: the new name takes the place of whichever of
  // the two comes first.
  const auto isEither = [&](const RcString& entry) { return entry == token || entry == newToken; };
  const auto first = std::ranges::find_if(*list, isEither);
  *first = RcString(newToken);
  list->erase(std::remove_if(first + 1, list->end(), isEither), list->end());
  if (Expected<void, DomError> change = WriteTokens(element_.handle_, element_, attribute_, *list);
      !change) {
    return Unexpected(change.error());
  }
  return true;
}

}  // namespace donner::svg
