#pragma once
/// @file

#include <array>
#include <optional>
#include <string>
#include <string_view>

#include "donner/base/parser/Url.h"
#include "donner/script/ClassBuilder.h"
#include "donner/script/DomCall.h"
#include "donner/script/QuickJsSymbols.h"
#include "quickjs.h"

namespace donner::script {

/**
 * Get a part of a URL, for the classes in \ref kUrlPartMembers.
 *
 * @tparam Owner See \ref kUrlPartMembers.
 * @tparam kGetter Function of \ref donner::parser::Url.
 */
template <typename Owner, auto kGetter>
JSValue GetUrlPart(DomCall& call) {
  const std::optional<Owner> owner = Owner::Of(call);
  if (!owner) {
    return JS_EXCEPTION;
  }
  const std::optional<parser::Url> url = owner->read(call);
  return url ? call.result(std::string_view(((*url).*kGetter)())) : call.result(std::string_view());
}

/// Same as \ref GetUrlPart, for the scheme.
template <typename Owner>
JSValue GetUrlProtocol(DomCall& call) {
  const std::optional<Owner> owner = Owner::Of(call);
  if (!owner) {
    return JS_EXCEPTION;
  }
  const std::optional<parser::Url> url = owner->read(call);
  return call.result(std::string_view(url ? url->protocol() : ":"));
}

/// Set a part of a URL. If the URL cannot have it, the owner does not change.
template <typename Owner, bool (parser::Url::*kSetter)(std::string_view)>
JSValue SetUrlPart(DomCall& call) {
  std::optional<Owner> owner = Owner::Of(call);
  const std::optional<std::string> value = owner ? call.text(0) : std::nullopt;
  if (!value) {
    return JS_EXCEPTION;
  }
  std::optional<parser::Url> url = owner->read(call);
  return url && ((*url).*kSetter)(*value) ? owner->write(call, *url) : JS_UNDEFINED;
}

/**
 * The properties that the class `URL` and links share, which are those of
 * [HyperlinkElementUtils](https://html.spec.whatwg.org/#hyperlinkelementutils).
 *
 * @tparam Owner Class for the object that has the URL, with these functions:
 *   - `static std::optional<Owner> Of(DomCall&)` gets the object that a function was called on. If
 *     it is the wrong one, this throws and returns nothing.
 *   - `std::optional<parser::Url> read(DomCall&) const` gets the URL, if it is valid.
 *   - `JSValue write(DomCall&, const parser::Url&)` stores a URL and returns the result of the
 *     function.
 */
template <typename Owner>
inline constexpr std::array<Member, 10> kUrlPartMembers = {
    Property<&GetUrlPart<Owner, &parser::Url::origin>>("origin"),
    WritableProperty<&GetUrlProtocol<Owner>, &SetUrlPart<Owner, &parser::Url::setProtocol>>(
        "protocol"),
    WritableProperty<&GetUrlPart<Owner, &parser::Url::username>,
                     &SetUrlPart<Owner, &parser::Url::setUsername>>("username"),
    WritableProperty<&GetUrlPart<Owner, &parser::Url::password>,
                     &SetUrlPart<Owner, &parser::Url::setPassword>>("password"),
    WritableProperty<&GetUrlPart<Owner, &parser::Url::host>,
                     &SetUrlPart<Owner, &parser::Url::setHost>>("host"),
    WritableProperty<&GetUrlPart<Owner, &parser::Url::hostname>,
                     &SetUrlPart<Owner, &parser::Url::setHostname>>("hostname"),
    WritableProperty<&GetUrlPart<Owner, &parser::Url::port>,
                     &SetUrlPart<Owner, &parser::Url::setPort>>("port"),
    WritableProperty<&GetUrlPart<Owner, &parser::Url::pathname>,
                     &SetUrlPart<Owner, &parser::Url::setPathname>>("pathname"),
    WritableProperty<&GetUrlPart<Owner, &parser::Url::search>,
                     &SetUrlPart<Owner, &parser::Url::setSearch>>("search"),
    WritableProperty<&GetUrlPart<Owner, &parser::Url::hash>,
                     &SetUrlPart<Owner, &parser::Url::setHash>>("hash"),
};

}  // namespace donner::script
