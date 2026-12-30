#include "donner/svg/properties/MaskLayers.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <string>

#include "donner/css/parser/ColorParser.h"
#include "donner/svg/parser/AngleParser.h"
#include "donner/svg/parser/LengthPercentageParser.h"

namespace donner::svg {
namespace {

using Component = css::ComponentValue;
using Position = RadialClipPath::Position;

ParseDiagnostic MaskError(std::string_view reason, FileOffset offset = FileOffset::Offset(0)) {
  ParseDiagnostic err;
  err.reason = std::string(reason);
  err.range.start = offset;
  return err;
}

bool IsIdent(const Component& component, std::string_view expected) {
  const auto* ident = component.tryGetToken<css::Token::Ident>();
  return ident != nullptr && ident->value.equalsLowercase(expected);
}

bool IsSlash(const Component& component) {
  const auto* delim = component.tryGetToken<css::Token::Delim>();
  return delim != nullptr && delim->value == '/';
}

std::optional<RcString> ParseUrlComponent(const Component& component) {
  if (const auto* url = component.tryGetToken<css::Token::Url>()) {
    return url->value;
  }
  if (component.is<css::Function>()) {
    const auto& fn = component.get<css::Function>();
    if (fn.name.equalsLowercase("url")) {
      const css::Token::String* str = nullptr;
      for (const Component& arg : fn.values) {
        if (arg.isToken<css::Token::Whitespace>()) {
          continue;
        }
        const auto* candidate = arg.tryGetToken<css::Token::String>();
        if (str != nullptr || candidate == nullptr) {
          return std::nullopt;
        }
        str = candidate;
      }
      if (str != nullptr) {
        return str->value;
      }
    }
  }
  return std::nullopt;
}

std::optional<Lengthd> ParseFiniteLength(const Component& component, bool nonNegative = false) {
  const double minClamp = nonNegative ? 0.0 : -std::numeric_limits<double>::infinity();
  auto parsed = parser::ParseLengthPercentage(component, /*allowUserUnits=*/false,
                                              /*allowPercentage=*/true, minClamp);
  if (parsed.hasError() ||
      (!parsed.result().hasMathExpr() && !std::isfinite(parsed.result().value))) {
    return std::nullopt;
  }
  if (nonNegative && !parsed.result().hasMathExpr() && parsed.result().value < 0.0) {
    return std::nullopt;
  }
  return parsed.result();
}

/// Split \p components by top-level commas, stripping surrounding whitespace per item.
/// Returns `std::nullopt` if empty or if any item is empty.
std::optional<std::vector<std::vector<const Component*>>> SplitCommaGroups(
    std::span<const Component> components) {
  std::vector<std::vector<const Component*>> groups;
  std::vector<const Component*> current;
  for (const Component& component : components) {
    if (component.isToken<css::Token::Whitespace>()) {
      continue;
    }
    if (component.isToken<css::Token::Comma>()) {
      if (current.empty()) {
        return std::nullopt;
      }
      groups.push_back(std::move(current));
      current.clear();
      continue;
    }
    current.push_back(&component);
  }
  if (current.empty()) {
    return std::nullopt;
  }
  groups.push_back(std::move(current));
  return groups;
}

/// Append \p value to \p layers unless they already hold \ref kMaxRetainedMaskLayers values.
template <typename T>
void RetainMaskLayer(std::vector<T>& layers, T value) {
  if (layers.size() < kMaxRetainedMaskLayers) {
    layers.push_back(std::move(value));
  }
}

/// Append \p image like \ref RetainMaskLayer, and keep a dropped image visible in the last entry.
void RetainMaskImage(std::vector<MaskImageSource>& images, MaskImageSource image) {
  if (images.size() < kMaxRetainedMaskLayers) {
    images.push_back(std::move(image));
  } else if (!image.isNone()) {
    // INVARIANT: A list that paints anything never truncates to only `none`, which means no mask.
    images.back() = std::move(image);
  }
}

int PositionAxis(const Component& component) {
  if (IsIdent(component, "left") || IsIdent(component, "right")) {
    return 0;
  }
  if (IsIdent(component, "top") || IsIdent(component, "bottom")) {
    return 1;
  }
  return -1;
}

std::optional<Position> ParseSimplePosition(const Component& component, int axis) {
  if (IsIdent(component, "center")) {
    return Position{Lengthd(50.0, Lengthd::Unit::Percent), false};
  }
  if (axis == 0 && IsIdent(component, "left")) {
    return Position{Lengthd(0.0, Lengthd::Unit::Percent), false};
  }
  if (axis == 0 && IsIdent(component, "right")) {
    return Position{Lengthd(100.0, Lengthd::Unit::Percent), false};
  }
  if (axis == 1 && IsIdent(component, "top")) {
    return Position{Lengthd(0.0, Lengthd::Unit::Percent), false};
  }
  if (axis == 1 && IsIdent(component, "bottom")) {
    return Position{Lengthd(100.0, Lengthd::Unit::Percent), false};
  }
  if (const auto length = ParseFiniteLength(component)) {
    return Position{*length, false};
  }
  return std::nullopt;
}

bool IsPositionToken(const Component& component) {
  return IsIdent(component, "center") || PositionAxis(component) >= 0 ||
         ParseFiniteLength(component).has_value();
}

std::optional<MaskPosition> ParseSingleTokenPosition(const Component& token) {
  MaskPosition pos = MaskPosition::Center();
  const int axis = PositionAxis(token);
  const auto value = ParseSimplePosition(token, axis == 1 ? 1 : 0);
  if (!value) {
    return std::nullopt;
  }
  if (axis == 1) {
    pos.y = *value;
  } else {
    pos.x = *value;
  }
  return pos;
}

bool ShouldSwapTwoTokenPosition(int axis0, int axis1) {
  return (axis0 == 1 && axis1 != 1) || (axis1 == 0 && axis0 != 0);
}

std::optional<MaskPosition> ParseTwoTokenPosition(const Component& first, const Component& second) {
  const int axis0 = PositionAxis(first);
  const int axis1 = PositionAxis(second);
  if (axis0 >= 0 && axis0 == axis1) {
    return std::nullopt;
  }
  const bool swapped = ShouldSwapTwoTokenPosition(axis0, axis1);
  if (swapped && (ParseFiniteLength(first).has_value() || ParseFiniteLength(second).has_value())) {
    return std::nullopt;
  }
  const auto x = ParseSimplePosition(swapped ? second : first, 0);
  const auto y = ParseSimplePosition(swapped ? first : second, 1);
  if (!x || !y) {
    return std::nullopt;
  }
  return MaskPosition{*x, *y};
}

bool ApplyDeferredCenter(MaskPosition& pos, bool& hasX, bool& hasY) {
  if (hasX == hasY) {
    return false;
  }
  const Position center{Lengthd(50.0, Lengthd::Unit::Percent), false};
  if (!hasX) {
    pos.x = center;
    hasX = true;
  } else {
    pos.y = center;
    hasY = true;
  }
  return true;
}

bool ConsumeEdgePositionToken(std::span<const Component* const> tokens, std::size_t& i, int axis,
                              MaskPosition& pos, bool& hasX, bool& hasY) {
  const bool duplicate = (axis == 0 && hasX) || (axis == 1 && hasY);
  if (duplicate) {
    return false;
  }
  const bool fromFar = axis == 0 ? IsIdent(*tokens[i], "right") : IsIdent(*tokens[i], "bottom");
  Position value{Lengthd(fromFar ? 100.0 : 0.0, Lengthd::Unit::Percent), false};
  if (i + 1 < tokens.size()) {
    if (const auto offset = ParseFiniteLength(*tokens[i + 1])) {
      value = Position{*offset, fromFar};
      ++i;
    }
  }
  if (axis == 0) {
    pos.x = value;
    hasX = true;
  } else {
    pos.y = value;
    hasY = true;
  }
  return true;
}

std::optional<MaskPosition> ParseMultiTokenPosition(std::span<const Component* const> tokens) {
  MaskPosition pos;
  bool hasX = false;
  bool hasY = false;
  bool hasCenter = false;
  for (std::size_t i = 0; i < tokens.size(); ++i) {
    const int axis = PositionAxis(*tokens[i]);
    if (axis < 0) {
      if (!IsIdent(*tokens[i], "center") || hasCenter) {
        return std::nullopt;
      }
      hasCenter = true;
      continue;
    }
    if (!ConsumeEdgePositionToken(tokens, i, axis, pos, hasX, hasY)) {
      return std::nullopt;
    }
  }
  if (hasCenter && !ApplyDeferredCenter(pos, hasX, hasY)) {
    return std::nullopt;
  }
  return (hasX && hasY) ? std::optional(pos) : std::nullopt;
}

std::optional<MaskPosition> ParsePositionTokens(std::span<const Component* const> tokens) {
  if (tokens.empty() || tokens.size() > 4) {
    return std::nullopt;
  }
  if (tokens.size() == 1) {
    return ParseSingleTokenPosition(*tokens[0]);
  }
  if (tokens.size() == 2) {
    return ParseTwoTokenPosition(*tokens[0], *tokens[1]);
  }
  return ParseMultiTokenPosition(tokens);
}

std::optional<MaskMode> ParseSingleMaskMode(const Component& component) {
  if (IsIdent(component, "match-source")) {
    return MaskMode::MatchSource;
  }
  if (IsIdent(component, "luminance")) {
    return MaskMode::Luminance;
  }
  if (IsIdent(component, "alpha")) {
    return MaskMode::Alpha;
  }
  return std::nullopt;
}

std::optional<MaskComposite> ParseSingleMaskComposite(const Component& component) {
  if (IsIdent(component, "add")) {
    return MaskComposite::Add;
  }
  if (IsIdent(component, "subtract")) {
    return MaskComposite::Subtract;
  }
  if (IsIdent(component, "intersect")) {
    return MaskComposite::Intersect;
  }
  if (IsIdent(component, "exclude")) {
    return MaskComposite::Exclude;
  }
  return std::nullopt;
}

std::optional<MaskRepeatKeyword> ParseRepeatAxisKeyword(const Component& component) {
  if (IsIdent(component, "repeat")) {
    return MaskRepeatKeyword::Repeat;
  }
  if (IsIdent(component, "space")) {
    return MaskRepeatKeyword::Space;
  }
  if (IsIdent(component, "round")) {
    return MaskRepeatKeyword::Round;
  }
  if (IsIdent(component, "no-repeat")) {
    return MaskRepeatKeyword::NoRepeat;
  }
  return std::nullopt;
}

std::optional<MaskRepeat> ParseRepeatTokens(std::span<const Component* const> tokens) {
  if (tokens.size() == 1) {
    if (IsIdent(*tokens[0], "repeat-x")) {
      return MaskRepeat{MaskRepeatKeyword::Repeat, MaskRepeatKeyword::NoRepeat};
    }
    if (IsIdent(*tokens[0], "repeat-y")) {
      return MaskRepeat{MaskRepeatKeyword::NoRepeat, MaskRepeatKeyword::Repeat};
    }
    if (const auto kw = ParseRepeatAxisKeyword(*tokens[0])) {
      return MaskRepeat{*kw, *kw};
    }
    return std::nullopt;
  }
  if (tokens.size() == 2) {
    const auto x = ParseRepeatAxisKeyword(*tokens[0]);
    const auto y = ParseRepeatAxisKeyword(*tokens[1]);
    if (x && y) {
      return MaskRepeat{*x, *y};
    }
  }
  return std::nullopt;
}

std::optional<MaskGeometryBox> ParseGeometryBoxKeyword(const Component& component,
                                                       bool allowNoClip) {
  if (IsIdent(component, "border-box")) {
    return MaskGeometryBox::BorderBox;
  }
  if (IsIdent(component, "padding-box")) {
    return MaskGeometryBox::PaddingBox;
  }
  if (IsIdent(component, "content-box")) {
    return MaskGeometryBox::ContentBox;
  }
  if (IsIdent(component, "margin-box")) {
    return MaskGeometryBox::MarginBox;
  }
  if (IsIdent(component, "fill-box")) {
    return MaskGeometryBox::FillBox;
  }
  if (IsIdent(component, "stroke-box")) {
    return MaskGeometryBox::StrokeBox;
  }
  if (IsIdent(component, "view-box")) {
    return MaskGeometryBox::ViewBox;
  }
  if (allowNoClip && IsIdent(component, "no-clip")) {
    return MaskGeometryBox::NoClip;
  }
  return std::nullopt;
}

std::optional<MaskSize> ParseSizeTokens(std::span<const Component* const> tokens) {
  if (tokens.size() == 1) {
    if (IsIdent(*tokens[0], "cover")) {
      return MaskSize{MaskSize::Mode::Cover, std::nullopt, std::nullopt};
    }
    if (IsIdent(*tokens[0], "contain")) {
      return MaskSize{MaskSize::Mode::Contain, std::nullopt, std::nullopt};
    }
    if (IsIdent(*tokens[0], "auto")) {
      return MaskSize{MaskSize::Mode::Lengths, std::nullopt, std::nullopt};
    }
    if (const auto len = ParseFiniteLength(*tokens[0], /*nonNegative=*/true)) {
      return MaskSize{MaskSize::Mode::Lengths, *len, std::nullopt};
    }
    return std::nullopt;
  }
  if (tokens.size() == 2) {
    std::optional<Lengthd> w;
    std::optional<Lengthd> h;
    if (!IsIdent(*tokens[0], "auto")) {
      w = ParseFiniteLength(*tokens[0], /*nonNegative=*/true);
      if (!w) {
        return std::nullopt;
      }
    }
    if (!IsIdent(*tokens[1], "auto")) {
      h = ParseFiniteLength(*tokens[1], /*nonNegative=*/true);
      if (!h) {
        return std::nullopt;
      }
    }
    return MaskSize{MaskSize::Mode::Lengths, w, h};
  }
  return std::nullopt;
}

bool ParseGradientStop(std::span<const Component* const> tokens,
                       std::vector<CssGradientStop>& outStops) {
  if (tokens.empty() || tokens.size() > 3) {
    return false;
  }
  const std::span<const Component> colorSpan(tokens[0], 1);
  auto parsedColor = css::parser::ColorParser::Parse(colorSpan);
  if (parsedColor.hasError()) {
    return false;
  }
  const css::Color color = parsedColor.result();
  if (tokens.size() == 1) {
    outStops.push_back(CssGradientStop{color, std::nullopt});
    return true;
  }
  const auto pos1 = ParseFiniteLength(*tokens[1]);
  if (!pos1) {
    return false;
  }
  outStops.push_back(CssGradientStop{color, *pos1});
  if (tokens.size() == 3) {
    const auto pos2 = ParseFiniteLength(*tokens[2]);
    if (!pos2) {
      return false;
    }
    outStops.push_back(CssGradientStop{color, *pos2});
  }
  return true;
}

bool ApplyLinearSideToken(const Component& token, int& toX, int& toY) {
  if (IsIdent(token, "left") && toX == 0) {
    toX = -1;
    return true;
  }
  if (IsIdent(token, "right") && toX == 0) {
    toX = 1;
    return true;
  }
  if (IsIdent(token, "top") && toY == 0) {
    toY = -1;
    return true;
  }
  if (IsIdent(token, "bottom") && toY == 0) {
    toY = 1;
    return true;
  }
  return false;
}

double AngleForSingleLinearSide(int toX, int toY) {
  if (toY == -1) {
    return 0.0;
  }
  if (toX == 1) {
    return 90.0;
  }
  if (toY == 1) {
    return 180.0;
  }
  return 270.0;
}

bool ParseToSideOrCorner(std::span<const Component* const> tokens, CssLinearGradient& gradient) {
  int toX = 0;
  int toY = 0;
  for (std::size_t i = 1; i < tokens.size(); ++i) {
    if (!ApplyLinearSideToken(*tokens[i], toX, toY)) {
      return false;
    }
  }
  if (toX == 0 && toY == 0) {
    return false;
  }
  if (toX != 0 && toY != 0) {
    gradient.directionKind = CssLinearGradient::DirectionKind::ToSideOrCorner;
    gradient.toX = toX;
    gradient.toY = toY;
  } else {
    gradient.directionKind = CssLinearGradient::DirectionKind::Angle;
    gradient.angleDeg = AngleForSingleLinearSide(toX, toY);
  }
  return true;
}

enum class LinearDirectionStatus { NotDirection, Parsed, Invalid };

LinearDirectionStatus ParseLinearDirection(std::span<const Component* const> first,
                                           CssLinearGradient& gradient) {
  if (first.size() == 1) {
    auto angle = parser::ParseAngle(*first[0], parser::AngleParseOptions::AllowBareZero);
    if (angle.hasResult() && std::isfinite(angle.result())) {
      gradient.directionKind = CssLinearGradient::DirectionKind::Angle;
      gradient.angleDeg = angle.result() * (180.0 / std::numbers::pi);
      return LinearDirectionStatus::Parsed;
    }
    return LinearDirectionStatus::NotDirection;
  }
  if (first.size() >= 2 && first.size() <= 3 && IsIdent(*first[0], "to")) {
    return ParseToSideOrCorner(first, gradient) ? LinearDirectionStatus::Parsed
                                                : LinearDirectionStatus::Invalid;
  }
  return LinearDirectionStatus::NotDirection;
}

/// Keep at most one stop past \ref kMaxCssGradientStops, which marks a gradient over the limit.
void DropExcessGradientStops(std::vector<CssGradientStop>& stops) {
  if (stops.size() > kMaxCssGradientStops + 1) {
    stops.erase(stops.begin() + kMaxCssGradientStops + 1, stops.end());
    stops.shrink_to_fit();
  }
}

bool ParseGradientStops(const std::vector<std::vector<const Component*>>& groups,
                        std::size_t stopStart, std::vector<CssGradientStop>& outStops) {
  if (groups.size() - stopStart < 2) {
    return false;
  }
  std::optional<Lengthd> pendingHint;
  for (std::size_t i = stopStart; i < groups.size(); ++i) {
    const auto& tokens = groups[i];
    if (!outStops.empty() && !pendingHint.has_value() && tokens.size() == 1) {
      if (const auto hint = ParseFiniteLength(*tokens[0])) {
        pendingHint = *hint;
        continue;
      }
    }
    const std::size_t beforeCount = outStops.size();
    if (!ParseGradientStop(tokens, outStops)) {
      return false;
    }
    if (pendingHint.has_value()) {
      outStops[beforeCount].transitionHint = *pendingHint;
      pendingHint.reset();
    }
  }
  const bool valid = !pendingHint.has_value() && outStops.size() >= 2;
  DropExcessGradientStops(outStops);
  return valid;
}

std::optional<CssLinearGradient> ParseLinearGradient(const css::Function& fn, bool repeating) {
  const auto groups = SplitCommaGroups(fn.values);
  if (!groups || groups->size() < 2) {
    return std::nullopt;
  }
  CssLinearGradient gradient;
  gradient.repeating = repeating;

  const LinearDirectionStatus dirStatus = ParseLinearDirection((*groups)[0], gradient);
  if (dirStatus == LinearDirectionStatus::Invalid) {
    return std::nullopt;
  }
  const std::size_t stopStart = dirStatus == LinearDirectionStatus::Parsed ? 1 : 0;
  if (!ParseGradientStops(*groups, stopStart, gradient.stops)) {
    return std::nullopt;
  }
  return gradient;
}

std::optional<std::size_t> FindAtKeywordIndex(std::span<const Component* const> tokens) {
  std::size_t atIndex = tokens.size();
  for (std::size_t i = 0; i < tokens.size(); ++i) {
    if (IsIdent(*tokens[i], "at")) {
      if (atIndex != tokens.size()) {
        return std::nullopt;
      }
      atIndex = i;
    }
  }
  return atIndex;
}

std::optional<CssRadialGradient::Extent> ParseRadialExtentKeyword(const Component& token) {
  if (IsIdent(token, "closest-side")) {
    return CssRadialGradient::Extent::ClosestSide;
  }
  if (IsIdent(token, "farthest-side")) {
    return CssRadialGradient::Extent::FarthestSide;
  }
  if (IsIdent(token, "closest-corner")) {
    return CssRadialGradient::Extent::ClosestCorner;
  }
  if (IsIdent(token, "farthest-corner")) {
    return CssRadialGradient::Extent::FarthestCorner;
  }
  return std::nullopt;
}

bool ApplyRadialPreludeToken(const Component& token, CssRadialGradient& gradient, bool& hasShape,
                             bool& hasSize, std::vector<Lengthd>& explicitLengths) {
  if (IsIdent(token, "circle") || IsIdent(token, "ellipse")) {
    if (hasShape) {
      return false;
    }
    gradient.shape = IsIdent(token, "circle") ? CssRadialGradient::Shape::Circle
                                              : CssRadialGradient::Shape::Ellipse;
    hasShape = true;
    return true;
  }
  if (const auto extent = ParseRadialExtentKeyword(token)) {
    if (hasSize || !explicitLengths.empty()) {
      return false;
    }
    gradient.extent = *extent;
    hasSize = true;
    return true;
  }
  if (const auto len = ParseFiniteLength(token, /*nonNegative=*/true)) {
    if (hasSize || explicitLengths.size() >= 2) {
      return false;
    }
    explicitLengths.push_back(*len);
    return true;
  }
  return false;
}

bool FinalizeRadialExplicitLengths(const std::vector<Lengthd>& explicitLengths, bool hasShape,
                                   CssRadialGradient& gradient) {
  if (explicitLengths.empty()) {
    return true;
  }
  gradient.extent = CssRadialGradient::Extent::Explicit;
  if (explicitLengths.size() == 1) {
    // Single explicit radius implies circle; percentage not allowed for single-length circle.
    if ((hasShape && gradient.shape == CssRadialGradient::Shape::Ellipse) ||
        explicitLengths[0].usesPercentage()) {
      return false;
    }
    gradient.shape = CssRadialGradient::Shape::Circle;
    gradient.radiusX = explicitLengths[0];
    gradient.radiusY = explicitLengths[0];
    return true;
  }
  if (hasShape && gradient.shape == CssRadialGradient::Shape::Circle) {
    return false;
  }
  gradient.shape = CssRadialGradient::Shape::Ellipse;
  gradient.radiusX = explicitLengths[0];
  gradient.radiusY = explicitLengths[1];
  return true;
}

bool ParseRadialPrelude(std::span<const Component* const> tokens, CssRadialGradient& gradient) {
  if (tokens.empty()) {
    return false;
  }
  const auto atIndex = FindAtKeywordIndex(tokens);
  if (!atIndex) {
    return false;
  }
  if (*atIndex < tokens.size()) {
    const auto pos = ParsePositionTokens(tokens.subspan(*atIndex + 1));
    if (!pos) {
      return false;
    }
    gradient.center = *pos;
  }

  bool hasShape = false;
  bool hasSize = false;
  std::vector<Lengthd> explicitLengths;
  for (const Component* token : tokens.subspan(0, *atIndex)) {
    if (!ApplyRadialPreludeToken(*token, gradient, hasShape, hasSize, explicitLengths)) {
      return false;
    }
  }
  if (!FinalizeRadialExplicitLengths(explicitLengths, hasShape, gradient)) {
    return false;
  }
  return hasShape || hasSize || !explicitLengths.empty() || *atIndex < tokens.size();
}

std::optional<CssRadialGradient> ParseRadialGradient(const css::Function& fn, bool repeating) {
  const auto groups = SplitCommaGroups(fn.values);
  if (!groups || groups->size() < 2) {
    return std::nullopt;
  }
  CssRadialGradient gradient;
  gradient.repeating = repeating;

  std::size_t stopStart = 0;
  // SPEC: CSS Images 3, section 3.2.1 (radial-gradient() Syntax): the shape, size and position
  // before the first stop are optional.
  std::vector<CssGradientStop> probe;
  if (!ParseGradientStop((*groups)[0], probe)) {
    if (!ParseRadialPrelude((*groups)[0], gradient)) {
      return std::nullopt;
    }
    stopStart = 1;
  }
  if (!ParseGradientStops(*groups, stopStart, gradient.stops)) {
    return std::nullopt;
  }
  return gradient;
}

std::optional<MaskImageSource> ParseGradientMaskFunction(const css::Function& fn) {
  if (fn.name.equalsLowercase("linear-gradient") ||
      fn.name.equalsLowercase("repeating-linear-gradient")) {
    const bool repeating = fn.name.equalsLowercase("repeating-linear-gradient");
    auto grad = ParseLinearGradient(fn, repeating);
    return grad ? std::optional(MaskImageSource(std::move(*grad))) : std::nullopt;
  }
  if (fn.name.equalsLowercase("radial-gradient") ||
      fn.name.equalsLowercase("repeating-radial-gradient")) {
    const bool repeating = fn.name.equalsLowercase("repeating-radial-gradient");
    auto grad = ParseRadialGradient(fn, repeating);
    return grad ? std::optional(MaskImageSource(std::move(*grad))) : std::nullopt;
  }
  return std::nullopt;
}

std::optional<MaskImageSource> ParseSingleMaskImage(const Component& component) {
  if (IsIdent(component, "none")) {
    return MaskImageSource{};
  }
  if (const auto url = ParseUrlComponent(component)) {
    return MaskImageSource(Reference(*url));
  }
  if (component.is<css::Function>()) {
    return ParseGradientMaskFunction(component.get<css::Function>());
  }
  return std::nullopt;
}

}  // namespace

std::ostream& operator<<(std::ostream& os, MaskMode mode) {
  switch (mode) {
    case MaskMode::MatchSource: return os << "match-source";
    case MaskMode::Luminance: return os << "luminance";
    case MaskMode::Alpha: return os << "alpha";
  }
  return os;
}

std::ostream& operator<<(std::ostream& os, MaskComposite composite) {
  switch (composite) {
    case MaskComposite::Add: return os << "add";
    case MaskComposite::Subtract: return os << "subtract";
    case MaskComposite::Intersect: return os << "intersect";
    case MaskComposite::Exclude: return os << "exclude";
  }
  return os;
}

std::ostream& operator<<(std::ostream& os, MaskRepeatKeyword keyword) {
  switch (keyword) {
    case MaskRepeatKeyword::Repeat: return os << "repeat";
    case MaskRepeatKeyword::Space: return os << "space";
    case MaskRepeatKeyword::Round: return os << "round";
    case MaskRepeatKeyword::NoRepeat: return os << "no-repeat";
  }
  return os;
}

std::ostream& operator<<(std::ostream& os, const MaskRepeat& repeat) {
  return os << repeat.x << " " << repeat.y;
}

std::ostream& operator<<(std::ostream& os, MaskGeometryBox box) {
  switch (box) {
    case MaskGeometryBox::BorderBox: return os << "border-box";
    case MaskGeometryBox::PaddingBox: return os << "padding-box";
    case MaskGeometryBox::ContentBox: return os << "content-box";
    case MaskGeometryBox::MarginBox: return os << "margin-box";
    case MaskGeometryBox::FillBox: return os << "fill-box";
    case MaskGeometryBox::StrokeBox: return os << "stroke-box";
    case MaskGeometryBox::ViewBox: return os << "view-box";
    case MaskGeometryBox::NoClip: return os << "no-clip";
  }
  return os;
}

std::ostream& operator<<(std::ostream& os, const MaskPosition& position) {
  return os << (position.x.fromFarEdge ? "right " : "left ") << position.x.offset << " "
            << (position.y.fromFarEdge ? "bottom " : "top ") << position.y.offset;
}

std::ostream& operator<<(std::ostream& os, const MaskSize& size) {
  if (size.mode == MaskSize::Mode::Cover) {
    return os << "cover";
  }
  if (size.mode == MaskSize::Mode::Contain) {
    return os << "contain";
  }
  if (size.width) {
    os << *size.width;
  } else {
    os << "auto";
  }
  os << " ";
  if (size.height) {
    os << *size.height;
  } else {
    os << "auto";
  }
  return os;
}

std::ostream& operator<<(std::ostream& os, const MaskImageSource& source) {
  if (std::holds_alternative<MaskImageSource::None>(source.value)) {
    return os << "none";
  }
  if (const auto* ref = std::get_if<Reference>(&source.value)) {
    return os << *ref;
  }
  if (const auto* lin = std::get_if<CssLinearGradient>(&source.value)) {
    return os << (lin->repeating ? "repeating-linear-gradient(...)" : "linear-gradient(...)");
  }
  const auto& rad = std::get<CssRadialGradient>(source.value);
  return os << (rad.repeating ? "repeating-radial-gradient(...)" : "radial-gradient(...)");
}

namespace {
template <typename T>
std::ostream& PrintCommaList(std::ostream& os, const std::vector<T>& values) {
  for (std::size_t i = 0; i < values.size(); ++i) {
    if (i > 0) {
      os << ", ";
    }
    os << values[i];
  }
  return os;
}
}  // namespace

std::ostream& operator<<(std::ostream& os, const std::vector<MaskImageSource>& values) {
  return PrintCommaList(os, values);
}
std::ostream& operator<<(std::ostream& os, const std::vector<MaskMode>& values) {
  return PrintCommaList(os, values);
}
std::ostream& operator<<(std::ostream& os, const std::vector<MaskRepeat>& values) {
  return PrintCommaList(os, values);
}
std::ostream& operator<<(std::ostream& os, const std::vector<MaskPosition>& values) {
  return PrintCommaList(os, values);
}
std::ostream& operator<<(std::ostream& os, const std::vector<MaskGeometryBox>& values) {
  return PrintCommaList(os, values);
}
std::ostream& operator<<(std::ostream& os, const std::vector<MaskSize>& values) {
  return PrintCommaList(os, values);
}
std::ostream& operator<<(std::ostream& os, const std::vector<MaskComposite>& values) {
  return PrintCommaList(os, values);
}

bool MaskImagesExceedLimits(std::span<const MaskImageSource> images) {
  return images.size() > kMaxMaskLayers ||
         std::any_of(images.begin(), images.end(), [](const MaskImageSource& image) {
           if (const auto* linear = std::get_if<CssLinearGradient>(&image.value)) {
             return linear->stops.size() > kMaxCssGradientStops;
           }
           const auto* radial = std::get_if<CssRadialGradient>(&image.value);
           return radial != nullptr && radial->stops.size() > kMaxCssGradientStops;
         });
}

ParseResult<std::vector<MaskImageSource>> ParseMaskImageList(
    std::span<const Component> components) {
  const auto groups = SplitCommaGroups(components);
  if (!groups) {
    return MaskError("Invalid mask-image value");
  }
  std::vector<MaskImageSource> result;
  result.reserve(std::min(groups->size(), kMaxRetainedMaskLayers));
  for (const auto& group : *groups) {
    if (group.size() != 1) {
      return MaskError("Invalid mask-image layer", group[0]->sourceOffset());
    }
    auto image = ParseSingleMaskImage(*group[0]);
    if (!image) {
      return MaskError("Invalid mask-image reference", group[0]->sourceOffset());
    }
    RetainMaskImage(result, std::move(*image));
  }
  return result;
}

ParseResult<std::vector<MaskMode>> ParseMaskModeList(std::span<const Component> components) {
  const auto groups = SplitCommaGroups(components);
  if (!groups) {
    return MaskError("Invalid mask-mode value");
  }
  std::vector<MaskMode> result;
  result.reserve(std::min(groups->size(), kMaxRetainedMaskLayers));
  for (const auto& group : *groups) {
    if (group.size() != 1) {
      return MaskError("Invalid mask-mode layer", group[0]->sourceOffset());
    }
    const auto mode = ParseSingleMaskMode(*group[0]);
    if (!mode) {
      return MaskError("Invalid mask-mode keyword", group[0]->sourceOffset());
    }
    RetainMaskLayer(result, *mode);
  }
  return result;
}

ParseResult<std::vector<MaskRepeat>> ParseMaskRepeatList(std::span<const Component> components) {
  const auto groups = SplitCommaGroups(components);
  if (!groups) {
    return MaskError("Invalid mask-repeat value");
  }
  std::vector<MaskRepeat> result;
  result.reserve(std::min(groups->size(), kMaxRetainedMaskLayers));
  for (const auto& group : *groups) {
    const auto repeat = ParseRepeatTokens(group);
    if (!repeat) {
      return MaskError("Invalid mask-repeat value", group[0]->sourceOffset());
    }
    RetainMaskLayer(result, *repeat);
  }
  return result;
}

ParseResult<std::vector<MaskPosition>> ParseMaskPositionList(
    std::span<const Component> components) {
  const auto groups = SplitCommaGroups(components);
  if (!groups) {
    return MaskError("Invalid mask-position value");
  }
  std::vector<MaskPosition> result;
  result.reserve(std::min(groups->size(), kMaxRetainedMaskLayers));
  for (const auto& group : *groups) {
    const auto pos = ParsePositionTokens(group);
    if (!pos) {
      return MaskError("Invalid mask-position value", group[0]->sourceOffset());
    }
    RetainMaskLayer(result, *pos);
  }
  return result;
}

ParseResult<std::vector<MaskGeometryBox>> ParseMaskClipList(std::span<const Component> components) {
  const auto groups = SplitCommaGroups(components);
  if (!groups) {
    return MaskError("Invalid mask-clip value");
  }
  std::vector<MaskGeometryBox> result;
  result.reserve(std::min(groups->size(), kMaxRetainedMaskLayers));
  for (const auto& group : *groups) {
    if (group.size() != 1) {
      return MaskError("Invalid mask-clip value", group[0]->sourceOffset());
    }
    const auto box = ParseGeometryBoxKeyword(*group[0], /*allowNoClip=*/true);
    if (!box) {
      return MaskError("Invalid mask-clip keyword", group[0]->sourceOffset());
    }
    RetainMaskLayer(result, *box);
  }
  return result;
}

ParseResult<std::vector<MaskGeometryBox>> ParseMaskOriginList(
    std::span<const Component> components) {
  const auto groups = SplitCommaGroups(components);
  if (!groups) {
    return MaskError("Invalid mask-origin value");
  }
  std::vector<MaskGeometryBox> result;
  result.reserve(std::min(groups->size(), kMaxRetainedMaskLayers));
  for (const auto& group : *groups) {
    if (group.size() != 1) {
      return MaskError("Invalid mask-origin value", group[0]->sourceOffset());
    }
    const auto box = ParseGeometryBoxKeyword(*group[0], /*allowNoClip=*/false);
    if (!box) {
      return MaskError("Invalid mask-origin keyword", group[0]->sourceOffset());
    }
    RetainMaskLayer(result, *box);
  }
  return result;
}

ParseResult<std::vector<MaskSize>> ParseMaskSizeList(std::span<const Component> components) {
  const auto groups = SplitCommaGroups(components);
  if (!groups) {
    return MaskError("Invalid mask-size value");
  }
  std::vector<MaskSize> result;
  result.reserve(std::min(groups->size(), kMaxRetainedMaskLayers));
  for (const auto& group : *groups) {
    const auto size = ParseSizeTokens(group);
    if (!size) {
      return MaskError("Invalid mask-size value", group[0]->sourceOffset());
    }
    RetainMaskLayer(result, *size);
  }
  return result;
}

ParseResult<std::vector<MaskComposite>> ParseMaskCompositeList(
    std::span<const Component> components) {
  const auto groups = SplitCommaGroups(components);
  if (!groups) {
    return MaskError("Invalid mask-composite value");
  }
  std::vector<MaskComposite> result;
  result.reserve(std::min(groups->size(), kMaxRetainedMaskLayers));
  for (const auto& group : *groups) {
    if (group.size() != 1) {
      return MaskError("Invalid mask-composite value", group[0]->sourceOffset());
    }
    const auto comp = ParseSingleMaskComposite(*group[0]);
    if (!comp) {
      return MaskError("Invalid mask-composite keyword", group[0]->sourceOffset());
    }
    RetainMaskLayer(result, *comp);
  }
  return result;
}

namespace {

struct MaskShorthandLayerState {
  MaskImageSource image;
  MaskMode mode = MaskMode::MatchSource;
  MaskRepeat repeat;
  MaskPosition position;
  MaskSize size;
  MaskComposite composite = MaskComposite::Add;
  bool hasImage = false;
  bool hasMode = false;
  bool hasRepeat = false;
  bool hasPosition = false;
  bool hasComposite = false;
  bool hasNoClip = false;
  std::vector<MaskGeometryBox> boxes;
};

bool IsMaskSizeToken(const Component& token) {
  return IsIdent(token, "cover") || IsIdent(token, "contain") || IsIdent(token, "auto") ||
         ParseFiniteLength(token, /*nonNegative=*/true).has_value();
}

std::optional<ParseDiagnostic> ConsumeMaskSizeAfterSlash(std::span<const Component* const> group,
                                                         std::size_t& i, MaskSize& outSize) {
  const FileOffset slashOffset = group[i]->sourceOffset();
  ++i;
  std::size_t sizeEnd = i;
  while (sizeEnd < group.size() && sizeEnd - i < 2 && IsMaskSizeToken(*group[sizeEnd])) {
    ++sizeEnd;
    if (IsIdent(*group[sizeEnd - 1], "cover") || IsIdent(*group[sizeEnd - 1], "contain")) {
      break;
    }
  }
  const auto parsedSize = ParseSizeTokens(group.subspan(i, sizeEnd - i));
  if (!parsedSize) {
    return MaskError("Invalid mask-size after '/' in mask shorthand", slashOffset);
  }
  outSize = *parsedSize;
  i = sizeEnd;
  return std::nullopt;
}

std::optional<ParseDiagnostic> ConsumeMaskPositionAndSize(std::span<const Component* const> group,
                                                          std::size_t& i,
                                                          MaskShorthandLayerState& state) {
  if (state.hasPosition) {
    return MaskError("Duplicate mask-position in layer", group[i]->sourceOffset());
  }
  std::size_t posEnd = i;
  while (posEnd < group.size() && posEnd - i < 4 && IsPositionToken(*group[posEnd])) {
    ++posEnd;
  }
  const auto parsedPos = ParsePositionTokens(group.subspan(i, posEnd - i));
  if (!parsedPos) {
    return MaskError("Invalid mask-position in mask shorthand", group[i]->sourceOffset());
  }
  state.position = *parsedPos;
  state.hasPosition = true;
  i = posEnd;
  if (i < group.size() && IsSlash(*group[i])) {
    return ConsumeMaskSizeAfterSlash(group, i, state.size);
  }
  return std::nullopt;
}

std::optional<ParseDiagnostic> ConsumeMaskRepeatToken(std::span<const Component* const> group,
                                                      std::size_t& i,
                                                      MaskShorthandLayerState& state) {
  if (state.hasRepeat) {
    return MaskError("Duplicate mask-repeat in layer", group[i]->sourceOffset());
  }
  const Component& tok = *group[i];
  const bool twoTokens = !IsIdent(tok, "repeat-x") && !IsIdent(tok, "repeat-y") &&
                         i + 1 < group.size() && ParseRepeatAxisKeyword(*group[i + 1]).has_value();
  const std::size_t count = twoTokens ? 2 : 1;
  state.repeat = *ParseRepeatTokens(group.subspan(i, count));
  state.hasRepeat = true;
  i += count;
  return std::nullopt;
}

std::optional<ParseDiagnostic> ConsumeMaskGeometryBox(MaskGeometryBox parsedBox, FileOffset offset,
                                                      MaskShorthandLayerState& state) {
  const std::size_t totalBoxes = state.boxes.size() + (state.hasNoClip ? 1u : 0u);
  if (totalBoxes >= 2) {
    return MaskError("Too many geometry-box values in mask layer", offset);
  }
  if (parsedBox == MaskGeometryBox::NoClip) {
    if (state.hasNoClip) {
      return MaskError("Duplicate no-clip in mask layer", offset);
    }
    state.hasNoClip = true;
  } else {
    state.boxes.push_back(parsedBox);
  }
  return std::nullopt;
}

std::optional<ParseDiagnostic> ConsumeMaskKeywordToken(const Component& tok,
                                                       MaskShorthandLayerState& state,
                                                       bool& matched) {
  if (auto parsedImage = ParseSingleMaskImage(tok)) {
    matched = true;
    if (state.hasImage) {
      return MaskError("Duplicate mask image in layer", tok.sourceOffset());
    }
    state.image = std::move(*parsedImage);
    state.hasImage = true;
    return std::nullopt;
  }
  if (const auto parsedMode = ParseSingleMaskMode(tok)) {
    matched = true;
    if (state.hasMode) {
      return MaskError("Duplicate mask-mode in layer", tok.sourceOffset());
    }
    state.mode = *parsedMode;
    state.hasMode = true;
    return std::nullopt;
  }
  if (const auto parsedComp = ParseSingleMaskComposite(tok)) {
    matched = true;
    if (state.hasComposite) {
      return MaskError("Duplicate mask-composite in layer", tok.sourceOffset());
    }
    state.composite = *parsedComp;
    state.hasComposite = true;
    return std::nullopt;
  }
  return std::nullopt;
}

std::optional<ParseDiagnostic> ConsumeMaskLayerToken(std::span<const Component* const> group,
                                                     std::size_t& i,
                                                     MaskShorthandLayerState& state) {
  const Component& tok = *group[i];
  bool matched = false;
  if (auto err = ConsumeMaskKeywordToken(tok, state, matched)) {
    return err;
  }
  if (matched) {
    ++i;
    return std::nullopt;
  }
  if (const auto parsedBox = ParseGeometryBoxKeyword(tok, /*allowNoClip=*/true)) {
    ++i;
    return ConsumeMaskGeometryBox(*parsedBox, tok.sourceOffset(), state);
  }
  if (IsIdent(tok, "repeat-x") || IsIdent(tok, "repeat-y") ||
      ParseRepeatAxisKeyword(tok).has_value()) {
    return ConsumeMaskRepeatToken(group, i, state);
  }
  if (IsPositionToken(tok)) {
    return ConsumeMaskPositionAndSize(group, i, state);
  }
  return MaskError("Unexpected token in mask shorthand", tok.sourceOffset());
}

std::optional<ParseDiagnostic> ParseMaskLayerInto(std::span<const Component* const> group,
                                                  ParsedMaskShorthand& result) {
  MaskShorthandLayerState state;
  std::size_t i = 0;
  while (i < group.size()) {
    if (auto err = ConsumeMaskLayerToken(group, i, state)) {
      return err;
    }
  }
  const MaskGeometryBox origin = state.boxes.empty() ? MaskGeometryBox::BorderBox : state.boxes[0];
  const MaskGeometryBox clip = state.hasNoClip
                                   ? MaskGeometryBox::NoClip
                                   : (state.boxes.size() == 2 ? state.boxes[1] : origin);

  RetainMaskImage(result.images, std::move(state.image));
  RetainMaskLayer(result.modes, state.mode);
  RetainMaskLayer(result.repeats, state.repeat);
  RetainMaskLayer(result.positions, state.position);
  RetainMaskLayer(result.clips, clip);
  RetainMaskLayer(result.origins, origin);
  RetainMaskLayer(result.sizes, state.size);
  RetainMaskLayer(result.composites, state.composite);
  return std::nullopt;
}

}  // namespace

ParseResult<ParsedMaskShorthand> ParseMaskShorthand(std::span<const Component> components) {
  const auto groups = SplitCommaGroups(components);
  if (!groups) {
    return MaskError("Invalid mask value");
  }

  ParsedMaskShorthand result;
  const std::size_t n = std::min(groups->size(), kMaxRetainedMaskLayers);
  result.images.reserve(n);
  result.modes.reserve(n);
  result.repeats.reserve(n);
  result.positions.reserve(n);
  result.clips.reserve(n);
  result.origins.reserve(n);
  result.sizes.reserve(n);
  result.composites.reserve(n);

  for (const auto& group : *groups) {
    if (auto err = ParseMaskLayerInto(group, result)) {
      return std::move(*err);
    }
  }
  return result;
}

}  // namespace donner::svg
