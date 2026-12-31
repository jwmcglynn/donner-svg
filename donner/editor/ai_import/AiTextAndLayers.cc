#include "donner/editor/ai_import/AiTextAndLayers.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace donner::editor::ai_import {
namespace {

constexpr std::array<std::uint16_t, 32> kWinAnsi80To9F = {
    0x20AC, 0x0000, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160,
    0x2039, 0x0152, 0x0000, 0x017D, 0x0000, 0x0000, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022,
    0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x0000, 0x017E, 0x0178,
};

constexpr std::array<std::uint16_t, 128> kMacRomanHigh = {
    0x00C4, 0x00C5, 0x00C7, 0x00C9, 0x00D1, 0x00D6, 0x00DC, 0x00E1, 0x00E0, 0x00E2, 0x00E4, 0x00E3,
    0x00E5, 0x00E7, 0x00E9, 0x00E8, 0x00EA, 0x00EB, 0x00ED, 0x00EC, 0x00EE, 0x00EF, 0x00F1, 0x00F3,
    0x00F2, 0x00F4, 0x00F6, 0x00F5, 0x00FA, 0x00F9, 0x00FB, 0x00FC, 0x2020, 0x00B0, 0x00A2, 0x00A3,
    0x00A7, 0x2022, 0x00B6, 0x00DF, 0x00AE, 0x00A9, 0x2122, 0x00B4, 0x00A8, 0x2260, 0x00C6, 0x00D8,
    0x221E, 0x00B1, 0x2264, 0x2265, 0x00A5, 0x00B5, 0x2202, 0x2211, 0x220F, 0x03C0, 0x222B, 0x00AA,
    0x00BA, 0x03A9, 0x00E6, 0x00F8, 0x00BF, 0x00A1, 0x00AC, 0x221A, 0x0192, 0x2248, 0x2206, 0x00AB,
    0x00BB, 0x2026, 0x00A0, 0x00C0, 0x00C3, 0x00D5, 0x0152, 0x0153, 0x2013, 0x2014, 0x201C, 0x201D,
    0x2018, 0x2019, 0x00F7, 0x25CA, 0x00FF, 0x0178, 0x2044, 0x20AC, 0x2039, 0x203A, 0xFB01, 0xFB02,
    0x2021, 0x00B7, 0x201A, 0x201E, 0x2030, 0x00C2, 0x00CA, 0x00C1, 0x00CB, 0x00C8, 0x00CD, 0x00CE,
    0x00CF, 0x00CC, 0x00D3, 0x00D4, 0xF8FF, 0x00D2, 0x00DA, 0x00DB, 0x00D9, 0x0131, 0x02C6, 0x02DC,
    0x00AF, 0x02D8, 0x02D9, 0x02DA, 0x00B8, 0x02DD, 0x02DB, 0x02C7,
};

bool IsValidXmlCodepoint(std::uint32_t cp) {
  if (cp == 0x09u || cp == 0x0Au || cp == 0x0Du) {
    return true;
  }
  if (cp < 0x20u || (cp >= 0xD800u && cp <= 0xDFFFu) || cp == 0xFFFEu || cp == 0xFFFFu) {
    return false;
  }
  return cp <= 0x10FFFFu;
}

void AppendUtf8Codepoint(std::uint32_t cp, std::string* out) {
  if (!IsValidXmlCodepoint(cp)) {
    return;
  }
  if (cp <= 0x7Fu) {
    out->push_back(static_cast<char>(cp));
  } else if (cp <= 0x7FFu) {
    out->push_back(static_cast<char>(0xC0u | (cp >> 6u)));
    out->push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
  } else if (cp <= 0xFFFFu) {
    out->push_back(static_cast<char>(0xE0u | (cp >> 12u)));
    out->push_back(static_cast<char>(0x80u | ((cp >> 6u) & 0x3Fu)));
    out->push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
  } else {
    out->push_back(static_cast<char>(0xF0u | (cp >> 18u)));
    out->push_back(static_cast<char>(0x80u | ((cp >> 12u) & 0x3Fu)));
    out->push_back(static_cast<char>(0x80u | ((cp >> 6u) & 0x3Fu)));
    out->push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
  }
}

Expected<void, AiImportError> AppendBounded(std::string* out, std::string_view piece,
                                            std::size_t maxBytes, std::size_t offset) {
  if (piece.size() > maxBytes || out->size() > maxBytes - piece.size()) {
    return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                    "Decoded PDF text exceeds SVG output limit", offset});
  }
  out->append(piece);
  return {};
}

Expected<void, AiImportError> AppendUtf8CodepointBounded(std::uint32_t cp, std::string* out,
                                                         std::size_t maxBytes, std::size_t offset) {
  std::string tmp;
  AppendUtf8Codepoint(cp, &tmp);
  return AppendBounded(out, tmp, maxBytes, offset);
}

Expected<std::string, AiImportError> DecodeUtf16BeBounded(std::string_view raw,
                                                          std::size_t maxBytes,
                                                          std::size_t offset) {
  std::string out;
  for (std::size_t i = 2u; i + 1u < raw.size(); i += 2u) {
    const std::uint16_t hi = static_cast<std::uint16_t>((static_cast<std::uint8_t>(raw[i]) << 8u) |
                                                        static_cast<std::uint8_t>(raw[i + 1u]));
    std::uint32_t cp = hi;
    if (hi >= 0xD800u && hi <= 0xDBFFu && i + 3u < raw.size()) {
      const std::uint16_t lo = static_cast<std::uint16_t>(
          (static_cast<std::uint8_t>(raw[i + 2u]) << 8u) | static_cast<std::uint8_t>(raw[i + 3u]));
      if (lo >= 0xDC00u && lo <= 0xDFFFu) {
        cp = 0x10000u + ((static_cast<std::uint32_t>(hi - 0xD800u) << 10u) | (lo - 0xDC00u));
        i += 2u;
      }
    }
    if (auto ok = AppendUtf8CodepointBounded(cp, &out, maxBytes, offset); !ok) {
      return Unexpected(ok.error());
    }
  }
  return out;
}

constexpr std::array<std::uint16_t, 95> kStandardHigh = {
    0x00A1, 0x00A2, 0x00A3, 0x2044, 0x00A5, 0x0192, 0x00A7, 0x00A4, 0x0027, 0x201C, 0x00AB, 0x2039,
    0x203A, 0xFB01, 0xFB02, 0x0000, 0x2013, 0x2020, 0x2021, 0x00B7, 0x0000, 0x00B6, 0x2022, 0x201A,
    0x201E, 0x201D, 0x00BB, 0x2026, 0x2030, 0x0000, 0x00BF, 0x0000, 0x0060, 0x00B4, 0x02C6, 0x02DC,
    0x00AF, 0x02D8, 0x02D9, 0x00A8, 0x0000, 0x02DA, 0x00B8, 0x0000, 0x02DD, 0x02DB, 0x02C7, 0x2014,
    0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000,
    0x0000, 0x0000, 0x0000, 0x0000, 0x00C6, 0x0000, 0x00AA, 0x0000, 0x0000, 0x0000, 0x0000, 0x0141,
    0x00D8, 0x0152, 0x00BA, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x00E6, 0x0000, 0x0000, 0x0000,
    0x0131, 0x0000, 0x0000, 0x0142, 0x00F8, 0x0153, 0x00DF, 0x0000, 0x0000, 0x0000, 0x0000,
};

std::uint32_t MapSingleByteCodepoint(unsigned char ch, PdfFontInfo::BaseEncoding encoding) {
  if (encoding == PdfFontInfo::BaseEncoding::MacRoman) {
    return ch >= 0x80u ? kMacRomanHigh[ch - 0x80u] : ch;
  }
  if (encoding == PdfFontInfo::BaseEncoding::WinAnsi) {
    return (ch >= 0x80u && ch <= 0x9Fu) ? kWinAnsi80To9F[ch - 0x80u] : ch;
  }
  if (ch == 0x27u) {
    return 0x2019u;
  }
  if (ch == 0x60u) {
    return 0x2018u;
  }
  return ch >= 0xA1u ? kStandardHigh[ch - 0xA1u] : (ch >= 0x80u ? 0u : ch);
}

Expected<std::string, AiImportError> DecodeSingleByteStringBounded(
    std::string_view raw, PdfFontInfo::BaseEncoding encoding, std::size_t maxBytes,
    std::size_t offset) {
  std::string out;
  out.reserve(std::min(raw.size(), maxBytes));
  for (unsigned char ch : raw) {
    const std::uint32_t cp = MapSingleByteCodepoint(ch, encoding);
    if (cp != 0u) {
      if (auto ok = AppendUtf8CodepointBounded(cp, &out, maxBytes, offset); !ok) {
        return Unexpected(ok.error());
      }
    }
  }
  return out;
}

bool IsAllowedFontFamilyChar(char c) {
  const unsigned char uc = static_cast<unsigned char>(c);
  return uc >= 0x20u && uc < 0x7Fu && c != '"' && c != '\'' && c != ';';
}

constexpr std::size_t kMaxTotalCmapBytes = 8u * 1024u * 1024u;
constexpr std::size_t kCmapEntryOverheadBytes = 64u;
constexpr std::size_t kCachedFontOverheadBytes = 64u;

struct CMapBudgetView {
  std::size_t maxEntries = 0u;
  std::size_t* usedEntries = nullptr;
  std::size_t maxBytes = 0u;
  std::size_t* usedBytes = nullptr;
};

struct FontFaceSpec {
  std::string_view pdfName;
  std::string_view family;
  int weight = 400;
  PdfFontInfo::FontStyle style = PdfFontInfo::FontStyle::Normal;
};

bool MatchStandardFontFace(std::string_view clean, PdfFontInfo* info) {
  static constexpr std::array<FontFaceSpec, 14> kStandard14 = {{
      {"Times-Roman", "Times", 400, PdfFontInfo::FontStyle::Normal},
      {"Times-Bold", "Times", 700, PdfFontInfo::FontStyle::Normal},
      {"Times-Italic", "Times", 400, PdfFontInfo::FontStyle::Italic},
      {"Times-BoldItalic", "Times", 700, PdfFontInfo::FontStyle::Italic},
      {"Helvetica", "Helvetica", 400, PdfFontInfo::FontStyle::Normal},
      {"Helvetica-Bold", "Helvetica", 700, PdfFontInfo::FontStyle::Normal},
      {"Helvetica-Oblique", "Helvetica", 400, PdfFontInfo::FontStyle::Oblique},
      {"Helvetica-BoldOblique", "Helvetica", 700, PdfFontInfo::FontStyle::Oblique},
      {"Courier", "Courier", 400, PdfFontInfo::FontStyle::Normal},
      {"Courier-Bold", "Courier", 700, PdfFontInfo::FontStyle::Normal},
      {"Courier-Oblique", "Courier", 400, PdfFontInfo::FontStyle::Oblique},
      {"Courier-BoldOblique", "Courier", 700, PdfFontInfo::FontStyle::Oblique},
      {"Symbol", "Symbol", 400, PdfFontInfo::FontStyle::Normal},
      {"ZapfDingbats", "ZapfDingbats", 400, PdfFontInfo::FontStyle::Normal},
  }};
  for (const FontFaceSpec& entry : kStandard14) {
    if (clean == entry.pdfName) {
      info->familyName = std::string(entry.family);
      info->fontWeight = entry.weight;
      info->fontStyle = entry.style;
      return true;
    }
  }
  return false;
}

bool MatchFaceSuffix(const std::string& clean, PdfFontInfo* info) {
  static constexpr std::array<FontFaceSpec, 6> kFaceSuffixes = {{
      {"-BoldItalic", "", 700, PdfFontInfo::FontStyle::Italic},
      {"-BoldOblique", "", 700, PdfFontInfo::FontStyle::Oblique},
      {"-Bold", "", 700, PdfFontInfo::FontStyle::Normal},
      {"-Italic", "", 400, PdfFontInfo::FontStyle::Italic},
      {"-Oblique", "", 400, PdfFontInfo::FontStyle::Oblique},
      {"-Regular", "", 400, PdfFontInfo::FontStyle::Normal},
  }};
  for (const FontFaceSpec& suffix : kFaceSuffixes) {
    if (clean.size() > suffix.pdfName.size() && std::string_view(clean).ends_with(suffix.pdfName)) {
      info->familyName = clean.substr(0u, clean.size() - suffix.pdfName.size());
      info->fontWeight = suffix.weight;
      info->fontStyle = suffix.style;
      return true;
    }
  }
  return false;
}

void ApplyFontFaceName(std::string_view baseFont, PdfFontInfo* info) {
  if (baseFont.size() > 7u && baseFont[6] == '+' &&
      std::all_of(baseFont.begin(), baseFont.begin() + 6,
                  [](char c) { return c >= 'A' && c <= 'Z'; })) {
    baseFont.remove_prefix(7u);
  }
  std::string clean;
  for (char c : baseFont) {
    if (IsAllowedFontFamilyChar(c)) {
      clean.push_back(c);
    }
  }
  if (clean.empty()) {
    info->familyName = "sans-serif";
    return;
  }
  if (MatchStandardFontFace(clean, info) || MatchFaceSuffix(clean, info)) {
    return;
  }
  info->familyName = std::move(clean);
}

int UpperHexDigit(char c) {
  if (c >= '0' && c <= '9') {
    return c - '0';
  }
  if (c >= 'A' && c <= 'F') {
    return 10 + (c - 'A');
  }
  return -1;
}

bool ParseHexCodepoint(std::string_view hex, std::uint32_t* out) {
  std::uint32_t value = 0u;
  for (char c : hex) {
    const int d = UpperHexDigit(c);
    if (d < 0) {
      return false;
    }
    value = (value << 4u) | static_cast<std::uint32_t>(d);
  }
  *out = value;
  return true;
}

std::string DecodePrefixedUniGlyphs(std::string_view hex) {
  std::string out;
  for (std::size_t i = 0u; i < hex.size(); i += 4u) {
    std::uint32_t cp = 0u;
    if (!ParseHexCodepoint(hex.substr(i, 4u), &cp) || !IsValidXmlCodepoint(cp)) {
      return {};
    }
    AppendUtf8Codepoint(cp, &out);
  }
  return out;
}

std::string DecodeUniGlyphName(std::string_view glyphName) {
  if (glyphName.size() >= 7u && glyphName.starts_with("uni") &&
      ((glyphName.size() - 3u) % 4u) == 0u) {
    return DecodePrefixedUniGlyphs(glyphName.substr(3u));
  }
  if (glyphName.size() >= 5u && glyphName.size() <= 7u && glyphName[0] == 'u') {
    std::uint32_t cp = 0u;
    if (ParseHexCodepoint(glyphName.substr(1u), &cp) && IsValidXmlCodepoint(cp)) {
      std::string out;
      AppendUtf8Codepoint(cp, &out);
      return out;
    }
  }
  return {};
}

std::string GlyphNameToUtf8(std::string_view glyphName) {
  static constexpr std::array<std::pair<std::string_view, std::string_view>, 179> kNamedGlyphs = {{
      {"space", " "},
      {"nbspace", " "},
      {"exclam", "!"},
      {"quotedbl", "\""},
      {"numbersign", "#"},
      {"dollar", "$"},
      {"percent", "%"},
      {"ampersand", "&"},
      {"quotesingle", "'"},
      {"parenleft", "("},
      {"parenright", ")"},
      {"asterisk", "*"},
      {"plus", "+"},
      {"comma", ","},
      {"hyphen", "-"},
      {"minus", "\xE2\x88\x92"},
      {"period", "."},
      {"slash", "/"},
      {"zero", "0"},
      {"one", "1"},
      {"two", "2"},
      {"three", "3"},
      {"four", "4"},
      {"five", "5"},
      {"six", "6"},
      {"seven", "7"},
      {"eight", "8"},
      {"nine", "9"},
      {"colon", ":"},
      {"semicolon", ";"},
      {"less", "<"},
      {"equal", "="},
      {"greater", ">"},
      {"question", "?"},
      {"at", "@"},
      {"bracketleft", "["},
      {"backslash", "\\"},
      {"bracketright", "]"},
      {"asciicircum", "^"},
      {"underscore", "_"},
      {"grave", "`"},
      {"braceleft", "{"},
      {"bar", "|"},
      {"braceright", "}"},
      {"asciitilde", "~"},
      {"exclamdown", "\xC2\xA1"},
      {"cent", "\xC2\xA2"},
      {"sterling", "\xC2\xA3"},
      {"currency", "\xC2\xA4"},
      {"yen", "\xC2\xA5"},
      {"brokenbar", "\xC2\xA6"},
      {"section", "\xC2\xA7"},
      {"dieresis", "\xC2\xA8"},
      {"copyright", "\xC2\xA9"},
      {"ordfeminine", "\xC2\xAA"},
      {"guillemotleft", "\xC2\xAB"},
      {"logicalnot", "\xC2\xAC"},
      {"softhyphen", "\xC2\xAD"},
      {"registered", "\xC2\xAE"},
      {"macron", "\xC2\xAF"},
      {"degree", "\xC2\xB0"},
      {"plusminus", "\xC2\xB1"},
      {"twosuperior", "\xC2\xB2"},
      {"threesuperior", "\xC2\xB3"},
      {"acute", "\xC2\xB4"},
      {"mu", "\xC2\xB5"},
      {"paragraph", "\xC2\xB6"},
      {"periodcentered", "\xC2\xB7"},
      {"cedilla", "\xC2\xB8"},
      {"onesuperior", "\xC2\xB9"},
      {"ordmasculine", "\xC2\xBA"},
      {"guillemotright", "\xC2\xBB"},
      {"onequarter", "\xC2\xBC"},
      {"onehalf", "\xC2\xBD"},
      {"threequarters", "\xC2\xBE"},
      {"questiondown", "\xC2\xBF"},
      {"Agrave", "\xC3\x80"},
      {"Aacute", "\xC3\x81"},
      {"Acircumflex", "\xC3\x82"},
      {"Atilde", "\xC3\x83"},
      {"Adieresis", "\xC3\x84"},
      {"Aring", "\xC3\x85"},
      {"AE", "\xC3\x86"},
      {"Ccedilla", "\xC3\x87"},
      {"Egrave", "\xC3\x88"},
      {"Eacute", "\xC3\x89"},
      {"Ecircumflex", "\xC3\x8A"},
      {"Edieresis", "\xC3\x8B"},
      {"Igrave", "\xC3\x8C"},
      {"Iacute", "\xC3\x8D"},
      {"Icircumflex", "\xC3\x8E"},
      {"Idieresis", "\xC3\x8F"},
      {"Eth", "\xC3\x90"},
      {"Ntilde", "\xC3\x91"},
      {"Ograve", "\xC3\x92"},
      {"Oacute", "\xC3\x93"},
      {"Ocircumflex", "\xC3\x94"},
      {"Otilde", "\xC3\x95"},
      {"Odieresis", "\xC3\x96"},
      {"multiply", "\xC3\x97"},
      {"Oslash", "\xC3\x98"},
      {"Ugrave", "\xC3\x99"},
      {"Uacute", "\xC3\x9A"},
      {"Ucircumflex", "\xC3\x9B"},
      {"Udieresis", "\xC3\x9C"},
      {"Yacute", "\xC3\x9D"},
      {"Thorn", "\xC3\x9E"},
      {"germandbls", "\xC3\x9F"},
      {"agrave", "\xC3\xA0"},
      {"aacute", "\xC3\xA1"},
      {"acircumflex", "\xC3\xA2"},
      {"atilde", "\xC3\xA3"},
      {"adieresis", "\xC3\xA4"},
      {"aring", "\xC3\xA5"},
      {"ae", "\xC3\xA6"},
      {"ccedilla", "\xC3\xA7"},
      {"egrave", "\xC3\xA8"},
      {"eacute", "\xC3\xA9"},
      {"ecircumflex", "\xC3\xAA"},
      {"edieresis", "\xC3\xAB"},
      {"igrave", "\xC3\xAC"},
      {"iacute", "\xC3\xAD"},
      {"icircumflex", "\xC3\xAE"},
      {"idieresis", "\xC3\xAF"},
      {"eth", "\xC3\xB0"},
      {"ntilde", "\xC3\xB1"},
      {"ograve", "\xC3\xB2"},
      {"oacute", "\xC3\xB3"},
      {"ocircumflex", "\xC3\xB4"},
      {"otilde", "\xC3\xB5"},
      {"odieresis", "\xC3\xB6"},
      {"divide", "\xC3\xB7"},
      {"oslash", "\xC3\xB8"},
      {"ugrave", "\xC3\xB9"},
      {"uacute", "\xC3\xBA"},
      {"ucircumflex", "\xC3\xBB"},
      {"udieresis", "\xC3\xBC"},
      {"yacute", "\xC3\xBD"},
      {"thorn", "\xC3\xBE"},
      {"ydieresis", "\xC3\xBF"},
      {"dotlessi", "\xC4\xB1"},
      {"Lslash", "\xC5\x81"},
      {"lslash", "\xC5\x82"},
      {"OE", "\xC5\x92"},
      {"oe", "\xC5\x93"},
      {"Scaron", "\xC5\xA0"},
      {"scaron", "\xC5\xA1"},
      {"Ydieresis", "\xC5\xB8"},
      {"Zcaron", "\xC5\xBD"},
      {"zcaron", "\xC5\xBE"},
      {"florin", "\xC6\x92"},
      {"circumflex", "\xCB\x86"},
      {"caron", "\xCB\x87"},
      {"breve", "\xCB\x98"},
      {"dotaccent", "\xCB\x99"},
      {"ring", "\xCB\x9A"},
      {"ogonek", "\xCB\x9B"},
      {"tilde", "\xCB\x9C"},
      {"hungarumlaut", "\xCB\x9D"},
      {"endash", "\xE2\x80\x93"},
      {"emdash", "\xE2\x80\x94"},
      {"quoteleft", "\xE2\x80\x98"},
      {"quoteright", "\xE2\x80\x99"},
      {"quotesinglbase", "\xE2\x80\x9A"},
      {"quotedblleft", "\xE2\x80\x9C"},
      {"quotedblright", "\xE2\x80\x9D"},
      {"quotedblbase", "\xE2\x80\x9E"},
      {"dagger", "\xE2\x80\xA0"},
      {"daggerdbl", "\xE2\x80\xA1"},
      {"bullet", "\xE2\x80\xA2"},
      {"ellipsis", "\xE2\x80\xA6"},
      {"perthousand", "\xE2\x80\xB0"},
      {"guilsinglleft", "\xE2\x80\xB9"},
      {"guilsinglright", "\xE2\x80\xBA"},
      {"fraction", "\xE2\x81\x84"},
      {"Euro", "\xE2\x82\xAC"},
      {"trademark", "\xE2\x84\xA2"},
      {"fi", "\xEF\xAC\x81"},
      {"fl", "\xEF\xAC\x82"},
  }};
  for (const auto& [name, utf8] : kNamedGlyphs) {
    if (name == glyphName) {
      return std::string(utf8);
    }
  }
  if (glyphName.size() == 1u) {
    return std::string(glyphName);
  }
  return DecodeUniGlyphName(glyphName);
}

std::size_t DecodeUtf8Sequence(std::string_view s, std::size_t pos, std::size_t length,
                               std::uint32_t leadMask, std::uint32_t minCp, std::uint32_t* cpOut) {
  if (pos + length > s.size()) {
    *cpOut = 0u;
    return 1u;
  }
  std::uint32_t cp = static_cast<unsigned char>(s[pos]) & leadMask;
  for (std::size_t i = 1u; i < length; ++i) {
    const unsigned char b = static_cast<unsigned char>(s[pos + i]);
    if ((b & 0xC0u) != 0x80u) {
      *cpOut = 0u;
      return 1u;
    }
    cp = (cp << 6u) | (b & 0x3Fu);
  }
  *cpOut = cp >= minCp ? cp : 0u;
  return length;
}

std::size_t DecodeUtf8Scalar(std::string_view s, std::size_t pos, std::uint32_t* cpOut) {
  const unsigned char b0 = static_cast<unsigned char>(s[pos]);
  if (b0 < 0x80u) {
    *cpOut = b0;
    return 1u;
  }
  if ((b0 & 0xE0u) == 0xC0u) {
    return DecodeUtf8Sequence(s, pos, 2u, 0x1Fu, 0x80u, cpOut);
  }
  if ((b0 & 0xF0u) == 0xE0u) {
    return DecodeUtf8Sequence(s, pos, 3u, 0x0Fu, 0x800u, cpOut);
  }
  if ((b0 & 0xF8u) == 0xF0u) {
    return DecodeUtf8Sequence(s, pos, 4u, 0x07u, 0x10000u, cpOut);
  }
  *cpOut = 0u;
  return 1u;
}

Expected<std::string, AiImportError> SanitizeUtf8ForXmlBounded(std::string_view utf8,
                                                               std::size_t maxBytes,
                                                               std::size_t offset) {
  std::string out;
  out.reserve(std::min(utf8.size(), maxBytes));
  std::size_t pos = 0u;
  while (pos < utf8.size()) {
    std::uint32_t cp = 0u;
    pos += DecodeUtf8Scalar(utf8, pos, &cp);
    if (cp != 0u) {
      if (auto ok = AppendUtf8CodepointBounded(cp, &out, maxBytes, offset); !ok) {
        return Unexpected(ok.error());
      }
    }
  }
  return out;
}

Expected<std::string, AiImportError> DecodePdfTextStringBounded(std::string_view raw,
                                                                std::size_t maxBytes,
                                                                std::size_t offset) {
  if (raw.size() >= 2u && static_cast<unsigned char>(raw[0]) == 0xFEu &&
      static_cast<unsigned char>(raw[1]) == 0xFFu) {
    return DecodeUtf16BeBounded(raw, maxBytes, offset);
  }
  if (raw.size() >= 3u && static_cast<unsigned char>(raw[0]) == 0xEFu &&
      static_cast<unsigned char>(raw[1]) == 0xBBu && static_cast<unsigned char>(raw[2]) == 0xBFu) {
    return SanitizeUtf8ForXmlBounded(raw.substr(3u), maxBytes, offset);
  }
  return DecodeSingleByteStringBounded(raw, PdfFontInfo::BaseEncoding::WinAnsi, maxBytes, offset);
}

std::uint64_t PackToUnicodeKey(std::size_t byteLen, std::uint32_t code) {
  return (static_cast<std::uint64_t>(byteLen) << 32u) | code;
}

Expected<void, AiImportError> ChargeCmapBytes(std::size_t bytes, std::size_t maxBytes,
                                              std::size_t* usedBytes) {
  if (bytes > maxBytes || *usedBytes > maxBytes - bytes) {
    return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                    "Document-wide CMap cache budget exceeded", 0u});
  }
  *usedBytes += bytes;
  return {};
}

Expected<void, AiImportError> InsertToUnicodeMapping(std::size_t byteLen, std::uint32_t code,
                                                     std::string value, PdfFontInfo* info,
                                                     CMapBudgetView* budget) {
  const std::uint64_t key = PackToUnicodeKey(byteLen, code);
  if (auto it = info->toUnicode.find(key); it != info->toUnicode.end()) {
    if (value.size() > it->second.size()) {
      if (auto ok = ChargeCmapBytes(value.size() - it->second.size(), budget->maxBytes,
                                    budget->usedBytes);
          !ok) {
        return ok;
      }
    } else {
      *budget->usedBytes -= (it->second.size() - value.size());
    }
    it->second = std::move(value);
    return {};
  }
  if (*budget->usedEntries >= budget->maxEntries) {
    return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                    "Document-wide CMap cache budget exceeded", 0u});
  }
  if (kCmapEntryOverheadBytes > budget->maxBytes ||
      value.size() > budget->maxBytes - kCmapEntryOverheadBytes) {
    return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                    "Document-wide CMap cache budget exceeded", 0u});
  }
  if (auto ok = ChargeCmapBytes(kCmapEntryOverheadBytes + value.size(), budget->maxBytes,
                                budget->usedBytes);
      !ok) {
    return ok;
  }
  ++(*budget->usedEntries);
  info->hasToUnicodeLength[byteLen] = true;
  info->toUnicode.emplace(key, std::move(value));
  return {};
}

std::uint32_t ReadBigEndianCode(std::string_view bytes) {
  std::uint32_t code = 0u;
  for (unsigned char ch : bytes) {
    code = (code << 8u) | ch;
  }
  return code;
}

std::string DecodeCMapTargetUtf16(std::string_view bytes) {
  std::string out;
  for (std::size_t i = 0u; i + 1u < bytes.size(); i += 2u) {
    const std::uint16_t hi = static_cast<std::uint16_t>(
        (static_cast<std::uint8_t>(bytes[i]) << 8u) | static_cast<std::uint8_t>(bytes[i + 1u]));
    if (hi >= 0xD800u && hi <= 0xDBFFu && i + 3u < bytes.size()) {
      const std::uint16_t lo =
          static_cast<std::uint16_t>((static_cast<std::uint8_t>(bytes[i + 2u]) << 8u) |
                                     static_cast<std::uint8_t>(bytes[i + 3u]));
      if (lo >= 0xDC00u && lo <= 0xDFFFu) {
        AppendUtf8Codepoint(
            0x10000u + ((static_cast<std::uint32_t>(hi - 0xD800u) << 10u) | (lo - 0xDC00u)), &out);
        i += 2u;
        continue;
      }
    }
    AppendUtf8Codepoint(hi, &out);
  }
  return out;
}

constexpr std::size_t kMaxCodeSpaceRanges = 256u;
constexpr std::size_t kCodeSpaceRangeOverheadBytes = 16u;
constexpr std::size_t kDifferenceOverheadBytes = 64u;

Expected<bool, AiImportError> ApplyCodeSpaceRangeEntry(const PdfToken& lowTok,
                                                       const PdfToken& highTok,
                                                       const AiImportLimits& limits,
                                                       std::size_t* entriesProcessed,
                                                       PdfFontInfo* info, CMapBudgetView* budget) {
  if (lowTok.kind != PdfToken::Kind::String || highTok.kind != PdfToken::Kind::String ||
      ++(*entriesProcessed) > limits.maxCmapEntries) {
    return false;
  }
  const std::size_t len = lowTok.text.size();
  if (info->codeSpaceCount < kMaxCodeSpaceRanges && len >= 1u && len <= 4u &&
      len == highTok.text.size()) {
    const std::uint32_t low = ReadBigEndianCode(lowTok.text);
    const std::uint32_t high = ReadBigEndianCode(highTok.text);
    if (low <= high) {
      if (auto ok =
              ChargeCmapBytes(kCodeSpaceRangeOverheadBytes, budget->maxBytes, budget->usedBytes);
          !ok) {
        return Unexpected(ok.error());
      }
      ++info->codeSpaceCount;
      info->codeSpaceByLen[len].push_back(PdfFontInfo::CodeSpaceRange{.low = low, .high = high});
    }
  }
  return true;
}

Expected<void, AiImportError> ParseCodeSpaceRangeSection(
    std::span<const uint8_t> data, std::size_t* pos, const AiImportLimits& limits,
    std::size_t* entriesProcessed, PdfFontInfo* info, CMapBudgetView* budget) {
  while (*pos < data.size()) {
    auto lowTok = ReadNextPdfToken(data, pos, limits);
    if (!lowTok || lowTok->kind == PdfToken::Kind::Eof ||
        (lowTok->kind == PdfToken::Kind::Keyword && lowTok->text == "endcodespacerange")) {
      return {};
    }
    auto highTok = ReadNextPdfToken(data, pos, limits);
    if (!highTok) {
      return {};
    }
    auto cont = ApplyCodeSpaceRangeEntry(*lowTok, *highTok, limits, entriesProcessed, info, budget);
    if (!cont.has_value()) {
      return Unexpected(cont.error());
    }
    if (!*cont) {
      return {};
    }
  }
  return {};
}

Expected<bool, AiImportError> ApplyBfCharEntry(const PdfToken& key, const PdfToken& val,
                                               const AiImportLimits& limits,
                                               std::size_t* entriesProcessed, PdfFontInfo* info,
                                               CMapBudgetView* budget) {
  if (key.kind != PdfToken::Kind::String || val.kind != PdfToken::Kind::String ||
      ++(*entriesProcessed) > limits.maxCmapEntries) {
    return false;
  }
  if (!key.text.empty() && key.text.size() <= 4u) {
    if (auto ok = InsertToUnicodeMapping(key.text.size(), ReadBigEndianCode(key.text),
                                         DecodeCMapTargetUtf16(val.text), info, budget);
        !ok) {
      return Unexpected(ok.error());
    }
  }
  return true;
}

Expected<void, AiImportError> ParseBfCharSection(std::span<const uint8_t> data, std::size_t* pos,
                                                 const AiImportLimits& limits,
                                                 std::size_t* entriesProcessed, PdfFontInfo* info,
                                                 CMapBudgetView* budget) {
  while (*pos < data.size()) {
    auto key = ReadNextPdfToken(data, pos, limits);
    if (!key || key->kind == PdfToken::Kind::Eof ||
        (key->kind == PdfToken::Kind::Keyword && key->text == "endbfchar")) {
      return {};
    }
    auto val = ReadNextPdfToken(data, pos, limits);
    if (!val) {
      return {};
    }
    auto cont = ApplyBfCharEntry(*key, *val, limits, entriesProcessed, info, budget);
    if (!cont.has_value()) {
      return Unexpected(cont.error());
    }
    if (!*cont) {
      return {};
    }
  }
  return {};
}

bool IncrementBigEndianBytes(std::string* bytes) {
  for (std::size_t i = bytes->size(); i > 0u; --i) {
    const unsigned char cur = static_cast<unsigned char>((*bytes)[i - 1u]);
    if (cur < 0xFFu) {
      (*bytes)[i - 1u] = static_cast<char>(cur + 1u);
      return true;
    }
    (*bytes)[i - 1u] = '\0';
  }
  return false;
}

Expected<void, AiImportError> AddBfRangeScalar(std::size_t byteLen, std::uint32_t startCode,
                                               std::uint32_t endCode, std::string_view destBytes,
                                               const AiImportLimits& limits,
                                               std::size_t* entriesProcessed, PdfFontInfo* info,
                                               CMapBudgetView* budget) {
  if (destBytes.empty() || destBytes.size() > 64u || (destBytes.size() % 2u) != 0u) {
    ++(*entriesProcessed);
    return {};
  }
  std::string currentDest(destBytes);
  for (std::uint32_t code = startCode; code <= endCode; ++code) {
    if (++(*entriesProcessed) > limits.maxCmapEntries) {
      return {};
    }
    if (auto ok =
            InsertToUnicodeMapping(byteLen, code, DecodeCMapTargetUtf16(currentDest), info, budget);
        !ok) {
      return ok;
    }
    if (code == UINT32_MAX || !IncrementBigEndianBytes(&currentDest)) {
      return {};
    }
  }
  return {};
}

Expected<void, AiImportError> ParseBfRangeArray(std::span<const uint8_t> data, std::size_t* pos,
                                                std::size_t byteLen, std::uint32_t startCode,
                                                std::uint32_t endCode, const AiImportLimits& limits,
                                                std::size_t* entriesProcessed, PdfFontInfo* info,
                                                CMapBudgetView* budget) {
  std::uint32_t code = startCode;
  while (*pos < data.size()) {
    auto elem = ReadNextPdfToken(data, pos, limits);
    if (!elem || elem->kind == PdfToken::Kind::Eof || elem->kind == PdfToken::Kind::ArrayEnd) {
      return {};
    }
    if (++(*entriesProcessed) > limits.maxCmapEntries) {
      return {};
    }
    if (elem->kind == PdfToken::Kind::String && code <= endCode) {
      if (auto ok = InsertToUnicodeMapping(byteLen, code, DecodeCMapTargetUtf16(elem->text), info,
                                           budget);
          !ok) {
        return ok;
      }
      if (code == UINT32_MAX) {
        return {};
      }
      ++code;
    }
  }
  return {};
}

Expected<bool, AiImportError> ApplyBfRangeEntry(std::span<const uint8_t> data, std::size_t* pos,
                                                const PdfToken& startTok, const PdfToken& endTok,
                                                const PdfToken& destTok,
                                                const AiImportLimits& limits,
                                                std::size_t* entriesProcessed, PdfFontInfo* info,
                                                CMapBudgetView* budget) {
  if (startTok.kind != PdfToken::Kind::String || endTok.kind != PdfToken::Kind::String) {
    return false;
  }
  const std::size_t byteLen = startTok.text.size();
  if (byteLen == 0u || byteLen > 4u || endTok.text.size() != byteLen) {
    ++(*entriesProcessed);
    return true;
  }
  const std::uint32_t startCode = ReadBigEndianCode(startTok.text);
  const std::uint32_t endCode = ReadBigEndianCode(endTok.text);
  if (destTok.kind == PdfToken::Kind::String) {
    if (auto ok = AddBfRangeScalar(byteLen, startCode, endCode, destTok.text, limits,
                                   entriesProcessed, info, budget);
        !ok) {
      return Unexpected(ok.error());
    }
  } else if (destTok.kind == PdfToken::Kind::ArrayStart) {
    if (auto ok = ParseBfRangeArray(data, pos, byteLen, startCode, endCode, limits,
                                    entriesProcessed, info, budget);
        !ok) {
      return Unexpected(ok.error());
    }
  } else {
    ++(*entriesProcessed);
  }
  return true;
}

Expected<void, AiImportError> ParseBfRangeSection(std::span<const uint8_t> data, std::size_t* pos,
                                                  const AiImportLimits& limits,
                                                  std::size_t* entriesProcessed, PdfFontInfo* info,
                                                  CMapBudgetView* budget) {
  while (*pos < data.size()) {
    auto startTok = ReadNextPdfToken(data, pos, limits);
    if (!startTok || startTok->kind == PdfToken::Kind::Eof ||
        (startTok->kind == PdfToken::Kind::Keyword && startTok->text == "endbfrange")) {
      return {};
    }
    auto endTok = ReadNextPdfToken(data, pos, limits);
    auto destTok = ReadNextPdfToken(data, pos, limits);
    if (!endTok || !destTok) {
      return {};
    }
    auto cont = ApplyBfRangeEntry(data, pos, *startTok, *endTok, *destTok, limits, entriesProcessed,
                                  info, budget);
    if (!cont.has_value()) {
      return Unexpected(cont.error());
    }
    if (!*cont) {
      return {};
    }
  }
  return {};
}

Expected<void, AiImportError> InsertDifferenceEntry(std::uint8_t code, std::string mapped,
                                                    PdfFontInfo* info, CMapBudgetView* budget) {
  if (auto it = info->differences.find(code); it != info->differences.end()) {
    if (mapped.size() > it->second.size()) {
      if (auto ok = ChargeCmapBytes(mapped.size() - it->second.size(), budget->maxBytes,
                                    budget->usedBytes);
          !ok) {
        return ok;
      }
    } else {
      *budget->usedBytes -= (it->second.size() - mapped.size());
    }
    it->second = std::move(mapped);
    return {};
  }
  if (kDifferenceOverheadBytes > budget->maxBytes ||
      mapped.size() > budget->maxBytes - kDifferenceOverheadBytes) {
    return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                    "Document-wide CMap cache budget exceeded", 0u});
  }
  if (auto ok = ChargeCmapBytes(kDifferenceOverheadBytes + mapped.size(), budget->maxBytes,
                                budget->usedBytes);
      !ok) {
    return ok;
  }
  info->differences.emplace(code, std::move(mapped));
  return {};
}

Expected<void, AiImportError> ApplyDifferenceName(std::string_view glyphName, std::uint8_t code,
                                                  PdfFontInfo* info,
                                                  std::vector<AiImportWarning>* warnings,
                                                  bool* warnedUnsupported, CMapBudgetView* budget) {
  std::string mapped = GlyphNameToUtf8(glyphName);
  if (mapped.empty() && warnings != nullptr && !*warnedUnsupported) {
    *warnedUnsupported = true;
    warnings->push_back(AiImportWarning{"Skipped unsupported glyph name in /Differences."});
  }
  return InsertDifferenceEntry(code, std::move(mapped), info, budget);
}

Expected<void, AiImportError> ParseEncodingDifferences(const PdfDocument& doc, const PdfArray& arr,
                                                       PdfFontInfo* info,
                                                       std::vector<AiImportWarning>* warnings,
                                                       CMapBudgetView* budget) {
  std::uint32_t code = 0u;
  bool warnedUnsupported = false;
  for (const PdfValue& item : arr.items) {
    auto resolved = doc.resolve(item);
    if (!resolved) {
      return {};
    }
    if (resolved->asInt() && *resolved->asInt() >= 0 && *resolved->asInt() <= 255) {
      code = static_cast<std::uint32_t>(*resolved->asInt());
    } else if (resolved->asName() != nullptr && code <= 255u) {
      if (auto ok = ApplyDifferenceName(*resolved->asName(), static_cast<std::uint8_t>(code), info,
                                        warnings, &warnedUnsupported, budget);
          !ok) {
        return ok;
      }
      ++code;
    }
  }
  return {};
}

void ApplyNamedEncoding(std::string_view name, PdfFontInfo* info) {
  if (name == "MacRomanEncoding") {
    info->baseEncoding = PdfFontInfo::BaseEncoding::MacRoman;
  } else if (name == "WinAnsiEncoding") {
    info->baseEncoding = PdfFontInfo::BaseEncoding::WinAnsi;
  } else if (name == "StandardEncoding") {
    info->baseEncoding = PdfFontInfo::BaseEncoding::Standard;
  }
}

Expected<void, AiImportError> ApplyFontEncoding(const PdfDocument& doc, const PdfValue& encVal,
                                                PdfFontInfo* info,
                                                std::vector<AiImportWarning>* warnings,
                                                CMapBudgetView* budget) {
  auto resolved = doc.resolve(encVal);
  if (!resolved) {
    return {};
  }
  if (const std::string* name = resolved->asName()) {
    ApplyNamedEncoding(*name, info);
    return {};
  }
  const PdfDict* dict = resolved->asDict();
  if (dict == nullptr) {
    return {};
  }
  if (const PdfValue* baseVal = dict->find("BaseEncoding"); baseVal != nullptr) {
    if (auto base = doc.resolve(*baseVal); base && base->asName() != nullptr) {
      ApplyNamedEncoding(*base->asName(), info);
    }
  }
  if (const PdfValue* diffVal = dict->find("Differences"); diffVal != nullptr) {
    if (auto diff = doc.resolve(*diffVal); diff && diff->asArray() != nullptr) {
      return ParseEncodingDifferences(doc, *diff->asArray(), info, warnings, budget);
    }
  }
  return {};
}

void MergeSortedRanges(std::vector<PdfFontInfo::CodeSpaceRange>* ranges) {
  std::sort(ranges->begin(), ranges->end(),
            [](const auto& a, const auto& b) { return a.low < b.low; });
  std::size_t write = 0u;
  for (std::size_t i = 1u; i < ranges->size(); ++i) {
    auto& prev = (*ranges)[write];
    const auto& cur = (*ranges)[i];
    if (cur.low <= prev.high || (prev.high < UINT32_MAX && cur.low == prev.high + 1u)) {
      prev.high = std::max(prev.high, cur.high);
    } else {
      (*ranges)[++write] = cur;
    }
  }
  ranges->resize(write + 1u);
}

void FinalizeCodeSpaceIndex(PdfFontInfo* info) {
  info->singleByteInCodeSpace.fill(false);
  for (std::size_t len = 1u; len <= 4u; ++len) {
    auto& ranges = info->codeSpaceByLen[len];
    if (!ranges.empty()) {
      MergeSortedRanges(&ranges);
    }
  }
  for (const auto& r : info->codeSpaceByLen[1]) {
    for (std::uint32_t c = r.low; c <= r.high && c < 256u; ++c) {
      info->singleByteInCodeSpace[c] = true;
    }
  }
}

bool ContainsCodeInSortedRanges(const std::vector<PdfFontInfo::CodeSpaceRange>& ranges,
                                std::uint32_t code) {
  if (ranges.empty()) {
    return false;
  }
  auto it = std::upper_bound(
      ranges.begin(), ranges.end(), code,
      [](std::uint32_t value, const PdfFontInfo::CodeSpaceRange& r) { return value < r.low; });
  if (it == ranges.begin()) {
    return false;
  }
  --it;
  return code <= it->high;
}

bool MatchDeclaredCodeSpace(std::string_view raw, std::size_t pos, const PdfFontInfo& font,
                            std::size_t* lenOut, std::uint32_t* codeOut) {
  if (font.singleByteInCodeSpace[static_cast<unsigned char>(raw[pos])]) {
    *lenOut = 1u;
    *codeOut = static_cast<unsigned char>(raw[pos]);
    return true;
  }
  for (std::size_t len = 2u; len <= 4u && pos + len <= raw.size(); ++len) {
    const std::uint32_t code = ReadBigEndianCode(raw.substr(pos, len));
    if (ContainsCodeInSortedRanges(font.codeSpaceByLen[len], code)) {
      *lenOut = len;
      *codeOut = code;
      return true;
    }
  }
  return false;
}

struct CodeMatch {
  std::size_t byteLen = 1u;
  const std::string* replacement = nullptr;
  bool inCodeSpace = false;
};

CodeMatch MatchToUnicodeAt(std::string_view raw, std::size_t pos, const PdfFontInfo& font) {
  std::size_t csLen = 0u;
  std::uint32_t csCode = 0u;
  if (MatchDeclaredCodeSpace(raw, pos, font, &csLen, &csCode)) {
    auto it = font.toUnicode.find(PackToUnicodeKey(csLen, csCode));
    return CodeMatch{.byteLen = csLen,
                     .replacement = it != font.toUnicode.end() ? &it->second : nullptr,
                     .inCodeSpace = true};
  }
  for (std::size_t len = 1u; len <= 4u && pos + len <= raw.size(); ++len) {
    if (!font.hasToUnicodeLength[len]) {
      continue;
    }
    const std::uint32_t code = ReadBigEndianCode(raw.substr(pos, len));
    if (auto it = font.toUnicode.find(PackToUnicodeKey(len, code)); it != font.toUnicode.end()) {
      return CodeMatch{.byteLen = len, .replacement = &it->second, .inCodeSpace = true};
    }
  }
  return CodeMatch{};
}

Expected<std::string, AiImportError> DecodeWithToUnicode(std::string_view raw,
                                                         const PdfFontInfo& font,
                                                         std::size_t maxOutputBytes,
                                                         std::size_t offset) {
  std::string out;
  std::size_t pos = 0u;
  while (pos < raw.size()) {
    const CodeMatch match = MatchToUnicodeAt(raw, pos, font);
    if (match.replacement != nullptr) {
      if (auto ok = AppendBounded(&out, *match.replacement, maxOutputBytes, offset); !ok) {
        return Unexpected(ok.error());
      }
    } else if (match.byteLen == 1u && !match.inCodeSpace) {
      const std::uint32_t cp =
          MapSingleByteCodepoint(static_cast<unsigned char>(raw[pos]), font.baseEncoding);
      if (cp != 0u) {
        if (auto ok = AppendUtf8CodepointBounded(cp, &out, maxOutputBytes, offset); !ok) {
          return Unexpected(ok.error());
        }
      }
    }
    pos += match.byteLen;
  }
  return out;
}

Expected<std::string, AiImportError> DecodeWithFontEncoding(std::string_view raw,
                                                            const PdfFontInfo& font,
                                                            std::size_t maxOutputBytes,
                                                            std::size_t offset) {
  std::string out;
  out.reserve(std::min(raw.size(), maxOutputBytes));
  for (unsigned char ch : raw) {
    if (auto it = font.differences.find(ch); it != font.differences.end()) {
      if (auto ok = AppendBounded(&out, it->second, maxOutputBytes, offset); !ok) {
        return Unexpected(ok.error());
      }
    } else {
      const std::uint32_t cp = MapSingleByteCodepoint(ch, font.baseEncoding);
      if (cp != 0u) {
        if (auto ok = AppendUtf8CodepointBounded(cp, &out, maxOutputBytes, offset); !ok) {
          return Unexpected(ok.error());
        }
      }
    }
  }
  return out;
}

void RecordOcgRefArray(const PdfDocument& doc, const PdfDict& dDict, std::string_view key,
                       std::unordered_set<std::uint32_t>* out) {
  const PdfValue* val = dDict.find(key);
  if (val == nullptr) {
    return;
  }
  auto arr = doc.resolve(*val);
  if (!arr || arr->asArray() == nullptr) {
    return;
  }
  for (const PdfValue& item : arr->asArray()->items) {
    if (const PdfRef* ref = item.asRef()) {
      out->insert(ref->objNum);
    }
  }
}

void RecordOcgConfig(const PdfDocument& doc, const PdfDict& ocProps, bool* defaultVisible,
                     std::unordered_set<std::uint32_t>* explicitOn,
                     std::unordered_set<std::uint32_t>* explicitOff) {
  const PdfValue* dVal = ocProps.find("D");
  if (dVal == nullptr) {
    return;
  }
  auto dDict = doc.resolveDict(*dVal);
  if (!dDict || *dDict == nullptr) {
    return;
  }
  if (const PdfValue* baseVal = (*dDict)->find("BaseState"); baseVal != nullptr) {
    if (auto base = doc.resolve(*baseVal); base && base->asName() != nullptr) {
      *defaultVisible = (*base->asName() != "OFF");
    }
  }
  RecordOcgRefArray(doc, **dDict, "ON", explicitOn);
  RecordOcgRefArray(doc, **dDict, "OFF", explicitOff);
}

const PdfValue* LookupResourceEntry(const PdfDocument& doc, const PdfDict& resources,
                                    std::string_view category, std::string_view name) {
  const PdfValue* mapVal = resources.find(category);
  if (mapVal == nullptr) {
    return nullptr;
  }
  auto mapDict = doc.resolveDict(*mapVal);
  return (mapDict && *mapDict != nullptr) ? (*mapDict)->find(name) : nullptr;
}

constexpr std::size_t kMaxCachedLayers = 4'096u;
constexpr std::size_t kMaxTotalLayerNameBytes = 4u * 1024u * 1024u;

bool IsAsciiAlpha(unsigned char ch) {
  return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z');
}

bool IsAsciiAlnum(unsigned char ch) {
  return IsAsciiAlpha(ch) || (ch >= '0' && ch <= '9');
}

std::string SanitizeSvgLayerIdBase(std::string_view name) {
  std::string base;
  base.reserve(std::min<std::size_t>(name.size(), 128u) + 6u);
  for (unsigned char ch : name) {
    if (IsAsciiAlnum(ch) || ch == '-' || ch == '_') {
      base.push_back(static_cast<char>(ch));
    } else if (ch == ' ') {
      base.push_back('_');
    }
  }
  if (base.empty() || !(IsAsciiAlpha(static_cast<unsigned char>(base[0])) || base[0] == '_')) {
    base.insert(0u, "layer_");
  }
  return base;
}

Expected<std::string, AiImportError> ReadOptionalSanitizedLayerName(
    const PdfDocument& doc, const PdfDict& dict, std::string_view key,
    std::size_t* remainingNameBytes) {
  const PdfValue* val = dict.find(key);
  if (val == nullptr) {
    return std::string{};
  }
  auto resolved = doc.resolve(*val);
  if (!resolved || resolved->asString() == nullptr) {
    return std::string{};
  }
  const std::string& raw = *resolved->asString();
  if (raw.size() > *remainingNameBytes) {
    return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                    "Optional-content layer name byte budget exceeded", 0u});
  }
  *remainingNameBytes -= raw.size();
  const std::string decoded = DecodePdfTextString(raw);
  return decoded.empty() ? std::string{} : SanitizeSvgLayerIdBase(decoded);
}

Expected<void, AiImportError> DispatchCMapSection(std::string_view keyword,
                                                  std::span<const uint8_t> decoded,
                                                  std::size_t* pos, const AiImportLimits& limits,
                                                  std::size_t* entriesProcessed, PdfFontInfo* info,
                                                  CMapBudgetView* budget) {
  if (keyword == "begincodespacerange") {
    return ParseCodeSpaceRangeSection(decoded, pos, limits, entriesProcessed, info, budget);
  }
  if (keyword == "beginbfchar") {
    return ParseBfCharSection(decoded, pos, limits, entriesProcessed, info, budget);
  }
  if (keyword == "beginbfrange") {
    return ParseBfRangeSection(decoded, pos, limits, entriesProcessed, info, budget);
  }
  return {};
}

Expected<void, AiImportError> ParseCMapTokens(std::span<const uint8_t> decoded,
                                              const AiImportLimits& limits, PdfFontInfo* info,
                                              CMapBudgetView* budget) {
  std::size_t pos = 0u;
  std::size_t entriesProcessed = 0u;
  while (pos < decoded.size() && entriesProcessed <= limits.maxCmapEntries) {
    auto tok = ReadNextPdfToken(decoded, &pos, limits);
    if (!tok || tok->kind == PdfToken::Kind::Eof) {
      break;
    }
    if (tok->kind == PdfToken::Kind::Keyword) {
      if (auto ok = DispatchCMapSection(tok->text, decoded, &pos, limits, &entriesProcessed, info,
                                        budget);
          !ok) {
        return ok;
      }
    }
  }
  FinalizeCodeSpaceIndex(info);
  return {};
}

void ApplyFontSubtypeAndBaseName(const PdfDocument& doc, const PdfDict& fontDict,
                                 PdfFontInfo* info) {
  if (const PdfValue* subVal = fontDict.find("Subtype"); subVal != nullptr) {
    if (auto resolved = doc.resolve(*subVal);
        resolved && resolved->asName() != nullptr && *resolved->asName() == "TrueType") {
      info->baseEncoding = PdfFontInfo::BaseEncoding::WinAnsi;
    }
  }
  if (const PdfValue* baseFont = fontDict.find("BaseFont"); baseFont != nullptr) {
    if (auto resolved = doc.resolve(*baseFont); resolved && resolved->asName() != nullptr) {
      ApplyFontFaceName(*resolved->asName(), info);
    }
  }
}

void ParseFontDescriptorMissingWidth(const PdfDocument& doc, const PdfDict& fontDict,
                                     PdfFontInfo* info) {
  const PdfValue* fdVal = fontDict.find("FontDescriptor");
  if (fdVal == nullptr) {
    return;
  }
  auto fd = doc.resolveDict(*fdVal);
  if (!fd || *fd == nullptr) {
    return;
  }
  const PdfValue* mwVal = (*fd)->find("MissingWidth");
  if (mwVal == nullptr) {
    return;
  }
  auto mw = doc.resolve(*mwVal);
  if (mw && mw->asDouble().has_value() && std::isfinite(*mw->asDouble()) &&
      *mw->asDouble() >= 0.0) {
    info->defaultWidth = *mw->asDouble();
  }
}

Expected<void, AiImportError> ReadSimpleWidthValues(const PdfDocument& doc, const PdfArray& arr,
                                                    PdfFontInfo* info, CMapBudgetView* budget) {
  if (arr.items.size() > 256u) {
    return {};
  }
  std::vector<double> widths;
  widths.reserve(arr.items.size());
  for (const PdfValue& item : arr.items) {
    auto r = doc.resolve(item);
    if (!r || !r->asDouble().has_value() || !std::isfinite(*r->asDouble()) ||
        *r->asDouble() < 0.0) {
      return {};
    }
    widths.push_back(*r->asDouble());
  }
  if (auto ok =
          ChargeCmapBytes(widths.size() * sizeof(double), budget->maxBytes, budget->usedBytes);
      !ok) {
    return ok;
  }
  info->simpleWidths = std::move(widths);
  return {};
}

Expected<void, AiImportError> ParseSimpleFontWidths(const PdfDocument& doc, const PdfDict& fontDict,
                                                    PdfFontInfo* info, CMapBudgetView* budget) {
  ParseFontDescriptorMissingWidth(doc, fontDict, info);
  if (const PdfValue* fcVal = fontDict.find("FirstChar"); fcVal != nullptr) {
    if (auto fc = doc.resolve(*fcVal);
        fc && fc->asInt().has_value() && *fc->asInt() >= 0 && *fc->asInt() <= 255) {
      info->firstChar = static_cast<int>(*fc->asInt());
    }
  }
  const PdfValue* wVal = fontDict.find("Widths");
  if (wVal == nullptr) {
    return {};
  }
  auto wRes = doc.resolve(*wVal);
  if (!wRes || wRes->asArray() == nullptr) {
    return {};
  }
  return ReadSimpleWidthValues(doc, *wRes->asArray(), info, budget);
}

double LookupCodeWidth(const PdfFontInfo& font, std::uint32_t code) {
  if (!font.simpleWidths.empty() && code >= static_cast<std::uint32_t>(font.firstChar)) {
    const std::size_t idx =
        static_cast<std::size_t>(code - static_cast<std::uint32_t>(font.firstChar));
    if (idx < font.simpleWidths.size()) {
      return font.simpleWidths[idx];
    }
  }
  return font.defaultWidth;
}

}  // namespace

std::string DecodePdfTextString(std::string_view raw) {
  auto res = DecodePdfTextStringBounded(raw, std::numeric_limits<std::size_t>::max(), 0u);
  return res ? std::move(*res) : std::string{};
}

std::string AllocateUniqueLayerId(const std::string& base, std::unordered_set<std::string>* usedIds,
                                  std::unordered_map<std::string, std::size_t>* nextSuffixByBase) {
  if (usedIds->insert(base).second) {
    return base;
  }
  std::size_t suffix = 2u;
  if (nextSuffixByBase != nullptr) {
    auto [it, _] = nextSuffixByBase->emplace(base, 2u);
    suffix = it->second;
  }
  std::string candidate;
  do {
    candidate = base + "_" + std::to_string(suffix++);
  } while (!usedIds->insert(candidate).second);
  if (nextSuffixByBase != nullptr) {
    (*nextSuffixByBase)[base] = suffix;
  }
  return candidate;
}

std::string SanitizeSvgLayerId(std::string_view name, std::unordered_set<std::string>* usedIds,
                               std::unordered_map<std::string, std::size_t>* nextSuffixByBase) {
  return AllocateUniqueLayerId(SanitizeSvgLayerIdBase(name), usedIds, nextSuffixByBase);
}

PdfFontCache::PdfFontCache(const PdfDocument& doc, const AiImportLimits& limits,
                           std::vector<AiImportWarning>* warnings)
    : doc_(doc),
      limits_(limits),
      warnings_(warnings),
      cmapBudget_{.maxEntries = limits.maxCmapEntries, .maxBytes = kMaxTotalCmapBytes} {}

Expected<void, AiImportError> PdfFontCache::parseToUnicodeCMap(const PdfValue& cMapRef,
                                                               PdfFontInfo* info) {
  auto stm = doc_.resolveStream(cMapRef);
  if (!stm || *stm == nullptr) {
    return {};
  }
  auto decoded = doc_.decodeStream(**stm);
  if (!decoded) {
    return decoded.error().code == AiImportErrorCode::LimitExceeded
               ? Expected<void, AiImportError>(Unexpected(decoded.error()))
               : Expected<void, AiImportError>{};
  }
  CMapBudgetView budget{.maxEntries = cmapBudget_.maxEntries,
                        .usedEntries = &cmapBudget_.usedEntries,
                        .maxBytes = cmapBudget_.maxBytes,
                        .usedBytes = &cmapBudget_.usedBytes};
  return ParseCMapTokens(*decoded, limits_, info, &budget);
}

Expected<PdfFontInfo, AiImportError> PdfFontCache::parseFontDict(const PdfDict& fontDict) {
  PdfFontInfo info{.familyName = "sans-serif"};
  ApplyFontSubtypeAndBaseName(doc_, fontDict, &info);
  CMapBudgetView budget{.maxEntries = cmapBudget_.maxEntries,
                        .usedEntries = &cmapBudget_.usedEntries,
                        .maxBytes = cmapBudget_.maxBytes,
                        .usedBytes = &cmapBudget_.usedBytes};
  if (auto ok = ParseSimpleFontWidths(doc_, fontDict, &info, &budget); !ok) {
    return Unexpected(ok.error());
  }
  if (const PdfValue* encVal = fontDict.find("Encoding"); encVal != nullptr) {
    if (auto ok = ApplyFontEncoding(doc_, *encVal, &info, warnings_, &budget); !ok) {
      return Unexpected(ok.error());
    }
  }
  if (const PdfValue* tuVal = fontDict.find("ToUnicode"); tuVal != nullptr) {
    if (auto ok = parseToUnicodeCMap(*tuVal, &info); !ok) {
      return Unexpected(ok.error());
    }
  }
  return info;
}

Expected<std::shared_ptr<const PdfFontInfo>, AiImportError> PdfFontCache::getFont(
    const std::string& resourceName, const PdfDict& resources) {
  const PdfValue* fontEntry = LookupResourceEntry(doc_, resources, "Font", resourceName);
  if (fontEntry == nullptr) {
    return std::shared_ptr<const PdfFontInfo>{};
  }
  if (const PdfRef* ref = fontEntry->asRef()) {
    const std::uint64_t key =
        (static_cast<std::uint64_t>(ref->objNum) << 16u) | static_cast<std::uint64_t>(ref->gen);
    if (auto it = byRefKey_.find(key); it != byRefKey_.end()) {
      return it->second;
    }
    auto resolved = doc_.resolveDict(*fontEntry);
    if (!resolved || *resolved == nullptr) {
      return std::shared_ptr<const PdfFontInfo>{};
    }
    if (auto ok =
            ChargeCmapBytes(kCachedFontOverheadBytes, cmapBudget_.maxBytes, &cmapBudget_.usedBytes);
        !ok) {
      return Unexpected(ok.error());
    }
    auto parsed = parseFontDict(**resolved);
    if (!parsed) {
      return Unexpected(parsed.error());
    }
    auto shared = std::make_shared<const PdfFontInfo>(std::move(*parsed));
    byRefKey_.emplace(key, shared);
    return shared;
  }
  auto resolved = doc_.resolveDict(*fontEntry);
  if (!resolved || *resolved == nullptr) {
    return std::shared_ptr<const PdfFontInfo>{};
  }
  auto parsed = parseFontDict(**resolved);
  if (!parsed) {
    return Unexpected(parsed.error());
  }
  return std::make_shared<const PdfFontInfo>(std::move(*parsed));
}

Expected<std::string, AiImportError> PdfFontCache::decodeString(std::string_view raw,
                                                                const PdfFontInfo* font,
                                                                std::size_t maxOutputBytes,
                                                                std::size_t offset) {
  if (font == nullptr) {
    return DecodePdfTextStringBounded(raw, maxOutputBytes, offset);
  }
  if (!font->toUnicode.empty()) {
    return DecodeWithToUnicode(raw, *font, maxOutputBytes, offset);
  }
  return DecodeWithFontEncoding(raw, *font, maxOutputBytes, offset);
}

double PdfFontCache::measureAdvance(std::string_view raw, const PdfFontInfo* font,
                                    double fontSize) {
  if (raw.empty() || !std::isfinite(fontSize)) {
    return 0.0;
  }
  if (font == nullptr) {
    const std::size_t units = (raw.size() >= 2u && static_cast<unsigned char>(raw[0]) == 0xFEu &&
                               static_cast<unsigned char>(raw[1]) == 0xFFu)
                                  ? (raw.size() - 2u) / 2u
                                  : raw.size();
    return static_cast<double>(units) * 0.5 * fontSize;
  }
  double totalWidth = 0.0;
  if (!font->toUnicode.empty()) {
    std::size_t pos = 0u;
    while (pos < raw.size()) {
      const CodeMatch match = MatchToUnicodeAt(raw, pos, *font);
      const std::uint32_t code = ReadBigEndianCode(raw.substr(pos, match.byteLen));
      totalWidth += LookupCodeWidth(*font, code);
      pos += match.byteLen;
    }
    return (totalWidth / 1000.0) * fontSize;
  }
  for (unsigned char ch : raw) {
    totalWidth += LookupCodeWidth(*font, ch);
  }
  return (totalWidth / 1000.0) * fontSize;
}

OptionalContentState::OptionalContentState(const PdfDocument& doc)
    : remainingNameBytes_(
          std::min<std::size_t>(doc.limits().maxSvgOutputBytes, kMaxTotalLayerNameBytes)) {
  auto catalog = doc.catalogDict();
  if (!catalog || *catalog == nullptr) {
    return;
  }
  const PdfValue* ocPropsVal = (*catalog)->find("OCProperties");
  if (ocPropsVal == nullptr) {
    return;
  }
  auto ocProps = doc.resolveDict(*ocPropsVal);
  if (ocProps && *ocProps != nullptr) {
    RecordOcgConfig(doc, **ocProps, &defaultVisible_, &explicitOnObjNums_, &explicitOffObjNums_);
  }
}

namespace {

OptionalContentState::LayerInfo FormatLayerInfo(const std::string& cachedName,
                                                std::string_view propName, bool visible) {
  return OptionalContentState::LayerInfo{
      .name = cachedName.empty() ? SanitizeSvgLayerIdBase(propName) : cachedName,
      .visible = visible};
}

bool ComputeLayerVisibility(std::uint32_t objNum, bool defaultVisible,
                            const std::unordered_set<std::uint32_t>& explicitOn,
                            const std::unordered_set<std::uint32_t>& explicitOff) {
  if (objNum == 0u) {
    return defaultVisible;
  }
  return explicitOff.count(objNum) == 0u && (defaultVisible || explicitOn.count(objNum) > 0u);
}

}  // namespace

Expected<std::optional<OptionalContentState::LayerInfo>, AiImportError>
OptionalContentState::resolveLayer(const PdfDocument& doc, std::string_view propName,
                                   const PdfDict& resources) {
  const PdfValue* ocEntry = LookupResourceEntry(doc, resources, "Properties", propName);
  if (ocEntry == nullptr) {
    return std::optional<LayerInfo>{std::nullopt};
  }
  const std::uint32_t objNum = ocEntry->asRef() != nullptr ? ocEntry->asRef()->objNum : 0u;
  if (auto it = objNum != 0u ? layerCacheByObjNum_.find(objNum) : layerCacheByObjNum_.end();
      it != layerCacheByObjNum_.end()) {
    return std::optional<LayerInfo>{FormatLayerInfo(it->second.name, propName, it->second.visible)};
  }
  auto ocDict = doc.resolveDict(*ocEntry);
  if (!ocDict || *ocDict == nullptr) {
    return std::optional<LayerInfo>{std::nullopt};
  }
  auto nameRes = ReadOptionalSanitizedLayerName(doc, **ocDict, "Name", &remainingNameBytes_);
  if (!nameRes.has_value()) {
    return Unexpected(nameRes.error());
  }
  const bool visible =
      ComputeLayerVisibility(objNum, defaultVisible_, explicitOnObjNums_, explicitOffObjNums_);
  if (objNum != 0u && layerCacheByObjNum_.size() < kMaxCachedLayers) {
    layerCacheByObjNum_.emplace(objNum, LayerInfo{.name = *nameRes, .visible = visible});
  }
  return std::optional<LayerInfo>{FormatLayerInfo(*nameRes, propName, visible)};
}

}  // namespace donner::editor::ai_import
