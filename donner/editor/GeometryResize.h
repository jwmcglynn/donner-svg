#pragma once
/// @file

#include <array>
#include <cstddef>
#include <optional>
#include <ostream>
#include <string>
#include <vector>

#include "donner/base/Length.h"
#include "donner/base/Transform.h"
#include "donner/base/Vector2.h"
#include "donner/svg/ElementType.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"

namespace donner::editor {

/// An attribute of a shape and its text, or \c std::nullopt for an attribute that is absent.
struct GeometryAttribute {
  std::string name;                  ///< Attribute name.
  std::optional<std::string> value;  ///< Attribute text.

  /// Equality operator.
  bool operator==(const GeometryAttribute&) const = default;
};

/// Print a \ref GeometryAttribute for test diagnostics.
std::ostream& operator<<(std::ostream& os, const GeometryAttribute& attribute);

/**
 * Resizes a shape by its own geometry, such as `width` or `points`, so that its stroke keeps its
 * width. The `transform` of the shape is not changed.
 *
 * It reads the shape once, at the start of a resize. Each step of the resize is then computed from
 * that start, without access to the document, and gives the text of each attribute.
 *
 * Supported are `<rect>`, `<circle>`, `<ellipse>`, `<line>`, `<polyline>` and `<polygon>`.
 */
class GeometryResize {
public:
  /**
   * Read the geometry of \p element.
   *
   * @param document Document that contains \p element.
   * @param element Element to resize.
   * @return The start of the resize, or \c std::nullopt if \p element has to be resized by its
   *   `transform`. That is the case for other kinds of elements, for a shape that is not drawn, and
   *   if something would not follow the new geometry: an animation of the geometry or of the
   *   transform, a reference to the shape, a pattern, a gradient, clip path, mask or filter in user
   *   space, a filter with a template, a transform origin in a box of the shape, a `calc()`, or a
   *   style rule with `!important`.
   */
  [[nodiscard]] static std::optional<GeometryResize> Begin(const svg::SVGDocument& document,
                                                           const svg::SVGElement& element);

  /// The attributes at the start. \ref attributesAfter returns the same names in the same order.
  [[nodiscard]] const std::vector<GeometryAttribute>& startAttributes() const {
    return startAttributes_;
  }

  /**
   * The attributes of the shape after \p newLocalFromOldLocal. A value that does not change keeps
   * the text that it has at the start.
   *
   * @param newLocalFromOldLocal Invertible mapping from the coordinates of the shape at the start
   *   to the new ones, both in the coordinate system inside its `transform`.
   * @return The attributes, or \c std::nullopt if this shape cannot take the mapping, such as a
   *   circle that is stretched.
   */
  [[nodiscard]] std::optional<std::vector<GeometryAttribute>> attributesAfter(
      const Transform2d& newLocalFromOldLocal) const;

private:
  /// A length of the shape, such as `x`.
  struct GeometryLength {
    std::string name;                          ///< Attribute and property name.
    std::optional<std::string> text;           ///< Text of the attribute.
    bool fromStyle = false;                    ///< Whether a style declaration sets it.
    bool automatic = false;                    ///< Whether an ellipse radius follows the other one.
    double user = 0.0;                         ///< Value in user units.
    double userPerUnit = 1.0;                  ///< Size of one \ref unit in user units.
    Lengthd::Unit unit = Lengthd::Unit::None;  ///< Unit to keep.

    /// Take value and unit from \p length, which is drawn as \p drawnValue user units. Returns
    /// false if the unit has no usable size.
    bool setValue(const Lengthd& length, double drawnValue);
  };

  /// A number in the text of `points`.
  struct PointsNumber {
    std::size_t offset = 0;  ///< Start in the text.
    std::size_t length = 0;  ///< Number of characters.
  };

  GeometryResize() = default;

  bool readLengths(const svg::SVGElement& element);
  bool readPoints(const svg::SVGElement& element);
  static std::optional<GeometryLength> ReadLength(const svg::SVGElement& element, const char* name,
                                                  double drawnValue);
  void collectStartAttributes();

  [[nodiscard]] std::optional<std::vector<double>> lengthsAfter(
      const Transform2d& newLocalFromOldLocal) const;
  [[nodiscard]] std::string pointsAfter(const Transform2d& newLocalFromOldLocal) const;
  /// The `style` text with \p declarations in it.
  [[nodiscard]] std::optional<std::string> styleWith(const std::string& declarations) const;
  [[nodiscard]] bool keepsAutomatic(std::size_t index, const std::vector<double>& values) const;

  svg::ElementType type_ = svg::ElementType::Unknown;
  /// Whether a gradient, clip path or mask on the bounding box follows only a positive scale.
  bool needsPositiveScale_ = false;
  std::vector<GeometryLength> lengths_;
  std::string pointsText_;
  std::vector<PointsNumber> pointsNumbers_;
  std::vector<Vector2d> points_;
  std::optional<std::string> styleText_;
  std::vector<GeometryAttribute> startAttributes_;
};

}  // namespace donner::editor
