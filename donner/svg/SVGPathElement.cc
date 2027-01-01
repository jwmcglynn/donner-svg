#include "donner/svg/SVGPathElement.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>

#include "donner/base/FormatNumber.h"
#include "donner/svg/NumericSetterGuards.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/components/RenderingBehaviorComponent.h"
#include "donner/svg/components/shape/PathComponent.h"
#include "donner/svg/parser/PathParser.h"

namespace donner::svg {

SVGPathElement SVGPathElement::CreateOn(EntityHandle handle) {
  CreateEntityOn(handle, Tag, Type);
  handle.emplace<components::RenderingBehaviorComponent>(
      components::RenderingBehavior::NoTraverseChildren);
  handle.emplace<components::PathComponent>();
  return SVGPathElement(handle);
}

RcString SVGPathElement::d() const {
  if (const auto* path = handle_.try_get<components::PathComponent>()) {
    if (auto maybeD = path->d.get()) {
      return maybeD.value();
    }
  }

  return "";
}

void SVGPathElement::setD(RcString d) {
  auto mutation = mutationScope([this]() { invalidate(); });
  handle_.get_or_emplace<components::PathComponent>(mutation.access()).splineOverride.reset();
  (void)setAttribute("d", d);
}

void SVGPathElement::setSpline(const Path& spline) {
  if (spline.commands().size() > parser::PathParser::kMaximumCommands ||
      spline.points().size() > parser::PathParser::kMaximumPoints ||
      !details::AllFinitePoints(spline.points())) {
    return;
  }
  auto mutation = mutationScope([this]() { invalidate(); });
  handle_.get_or_emplace<components::PathComponent>(mutation.access()).splineOverride.reset();
  (void)setAttribute("d", spline.toSVGPathData());
}

namespace {

std::vector<SVGPathSegment> BuildNormalizedPathData(const Path& spline) {
  std::vector<SVGPathSegment> segments;
  segments.reserve(spline.commands().size());
  const std::span<const Vector2d> points = spline.points();
  Vector2d current = Vector2d::Zero();
  Vector2d subpathStart = Vector2d::Zero();
  for (const Path::Command& cmd : spline.commands()) {
    switch (cmd.verb) {
      case Path::Verb::MoveTo: {
        current = points[cmd.pointIndex];
        subpathStart = current;
        if (!cmd.isInternal) {
          segments.push_back({'M', {current.x, current.y}});
        }
        break;
      }
      case Path::Verb::LineTo: {
        current = points[cmd.pointIndex];
        segments.push_back({'L', {current.x, current.y}});
        break;
      }
      case Path::Verb::QuadTo: {
        const Vector2d control = points[cmd.pointIndex];
        const Vector2d end = points[cmd.pointIndex + 1];
        // INVARIANT: Scale the points before adding them. The difference of two finite points can
        // be infinite.
        const Vector2d c1 = current * (1.0 / 3.0) + control * (2.0 / 3.0);
        const Vector2d c2 = end * (1.0 / 3.0) + control * (2.0 / 3.0);
        segments.push_back({'C', {c1.x, c1.y, c2.x, c2.y, end.x, end.y}});
        current = end;
        break;
      }
      case Path::Verb::CurveTo: {
        const Vector2d c1 = points[cmd.pointIndex];
        const Vector2d c2 = points[cmd.pointIndex + 1];
        const Vector2d end = points[cmd.pointIndex + 2];
        segments.push_back({'C', {c1.x, c1.y, c2.x, c2.y, end.x, end.y}});
        current = end;
        break;
      }
      case Path::Verb::ClosePath: {
        segments.push_back({'Z', {}});
        for (std::uint16_t i = 0; i < cmd.repeatedCloses; ++i) {
          segments.push_back({'Z', {}});
        }
        current = subpathStart;
        break;
      }
    }
  }
  return segments;
}

}  // namespace

std::vector<SVGPathSegment> SVGPathElement::getPathData(SVGPathDataOptions options) const {
  // INVARIANT: Read the attribute, not computedSpline(), which has the value that styles and
  // animations give. setD() and setPathData() of scripts write the attribute.
  const RcString data = getAttribute("d").value_or(RcString());
  if (options.normalize) {
    const ParseResult<Path> path = parser::PathParser::Parse(data);
    return path.hasResult() ? BuildNormalizedPathData(path.result())
                            : std::vector<SVGPathSegment>{};
  }
  const ParseResult<parser::PathParser::CommandList> parsed =
      parser::PathParser::ParseCommands(data);
  if (!parsed.hasResult()) {
    return {};
  }
  const parser::PathParser::CommandList& list = parsed.result();
  std::vector<SVGPathSegment> segments;
  segments.reserve(list.commands.size());
  for (const parser::PathParser::Command& cmd : list.commands) {
    const auto begin = list.parameters.begin() + static_cast<std::ptrdiff_t>(cmd.parameterOffset);
    segments.push_back({cmd.letter, {begin, begin + cmd.parameterCount}});
  }
  return segments;
}

Expected<std::optional<std::size_t>, DomError> SVGPathElement::getPathSegmentAtLength(
    double distance) const {
  if (!std::isfinite(distance)) {
    return Unexpected(DomError{DomErrorType::TypeError, "Distance is not finite"});
  }
  const std::optional<Path> spline = computedSpline();
  if (!spline || spline->empty()) {
    return std::optional<std::size_t>();
  }
  const std::optional<std::size_t> index = spline->commandIndexAtArcLength(distance);
  if (!index) {
    return Unexpected(DomError{DomErrorType::InvalidStateError, "Path cannot be measured"});
  }
  return index;
}

}  // namespace donner::svg
