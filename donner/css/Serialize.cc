#include "donner/css/Serialize.h"

#include <cstdint>
#include <format>
#include <type_traits>
#include <utility>

namespace donner::css {

namespace {

constexpr std::string_view kReplacementCharacter = "\xEF\xBF\xBD";

/// Appends a CSS hex escape for @p byte, followed by the space that terminates it.
void AppendHexEscape(std::string& out, unsigned char byte) {
  out += std::format("\\{:x} ", byte);
}

bool IsControl(unsigned char c) {
  return (c >= 0x01 && c <= 0x1F) || c == 0x7F;
}

bool IsAsciiDigit(unsigned char c) {
  return c >= '0' && c <= '9';
}

bool IsPlainIdentifierByte(unsigned char c) {
  return c >= 0x80 || c == '-' || c == '_' || IsAsciiDigit(c) || (c >= 'a' && c <= 'z') ||
         (c >= 'A' && c <= 'Z');
}

/// Whether the byte at @p index of an identifier needs a hex escape because it is a digit in a
/// position where it would start a number.
bool IsLeadingDigit(std::string_view value, std::size_t index) {
  const auto c = static_cast<unsigned char>(value[index]);
  return IsAsciiDigit(c) && (index == 0 || (index == 1 && value[0] == '-'));
}

std::string SerializeHash(const Token::Hash& hash) {
  if (hash.type == Token::Hash::Type::Id) {
    return "#" + SerializeIdentifier(hash.name);
  }
  // INVARIANT: The name of a color such as #123 can start with a digit, which must not be escaped,
  // or the hash becomes an ID.
  return "#" + SerializeIdentifier("_" + hash.name.str()).substr(1);
}

std::string SerializeDimension(const Token::Dimension& dimension) {
  std::string unit = SerializeIdentifier(dimension.suffixString);
  // INVARIANT: A unit such as `e3` or `e-3` must not become the exponent of the number.
  const std::size_t digit = unit.size() > 1 && unit[1] == '-' ? 2 : 1;
  if ((unit.starts_with('e') || unit.starts_with('E')) && unit.size() > digit &&
      IsAsciiDigit(static_cast<unsigned char>(unit[digit]))) {
    unit.replace(0, 1, unit.front() == 'e' ? "\\65 " : "\\45 ");
  }
  return dimension.valueString.str() + unit;
}

std::string SerializeToken(const Token& token) {
  return token.visit([&token](const auto& value) -> std::string {
    using T = std::remove_cvref_t<decltype(value)>;
    if constexpr (std::is_same_v<T, Token::String>) {
      return "\"" + SerializeStringContents(value.value, '"') + "\"";
    } else if constexpr (std::is_same_v<T, Token::Url>) {
      return "url(" + SerializeUrlTokenValue(value.value) + ")";
    } else if constexpr (std::is_same_v<T, Token::BadUrl>) {
      // INVARIANT: A bad token makes its declaration or rule invalid. It must stay a bad token, or
      // the values around it become valid or join.
      return "url(()";
    } else if constexpr (std::is_same_v<T, Token::BadString>) {
      return "\"" + SerializeStringContents(value.value, '"') + "\n";
    } else if constexpr (std::is_same_v<T, Token::Ident>) {
      return SerializeIdentifier(value.value);
    } else if constexpr (std::is_same_v<T, Token::AtKeyword>) {
      return "@" + SerializeIdentifier(value.value);
    } else if constexpr (std::is_same_v<T, Token::Hash>) {
      return SerializeHash(value);
    } else if constexpr (std::is_same_v<T, Token::Dimension>) {
      return SerializeDimension(value);
    } else if constexpr (std::is_same_v<T, Token::Delim>) {
      // SPEC: CSS Syntax 3, section 9: only a newline keeps a backslash from starting an escape.
      return value.value == '\\' ? "\\\n" : token.toCssText();
    } else {
      return token.toCssText();
    }
  });
}

bool IsDelim(const ComponentValue& value, std::string_view characters) {
  const auto* delim = value.tryGetToken<Token::Delim>();
  return delim != nullptr && characters.find(delim->value) != std::string_view::npos;
}

bool IsNumeric(const ComponentValue& value) {
  return value.isToken<Token::Number>() || value.isToken<Token::Percentage>() ||
         value.isToken<Token::Dimension>();
}

/// Whether \p value can continue a name or a number that ends before it.
bool ContinuesNameOrNumber(const ComponentValue& value) {
  return value.is<Function>() || IsNumeric(value) || value.isToken<Token::Ident>() ||
         value.isToken<Token::Url>() || value.isToken<Token::BadUrl>() ||
         value.isToken<Token::CDC>() || IsDelim(value, "-");
}

bool IsParenthesisBlock(const ComponentValue& value) {
  return value.is<SimpleBlock>() &&
         value.get<SimpleBlock>().associatedToken == Token::indexOf<Token::Parenthesis>();
}

/// Whether \p value ends with a name, or with a character that can start one.
bool EndsWithName(const ComponentValue& value) {
  return value.isToken<Token::Ident>() || value.isToken<Token::AtKeyword>() ||
         value.isToken<Token::Hash>() || value.isToken<Token::Dimension>() || IsDelim(value, "#-@");
}

/// Whether \p first and \p second are the start of a comment, or can be that of `<!--`.
bool StartsCommentOrCdo(const ComponentValue& first, const ComponentValue& second) {
  return (IsDelim(first, "/") && IsDelim(second, "*")) ||
         (IsDelim(first, "<") && IsDelim(second, "!"));
}

/// Whether \p first and \p second would become other tokens if nothing was between them.
bool NeedComment(const ComponentValue& first, const ComponentValue& second) {
  // SPEC: CSS Syntax 3, section 9 (Serialization), the table of token pairs.
  if (EndsWithName(first) || first.isToken<Token::Number>()) {
    return ContinuesNameOrNumber(second) ||
           (first.isToken<Token::Ident>() && IsParenthesisBlock(second)) ||
           (first.isToken<Token::Number>() && IsDelim(second, "%"));
  }
  return (IsDelim(first, ".+") && IsNumeric(second)) || StartsCommentOrCdo(first, second);
}

/// The characters around the values of a block.
std::pair<char, char> BracketsOf(const SimpleBlock& block) {
  if (block.associatedToken == Token::indexOf<Token::SquareBracket>()) {
    return {'[', ']'};
  }
  return block.associatedToken == Token::indexOf<Token::CurlyBracket>() ? std::pair('{', '}')
                                                                        : std::pair('(', ')');
}

void AppendComponentValues(std::string& text, std::span<const ComponentValue> values) {
  const ComponentValue* previous = nullptr;
  for (const ComponentValue& value : values) {
    if (previous != nullptr && NeedComment(*previous, value)) {
      text += "/**/";
    }
    previous = &value;
    if (value.is<Token>()) {
      text += SerializeToken(value.get<Token>());
    } else if (value.is<Function>()) {
      const auto& function = value.get<Function>();
      text += SerializeIdentifier(function.name) + "(";
      AppendComponentValues(text, function.values);
      text += ')';
    } else {
      const auto& block = value.get<SimpleBlock>();
      const auto [open, close] = BracketsOf(block);
      text += open;
      AppendComponentValues(text, block.values);
      text += close;
    }
  }
}

}  // namespace

std::string SerializeIdentifier(std::string_view value) {
  std::string out;
  if (value == "-") {
    return "\\-";
  }
  for (std::size_t i = 0; i < value.size(); ++i) {
    const auto c = static_cast<unsigned char>(value[i]);
    if (c == 0) {
      out += kReplacementCharacter;
    } else if (IsControl(c) || IsLeadingDigit(value, i)) {
      AppendHexEscape(out, c);
    } else if (IsPlainIdentifierByte(c)) {
      out.push_back(static_cast<char>(c));
    } else {
      out.push_back('\\');
      out.push_back(static_cast<char>(c));
    }
  }
  return out;
}

std::string SerializeStringContents(std::string_view value, char quote) {
  std::string out;
  for (const char ch : value) {
    const auto c = static_cast<unsigned char>(ch);
    if (c == 0) {
      out += kReplacementCharacter;
    } else if (IsControl(c)) {
      AppendHexEscape(out, c);
    } else if (ch == quote || ch == '\\') {
      out.push_back('\\');
      out.push_back(ch);
    } else {
      out.push_back(ch);
    }
  }
  return out;
}

std::string SerializeUrlTokenValue(std::string_view value) {
  std::string out;
  for (const char ch : value) {
    const auto c = static_cast<unsigned char>(ch);
    if (c == 0) {
      out += kReplacementCharacter;
    } else if (IsControl(c) || c == ' ' || ch == '"' || ch == '\'' || ch == '(' || ch == ')' ||
               ch == '\\') {
      AppendHexEscape(out, c);
    } else {
      out.push_back(ch);
    }
  }
  return out;
}

std::string SerializeComponentValues(std::span<const ComponentValue> values) {
  std::string result;
  AppendComponentValues(result, values);
  return result;
}

}  // namespace donner::css
