#include "donner/svg/renderer/geode/GeodeOutlineTiles.h"

#include <algorithm>
#include <cmath>
#include <span>
#include <utility>

#include "donner/base/FillRule.h"

namespace donner::geode {

namespace {

/// A subpath of an outline.
struct Subpath {
  std::span<const Path::Command> commands;
  Box2d deviceBox;  ///< Box of its points in pixels.
};

/// The overlap of \p a and \p b, or a box without an area.
Box2d Intersect(const Box2d& a, const Box2d& b) {
  const Vector2d topLeft(std::max(a.topLeft.x, b.topLeft.x), std::max(a.topLeft.y, b.topLeft.y));
  return Box2d(topLeft, Vector2d(std::max(topLeft.x, std::min(a.bottomRight.x, b.bottomRight.x)),
                                 std::max(topLeft.y, std::min(a.bottomRight.y, b.bottomRight.y))));
}

std::vector<Subpath> FindSubpaths(const Path& outline, const Transform2d& deviceFromOutline) {
  const std::span<const Path::Command> commands = outline.commands();
  const std::span<const Vector2d> points = outline.points();
  std::vector<Subpath> subpaths;
  std::size_t first = 0;
  while (first < commands.size()) {
    std::size_t end = first + 1;
    while (end < commands.size() && commands[end].verb != Path::Verb::MoveTo) {
      ++end;
    }
    const std::size_t firstPoint = commands[first].pointIndex;
    const std::size_t endPoint = end < commands.size() ? commands[end].pointIndex : points.size();
    Box2d box = Box2d::CreateEmpty(points[firstPoint]);
    for (const Vector2d& point : points.subspan(firstPoint, endPoint - firstPoint)) {
      box.addPoint(point);
    }
    subpaths.push_back({commands.subspan(first, end - first), deviceFromOutline.transformBox(box)});
    first = end;
  }
  return subpaths;
}

void AppendCommands(const Path& outline, std::span<const Path::Command> commands,
                    PathBuilder& builder) {
  const std::span<const Vector2d> points = outline.points();
  for (const Path::Command& command : commands) {
    const std::size_t point = command.pointIndex;
    switch (command.verb) {
      case Path::Verb::MoveTo: builder.moveTo(points[point]); break;
      case Path::Verb::LineTo: builder.lineTo(points[point]); break;
      case Path::Verb::QuadTo: builder.quadTo(points[point], points[point + 1]); break;
      case Path::Verb::CurveTo:
        builder.curveTo(points[point], points[point + 1], points[point + 2]);
        break;
      case Path::Verb::ClosePath: builder.closePath(); break;
    }
  }
}

/// The subpaths of \p outline that can cover a part of \p pixels, with a margin for antialiasing.
Path PartOfOutline(const Path& outline, std::span<const Subpath> subpaths, const Box2d& pixels) {
  const Box2d area = pixels.inflatedBy(1.0);
  PathBuilder builder;
  for (const Subpath& subpath : subpaths) {
    const Box2d& box = subpath.deviceBox;
    if (box.topLeft.x <= area.bottomRight.x && box.bottomRight.x >= area.topLeft.x &&
        box.topLeft.y <= area.bottomRight.y && box.bottomRight.y >= area.topLeft.y) {
      AppendCommands(outline, subpath.commands, builder);
    }
  }
  return builder.build();
}

/// Adds the two halves of \p area, divided across its longer side on a whole pixel.
void PushHalves(const Box2d& area, std::vector<Box2d>& areas) {
  Vector2d firstEnd = area.bottomRight;
  Vector2d secondStart = area.topLeft;
  if (area.width() >= area.height()) {
    firstEnd.x = secondStart.x = std::ceil(0.5 * (area.topLeft.x + area.bottomRight.x));
  } else {
    firstEnd.y = secondStart.y = std::ceil(0.5 * (area.topLeft.y + area.bottomRight.y));
  }
  areas.emplace_back(secondStart, area.bottomRight);
  areas.emplace_back(area.topLeft, firstEnd);
}

}  // namespace

OutlineTiles DivideOutline(const Path& outline, const Transform2d& deviceFromOutline,
                           const Vector2d& targetSize, double tolerance,
                           const GeodePathEncoder::Limits& limits) {
  OutlineTiles result;
  const std::vector<Subpath> subpaths = FindSubpaths(outline, deviceFromOutline);
  const Box2d visible = Intersect(deviceFromOutline.transformBox(outline.bounds()),
                                  Box2d(Vector2d::Zero(), targetSize));
  std::vector<Box2d> areas;
  PushHalves(Box2d(Vector2d(std::floor(visible.topLeft.x), std::floor(visible.topLeft.y)),
                   Vector2d(std::ceil(visible.bottomRight.x), std::ceil(visible.bottomRight.y))),
             areas);
  std::size_t items = 0;
  while (!areas.empty() && result.complete) {
    const Box2d area = areas.back();
    areas.pop_back();
    if (!(area.width() > 0.0 && area.height() > 0.0)) {
      continue;
    }
    Path part = PartOfOutline(outline, subpaths, area);
    ++result.encodes;
    EncodedPath encoded = GeodePathEncoder::encode(part, FillRule::NonZero, tolerance, limits);
    if (encoded.rejected()) {
      result.rejectedPoints += part.points().size();
      result.complete = std::max(area.width(), area.height()) > OutlineTiles::kSmallestTile &&
                        result.rejectedPoints <= OutlineTiles::kMaximumRejectedPoints;
      PushHalves(area, areas);
    } else if (!encoded.empty()) {
      items += encoded.geometryItemCount();
      result.complete = items <= OutlineTiles::kMaximumItems;
      result.tiles.push_back({area, std::move(part), std::move(encoded)});
    }
  }
  if (!result.complete) {
    result.tiles.clear();
  }
  return result;
}

}  // namespace donner::geode
