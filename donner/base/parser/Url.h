#pragma once
/// @file

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "donner/base/Utils.h"

namespace donner::parser {

/**
 * A URL as scripts see it, parsed and written by the rules of the
 * [URL Standard](https://url.spec.whatwg.org/).
 *
 * The parts are stored in the form in which the URL is written: percent-encoded, with a lowercase
 * scheme and host, without the default port of the scheme and without dot segments.
 *
 * A host name with characters that are not ASCII is refused, because converting it needs the
 * Unicode tables of IDNA. A name that is already converted, such as `xn--bcher-kva.example`, is
 * accepted and not checked.
 *
 * To resolve the reference of a resource against the URL of a document, use \ref
 * svg::ResolveUrlReference, which also accepts relative documents.
 */
class Url {
public:
  /// Largest size of a text to parse and of a URL, in bytes. Longer ones are refused.
  static constexpr std::size_t kMaximumSize = 2 * 1024 * 1024;

  /**
   * Parse a URL.
   *
   * @param input Text to parse, as UTF-8.
   * @param base URL to which \p input is relative, or null if it has to be absolute.
   * @return The URL, or `std::nullopt` if \p input is not valid or too long.
   */
  static std::optional<Url> Parse(std::string_view input, const Url* base = nullptr);

  /// Get the whole URL. \ref Parse turns it into the same URL again.
  std::string href() const;

  /// Get the origin, such as `https://example.com:8080`, or `null` if it is opaque.
  std::string origin() const;

  /// Get the scheme with a colon, such as `https:`.
  std::string protocol() const { return scheme_ + ':'; }

  /// Get the user name, or an empty string.
  std::string_view username() const UTILS_LIFETIME_BOUND { return username_; }

  /// Get the password, or an empty string.
  std::string_view password() const UTILS_LIFETIME_BOUND { return password_; }

  /// Get the host with the port, if there is one.
  std::string host() const;

  /// Get the host without the port.
  std::string_view hostname() const UTILS_LIFETIME_BOUND;

  /// Get the port, or an empty string if it is the default port of the scheme.
  std::string port() const;

  /// Get the path.
  std::string_view pathname() const UTILS_LIFETIME_BOUND { return path_; }

  /// Get the query with a `?`, or an empty string if it is empty.
  std::string search() const;

  /// Get the fragment with a `#`, or an empty string if it is empty.
  std::string hash() const;

  /// @name Setters
  /// Set one part, as the setter of the same name of the `URL` class does for scripts. A value that
  /// is not valid, that does not fit the scheme, that is longer than \ref kMaximumSize, or that
  /// makes the URL longer than that changes nothing. They return false if the URL cannot have this
  /// part at all.
  /// @{

  /// Set the scheme. Everything from a colon on is ignored.
  bool setProtocol(std::string_view value);
  /// Set the user name.
  bool setUsername(std::string_view value);
  /// Set the password.
  bool setPassword(std::string_view value);
  /// Set the host, and the port if \p value has one.
  bool setHost(std::string_view value);
  /// Set the host without the port.
  bool setHostname(std::string_view value);
  /// Set the port, or remove it if \p value is empty. Everything after the digits is ignored.
  bool setPort(std::string_view value);
  /// Set the path.
  bool setPathname(std::string_view value);
  /// Set the query, or remove it if \p value is empty. A `?` at the start is optional.
  bool setSearch(std::string_view value);
  /// Set the fragment, or remove it if \p value is empty. A `#` at the start is optional.
  bool setHash(std::string_view value);

  /// @}

private:
  /// Who sets the host.
  enum class HostSource : std::uint8_t {
    Parser,          ///< \ref Parse.
    HostSetter,      ///< \ref setHost.
    HostnameSetter,  ///< \ref setHostname.
  };

  Url() = default;

  bool isSpecial() const;
  bool isFile() const { return scheme_ == "file"; }
  bool hasCredentials() const { return !username_.empty() || !password_.empty(); }
  bool canHaveCredentialsOrPort() const { return host_ && !host_->empty() && !isFile(); }
  bool canHaveEmptyHost(HostSource source) const;
  bool canChangeSchemeTo(std::string_view scheme) const;
  /// Get a size that \ref href does not exceed.
  std::size_t size() const;

  /// Characters that separate the segments of the path.
  std::string_view pathDelimiters() const { return isSpecial() ? "/\\" : "/"; }
  bool startsWithPathDelimiter(std::string_view text) const;
  /// Take the text before the first path delimiter from the start of \p rest.
  std::string_view takeSegment(std::string_view& rest) const;

  bool parseWithScheme(std::string_view rest, const Url* base);
  bool parseWithoutScheme(std::string_view rest, const Url& base);
  bool parseFile(std::string_view rest, const Url* base);
  bool parseFileHost(std::string_view rest);
  bool parseAuthority(std::string_view rest);

  void setPathAfterAuthority(std::string_view text);
  /// Add the segments of \p text, which does not start with the delimiter before the first one.
  void appendPath(std::string_view text);
  void appendSegment(std::string_view segment);
  void removeLastSegment();

  bool setHostAndPort(std::string_view text, HostSource source);
  bool setFileHost(std::string_view text);
  bool setPortFromDigits(std::string_view digits);
  bool setHostFrom(std::string_view value, HostSource source);
  void setQuery(std::string_view text);

  /// Call \p change, which sets a part to \p value, with this URL. Undo it if the URL gets too
  /// long, and do nothing if \p value alone is.
  void changeWithinLimit(std::string_view value, const auto& change);

  std::string scheme_;                   ///< Scheme without the colon.
  std::string username_;                 ///< User name, or empty.
  std::string password_;                 ///< Password, or empty.
  std::optional<std::string> host_;      ///< Host, which can be empty.
  std::optional<std::uint16_t> port_;    ///< Port, unless it is the default one.
  std::string path_;                     ///< Path. Starts with `/` unless it is empty or opaque.
  bool hasOpaquePath_ = false;           ///< Whether the path has no segments, as in `data:a`.
  std::optional<std::string> query_;     ///< Query without the `?`.
  std::optional<std::string> fragment_;  ///< Fragment without the `#`.
};

}  // namespace donner::parser
