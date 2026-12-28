#include <cstdlib>
#include <string>

#include "donner/base/parser/DataUrlParser.h"

namespace donner::parser {

namespace {

using ParsedUrl = std::variant<DataUrlParser::Result, DataUrlParserError>;

/// Abort unless both results are errors, or have the same type and data.
void CheckSameResult(const ParsedUrl& first, const ParsedUrl& second) {
  const auto* firstData = std::get_if<DataUrlParser::Result>(&first);
  const auto* secondData = std::get_if<DataUrlParser::Result>(&second);
  if (first.index() != second.index()) {
    std::abort();
  }
  if (firstData && secondData &&
      (firstData->payload != secondData->payload || firstData->mimeType != secondData->mimeType)) {
    std::abort();
  }
}

/// Neither percent-encoding data without a '%' nor another spelling of the base64 marker changes
/// the result.
void CheckEquivalentUrl(std::string_view url, const ParsedUrl& result) {
  constexpr std::string_view kMarker = ";base64";
  constexpr std::string_view kHexDigits = "0123456789ABCDEF";
  const std::string_view withoutFragment = url.substr(0, url.find('#'));
  const size_t comma = withoutFragment.find(',');
  if (!url.starts_with("data:") || comma == std::string_view::npos ||
      url.size() > DataUrlParser::kDefaultMaximumInputSize) {
    return;
  }

  std::string other(withoutFragment.substr(0, comma));
  if (other.ends_with(kMarker)) {
    other.replace(other.size() - kMarker.size(), kMarker.size(), ";  BaSe64 ");
  }
  other += ',';
  const std::string_view data = withoutFragment.substr(comma + 1);
  if (data.find('%') == std::string_view::npos) {
    for (const char c : data) {
      const auto byte = static_cast<unsigned char>(c);
      other += {'%', kHexDigits[byte >> 4], kHexDigits[byte & 0xF]};
    }
  } else {
    other += data;
  }
  if (other.size() <= DataUrlParser::kDefaultMaximumInputSize) {
    CheckSameResult(result, DataUrlParser::Parse(other));
  }
}

}  // namespace

/// Fuzzer entry point, see https://llvm.org/docs/LibFuzzer.html
///
/// Exercises data: URL parsing (base64 and percent-encoded payloads) and plain external URL
/// passthrough, both of which are reachable from untrusted SVG/CSS `url(...)` and `xlink:href`
/// attribute values.
extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  constexpr std::string_view kExternalUrlBudgetSeed = "EXTERNAL_URL_BUDGET\n";
  // NOLINTNEXTLINE: Allow reinterpret_cast
  const std::string_view buffer(reinterpret_cast<const char*>(data), size);

  if (buffer == kExternalUrlBudgetSeed) {
    const std::string oversized(DataUrlParser::kDefaultMaximumExternalUrlSize + 1, 'a');
    const auto oversizedResult = DataUrlParser::Parse(oversized);
    if (!std::holds_alternative<DataUrlParserError>(oversizedResult) ||
        std::get<DataUrlParserError>(oversizedResult) != DataUrlParserError::InputTooLarge) {
      std::abort();
    }
  }

  auto result = DataUrlParser::Parse(buffer);
  if (std::holds_alternative<DataUrlParser::Result>(result)) {
    const DataUrlParser::Result& parsed = std::get<DataUrlParser::Result>(result);
    if (parsed.kind == DataUrlParser::Result::Kind::Data) {
      if (!std::holds_alternative<std::vector<uint8_t>>(parsed.payload)) {
        std::abort();
      }
    } else {
      if (!std::holds_alternative<RcString>(parsed.payload)) {
        std::abort();
      }
    }
  }

  // A fragment never changes the data.
  constexpr std::string_view kFragment = "#,A";
  if (buffer.starts_with("data:") &&
      size + kFragment.size() <= DataUrlParser::kDefaultMaximumInputSize) {
    CheckSameResult(result, DataUrlParser::Parse(std::string(buffer).append(kFragment)));
  }
  CheckEquivalentUrl(buffer, result);

  DataUrlParser::Options limitedOptions;
  limitedOptions.maximumInputSize = size / 2;
  auto limitedResult = DataUrlParser::Parse(buffer, limitedOptions);
  if (size > limitedOptions.maximumInputSize &&
      (!std::holds_alternative<DataUrlParserError>(limitedResult) ||
       std::get<DataUrlParserError>(limitedResult) != DataUrlParserError::InputTooLarge)) {
    std::abort();
  }

  return 0;
}

}  // namespace donner::parser
