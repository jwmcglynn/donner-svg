#include "donner/css/parser/AnbMicrosyntaxParser.h"

#include <cmath>
#include <limits>

#include "donner/base/StringUtils.h"

namespace donner::css::parser {

namespace {

/**
 * Token for the An+B CSS microsyntax parser.
 */
struct AnbToken {
  /**
   * The type of the An+B token, from
   * https://www.w3.org/TR/css-syntax-3/#the-anb-type.
   */
  enum class Type : uint8_t {
    /// The ident 'odd'
    Odd,

    /// The ident 'even'
    Even,

    /// The token is a '+' <delim-token>
    Plus,

    /// The token is a '-' <delim-token>
    Minus,

    /// The token is a 'n' <ident-token>
    N,

    /// The token is a 'n-' <ident-token>
    NMinus,

    /// The token is a '-n' <ident-token>
    MinusN,

    /// The token is a '-n-' <ident-token>
    MinusNMinus,

    /// <n-dimension> is a <dimension-token> with its type flag set to
    /// "integer", and
    /// a unit that is an ASCII case-insensitive match for "n"
    NDimension,

    /// <ndash-dimension> is a <dimension-token> with its type flag set to
    /// "integer", and a unit that is an ASCII case-insensitive match for "n-"
    NDashDimension,

    /// <ndashdigit-dimension> is a <dimension-token> with its type flag set
    /// to "integer", and a unit that is an ASCII case-insensitive match for
    /// "n-*", where "*" is a series of one or more digits
    NDashDigitDimension,

    /// <ndashdigit-ident> is an <ident-token> whose value is an ASCII
    /// case-insensitive match for "n-*", where "*" is a series of one or more
    /// digits
    NDashDigitIdent,

    /// <dashndashdigit-ident> is an <ident-token> whose value is an ASCII
    /// case-insensitive match for "-n-*", where "*" is a series of one or
    /// more digits
    DashNDashDigitIdent,

    /// <signed-integer> is a <number-token> with its type flag set to
    /// "integer", and whose representation starts with "+" or "-"
    SignedInteger,

    /// <signless-integer> is a <number-token> with its type flag set to
    /// "integer", and whose representation starts with a digit
    SignlessInteger
  };

  Type type;                      //!< The type of the An+B token
  std::optional<int> value;       //!< The token value
  std::optional<int> digitValue;  //!< The digit value, if this is a token that has Digit in it.

  /**
   * Token for the An+B CSS microsyntax parser.
   *
   * @param type The type of the An+B token
   * @param value The token value
   */
  AnbToken(Type type, std::optional<int> value = std::nullopt,
           std::optional<int> digitValue = std::nullopt)
      : type(type), value(value), digitValue(digitValue) {
    assertInvariants();
  }

  /**
   * Validates that the type held in \ref type matches the type of the token
   * value in \ref value.
   */
  void assertInvariants() {
    if (value.has_value()) {
      assert(type == Type::NDimension || type == Type::NDashDimension ||
             type == Type::NDashDigitDimension || type == Type::SignedInteger ||
             type == Type::SignlessInteger);
    } else {
      assert(type == Type::Even || type == Type::Odd || type == Type::Plus || type == Type::Minus ||
             type == Type::N || type == Type::NMinus || type == Type::MinusN ||
             type == Type::MinusNMinus || type == Type::NDashDigitIdent ||
             type == Type::DashNDashDigitIdent);
    }

    if (digitValue.has_value()) {
      assert(type == Type::NDashDigitDimension || type == Type::NDashDigitIdent ||
             type == Type::DashNDashDigitIdent);
    }
  }
};

class AnbMicrosyntaxParserImpl {
public:
  AnbMicrosyntaxParserImpl(std::span<const css::ComponentValue> components)
      : components_(components) {}

  ParseResult<AnbValue> parse() {
    skipWhitespace();

    if (components_.empty()) {
      return ParseDiagnostic::Error("An+B microsyntax expected, found empty list",
                                    FileOffset::Offset(0));
    }

    auto firstTokenResult = consumeToken();
    if (firstTokenResult.hasError()) {
      return std::move(firstTokenResult.error());
    }

    const bool hasLeadingPlus = firstTokenResult.result().type == AnbToken::Type::Plus;
    if (hasLeadingPlus) {
      // SPEC: CSS Syntax 3, section 6.2 (The <a-n-plus-b> type): no whitespace is allowed between a
      // plus sign and an ident that starts with "n", so it is not skipped here. It is allowed
      // between any other two tokens.
      firstTokenResult = consumeToken();
    }

    if (firstTokenResult.hasError()) {
      return std::move(firstTokenResult.error());
    }

    const AnbToken firstToken = firstTokenResult.result();
    skipWhitespace();
    const std::optional<AnbToken::Type> maybeSecondTokenType = peekNextTokenType();

    if (!hasLeadingPlus) {
      if (firstToken.type == AnbToken::Type::Odd) {
        return AnbValue{2, 1};
      } else if (firstToken.type == AnbToken::Type::Even) {
        return AnbValue{2, 0};
      } else if (firstToken.type == AnbToken::Type::SignedInteger ||
                 firstToken.type == AnbToken::Type::SignlessInteger) {
        return AnbValue{0, firstToken.value.value()};
      } else if (firstToken.type == AnbToken::Type::NDimension) {
        if (!maybeSecondTokenType.has_value()) {
          return AnbValue{firstToken.value.value(), 0};
        } else if (maybeSecondTokenType == AnbToken::Type::SignedInteger) {
          return AnbValue{firstToken.value.value(), consumeToken().result().value.value()};
        } else if (maybeSecondTokenType == AnbToken::Type::Plus ||
                   maybeSecondTokenType == AnbToken::Type::Minus) {
          const AnbToken secondToken = consumeToken().result();
          skipWhitespace();

          if (peekNextTokenType() == AnbToken::Type::SignlessInteger) {
            const AnbToken thirdToken = consumeToken().result();

            return AnbValue{firstToken.value.value(), secondToken.type == AnbToken::Type::Minus
                                                          ? -thirdToken.value.value()
                                                          : thirdToken.value.value()};
          }
        }
      } else if (firstToken.type == AnbToken::Type::MinusN) {
        if (!maybeSecondTokenType.has_value()) {
          return AnbValue{-1, 0};
        } else {
          if (maybeSecondTokenType == AnbToken::Type::SignedInteger) {
            const AnbToken secondToken = consumeToken().result();
            return AnbValue{-1, secondToken.value.value()};
          } else if (maybeSecondTokenType == AnbToken::Type::Plus ||
                     maybeSecondTokenType == AnbToken::Type::Minus) {
            const AnbToken secondToken = consumeToken().result();
            skipWhitespace();

            if (peekNextTokenType() == AnbToken::Type::SignlessInteger) {
              const AnbToken thirdToken = consumeToken().result();

              return AnbValue{-1, secondToken.type == AnbToken::Type::Minus
                                      ? -thirdToken.value.value()
                                      : thirdToken.value.value()};
            } else {
              return ParseDiagnostic::Error("An+B microsyntax unexpected end of list",
                                            FileOffset::EndOfString());
            }
          }
        }
      } else if (firstToken.type == AnbToken::Type::NDashDigitDimension) {
        return AnbValue{firstToken.value.value(), -firstToken.digitValue.value()};
      } else if (firstToken.type == AnbToken::Type::DashNDashDigitIdent) {
        return AnbValue{-1, -firstToken.digitValue.value()};
      } else if (firstToken.type == AnbToken::Type::NDashDimension &&
                 maybeSecondTokenType == AnbToken::Type::SignlessInteger) {
        return AnbValue{firstToken.value.value(), -consumeToken().result().value.value()};
      } else if (firstToken.type == AnbToken::Type::MinusNMinus &&
                 maybeSecondTokenType == AnbToken::Type::SignlessInteger) {
        return AnbValue{-1, -consumeToken().result().value.value()};
      }
    }

    if (firstToken.type == AnbToken::Type::NDashDigitIdent) {
      return AnbValue{1, -firstToken.digitValue.value()};
    } else if (firstToken.type == AnbToken::Type::N) {
      if (!maybeSecondTokenType.has_value()) {
        return AnbValue{1, 0};
      }

      if (maybeSecondTokenType == AnbToken::Type::SignedInteger) {
        const AnbToken secondToken = consumeToken().result();
        return AnbValue{1, secondToken.value.value()};
      } else if (maybeSecondTokenType == AnbToken::Type::Plus ||
                 maybeSecondTokenType == AnbToken::Type::Minus) {
        const AnbToken secondToken = consumeToken().result();
        skipWhitespace();

        if (const auto maybeThirdTokenType = peekNextTokenType();
            maybeThirdTokenType == AnbToken::Type::SignlessInteger) {
          const AnbToken thirdToken = consumeToken().result();

          return AnbValue{1, secondToken.type == AnbToken::Type::Minus ? -thirdToken.value.value()
                                                                       : thirdToken.value.value()};
        }
      }
    } else if (firstToken.type == AnbToken::Type::NMinus &&
               maybeSecondTokenType == AnbToken::Type::SignlessInteger) {
      return AnbValue{1, -consumeToken().result().value.value()};
    }

    if (components_.empty()) {
      return ParseDiagnostic::Error("An+B microsyntax unexpected end of list",
                                    FileOffset::EndOfString());
    } else {
      return ParseDiagnostic::Error("Unexpected token when parsing An+B microsyntax",
                                    components_.front().sourceOffset());
    }
  }

  std::span<const css::ComponentValue> remainingComponents() const { return components_; }

private:
  ParseResult<AnbToken> consumeToken() {
    auto result = parseNextToken();
    if (result.hasError()) {
      return result;
    } else {
      components_ = components_.subspan(1);
      return result;
    }
  }

  void skipWhitespace() {
    const std::size_t numSkipped = skipWhitespace(0);
    components_ = components_.subspan(numSkipped);
  }

  std::optional<AnbToken::Type> peekNextTokenType() {
    if (!components_.empty()) {
      if (const auto anbTokenResult = parseNextToken(); anbTokenResult.hasResult()) {
        return anbTokenResult.result().type;
      }
    }

    return std::nullopt;
  }

  ParseResult<AnbToken> parseNextToken() {
    if (components_.empty()) {
      return ParseDiagnostic::Error("An+B microsyntax unexpected end of list",
                                    FileOffset::Offset(0));
    }

    const ComponentValue& component = components_[0];

    if (!component.is<Token>()) {
      return ParseDiagnostic::Error("Expected CSS token when parsing An+B microsyntax",
                                    component.sourceOffset());
    }

    auto token = component.get<Token>();
    const FileOffset tokenOffset = token.offset();
    if (token.is<Token::Delim>()) {
      const auto& delim = token.get<Token::Delim>();

      if (delim.value == '+') {
        return AnbToken(AnbToken::Type::Plus);
      } else if (delim.value == '-') {
        return AnbToken(AnbToken::Type::Minus);
      }
    } else if (token.is<Token::Dimension>()) {
      auto dimension = std::move(token.get<Token::Dimension>());

      if (dimension.type == NumberType::Integer) {
        if (dimension.suffixString.equalsLowercase("n")) {
          return makeIntegerToken(AnbToken::Type::NDimension, dimension.value, tokenOffset);
        } else if (StringUtils::StartsWith<StringComparison::IgnoreCase>(dimension.suffixString,
                                                                         std::string_view("n-")) &&
                   isAllDigits(dimension.suffixString.substr(2))) {
          const auto digitValue = parseDigits(dimension.suffixString.substr(2));
          if (!digitValue.has_value()) {
            return integerOutOfRange(tokenOffset);
          }

          return makeIntegerToken(AnbToken::Type::NDashDigitDimension, dimension.value, tokenOffset,
                                  digitValue);
        } else if (StringUtils::EqualsLowercase(dimension.suffixString, std::string_view("n-"))) {
          return makeIntegerToken(AnbToken::Type::NDashDimension, dimension.value, tokenOffset);
        }
      }
    } else if (token.is<Token::Ident>()) {
      auto ident = std::move(token.get<Token::Ident>());

      if (ident.value.equalsLowercase("odd")) {
        return AnbToken(AnbToken::Type::Odd, std::nullopt);
      } else if (ident.value.equalsLowercase("even")) {
        return AnbToken(AnbToken::Type::Even, std::nullopt);
      } else if (ident.value.equalsLowercase("n")) {
        return AnbToken(AnbToken::Type::N, std::nullopt);
      } else if (ident.value.equalsLowercase("-n")) {
        return AnbToken(AnbToken::Type::MinusN, std::nullopt);
      } else if (ident.value.equalsLowercase("-n-")) {
        return AnbToken(AnbToken::Type::MinusNMinus, std::nullopt);
      } else if (ident.value.equalsLowercase("n-")) {
        return AnbToken(AnbToken::Type::NMinus, std::nullopt);
      } else if (StringUtils::StartsWith(ident.value, std::string_view("n-")) &&
                 isAllDigits(ident.value.substr(2))) {
        if (const auto digitValue = parseDigits(ident.value.substr(2)); digitValue.has_value()) {
          return AnbToken(AnbToken::Type::NDashDigitIdent, std::nullopt, digitValue);
        }

        return integerOutOfRange(tokenOffset);
      } else if (StringUtils::StartsWith(ident.value, std::string_view("-n-")) &&
                 isAllDigits(ident.value.substr(3))) {
        if (const auto digitValue = parseDigits(ident.value.substr(3)); digitValue.has_value()) {
          return AnbToken(AnbToken::Type::DashNDashDigitIdent, std::nullopt, digitValue);
        }

        return integerOutOfRange(tokenOffset);
      }

    } else if (token.is<Token::Number>()) {
      auto number = std::move(token.get<Token::Number>());
      assert(!number.valueString.empty() && "Parsed number should not have empty valueString");

      const std::string_view numberStr(number.valueString);

      if (number.type == NumberType::Integer) {
        if (number.type == NumberType::Integer &&
            (numberStr.starts_with('+') || numberStr.starts_with('-'))) {
          return makeIntegerToken(AnbToken::Type::SignedInteger, number.value, tokenOffset);
        } else {
          assert(isAsciiDigit(numberStr[0]));
          return makeIntegerToken(AnbToken::Type::SignlessInteger, number.value, tokenOffset);
        }
      }
    }

    return ParseDiagnostic::Error("Unexpected token when parsing An+B microsyntax", tokenOffset);
  }

  std::size_t skipWhitespace(std::size_t nextToken) {
    while (nextToken < components_.size() && components_[nextToken].isToken<Token::Whitespace>()) {
      nextToken++;
    }

    return nextToken;
  }

private:
  static bool isAsciiDigit(char value) { return value >= '0' && value <= '9'; }

  static bool isAllDigits(std::string_view str) {
    if (str.empty()) {
      return false;
    }

    for (const char value : str) {
      if (!isAsciiDigit(value)) {
        return false;
      }
    }

    return true;
  }

  static std::optional<int> parseDigits(std::string_view str) {
    assert(!str.empty() && isAsciiDigit(str[0]) && "First character must be a digit");

    int value = 0;
    for (const char character : str) {
      assert(isAsciiDigit(character));
      const int digit = character - '0';
      if (value > (std::numeric_limits<int>::max() - digit) / 10) {
        return std::nullopt;
      }

      value = value * 10 + digit;
    }

    return value;
  }

  static std::optional<int> checkedInteger(double value) {
    if (!std::isfinite(value) || value < std::numeric_limits<int>::min() ||
        value > std::numeric_limits<int>::max()) {
      return std::nullopt;
    }

    return static_cast<int>(value);
  }

  static ParseResult<AnbToken> integerOutOfRange(FileOffset offset) {
    return ParseDiagnostic::Error("An+B microsyntax integer out of range", offset);
  }

  static ParseResult<AnbToken> makeIntegerToken(AnbToken::Type type, double value,
                                                FileOffset offset,
                                                std::optional<int> digitValue = std::nullopt) {
    if (const auto integerValue = checkedInteger(value); integerValue.has_value()) {
      return AnbToken(type, integerValue, digitValue);
    }

    return integerOutOfRange(offset);
  }

  std::span<const css::ComponentValue> components_;
};

}  // namespace

ParseResult<AnbMicrosyntaxParser::Result> AnbMicrosyntaxParser::Parse(
    std::span<const css::ComponentValue> components) {
  AnbMicrosyntaxParserImpl parser(components);
  return parser.parse().map<AnbMicrosyntaxParser::Result>([&parser](const AnbValue& value) {
    return AnbMicrosyntaxParser::Result{value, parser.remainingComponents()};
  });
}

}  // namespace donner::css::parser
