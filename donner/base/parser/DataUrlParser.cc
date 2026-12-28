#include "donner/base/parser/DataUrlParser.h"

#include "donner/base/StringUtils.h"
#include "donner/base/encoding/Base64.h"
#include "donner/base/encoding/UrlDecode.h"

namespace donner::parser {

namespace {

/// Decode the data of a base64 `data:` URL, which can contain percent-encoded bytes.
ParseResult<std::vector<uint8_t>> DecodeBase64Payload(std::string_view payload) {
  if (payload.find('%') == std::string_view::npos) {
    return DecodeBase64Data(payload);
  }

  // INVARIANT: This buffer must stay no longer than the URL, which `maximumInputSize` limits, or an
  // untrusted URL could allocate without a limit. Percent-decoding never makes data longer.
  const std::vector<uint8_t> base64 = UrlDecode(payload);
  // NOLINTNEXTLINE: Allow reinterpret_cast
  return DecodeBase64Data({reinterpret_cast<const char*>(base64.data()), base64.size()});
}

}  // namespace

std::variant<DataUrlParser::Result, DataUrlParserError> DataUrlParser::Parse(std::string_view uri) {
  return Parse(uri, Options{});
}

std::variant<DataUrlParser::Result, DataUrlParserError> DataUrlParser::Parse(
    std::string_view uri, const Options& options) {
  if (uri.size() > options.maximumInputSize) {
    return DataUrlParserError::InputTooLarge;
  }

  constexpr std::string_view dataPrefix = "data:";
  if (!StringUtils::StartsWith(uri, dataPrefix) && uri.size() > options.maximumExternalUrlSize) {
    return DataUrlParserError::InputTooLarge;
  }

  Result result;

  if (!StringUtils::StartsWith(uri, dataPrefix)) {
    result.kind = Result::Kind::ExternalUrl;
    result.payload = RcString(uri);
    return result;
  }

  // SPEC: Fetch Standard, section 6 (data: URL processor): the fragment is excluded before the data
  // is read, so the first '#' ends the data even when it comes before the comma.
  std::string_view remaining = uri.substr(dataPrefix.size());
  remaining = remaining.substr(0, remaining.find('#'));

  result.kind = Result::Kind::Data;

  const size_t commaPos = remaining.find(',');
  if (commaPos == std::string_view::npos) {
    return DataUrlParserError::InvalidDataUrl;
  }

  const std::string_view metadata = remaining.substr(0, commaPos);
  std::string_view payload = remaining.substr(commaPos + 1);

  const std::optional<std::string_view> withoutMarker = WithoutBase64Marker(metadata);
  const std::string_view mimeTypePart = withoutMarker.value_or(metadata);

  if (!mimeTypePart.empty()) {
    if (const size_t semicolonPos = mimeTypePart.find(';');
        semicolonPos != std::string_view::npos) {
      result.mimeType = std::string(mimeTypePart.substr(0, semicolonPos));
    } else {
      result.mimeType = std::string(mimeTypePart);
    }
  }

  if (withoutMarker) {
    auto maybeLoadedData = DecodeBase64Payload(payload);
    if (maybeLoadedData.hasResult()) {
      result.payload = std::move(maybeLoadedData.result());
    } else {
      return DataUrlParserError::InvalidDataUrl;
    }
  } else {
    result.payload = UrlDecode(payload);
  }

  return result;
}

std::optional<std::string_view> DataUrlParser::WithoutBase64Marker(std::string_view metadata) {
  constexpr std::string_view kToken = "base64";

  // SPEC: Fetch Standard, section 6 (data: URL processor): white space at the end of the metadata
  // is removed before the marker is matched, and only spaces can be between the ';' and "base64".
  std::string_view rest = metadata.substr(0, metadata.find_last_not_of(" \t\n\f\r") + 1);
  if (!StringUtils::EndsWith<StringComparison::IgnoreCase>(rest, kToken)) {
    return std::nullopt;
  }
  rest.remove_suffix(kToken.size());
  rest = rest.substr(0, rest.find_last_not_of(' ') + 1);
  if (!rest.ends_with(';')) {
    return std::nullopt;
  }
  rest.remove_suffix(1);
  return rest;
}

}  // namespace donner::parser
