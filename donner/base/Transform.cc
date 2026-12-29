#include "donner/base/Transform.h"

#include <cmath>

#include "donner/base/FormatNumber.h"

namespace donner {

RcString toSVGTransformString(const Transform2d& transform) {
  if (transform.isIdentity()) {
    return RcString("");
  }

  const double a = transform.data[0];
  const double b = transform.data[1];
  const double c = transform.data[2];
  const double d = transform.data[3];
  const double e = transform.data[4];
  const double f = transform.data[5];

  if (NearEquals(a, 1.0) && NearZero(b) && NearZero(c) && NearEquals(d, 1.0)) {
    if (NearZero(f)) {
      return RcString::fromFormat("translate({})", detail::FormatNumberForSVG(e));
    }
    return RcString::fromFormat("translate({}, {})", detail::FormatNumberForSVG(e),
                                detail::FormatNumberForSVG(f));
  }

  // INVARIANT: Test for a rotation before a scale. rotate(180) is [-1, 0, 0, -1, 0, 0], which would
  // otherwise be written as scale(-1). The test of a * a + b * b keeps out a rotation with a scale,
  // which would lose its scale.
  if (NearZero(e) && NearZero(f) && NearEquals(a, d) && NearEquals(b, -c) &&
      NearEquals(a * a + b * b, 1.0)) {
    const double angleDegrees = std::atan2(b, a) * MathConstants<double>::kRadToDeg;
    return RcString::fromFormat("rotate({})", detail::FormatNumberForSVG(angleDegrees));
  }

  if (NearZero(b) && NearZero(c) && NearZero(e) && NearZero(f)) {
    if (NearEquals(a, d)) {
      return RcString::fromFormat("scale({})", detail::FormatNumberForSVG(a));
    }
    return RcString::fromFormat("scale({}, {})", detail::FormatNumberForSVG(a),
                                detail::FormatNumberForSVG(d));
  }

  return RcString::fromFormat("matrix({}, {}, {}, {}, {}, {})", detail::FormatNumberForSVG(a),
                              detail::FormatNumberForSVG(b), detail::FormatNumberForSVG(c),
                              detail::FormatNumberForSVG(d), detail::FormatNumberForSVG(e),
                              detail::FormatNumberForSVG(f));
}

}  // namespace donner
