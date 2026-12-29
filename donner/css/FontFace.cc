#include "donner/css/FontFace.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "donner/base/StringUtils.h"

namespace donner::css {

FontFaceDescriptor IdentifyFontFaceDescriptor(std::string_view name) {
  using D = FontFaceDescriptor;
  static constexpr std::pair<std::string_view, D> kDescriptors[] = {
      {"font-family", D::Family},         {"src", D::Source},          {"font-weight", D::Weight},
      {"font-width", D::Width},           {"font-stretch", D::Width},  {"font-style", D::Style},
      {"unicode-range", D::UnicodeRange}, {"font-display", D::Display}};
  for (const auto& [key, descriptor] : kDescriptors) {
    if (StringUtils::EqualsLowercase(name, key)) {
      return descriptor;
    }
  }
  return D::Unknown;
}

namespace {

/// Append a length-prefixed field, so a delimiter inside @p value cannot be read as a field
/// boundary and let two different declarations produce one key.
void appendField(std::string& key, std::string_view value) {
  key += std::to_string(value.size());
  key += ':';
  key += value;
}

/// Round-trip finite percentages without locale-dependent formatting or precision loss.
void AppendPercentageField(std::string& key, double percentage) {
  std::array<char, 64> buffer{};
  const auto result = std::to_chars(buffer.data(), buffer.data() + buffer.size(), percentage);
  assert(result.ec == std::errc{} && "Finite percentage fits the formatting buffer");
  appendField(key, std::string_view(buffer.data(), result.ptr - buffer.data()));
}

/// Append a field holding a pointer value, as a decimal number so that the key stays printable.
void appendPointerField(std::string& key, const void* pointer) {
  appendField(key, std::to_string(reinterpret_cast<uintptr_t>(pointer)));
}

/// Append the identity key fields for a single \ref FontFaceSource entry.
void AppendFontFaceSourceKey(std::string& key, const FontFaceSource& source) {
  appendField(key, std::to_string(static_cast<int>(source.kind)));
  appendField(key, source.trusted ? "T" : "U");
  appendField(key, std::string_view(source.formatHint));
  appendField(key, source.formatHintFromMime ? "M" : "H");
  appendField(key, std::to_string(source.techHints.size()));
  for (const RcString& tech : source.techHints) {
    appendField(key, std::string_view(tech));
  }

  // INVARIANT: Tag which payload alternative is held, or a string payload can read as a payload of
  // another shape. The kind above is not enough, because a malformed source can pair any kind with
  // either alternative.
  if (const auto* text = std::get_if<RcString>(&source.payload)) {
    appendField(key, "payload-string");
    appendField(key, std::string_view(*text));
  } else if (const auto* data =
                 std::get_if<std::shared_ptr<const std::vector<uint8_t>>>(&source.payload)) {
    // INVARIANT: This is the identity of the buffer, not its contents, because hashing every byte
    // would cost more than the load that the key avoids. The buffer must stay alive for as long as
    // the key is used, or a new buffer at the same address matches it.
    appendField(key, "payload-bytes");
    appendPointerField(key, data->get());
  } else {
    // INVARIANT: A new payload alternative needs a tag of its own. Until it has one, this tag keeps
    // it apart from the known ones.
    appendField(key, "payload-unknown");
  }
}

}  // namespace

double FontFace::FontStretchPercentage(int stretch) {
  constexpr std::array<double, 9> kWidths = {50, 62.5, 75, 87.5, 100, 112.5, 125, 150, 200};
  return kWidths[std::clamp(stretch, 1, 9) - 1];
}

std::pair<double, double> FontFace::normalizedFontStretchRange() const {
  if (fontStretchPercentRange) {
    const auto [first, last] = *fontStretchPercentRange;
    if (std::isfinite(first) && std::isfinite(last) && first >= 0 && last >= 0) {
      const double minimum = std::min(first, last);
      const double maximum = std::max(first, last);
      return {minimum == 0 ? 0.0 : minimum, maximum == 0 ? 0.0 : maximum};
    }
  }
  const double width = FontStretchPercentage(fontStretch);
  return {width, width};
}

std::pair<int, int> FontFace::normalizedFontWeightRange() const {
  const int first = std::clamp(fontWeight, 1, 1000);
  const int last = std::clamp(fontWeightMaximum.value_or(fontWeight), 1, 1000);
  return first <= last ? std::pair{first, last} : std::pair{last, first};
}

bool FontFace::coversCodepoint(uint32_t codepoint) const {
  if (unicodeRange.empty()) {
    return true;
  }
  for (const UnicodeRange& range : unicodeRange) {
    if (range.contains(codepoint)) {
      return true;
    }
  }
  return false;
}

std::string FontFaceIdentityKey(const FontFace& face) {
  std::string key;
  appendField(key, StringUtils::ToLowerAscii(std::string_view(face.familyName)));
  const auto [minimumWeight, maximumWeight] = face.normalizedFontWeightRange();
  appendField(key, std::to_string(minimumWeight));
  appendField(key, std::to_string(maximumWeight));
  appendField(key, std::to_string(face.fontStyle));
  const auto [minimumWidth, maximumWidth] = face.normalizedFontStretchRange();
  AppendPercentageField(key, minimumWidth);
  AppendPercentageField(key, maximumWidth);
  appendField(key, face.fontWeightDeclared ? "W" : "-");
  appendField(key, face.fontStretchDeclared ? "S" : "-");
  appendField(key, std::to_string(static_cast<int>(face.fontDisplay)));
  appendField(key, std::to_string(face.unicodeRange.size()));
  for (const UnicodeRange& range : face.unicodeRange) {
    appendField(key, std::to_string(range.start));
    appendField(key, std::to_string(range.end));
  }
  appendField(key, std::to_string(face.sources.size()));
  for (const FontFaceSource& source : face.sources) {
    AppendFontFaceSourceKey(key, source);
  }
  appendField(key, std::to_string(face.fallbackSourceLists.size()));
  for (const std::vector<FontFaceSource>& list : face.fallbackSourceLists) {
    appendField(key, std::to_string(list.size()));
    for (const FontFaceSource& source : list) {
      AppendFontFaceSourceKey(key, source);
    }
  }

  return key;
}

}  // namespace donner::css
