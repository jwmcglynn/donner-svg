#include "donner/editor/GeometryResize.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <span>
#include <string_view>
#include <utility>

#include "donner/base/Box.h"
#include "donner/base/FormatNumber.h"
#include "donner/base/Path.h"
#include "donner/base/RelativeLengthMetrics.h"
#include "donner/base/StringUtils.h"
#include "donner/base/parser/LengthParser.h"
#include "donner/base/parser/NumberParser.h"
#include "donner/base/xml/XMLQualifiedName.h"
#include "donner/css/CSS.h"
#include "donner/css/Declaration.h"
#include "donner/editor/ElementDependents.h"
#include "donner/svg/AllSVGElements.h"
#include "donner/svg/SVGAnimationElement.h"
#include "donner/svg/SVGAnimationQuery.h"
#include "donner/svg/internal/TransientTransform.h"
#include "donner/svg/properties/PropertyRegistry.h"

namespace donner::editor {

namespace {

/// Relative difference below which two values count as equal. It is far above the rounding of the
/// mapping and far below what a display can show.
constexpr double kRelativeTolerance = 1e-10;

/// Most `href` steps that are followed from a gradient to its templates.
constexpr int kMaximumTemplateDepth = 32;

bool NearlyEqual(double a, double b) {
  return std::abs(a - b) <= kRelativeTolerance * std::max({1.0, std::abs(a), std::abs(b)});
}

/// Whether \p newLocalFromOldLocal only scales and moves, apart from rounding. A negative scale
/// counts too.
bool IsScaleAndTranslation(const Transform2d& newLocalFromOldLocal) {
  const auto& data = newLocalFromOldLocal.data;
  const double size = std::max(std::abs(data[0]), std::abs(data[3]));
  return std::abs(data[1]) <= kRelativeTolerance * size &&
         std::abs(data[2]) <= kRelativeTolerance * size;
}

bool IsPositiveScaleAndTranslation(const Transform2d& newLocalFromOldLocal) {
  return IsScaleAndTranslation(newLocalFromOldLocal) && newLocalFromOldLocal.data[0] > 0.0 &&
         newLocalFromOldLocal.data[3] > 0.0;
}

/// Text of \p value without the last digits, which hold only rounding of the mapping.
std::string FormatValue(double value) {
  const std::string digits = std::format("{:.12g}", value);
  const auto rounded = parser::NumberParser::Parse(digits);
  return donner::detail::FormatNumberForSVG(rounded.hasResult() ? rounded.result().number : value);
}

/// The element that \p reference names, if it is in \p document.
std::optional<svg::SVGElement> ReferencedElement(const svg::SVGDocument& document,
                                                 const svg::Reference& reference) {
  const RcString id = reference.sameDocumentId();
  return id.empty() ? std::nullopt : document.getElementById(id);
}

std::optional<RcString> HrefOf(const svg::SVGElement& element) {
  const std::optional<RcString> href = element.getAttribute("href");
  return href.has_value() ? href : element.getAttribute(xml::XMLQualifiedNameRef("xlink", "href"));
}

/// Whether \p gradient is placed on the bounding box of the element that it paints. Returns false
/// if a template of the gradient cannot be read, since it could set the units.
bool GradientUsesBoundingBox(const svg::SVGDocument& document, svg::SVGElement gradient) {
  for (int depth = 0; depth < kMaximumTemplateDepth; ++depth) {
    if (const std::optional<RcString> units = gradient.getAttribute("gradientUnits")) {
      return *units != "userSpaceOnUse";
    }
    const std::optional<RcString> href = HrefOf(gradient);
    if (!href.has_value()) {
      return true;
    }
    const std::optional<svg::SVGElement> next = ReferencedElement(document, svg::Reference(*href));
    if (!next.has_value()) {
      return false;
    }
    gradient = *next;
  }
  return false;
}

/// How a paint or an effect behaves when the geometry of its element changes.
enum class Follows {
  Always,         ///< It needs no change for any mapping.
  PositiveScale,  ///< It needs no change if the mapping only moves and enlarges or reduces.
  Never,          ///< It would stay behind.
};

Follows FollowsOf(const svg::SVGDocument& document, const std::optional<svg::PaintServer>& paint) {
  if (!paint.has_value() || !paint->is<svg::PaintServer::ElementReference>()) {
    return Follows::Always;
  }
  const svg::Reference& reference = paint->get<svg::PaintServer::ElementReference>().reference;
  const std::optional<svg::SVGElement> server = ReferencedElement(document, reference);
  if (!server.has_value()) {
    return reference.sameDocumentId().empty() ? Follows::Never : Follows::Always;
  }
  switch (server->tryType().value_or(svg::ElementType::Unknown)) {
    case svg::ElementType::LinearGradient:
    case svg::ElementType::RadialGradient:
      return GradientUsesBoundingBox(document, *server) ? Follows::PositiveScale : Follows::Never;
    default: return Follows::Never;
  }
}

/// Whether \p element has a clip path or a mask of its own. It can be in the user space of the
/// shape, also if \p element is on the bounding box.
bool IsClippedOrMasked(const svg::SVGElement& element) {
  const svg::PropertyRegistry& style = element.getComputedStyle();
  return style.clipPath.get().has_value() ||
         !style.maskImage.get().value_or(std::vector<svg::MaskImageSource>()).empty();
}

/// Whether \p predicate is true for a child of \p element.
bool AnyChild(const svg::SVGElement& element, bool (*predicate)(const svg::SVGElement&)) {
  for (std::optional<svg::SVGElement> child = element.firstChild(); child.has_value();
       child = child->nextSibling()) {
    if (predicate(*child)) {
      return true;
    }
  }
  return false;
}

Follows FollowsOf(const svg::SVGDocument& document, const std::optional<svg::ClipPath>& clip) {
  if (!clip.has_value()) {
    return Follows::Always;
  }
  const auto* reference = std::get_if<svg::Reference>(&clip->value);
  const std::optional<svg::SVGElement> element =
      reference != nullptr ? ReferencedElement(document, *reference) : std::nullopt;
  const bool onBoundingBox = element.has_value() && element->isa<svg::SVGClipPathElement>() &&
                             element->cast<svg::SVGClipPathElement>().clipPathUnits() ==
                                 svg::ClipPathUnits::ObjectBoundingBox;
  return onBoundingBox && !IsClippedOrMasked(*element) && !AnyChild(*element, IsClippedOrMasked)
             ? Follows::PositiveScale
             : Follows::Never;
}

Follows FollowsOf(const svg::SVGDocument& document, const svg::MaskImageSource& mask) {
  const auto* reference = std::get_if<svg::Reference>(&mask.value);
  const std::optional<svg::SVGElement> element =
      reference != nullptr ? ReferencedElement(document, *reference) : std::nullopt;
  if (!element.has_value() || !element->isa<svg::SVGMaskElement>()) {
    return Follows::Never;
  }
  const svg::SVGMaskElement maskElement = element->cast<svg::SVGMaskElement>();
  const bool onBoundingBox =
      maskElement.maskUnits() == svg::MaskUnits::ObjectBoundingBox &&
      maskElement.maskContentUnits() == svg::MaskContentUnits::ObjectBoundingBox;
  return onBoundingBox && !IsClippedOrMasked(*element) ? Follows::PositiveScale : Follows::Never;
}

/// Whether \p light has a position in user space.
bool IsPositionedLight(const svg::SVGElement& light) {
  return light.isa<svg::SVGFEPointLightElement>() || light.isa<svg::SVGFESpotLightElement>();
}

/// Whether \p primitive has a region of its own, or draws something at a place in user space.
bool HasPlaceInUserSpace(const svg::SVGElement& primitive) {
  constexpr std::array<std::string_view, 4> kRegion = {"x", "y", "width", "height"};
  return primitive.isa<svg::SVGFEImageElement>() || primitive.isa<svg::SVGFETurbulenceElement>() ||
         AnyChild(primitive, IsPositionedLight) ||
         std::ranges::any_of(kRegion,
                             [&](std::string_view name) { return primitive.hasAttribute(name); });
}

/// How a filter behaves. One with a template counts as staying behind, because the template can set
/// its units and its primitives.
Follows FollowsOf(const svg::SVGDocument& document, const svg::FilterEffect& effect) {
  const auto* reference = std::get_if<svg::FilterEffect::ElementReference>(&effect.value);
  if (reference == nullptr) {
    return Follows::Always;
  }
  const std::optional<svg::SVGElement> element = ReferencedElement(document, reference->reference);
  if (!element.has_value() || !element->isa<svg::SVGFilterElement>() ||
      HrefOf(*element).has_value() ||
      element->cast<svg::SVGFilterElement>().filterUnits() != svg::FilterUnits::ObjectBoundingBox) {
    return Follows::Never;
  }
  return AnyChild(*element, HasPlaceInUserSpace) ? Follows::Never : Follows::PositiveScale;
}

template <typename T>
Follows FollowsOfList(const svg::SVGDocument& document,
                      const std::optional<std::vector<T>>& items) {
  Follows result = Follows::Always;
  for (const T& item : items.value_or(std::vector<T>())) {
    result = std::max(result, FollowsOf(document, item));
  }
  return result;
}

/// How the paint and the effects of \p element behave when its geometry changes.
Follows PaintFollows(const svg::SVGDocument& document, const svg::SVGElement& element) {
  const svg::PropertyRegistry& style = element.getComputedStyle();
  return std::max({FollowsOf(document, style.fill.get()), FollowsOf(document, style.stroke.get()),
                   FollowsOf(document, style.clipPath.get()),
                   FollowsOfList(document, style.maskImage.get()),
                   FollowsOfList(document, style.filter.get())});
}

/// Whether the origin of the element's transform moves when the geometry changes.
bool TransformOriginFollowsGeometry(const svg::SVGElement& element) {
  return element.getComputedStyle().transformBox.get() != svg::TransformBox::ViewBox &&
         !element.cast<svg::SVGGraphicsElement>().transform().isIdentity();
}

/// Whether \p animation changes the geometry or the transform of its target.
bool AnimatesGeometry(const svg::SVGElement& animation) {
  constexpr std::array<std::string_view, 15> kNames = {"x",  "y",  "width", "height", "cx",
                                                       "cy", "r",  "rx",    "ry",     "x1",
                                                       "y1", "x2", "y2",    "points", "transform"};
  const std::optional<svg::SVGAnimatedAttributeValues> values =
      svg::AnimatedAttributeValues(animation);
  return !values.has_value() || std::ranges::find(kNames, values->attributeName) != kNames.end();
}

/// Whether an animation changes the geometry or the transform of \p element. Returns true if that
/// cannot be told.
bool IsGeometryAnimated(svg::SVGDocument document, const svg::SVGElement& element) {
  if (!svg::IsAnimationTarget(element)) {
    return false;
  }
  bool found = false;
  for (const svg::SVGElement& animation :
       document.querySelectorAll("animate, set, animateTransform, animateMotion")) {
    if (animation.cast<svg::SVGAnimationElement>().targetElement() != element) {
      continue;
    }
    if (AnimatesGeometry(animation)) {
      return true;
    }
    found = true;
  }
  return !found;
}

/// Whether another element refers to \p element, or the document is too large to tell.
bool IsReferenced(const svg::SVGDocument& document, const svg::SVGElement& element) {
  if (element.id().empty()) {
    return false;
  }
  const ElementDependents dependents = CountElementDependents(document, std::span(&element, 1));
  return dependents.count > 0 || !dependents.complete;
}

/// Value of the geometry property \p name after the cascade.
std::optional<Lengthd> ComputedLength(const svg::SVGElement& element, std::string_view name) {
  std::vector<std::pair<std::string_view, std::optional<Lengthd>>> lengths;
  if (element.isa<svg::SVGRectElement>()) {
    const svg::SVGRectElement rect = element.cast<svg::SVGRectElement>();
    lengths = {{"x", rect.computedX()},
               {"y", rect.computedY()},
               {"width", rect.computedWidth()},
               {"height", rect.computedHeight()}};
  } else if (element.isa<svg::SVGCircleElement>()) {
    const svg::SVGCircleElement circle = element.cast<svg::SVGCircleElement>();
    lengths = {{"cx", circle.computedCx()}, {"cy", circle.computedCy()}, {"r", circle.computedR()}};
  } else if (element.isa<svg::SVGEllipseElement>()) {
    const svg::SVGEllipseElement ellipse = element.cast<svg::SVGEllipseElement>();
    lengths = {{"cx", ellipse.computedCx()},
               {"cy", ellipse.computedCy()},
               {"rx", ellipse.computedRx()},
               {"ry", ellipse.computedRy()}};
  }
  const auto length =
      std::ranges::find(lengths, name, [](const auto& entry) { return entry.first; });
  return length != lengths.end() ? length->second : std::nullopt;
}

/// The length that \p text holds, or \c std::nullopt for anything else, such as `calc()`.
std::optional<Lengthd> ParsePlainLength(std::string_view text) {
  const std::string_view trimmed = StringUtils::TrimWhitespace(text);
  parser::LengthParser::Options options;
  options.unitOptional = true;
  const auto result = parser::LengthParser::Parse(trimmed, options);
  if (!result.hasResult() || result.result().consumedChars != trimmed.size()) {
    return std::nullopt;
  }
  return result.result().length;
}

/// A geometry property and its value in user units.
struct DrawnValue {
  const char* name;
  double value;
};

/// Values of a shape of \p type that is drawn as \p path. Empty for other types.
std::vector<DrawnValue> DrawnValues(svg::ElementType type, const Path& path) {
  const Box2d box = path.bounds();
  const Vector2d center = (box.topLeft + box.bottomRight) * 0.5;
  const Vector2d radius = box.size() * 0.5;
  const Vector2d start = path.points()[0];
  const Vector2d end = path.points()[1];
  switch (type) {
    case svg::ElementType::Rect:
      return {{"x", box.topLeft.x},
              {"y", box.topLeft.y},
              {"width", box.width()},
              {"height", box.height()}};
    case svg::ElementType::Circle: return {{"cx", center.x}, {"cy", center.y}, {"r", radius.x}};
    case svg::ElementType::Ellipse:
      return {{"cx", center.x}, {"cy", center.y}, {"rx", radius.x}, {"ry", radius.y}};
    case svg::ElementType::Line:
      return {{"x1", start.x}, {"y1", start.y}, {"x2", end.x}, {"y2", end.y}};
    default: return {};
  }
}

/// Offset of the first character at or after \p offset that does not separate numbers in `points`.
std::size_t SkipPointsSeparators(std::string_view source, std::size_t offset) {
  while (offset < source.size() &&
         (StringUtils::IsAsciiWhitespace(source[offset]) || source[offset] == ',')) {
    ++offset;
  }
  return offset;
}

std::optional<std::string> ToText(const std::optional<RcString>& value) {
  return value.has_value() ? std::make_optional<std::string>(*value) : std::nullopt;
}

}  // namespace

std::ostream& operator<<(std::ostream& os, const GeometryAttribute& attribute) {
  os << attribute.name << "=";
  return attribute.value.has_value() ? os << '"' << *attribute.value << '"' : os << "(none)";
}

std::optional<GeometryResize> GeometryResize::Begin(const svg::SVGDocument& document,
                                                    const svg::SVGElement& element) {
  GeometryResize result;
  result.type_ = element.tryType().value_or(svg::ElementType::Unknown);
  const bool isPoly =
      result.type_ == svg::ElementType::Polyline || result.type_ == svg::ElementType::Polygon;
  if (!(isPoly ? result.readPoints(element) : result.readLengths(element))) {
    return std::nullopt;
  }

  const Follows paint = PaintFollows(document, element);
  if (paint == Follows::Never || TransformOriginFollowsGeometry(element) ||
      IsGeometryAnimated(document, element) || IsReferenced(document, element)) {
    return std::nullopt;
  }
  result.needsPositiveScale_ = paint == Follows::PositiveScale;
  result.styleText_ = ToText(element.getAttribute("style"));
  result.collectStartAttributes();
  return result;
}

void GeometryResize::collectStartAttributes() {
  for (const GeometryLength& length : lengths_) {
    if (!length.fromStyle) {
      startAttributes_.push_back({length.name, length.text});
    }
  }
  if (lengths_.empty()) {
    startAttributes_.push_back({"points", pointsText_});
  }
  if (std::ranges::any_of(lengths_, &GeometryLength::fromStyle)) {
    startAttributes_.push_back({"style", styleText_});
  }
}

bool GeometryResize::readLengths(const svg::SVGElement& element) {
  if (!element.isa<svg::SVGGeometryElement>()) {
    return false;
  }
  const std::optional<Path> path = element.cast<svg::SVGGeometryElement>().computedSpline();
  if (!path.has_value() || path->points().size() < 2u) {
    return false;
  }
  for (const DrawnValue& drawn : DrawnValues(type_, *path)) {
    std::optional<GeometryLength> length = ReadLength(element, drawn.name, drawn.value);
    if (!length.has_value()) {
      return false;
    }
    lengths_.push_back(std::move(*length));
  }
  return !lengths_.empty();
}

std::optional<GeometryResize::GeometryLength> GeometryResize::ReadLength(
    const svg::SVGElement& element, const char* name, double drawnValue) {
  const svg::internal::CssCascade cascade =
      svg::internal::ClassifyCssCascadedProperty(element, name);
  if (cascade == svg::internal::CssCascade::Important) {
    return std::nullopt;
  }
  GeometryLength result{.name = name, .text = ToText(element.getAttribute(name))};
  result.fromStyle = cascade == svg::internal::CssCascade::Normal;

  const bool isRadius = result.name == "rx" || result.name == "ry";
  std::optional<Lengthd> length;
  if (result.fromStyle) {
    length = ComputedLength(element, name);
  } else if (!result.text.has_value() || (isRadius && *result.text == "auto")) {
    result.automatic = isRadius;
    length = Lengthd(isRadius ? drawnValue : 0.0);
  } else {
    length = ParsePlainLength(*result.text);
  }
  const bool usable =
      length.has_value() && !length->hasMathExpr() && result.setValue(*length, drawnValue);
  return usable ? std::make_optional(std::move(result)) : std::nullopt;
}

bool GeometryResize::GeometryLength::setValue(const Lengthd& length, double drawnValue) {
  unit = length.unit;
  if (length.isAbsoluteSize()) {
    userPerUnit = Lengthd(1.0, length.unit).toPixels(Box2d(), FontMetrics());
    user = length.value * userPerUnit;
  } else if (length.value != 0.0) {
    // INVARIANT: The drawn shape gives the size of a percentage, `em` and the like.
    userPerUnit = drawnValue / length.value;
    user = drawnValue;
  } else {
    unit = Lengthd::Unit::None;
  }
  if (fromStyle && unit == Lengthd::Unit::None) {
    unit = Lengthd::Unit::Px;
  }
  return std::isfinite(user) && std::isfinite(userPerUnit) && userPerUnit != 0.0;
}

bool GeometryResize::readPoints(const svg::SVGElement& element) {
  points_ = type_ == svg::ElementType::Polyline ? element.cast<svg::SVGPolylineElement>().points()
                                                : element.cast<svg::SVGPolygonElement>().points();
  const std::optional<RcString> text = element.getAttribute("points");
  if (!text.has_value() || points_.size() < 2u) {
    return false;
  }
  pointsText_ = std::string(*text);

  const std::string_view source = pointsText_;
  std::size_t offset = 0;
  while (true) {
    offset = SkipPointsSeparators(source, offset);
    if (offset == source.size()) {
      break;
    }
    const auto number = parser::NumberParser::Parse(source.substr(offset));
    const std::size_t index = pointsNumbers_.size();
    if (number.hasError() || index / 2 >= points_.size()) {
      return false;
    }
    const Vector2d& point = points_[index / 2];
    if (!NearlyEqual(number.result().number, index % 2 == 0 ? point.x : point.y)) {
      return false;
    }
    pointsNumbers_.push_back({.offset = offset, .length = number.result().consumedChars});
    offset += number.result().consumedChars;
  }
  return pointsNumbers_.size() == points_.size() * 2;
}

std::optional<std::vector<GeometryAttribute>> GeometryResize::attributesAfter(
    const Transform2d& newLocalFromOldLocal) const {
  if (needsPositiveScale_ && !IsPositiveScaleAndTranslation(newLocalFromOldLocal)) {
    return std::nullopt;
  }
  if (lengths_.empty()) {
    return std::vector<GeometryAttribute>{{"points", pointsAfter(newLocalFromOldLocal)}};
  }
  const std::optional<std::vector<double>> values = lengthsAfter(newLocalFromOldLocal);
  if (!values.has_value()) {
    return std::nullopt;
  }

  std::vector<GeometryAttribute> result;
  std::string declarations;
  for (std::size_t i = 0; i < lengths_.size(); ++i) {
    const GeometryLength& length = lengths_[i];
    const bool keep =
        length.automatic ? keepsAutomatic(i, *values) : NearlyEqual((*values)[i], length.user);
    const std::string text =
        FormatValue((*values)[i] / length.userPerUnit) + LengthUnitSuffix(length.unit);
    if (!length.fromStyle) {
      result.push_back({length.name, keep ? length.text : text});
    } else if (!keep) {
      declarations += length.name + ": " + text + "; ";
    }
  }
  if (std::ranges::any_of(lengths_, &GeometryLength::fromStyle)) {
    result.push_back({"style", styleWith(declarations)});
  }
  return result;
}

std::optional<std::string> GeometryResize::styleWith(const std::string& declarations) const {
  if (declarations.empty()) {
    return styleText_;
  }
  return css::mergeStyleDeclarations(
      css::CSS::ParseStyleAttribute(styleText_.value_or(std::string())),
      css::CSS::ParseStyleAttribute(declarations));
}

bool GeometryResize::keepsAutomatic(std::size_t index, const std::vector<double>& values) const {
  const std::size_t other = lengths_[index].name == "rx" ? index + 1 : index - 1;
  return NearlyEqual(values[index], values[other]);
}

std::optional<std::vector<double>> GeometryResize::lengthsAfter(
    const Transform2d& newLocalFromOldLocal) const {
  const auto user = [this](std::size_t index) { return lengths_[index].user; };
  if (type_ == svg::ElementType::Line) {
    const Vector2d start = newLocalFromOldLocal.transformPosition(Vector2d(user(0), user(1)));
    const Vector2d end = newLocalFromOldLocal.transformPosition(Vector2d(user(2), user(3)));
    return std::vector<double>{start.x, start.y, end.x, end.y};
  }

  if (!IsScaleAndTranslation(newLocalFromOldLocal)) {
    return std::nullopt;
  }
  const Vector2d scale(newLocalFromOldLocal.data[0], newLocalFromOldLocal.data[3]);
  const Vector2d size(std::abs(scale.x), std::abs(scale.y));
  const Vector2d position = Vector2d(user(0), user(1)) * scale + newLocalFromOldLocal.translation();
  switch (type_) {
    case svg::ElementType::Rect: {
      // INVARIANT: The position is the left top corner. A flip makes the right edge the left one.
      const Vector2d newSize(user(2) * size.x, user(3) * size.y);
      return std::vector<double>{scale.x < 0.0 ? position.x - newSize.x : position.x,
                                 scale.y < 0.0 ? position.y - newSize.y : position.y, newSize.x,
                                 newSize.y};
    }
    case svg::ElementType::Circle:
      if (!NearlyEqual(size.x, size.y)) {
        return std::nullopt;
      }
      return std::vector<double>{position.x, position.y, user(2) * size.x};
    case svg::ElementType::Ellipse:
      return std::vector<double>{position.x, position.y, user(2) * size.x, user(3) * size.y};
    default: return std::nullopt;
  }
}

std::string GeometryResize::pointsAfter(const Transform2d& newLocalFromOldLocal) const {
  const std::string_view source = pointsText_;
  std::string result;
  std::size_t copied = 0;
  for (std::size_t i = 0; i < pointsNumbers_.size(); ++i) {
    const PointsNumber& number = pointsNumbers_[i];
    const Vector2d& oldPoint = points_[i / 2];
    const Vector2d newPoint = newLocalFromOldLocal.transformPosition(oldPoint);
    const double oldValue = i % 2 == 0 ? oldPoint.x : oldPoint.y;
    const double newValue = i % 2 == 0 ? newPoint.x : newPoint.y;
    const std::string text = NearlyEqual(oldValue, newValue)
                                 ? std::string(source.substr(number.offset, number.length))
                                 : FormatValue(newValue);

    result += source.substr(copied, number.offset - copied);
    // INVARIANT: Two numbers stay apart. Without a separator in the source, a sign or a point
    // started this number, as in "10-5" and ".5.5".
    const bool touchesPrevious = i > 0 && copied == number.offset;
    if (touchesPrevious && !text.starts_with('-') && !text.starts_with('+')) {
      result += ' ';
    }
    result += text;
    copied = number.offset + number.length;
  }
  result += source.substr(copied);
  return result;
}

}  // namespace donner::editor
