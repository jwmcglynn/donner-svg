#include "donner/engine/physics2d/PhysicsDebugSvg.h"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <sstream>
#include <string>
#include <vector>

#include "donner/base/Length.h"
#include "donner/base/Path.h"
#include "donner/svg/SVGCircleElement.h"
#include "donner/svg/SVGGElement.h"
#include "donner/svg/SVGLineElement.h"
#include "donner/svg/SVGPathElement.h"
#include "donner/svg/SVGPolygonElement.h"
#include "donner/svg/SVGPolylineElement.h"
#include "donner/svg/SVGSVGElement.h"

namespace donner::engine {

namespace {

Vector2d MapPoint(Vector2d worldPt, bool flipY) {
  return flipY ? Vector2d(worldPt.x, -worldPt.y) : worldPt;
}

std::string FormatDecimal(double value) {
  std::ostringstream oss;
  oss << std::setprecision(6) << value;
  return oss.str();
}

struct StyleSpec {
  const char* stroke;
  const char* fill;
  const char* fillOpacity;
  bool dashed;
};

StyleSpec StyleForRecord(const DebugShapeRecord& rec) {
  if (rec.isSensor) {
    return StyleSpec{"#ad1457", "#ad1457", "0.12", true};
  }
  if (rec.kind == ShapeKind::Chain) {
    return StyleSpec{"#00695c", "none", "0", false};
  }
  if (!rec.enabled) {
    return StyleSpec{"#9e9e9e", "#9e9e9e", "0.08", true};
  }
  switch (rec.bodyType) {
    case BodyType::Static: return StyleSpec{"#2e7d32", "#2e7d32", "0.20", false};
    case BodyType::Kinematic: return StyleSpec{"#1565c0", "#1565c0", "0.25", false};
    case BodyType::Dynamic:
      return rec.awake ? StyleSpec{"#ef6c00", "#ef6c00", "0.25", false}
                       : StyleSpec{"#616161", "#616161", "0.15", false};
  }
  return StyleSpec{"#424242", "#424242", "0.20", false};
}

void ApplyStyle(svg::SVGElement& elem, const StyleSpec& style, double strokeWidth) {
  (void)elem.setAttribute("stroke", style.stroke);
  (void)elem.setAttribute("fill", style.fill);
  (void)elem.setAttribute("fill-opacity", style.fillOpacity);
  (void)elem.setAttribute("stroke-width", FormatDecimal(strokeWidth));
  (void)elem.setAttribute("stroke-linejoin", "round");
  (void)elem.setAttribute("stroke-linecap", "round");
  if (style.dashed) {
    const std::string dash =
        FormatDecimal(strokeWidth * 3.0) + " " + FormatDecimal(strokeWidth * 2.0);
    (void)elem.setAttribute("stroke-dasharray", dash);
  }
}

Path BuildCapsulePath(Vector2d c1, Vector2d c2, double radius) {
  PathBuilder builder;
  const Vector2d axis = c2 - c1;
  const double len = axis.length();
  if (len <= 1e-6) {
    builder.moveTo(Vector2d(c1.x + radius, c1.y));
    builder.arcTo(Vector2d(radius, radius), 0.0, false, true, Vector2d(c1.x - radius, c1.y));
    builder.arcTo(Vector2d(radius, radius), 0.0, false, true, Vector2d(c1.x + radius, c1.y));
    builder.closePath();
    return builder.build();
  }

  const Vector2d dir = axis / len;
  const Vector2d perp(-dir.y * radius, dir.x * radius);
  const Vector2d p1Left = c1 + perp;
  const Vector2d p2Left = c2 + perp;
  const Vector2d p2Right = c2 - perp;
  const Vector2d p1Right = c1 - perp;

  builder.moveTo(p1Left);
  builder.lineTo(p2Left);
  builder.arcTo(Vector2d(radius, radius), 0.0, false, false, p2Right);
  builder.lineTo(p1Right);
  builder.arcTo(Vector2d(radius, radius), 0.0, false, false, p1Left);
  builder.closePath();
  return builder.build();
}

void ExpandBounds(std::optional<Box2d>& bounds, Vector2d pt) {
  if (!bounds.has_value()) {
    bounds = Box2d::CreateEmpty(pt);
  } else {
    bounds->addPoint(pt);
  }
}

void ExpandBoundsCircle(std::optional<Box2d>& bounds, Vector2d center, double radius) {
  ExpandBounds(bounds, Vector2d(center.x - radius, center.y - radius));
  ExpandBounds(bounds, Vector2d(center.x + radius, center.y + radius));
}

}  // namespace

svg::SVGDocument BuildDebugSvgDocument(const PhysicsWorld2D& world, const DebugSvgOptions& options,
                                       std::span<const CapsuleShape> extraCapsules) {
  svg::SVGDocument document;
  svg::SVGSVGElement root = document.svgElement();
  const double widthPx =
      (std::isfinite(options.widthPx) && options.widthPx > 0.0) ? options.widthPx : 800.0;
  const double heightPx =
      (std::isfinite(options.heightPx) && options.heightPx > 0.0) ? options.heightPx : 600.0;
  root.setWidth(Lengthd(widthPx, Lengthd::Unit::Px));
  root.setHeight(Lengthd(heightPx, Lengthd::Unit::Px));

  const std::vector<DebugShapeRecord> records = world.collectDebugShapes();

  std::optional<Box2d> fittedBounds;
  for (const DebugShapeRecord& rec : records) {
    switch (rec.kind) {
      case ShapeKind::Circle:
        ExpandBoundsCircle(fittedBounds, MapPoint(rec.center1, options.flipY), rec.radius);
        break;
      case ShapeKind::Capsule:
        ExpandBoundsCircle(fittedBounds, MapPoint(rec.center1, options.flipY), rec.radius);
        ExpandBoundsCircle(fittedBounds, MapPoint(rec.center2, options.flipY), rec.radius);
        break;
      case ShapeKind::Box:
      case ShapeKind::Polygon:
      case ShapeKind::Chain:
        for (const Vector2d& pt : rec.points) {
          ExpandBounds(fittedBounds, MapPoint(pt, options.flipY));
        }
        break;
    }
  }
  for (const CapsuleShape& cap : extraCapsules) {
    ExpandBoundsCircle(fittedBounds, MapPoint(cap.center1, options.flipY), cap.radius);
    ExpandBoundsCircle(fittedBounds, MapPoint(cap.center2, options.flipY), cap.radius);
  }

  Box2d viewBox =
      options.viewBox.value_or(fittedBounds.value_or(Box2d::FromXYWH(-5.0, -5.0, 10.0, 10.0)));
  if (!options.viewBox.has_value()) {
    const double pad =
        (std::isfinite(options.padding) && options.padding >= 0.0) ? options.padding : 1.0;
    viewBox.topLeft -= Vector2d(pad, pad);
    viewBox.bottomRight += Vector2d(pad, pad);
    if (viewBox.width() < 1e-3) {
      viewBox.topLeft.x -= 1.0;
      viewBox.bottomRight.x += 1.0;
    }
    if (viewBox.height() < 1e-3) {
      viewBox.topLeft.y -= 1.0;
      viewBox.bottomRight.y += 1.0;
    }
  }
  root.setViewBox(viewBox);

  const double maxExtent = std::max(viewBox.width(), viewBox.height());
  const double strokeWidth = (std::isfinite(options.strokeWidth) && options.strokeWidth > 0.0)
                                 ? options.strokeWidth
                                 : std::max(1e-3, maxExtent * 0.004);

  svg::SVGGElement shapesGroup = svg::SVGGElement::Create(document);
  (void)shapesGroup.setAttribute("id", "physics-shapes");
  (void)root.appendChild(shapesGroup);

  for (const DebugShapeRecord& rec : records) {
    const StyleSpec style = StyleForRecord(rec);
    const std::string bodyIdAttr = std::to_string(rec.body.value);

    switch (rec.kind) {
      case ShapeKind::Circle: {
        const Vector2d center = MapPoint(rec.center1, options.flipY);
        svg::SVGCircleElement elem = svg::SVGCircleElement::Create(document);
        elem.setCx(Lengthd(center.x, Lengthd::Unit::None));
        elem.setCy(Lengthd(center.y, Lengthd::Unit::None));
        elem.setR(Lengthd(rec.radius, Lengthd::Unit::None));
        ApplyStyle(elem, style, strokeWidth);
        (void)elem.setAttribute("data-body-id", bodyIdAttr);
        (void)elem.setAttribute("data-shape-kind", "circle");
        (void)shapesGroup.appendChild(elem);

        if (options.drawCircleOrientation) {
          const Vector2d edgeWorld(rec.center1.x + std::cos(rec.bodyAngle) * rec.radius,
                                   rec.center1.y + std::sin(rec.bodyAngle) * rec.radius);
          const Vector2d edge = MapPoint(edgeWorld, options.flipY);
          svg::SVGLineElement spoke = svg::SVGLineElement::Create(document);
          spoke.setX1(Lengthd(center.x, Lengthd::Unit::None));
          spoke.setY1(Lengthd(center.y, Lengthd::Unit::None));
          spoke.setX2(Lengthd(edge.x, Lengthd::Unit::None));
          spoke.setY2(Lengthd(edge.y, Lengthd::Unit::None));
          (void)spoke.setAttribute("stroke", style.stroke);
          (void)spoke.setAttribute("stroke-width", FormatDecimal(strokeWidth));
          (void)shapesGroup.appendChild(spoke);
        }
        break;
      }

      case ShapeKind::Box:
      case ShapeKind::Polygon: {
        std::vector<Vector2d> pts;
        pts.reserve(rec.points.size());
        for (const Vector2d& pt : rec.points) {
          pts.push_back(MapPoint(pt, options.flipY));
        }
        svg::SVGPolygonElement elem = svg::SVGPolygonElement::Create(document);
        elem.setPoints(std::move(pts));
        ApplyStyle(elem, style, strokeWidth);
        (void)elem.setAttribute("data-body-id", bodyIdAttr);
        (void)elem.setAttribute("data-shape-kind", rec.kind == ShapeKind::Box ? "box" : "polygon");
        (void)shapesGroup.appendChild(elem);
        break;
      }

      case ShapeKind::Capsule: {
        const Vector2d c1 = MapPoint(rec.center1, options.flipY);
        const Vector2d c2 = MapPoint(rec.center2, options.flipY);
        svg::SVGPathElement elem = svg::SVGPathElement::Create(document);
        elem.setSpline(BuildCapsulePath(c1, c2, rec.radius));
        ApplyStyle(elem, style, strokeWidth);
        (void)elem.setAttribute("data-body-id", bodyIdAttr);
        (void)elem.setAttribute("data-shape-kind", "capsule");
        (void)shapesGroup.appendChild(elem);
        break;
      }

      case ShapeKind::Chain: {
        std::vector<Vector2d> pts;
        pts.reserve(rec.points.size());
        for (const Vector2d& pt : rec.points) {
          pts.push_back(MapPoint(pt, options.flipY));
        }
        if (rec.isLoop) {
          svg::SVGPolygonElement elem = svg::SVGPolygonElement::Create(document);
          elem.setPoints(std::move(pts));
          ApplyStyle(elem, style, strokeWidth);
          (void)elem.setAttribute("data-body-id", bodyIdAttr);
          (void)elem.setAttribute("data-shape-kind", "chain-loop");
          (void)shapesGroup.appendChild(elem);
        } else {
          svg::SVGPolylineElement elem = svg::SVGPolylineElement::Create(document);
          elem.setPoints(std::move(pts));
          ApplyStyle(elem, style, strokeWidth);
          (void)elem.setAttribute("data-body-id", bodyIdAttr);
          (void)elem.setAttribute("data-shape-kind", "chain");
          (void)shapesGroup.appendChild(elem);
        }
        break;
      }
    }
  }

  if (!extraCapsules.empty()) {
    svg::SVGGElement overlayGroup = svg::SVGGElement::Create(document);
    (void)overlayGroup.setAttribute("id", "physics-overlays");
    (void)root.appendChild(overlayGroup);

    const StyleSpec overlayStyle{"#6a1b9a", "#6a1b9a", "0.22", false};
    for (const CapsuleShape& cap : extraCapsules) {
      svg::SVGPathElement elem = svg::SVGPathElement::Create(document);
      elem.setSpline(BuildCapsulePath(MapPoint(cap.center1, options.flipY),
                                      MapPoint(cap.center2, options.flipY), cap.radius));
      ApplyStyle(elem, overlayStyle, strokeWidth);
      (void)elem.setAttribute("data-shape-kind", "character-capsule");
      (void)overlayGroup.appendChild(elem);
    }
  }

  if (options.drawVelocities) {
    svg::SVGGElement velGroup = svg::SVGGElement::Create(document);
    (void)velGroup.setAttribute("id", "physics-velocities");
    (void)root.appendChild(velGroup);

    std::vector<BodyId> drawnBodies;
    for (const DebugShapeRecord& rec : records) {
      if (rec.linearVelocity.lengthSquared() <= 1e-6) {
        continue;
      }
      if (std::find(drawnBodies.begin(), drawnBodies.end(), rec.body) != drawnBodies.end()) {
        continue;
      }
      drawnBodies.push_back(rec.body);
      const Vector2d start = MapPoint(rec.bodyPosition, options.flipY);
      const Vector2d end =
          MapPoint(rec.bodyPosition + rec.linearVelocity * options.velocityScale, options.flipY);
      svg::SVGLineElement arrow = svg::SVGLineElement::Create(document);
      arrow.setX1(Lengthd(start.x, Lengthd::Unit::None));
      arrow.setY1(Lengthd(start.y, Lengthd::Unit::None));
      arrow.setX2(Lengthd(end.x, Lengthd::Unit::None));
      arrow.setY2(Lengthd(end.y, Lengthd::Unit::None));
      (void)arrow.setAttribute("stroke", "#d50000");
      (void)arrow.setAttribute("stroke-width", FormatDecimal(strokeWidth));
      (void)velGroup.appendChild(arrow);
    }
  }

  return document;
}

}  // namespace donner::engine
