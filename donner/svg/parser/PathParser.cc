#include "donner/svg/parser/PathParser.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <initializer_list>
#include <span>
#include <type_traits>
#include <utility>

#include "donner/base/StringUtils.h"
#include "donner/base/parser/NumberParser.h"

namespace donner::svg::parser {

namespace {

/// Syntax output for the shared parser; geometry callbacks intentionally do not expand curves.
class CommandRecorder {
public:
  explicit CommandRecorder(std::size_t) {}

  void reserve(std::size_t sourceBytes) {
    data_.commands.reserve(std::min(sourceBytes, PathParser::kMaximumCommands));
    data_.parameters.reserve(std::min(sourceBytes, PathParser::kMaximumParameters));
  }

  void begin(char letter) {
    pending_ = {static_cast<std::uint32_t>(data_.parameters.size()), 0, letter};
  }

  void parameter(double value) {
    if (pending_.parameterCount >= 7 || data_.parameters.size() >= PathParser::kMaximumParameters) {
      exceeded_ = true;
      return;
    }
    data_.parameters.push_back(value);
    ++pending_.parameterCount;
  }

  void commit() {
    data_.commands.push_back(pending_);
    committedParameters_ = data_.parameters.size();
  }

  PathParser::CommandList build() {
    data_.parameters.resize(committedParameters_);
    return std::move(data_);
  }

  void moveTo(const Vector2d&) {}
  void lineTo(const Vector2d&) {}
  void quadTo(const Vector2d&, const Vector2d&) {}
  void curveTo(const Vector2d&, const Vector2d&, const Vector2d&) {}
  void arcTo(const Vector2d&, double, bool, bool, const Vector2d&) {}
  void closePath() {}
  bool exceededMaximumPoints() const { return exceeded_; }

private:
  PathParser::CommandList data_;
  PathParser::Command pending_;
  std::size_t committedParameters_ = 0;
  bool exceeded_ = false;
};

/**
 * Implementation of \ref PathParser.
 *
 * Note that this doesn't inherit from ParserBase, since it has a slightly different interpretation
 * of isWhitespace per the spec.
 */
template <typename Builder>
class PathParserImpl {
public:
  /**
   * Construct a PathParserImpl.
   *
   * @param d The string to parse.
   */
  explicit PathParserImpl(std::string_view d)
      : builder_(PathParser::kMaximumPoints), d_(d), remaining_(d) {
    if constexpr (std::is_same_v<Builder, CommandRecorder>) {
      builder_.reserve(d.size());
    }
  }

  /**
   * Parse the path data.
   *
   * @return The parsed path data, or an error if parsing failed.
   */
  ParseResult<decltype(std::declval<Builder&>().build())> parse() {
    skipWhitespace();
    if (remaining_.empty()) {
      return builder_.build();
    }

    {
      const FileOffset sourceOffset = currentOffset();

      ParseResult<TokenCommand> maybeCommand = readCommand();
      if (maybeCommand.hasError()) {
        return ParseResult(builder_.build(), std::move(maybeCommand.error()));
      }

      const TokenCommand command = maybeCommand.result();
      if (command.token != Token::MoveTo) {
        ParseDiagnostic err;
        err.reason = "Unexpected command, first command must be 'm' or 'M'";
        err.range = rangeFrom(sourceOffset.offset.value());
        return ParseResult(builder_.build(), std::move(err));
      }

      if (auto error = processUntilNextCommand(command)) {
        return ParseResult(builder_.build(), std::move(error.value()));
      }
      skipWhitespace();
    }

    while (!remaining_.empty()) {
      ParseResult<TokenCommand> maybeCommand = readCommand();
      // INVARIANT: processUntilNextCommand() succeeds only at the end of the data or directly
      // before a command, so this read cannot fail, whatever the input is.
      assert(maybeCommand.hasResult());

      const TokenCommand command = maybeCommand.result();
      std::optional<ParseDiagnostic> maybeError = processUntilNextCommand(command);
      if (maybeError.has_value()) {
        return ParseResult(builder_.build(), std::move(maybeError.value()));
      }
    }

    return builder_.build();
  }

private:
  enum class Token : char {
    InvalidCommand = 0,
    MoveTo = 'M',
    ClosePath = 'Z',
    LineTo = 'L',
    HorizontalLineTo = 'H',
    VerticalLineTo = 'V',
    CurveTo = 'C',
    SmoothCurveTo = 'S',
    QuadCurveTo = 'Q',
    SmoothQuadCurveTo = 'T',
    EllipticalArc = 'A'
  };

  struct TokenCommand {
    Token token;
    bool relative;
  };

  void beginCapture(TokenCommand command) {
    if constexpr (std::is_same_v<Builder, CommandRecorder>) {
      char letter = static_cast<char>(command.token);
      if (command.relative && command.token != Token::ClosePath) {
        letter = StringUtils::ToLowerAscii(letter);
      }
      builder_.begin(letter);
    }
  }

  void captureParameter(double value) {
    if constexpr (std::is_same_v<Builder, CommandRecorder>) {
      builder_.parameter(value);
    }
  }

  void commitCapture() {
    if constexpr (std::is_same_v<Builder, CommandRecorder>) {
      builder_.commit();
    }
  }

  const char* capacityError() const {
    if constexpr (std::is_same_v<Builder, CommandRecorder>) {
      return "Path parameter limit exceeded";
    } else {
      return "Path point limit exceeded";
    }
  }

  void skipWhitespace() {
    while (!remaining_.empty() && isWhitespace(remaining_[0])) {
      remaining_.remove_prefix(1);
    }
  }

  void skipCommaWhitespace() {
    bool foundComma = false;
    while (!remaining_.empty()) {
      const char ch = remaining_[0];
      if (!foundComma && ch == ',') {
        foundComma = true;
        remaining_.remove_prefix(1);
      } else if (isWhitespace(ch)) {
        remaining_.remove_prefix(1);
      } else {
        break;
      }
    }
  }

  bool isWhitespace(char ch) const {
    // SPEC: SVG 2, section 9.3.9 (The grammar for path data):
    // wsp ::= (#x9 | #x20 | #xA | #xC | #xD)
    return ch == '\t' || ch == ' ' || ch == '\n' || ch == '\f' || ch == '\r';
  }

  FileOffset currentOffset() { return FileOffset::Offset(remaining_.data() - d_.data()); }

  SourceRange currentRange(int startIndex, int endIndex) {
    const size_t base = remaining_.data() - d_.data();
    return {FileOffset::Offset(base + startIndex), FileOffset::Offset(base + endIndex)};
  }

  SourceRange rangeFrom(size_t startOffset) {
    return {FileOffset::Offset(startOffset), currentOffset()};
  }

  std::optional<TokenCommand> peekCommand() {
    assert(!remaining_.empty());

    const char ch = StringUtils::ToLowerAscii(remaining_[0]);
    const bool relative = ch == remaining_[0];

    Token token;
    switch (ch) {
      case 'm': token = Token::MoveTo; break;
      case 'z': token = Token::ClosePath; break;
      case 'l': token = Token::LineTo; break;
      case 'h': token = Token::HorizontalLineTo; break;
      case 'v': token = Token::VerticalLineTo; break;
      case 'c': token = Token::CurveTo; break;
      case 's': token = Token::SmoothCurveTo; break;
      case 'q': token = Token::QuadCurveTo; break;
      case 't': token = Token::SmoothQuadCurveTo; break;
      case 'a': token = Token::EllipticalArc; break;
      default: {
        return std::nullopt;
      }
    }

    return TokenCommand{token, relative};
  }

  ParseResult<TokenCommand> readCommand() {
    auto maybeCommand = peekCommand();
    if (!maybeCommand) {
      ParseDiagnostic err;
      err.reason = std::string("Unexpected token '") + remaining_[0] + "' in path data";
      err.range = currentRange(0, 1);
      return err;
    }

    remaining_.remove_prefix(1);
    return maybeCommand.value();
  }

  ParseResult<double> readNumber() {
    using donner::parser::NumberParser;

    skipWhitespace();

    auto maybeResult = NumberParser::Parse(remaining_);
    if (maybeResult.hasError()) {
      ParseDiagnostic err = std::move(maybeResult.error());
      err.range.start = err.range.start.addParentOffset(currentOffset());
      err.range.end = err.range.end.addParentOffset(currentOffset());
      return err;
    }

    const NumberParser::Result& result = maybeResult.result();
    remaining_.remove_prefix(result.consumedChars);
    captureParameter(result.number);
    return result.number;
  }

  std::optional<ParseDiagnostic> readNumbers(std::span<double> resultStorage) {
    for (size_t i = 0; i < resultStorage.size(); ++i) {
      if (i != 0) {
        skipCommaWhitespace();
      }

      auto maybeNumber = readNumber();
      if (maybeNumber.hasError()) {
        return std::move(maybeNumber.error());
      }

      resultStorage[i] = maybeNumber.result();
    }

    return std::nullopt;
  }

  std::optional<ParseDiagnostic> readFlag(bool* out_flag) {
    if (!remaining_.empty()) {
      const char ch = remaining_[0];
      if (ch == '1') {
        *out_flag = true;
      } else if (ch == '0') {
        *out_flag = false;
      } else {
        ParseDiagnostic err;
        err.reason = "Unexpected character when parsing flag, expected '1' or '0'";
        err.range = currentRange(0, 1);
        return err;
      }

      remaining_.remove_prefix(1);
      captureParameter(*out_flag ? 1.0 : 0.0);
      return std::nullopt;
    } else {
      ParseDiagnostic err;
      err.reason = "Unexpected end of string when parsing flag";
      err.range = {FileOffset::EndOfString(), FileOffset::EndOfString()};
      return err;
    }
  }

  std::optional<ParseDiagnostic> processUntilNextCommand(TokenCommand command) {
    bool firstIteration = true;
    while (firstIteration || (!remaining_.empty() && !peekCommand().has_value())) {
      firstIteration = false;

      if (auto error = processCommand(command)) {
        return std::move(error.value());
      }

      if (command.token == Token::MoveTo) {
        // SPEC: SVG 2, section 9.3.3 (The "moveto" commands): further coordinate pairs are implicit
        // lineto commands.
        command.token = Token::LineTo;
      } else if (command.token == Token::ClosePath) {
        // SPEC: SVG 2, section 9.3.4 (The "closepath" command): closepath has no parameters, so
        // anything but a command after it is an error.
        command.token = Token::InvalidCommand;
      }

      skipWhitespace();
      if (remaining_.starts_with(',')) {
        const FileOffset commaOffset = currentOffset();
        remaining_.remove_prefix(1);
        skipWhitespace();

        if (!remaining_.empty() && peekCommand().has_value()) {
          ParseDiagnostic err;
          err.reason = "Unexpected ',' before command";
          err.range = {commaOffset, FileOffset::Offset(commaOffset.offset.value() + 1)};
          return err;
        } else if (remaining_.empty()) {
          ParseDiagnostic err;
          err.reason = "Unexpected ',' at end of string";
          err.range = {commaOffset, FileOffset::Offset(commaOffset.offset.value() + 1)};
          return err;
        }
      }
    }

    return std::nullopt;
  }

  Vector2d makeAbsolute(TokenCommand command, std::span<double, 2> coords) {
    Vector2d point = Vector2d(coords[0], coords[1]);
    if (command.relative) {
      point += currentPoint_;
    }

    return point;
  }

  /**
   * Calls \p append to add a segment to the path, unless any of \p points is not finite.
   *
   * Each number is range-checked as it is parsed, but relative coordinates and reflected control
   * points are computed from the current point and can still overflow to infinity. A segment with
   * such a point is left out of the path, and \ref commandError reports it once the command ends.
   *
   * @param points Absolute points computed for the current command.
   * @param append Adds the segment to \ref builder_.
   */
  template <typename Append>
  void appendIfFinite(std::initializer_list<Vector2d> points, Append&& append) {
    const bool allFinite = std::all_of(points.begin(), points.end(), [](const Vector2d& point) {
      return std::isfinite(point.x) && std::isfinite(point.y);
    });
    if (!allFinite) {
      hasNonFinitePoint_ = true;
      return;
    }

    append();
  }

  /**
   * Returns an error if the command just processed produced a non-finite point or ran past the
   * path's capacity.
   *
   * @param commandStart Offset of the start of the current command, for the error range.
   */
  std::optional<ParseDiagnostic> commandError(size_t commandStart) {
    ParseDiagnostic err;
    if (hasNonFinitePoint_) {
      err.reason = "Path coordinate out of range";
      err.range = rangeFrom(commandStart);
      return err;
    }

    if (builder_.exceededMaximumPoints()) {
      err.reason = capacityError();
      err.range = currentRange(0, 0);
      return err;
    }

    return std::nullopt;
  }

  std::optional<ParseDiagnostic> processCommand(TokenCommand command) {
    if (commandCount_ >= PathParser::kMaximumCommands) {
      ParseDiagnostic err;
      err.reason = "Path command limit exceeded";
      err.range = currentRange(0, 0);
      return err;
    }
    ++commandCount_;
    beginCapture(command);
    const size_t commandStart = currentOffset().offset.value();

    if (command.token == Token::MoveTo) {
      double coords[2];
      if (auto error = readNumbers(coords)) {
        return error;
      }

      Vector2d point = makeAbsolute(command, coords);
      appendIfFinite({point}, [&] { builder_.moveTo(point); });
      initialPoint_ = point;
      currentPoint_ = point;
    } else if (command.token == Token::ClosePath) {
      builder_.closePath();
      currentPoint_ = initialPoint_;

    } else if (command.token == Token::LineTo) {
      double coords[2];
      if (auto error = readNumbers(coords)) {
        return error;
      }

      const Vector2d point = makeAbsolute(command, coords);
      appendIfFinite({point}, [&] { builder_.lineTo(point); });
      currentPoint_ = point;

    } else if (command.token == Token::HorizontalLineTo) {
      auto maybeX = readNumber();
      if (maybeX.hasError()) {
        return std::move(maybeX.error());
      }

      const Vector2d point(maybeX.result() + (command.relative ? currentPoint_.x : 0.0),
                           currentPoint_.y);
      appendIfFinite({point}, [&] { builder_.lineTo(point); });
      currentPoint_ = point;

    } else if (command.token == Token::VerticalLineTo) {
      auto maybeY = readNumber();
      if (maybeY.hasError()) {
        return std::move(maybeY.error());
      }

      const Vector2d point(currentPoint_.x,
                           maybeY.result() + (command.relative ? currentPoint_.y : 0.0));
      appendIfFinite({point}, [&] { builder_.lineTo(point); });
      currentPoint_ = point;

    } else if (command.token == Token::CurveTo) {
      double coords[6];
      if (auto error = readNumbers(coords)) {
        return error;
      }

      const std::span<double, 6> coordsSpan(coords);

      const Vector2d point1 = makeAbsolute(command, coordsSpan.subspan<0, 2>());
      const Vector2d point2 = makeAbsolute(command, coordsSpan.subspan<2, 2>());
      const Vector2d end = makeAbsolute(command, coordsSpan.subspan<4, 2>());

      appendIfFinite({point1, point2, end}, [&] { builder_.curveTo(point1, point2, end); });

      prevControlPoint_ = point2;
      currentPoint_ = end;

    } else if (command.token == Token::SmoothCurveTo) {
      double coords[4];
      if (auto error = readNumbers(coords)) {
        return error;
      }

      const std::span<double, 4> coordsSpan(coords);

      const Vector2 point1 = lastCommandWasCurveTo() ? reflectedControlPoint() : currentPoint_;
      const Vector2d point2 = makeAbsolute(command, coordsSpan.subspan<0, 2>());
      const Vector2d end = makeAbsolute(command, coordsSpan.subspan<2, 2>());

      appendIfFinite({point1, point2, end}, [&] { builder_.curveTo(point1, point2, end); });

      prevControlPoint_ = point2;
      currentPoint_ = end;
    } else if (command.token == Token::QuadCurveTo) {
      double coords[4];
      if (auto error = readNumbers(coords)) {
        return error;
      }

      const std::span<double, 4> coordsSpan(coords);

      const Vector2d point1 = makeAbsolute(command, coordsSpan.subspan<0, 2>());
      const Vector2d end = makeAbsolute(command, coordsSpan.subspan<2, 2>());

      appendIfFinite({point1, end}, [&] { quadCurveTo(point1, end); });

      prevControlPoint_ = point1;
      currentPoint_ = end;

    } else if (command.token == Token::SmoothQuadCurveTo) {
      double coords[2];
      if (auto error = readNumbers(coords)) {
        return error;
      }

      const Vector2 point1 = lastCommandWasQuadCurveTo() ? reflectedControlPoint() : currentPoint_;
      const Vector2d end = makeAbsolute(command, coords);

      appendIfFinite({point1, end}, [&] { quadCurveTo(point1, end); });

      prevControlPoint_ = point1;
      currentPoint_ = end;
    } else if (command.token == Token::EllipticalArc) {
      double radiusAndRotation[3];
      if (auto error = readNumbers(radiusAndRotation)) {
        return error;
      }

      bool largeArcFlag = false;
      bool sweepFlag = false;

      skipCommaWhitespace();
      if (auto error = readFlag(&largeArcFlag)) {
        return error;
      }
      skipCommaWhitespace();
      if (auto error = readFlag(&sweepFlag)) {
        return error;
      }
      skipCommaWhitespace();

      std::array<double, 2> endCoords = {};
      if (auto error = readNumbers(endCoords)) {
        return error;
      }

      const Vector2d radius = Vector2d(radiusAndRotation[0], radiusAndRotation[1]);
      const double rotationRadians = radiusAndRotation[2] * MathConstants<double>::kDegToRad;
      const Vector2d end = makeAbsolute(command, endCoords);

      appendIfFinite(
          {end}, [&] { builder_.arcTo(radius, rotationRadians, largeArcFlag, sweepFlag, end); });
      currentPoint_ = end;

    } else {
      ParseDiagnostic err;
      err.reason = "Expected command";
      err.range = currentRange(0, 1);
      return err;
    }

    if (auto error = commandError(commandStart)) {
      return error;
    }

    commitCapture();
    lastToken_ = command.token;
    return std::nullopt;
  }

  void quadCurveTo(const Vector2d& point1, const Vector2d& end) { builder_.quadTo(point1, end); }

  /// The previous control point reflected about the current point. See SVG 2, section 9.5.2
  /// (Reflected control points).
  Vector2d reflectedControlPoint() const { return 2.0 * currentPoint_ - prevControlPoint_; }

  bool lastCommandWasCurveTo() const {
    return lastToken_ == Token::CurveTo || lastToken_ == Token::SmoothCurveTo;
  }

  bool lastCommandWasQuadCurveTo() const {
    return lastToken_ == Token::QuadCurveTo || lastToken_ == Token::SmoothQuadCurveTo;
  }

  Builder builder_;
  std::size_t commandCount_ = 0;
  bool hasNonFinitePoint_ = false;  //!< Set when a command produced a point that is not finite.

  std::string_view d_;
  std::string_view remaining_;

  Token lastToken_ = Token::InvalidCommand;

  Vector2d initialPoint_;      //!< Initial point, used for ClosePath operations.
  Vector2d currentPoint_;      //!< Current point.
  Vector2d prevControlPoint_;  //!< Previous curve's control point, for use with smooth curves.
};

}  // namespace

ParseResult<Path> PathParser::Parse(std::string_view d) {
  PathParserImpl<PathBuilder> parser(d);
  return parser.parse();
}

ParseResult<PathParser::CommandList> PathParser::ParseCommands(std::string_view d) {
  PathParserImpl<CommandRecorder> parser(d);
  return parser.parse();
}

}  // namespace donner::svg::parser
