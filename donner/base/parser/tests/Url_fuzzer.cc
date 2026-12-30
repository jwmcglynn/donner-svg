#include <array>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>

#include "donner/base/encoding/UrlDecode.h"
#include "donner/base/parser/Url.h"

namespace donner::parser {

namespace {

/// Abort unless parsing \p url again gives the same parts.
void CheckIsStable(const Url& url) {
  const std::string href = url.href();
  const std::optional<Url> again = Url::Parse(href);
  if (!again || again->href() != href || again->origin() != url.origin() ||
      again->username() != url.username() || again->password() != url.password() ||
      again->host() != url.host() || again->pathname() != url.pathname() ||
      again->search() != url.search() || again->hash() != url.hash()) {
    std::abort();
  }
}

}  // namespace

/// Fuzzer entry point, see https://llvm.org/docs/LibFuzzer.html. The input has up to three parts
/// with a zero byte between them: a base URL, a URL, and a value for all setters.
extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  // NOLINTNEXTLINE: Allow reinterpret_cast
  std::string_view base(reinterpret_cast<const char*>(data), size);
  std::string_view input = SplitUrlAt(base, '\0').value_or("");
  const std::string_view value = SplitUrlAt(input, '\0').value_or("");

  const std::optional<Url> baseUrl = Url::Parse(base);
  if (baseUrl) {
    CheckIsStable(*baseUrl);
  }
  const std::optional<Url> url = Url::Parse(input, baseUrl ? &*baseUrl : nullptr);
  if (!url) {
    return 0;
  }
  CheckIsStable(*url);

  constexpr std::array kSetters = {
      &Url::setProtocol, &Url::setUsername, &Url::setPassword, &Url::setHost, &Url::setHostname,
      &Url::setPort,     &Url::setPathname, &Url::setSearch,   &Url::setHash,
  };
  Url changedByAll = *url;
  for (const auto setter : kSetters) {
    Url changed = *url;
    (changed.*setter)(value);
    (changedByAll.*setter)(value);
    // The host `localhost` of a `file` URL is only dropped when it is parsed.
    if (changed.protocol() != "file:") {
      CheckIsStable(changed);
    }
  }
  if (changedByAll.protocol() != "file:") {
    CheckIsStable(changedByAll);
  }
  return 0;
}

}  // namespace donner::parser
