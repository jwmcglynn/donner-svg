#include "donner/editor/ai_import/AiToSvgConverter.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "donner/base/FormatNumber.h"
#include "donner/base/Transform.h"
#include "donner/base/Utils.h"
#include "donner/base/Vector2.h"
#include "donner/base/xml/XMLDocument.h"
#include "donner/base/xml/XMLNode.h"
#include "donner/base/xml/XMLParser.h"
#include "donner/base/xml/XMLWriter.h"
#include "donner/editor/ai_import/AiColor.h"
#include "donner/editor/ai_import/AiImageEncode.h"
#include "donner/editor/ai_import/AiTextAndLayers.h"
#include "donner/editor/ai_import/PdfDocument.h"

namespace donner::editor::ai_import {
namespace {

using xml::XMLDocument;
using xml::XMLNode;

constexpr double kNearZero = 1e-9;
constexpr std::size_t kMaxPendingOperands = 256u;

bool IsOneOf(std::string_view value, std::initializer_list<std::string_view> candidates) {
  for (std::string_view item : candidates) {
    if (value == item) {
      return true;
    }
  }
  return false;
}

std::string FormatDouble(double value) {
  if (!std::isfinite(value) || std::abs(value) < kNearZero) {
    return "0";
  }
  return detail::FormatNumberForSVG(value);
}

void AppendNumber(std::string* out, double value) {
  out->append(FormatDouble(value));
}

bool IsFiniteTransform(const Transform2d& t) {
  for (double entry : t.data) {
    if (!std::isfinite(entry)) {
      return false;
    }
  }
  return true;
}

bool IsAxisAlignedUniformScale(const Transform2d& t, double* scaleOut) {
  if (std::abs(t.data[1]) > kNearZero || std::abs(t.data[2]) > kNearZero) {
    return false;
  }
  const double sx = std::abs(t.data[0]);
  const double sy = std::abs(t.data[3]);
  if (sx < kNearZero || std::abs(sx - sy) > 1e-6 * std::max(1.0, sx)) {
    return false;
  }
  *scaleOut = sx;
  return true;
}

Transform2d MakeTransform(double a, double b, double c, double d, double e, double f) {
  Transform2d t;
  t.data[0] = a;
  t.data[1] = b;
  t.data[2] = c;
  t.data[3] = d;
  t.data[4] = e;
  t.data[5] = f;
  return t;
}

Transform2d BuildInitialSvgFromUser(const PdfRect& box, int rotateDegrees, double* widthOut,
                                    double* heightOut) {
  const double w = box.width();
  const double h = box.height();
  const Transform2d boxOriginFromUser = Transform2d::Translate(-box.llx, -box.lly);
  Transform2d svgFromBoxOrigin;
  switch (rotateDegrees) {
    case 90:
      *widthOut = h;
      *heightOut = w;
      svgFromBoxOrigin = MakeTransform(0.0, 1.0, 1.0, 0.0, 0.0, 0.0);
      break;
    case 180:
      *widthOut = w;
      *heightOut = h;
      svgFromBoxOrigin = MakeTransform(-1.0, 0.0, 0.0, 1.0, w, 0.0);
      break;
    case 270:
      *widthOut = h;
      *heightOut = w;
      svgFromBoxOrigin = MakeTransform(0.0, -1.0, -1.0, 0.0, h, w);
      break;
    default:
      *widthOut = w;
      *heightOut = h;
      svgFromBoxOrigin = MakeTransform(1.0, 0.0, 0.0, -1.0, 0.0, h);
      break;
  }
  return boxOriginFromUser * svgFromBoxOrigin;
}

std::string_view MapPdfBlendModeToCss(std::string_view pdfMode) {
  static constexpr std::array<std::pair<std::string_view, std::string_view>, 15> kModes = {{
      {"Multiply", "multiply"},
      {"Screen", "screen"},
      {"Overlay", "overlay"},
      {"Darken", "darken"},
      {"Lighten", "lighten"},
      {"ColorDodge", "color-dodge"},
      {"ColorBurn", "color-burn"},
      {"HardLight", "hard-light"},
      {"SoftLight", "soft-light"},
      {"Difference", "difference"},
      {"Exclusion", "exclusion"},
      {"Hue", "hue"},
      {"Saturation", "saturation"},
      {"Color", "color"},
      {"Luminosity", "luminosity"},
  }};
  for (const auto& [pdf, css] : kModes) {
    if (pdf == pdfMode) {
      return css;
    }
  }
  return "";
}

struct PathCmd {
  enum class Kind : std::uint8_t { MoveTo, LineTo, CubicTo, Close };
  Kind kind = Kind::MoveTo;
  Vector2d p1;
  Vector2d p2;
  Vector2d p3;
};

enum class ClipRule : std::uint8_t { None, NonZero, EvenOdd };

constexpr std::size_t kMaxCachedShadings = 16'384u;
constexpr std::size_t kMaxCachedImages = 16'384u;

struct CachedShading {
  bool skip = false;
  bool isAxial = false;
  std::vector<double> effectiveCoords;
  bool extendStart = false;
  bool extendEnd = false;
  std::optional<std::string> bboxPath;
  std::vector<std::pair<std::string, std::string>> stops;
};

struct GraphicsState {
  Transform2d svgFromUser;
  AiColorSpace fillColorSpace{.kind = AiColorSpaceKind::DeviceGray, .componentCount = 1u};
  AiColorSpace strokeColorSpace{.kind = AiColorSpaceKind::DeviceGray, .componentCount = 1u};
  RgbColor fillColor{0.0, 0.0, 0.0};
  RgbColor strokeColor{0.0, 0.0, 0.0};
  double fillOpacity = 1.0;
  double strokeOpacity = 1.0;
  std::string blendMode;
  double lineWidth = 1.0;
  int lineCap = 0;   //!< 0=butt, 1=round, 2=square.
  int lineJoin = 0;  //!< 0=miter, 1=round, 2=bevel.
  double miterLimit = 10.0;
  std::vector<double> dashArray;
  double dashPhase = 0.0;
  std::shared_ptr<const PdfFontInfo> activeFont;
  double fontSize = 12.0;
  double textLeading = 0.0;
  int textRenderMode = 0;  //!< 0=fill, 1=stroke, 2=fill+stroke, 3=invisible.
};

struct ArrayElem {
  bool isString = false;
  double num = 0.0;
  std::string text;
};

struct Operand {
  enum class Kind : std::uint8_t { Number, Name, String, Array, Dict };
  Kind kind = Kind::Number;
  double num = 0.0;
  std::string text;
  std::vector<double> numArray;
  std::vector<ArrayElem> mixedArray;
};

struct StreamCursorState {
  std::vector<GraphicsState> stateStack;
  GraphicsState state;
  std::vector<PathCmd> path;
  bool hasPathCtm = false;
  bool pathHasUniformCtm = true;
  Transform2d pathCtm;
  Vector2d currentPoint{0.0, 0.0};
  Vector2d subpathStart{0.0, 0.0};
  bool hasCurrentPoint = false;
  ClipRule pendingClipRule = ClipRule::None;
  Transform2d textMatrix;
  Transform2d textLineMatrix;
  std::vector<Operand> operands;
  std::vector<bool> markedContentOpenedLayer;
  std::size_t entryLayers = 1u;
  std::size_t entryClips = 0u;
};

bool TransformsEqual(const Transform2d& a, const Transform2d& b) {
  for (std::size_t i = 0u; i < 6u; ++i) {
    if (std::abs(a.data[i] - b.data[i]) > kNearZero) {
      return false;
    }
  }
  return true;
}

void FreezePathToSvgRoot(StreamCursorState* cursor) {
  for (PathCmd& cmd : cursor->path) {
    cmd.p1 = cursor->pathCtm.transformPosition(cmd.p1);
    if (cmd.kind == PathCmd::Kind::CubicTo) {
      cmd.p2 = cursor->pathCtm.transformPosition(cmd.p2);
      cmd.p3 = cursor->pathCtm.transformPosition(cmd.p3);
    }
  }
  cursor->currentPoint = cursor->pathCtm.transformPosition(cursor->currentPoint);
  cursor->subpathStart = cursor->pathCtm.transformPosition(cursor->subpathStart);
  cursor->pathHasUniformCtm = false;
}

Vector2d ToPathSpace(Vector2d userPt, StreamCursorState* cursor) {
  if (!cursor->hasPathCtm) {
    cursor->hasPathCtm = true;
    cursor->pathHasUniformCtm = true;
    cursor->pathCtm = cursor->state.svgFromUser;
  } else if (cursor->pathHasUniformCtm &&
             !TransformsEqual(cursor->pathCtm, cursor->state.svgFromUser)) {
    FreezePathToSvgRoot(cursor);
  }
  return cursor->pathHasUniformCtm ? userPt : cursor->state.svgFromUser.transformPosition(userPt);
}

bool AllNumbers(const std::vector<Operand>& operands, std::size_t start, std::size_t count) {
  if (start > operands.size() || count > operands.size() - start) {
    return false;
  }
  for (std::size_t i = 0u; i < count; ++i) {
    if (operands[start + i].kind != Operand::Kind::Number ||
        !std::isfinite(operands[start + i].num)) {
      return false;
    }
  }
  return true;
}

bool PopCoords(const std::vector<Operand>& operands, double* x, double* y) {
  if (operands.size() < 2u) {
    return false;
  }
  const std::size_t b = operands.size() - 2u;
  if (!AllNumbers(operands, b, 2u)) {
    return false;
  }
  *x = operands[b].num;
  *y = operands[b + 1u].num;
  return true;
}

std::string BuildPathData(const std::vector<PathCmd>& path, const Transform2d& svgFromUser,
                          bool foldTransform) {
  std::string d;
  d.reserve(path.size() * 20u);
  auto emitPt = [&](const Vector2d& p) {
    const Vector2d out = foldTransform ? svgFromUser.transformPosition(p) : p;
    AppendNumber(&d, out.x);
    d.push_back(' ');
    AppendNumber(&d, out.y);
  };
  for (std::size_t i = 0u; i < path.size(); ++i) {
    if (i > 0u) {
      d.push_back(' ');
    }
    const PathCmd& cmd = path[i];
    if (cmd.kind == PathCmd::Kind::MoveTo) {
      d.push_back('M');
      emitPt(cmd.p1);
    } else if (cmd.kind == PathCmd::Kind::LineTo) {
      d.push_back('L');
      emitPt(cmd.p1);
    } else if (cmd.kind == PathCmd::Kind::CubicTo) {
      d.push_back('C');
      emitPt(cmd.p1);
      d.push_back(' ');
      emitPt(cmd.p2);
      d.push_back(' ');
      emitPt(cmd.p3);
    } else {
      d.push_back('Z');
    }
  }
  return d;
}

struct SvgOutputBudget {
  std::size_t usedBytes = 128u;  //!< Lower-bound budget including root `<svg>` header.
  std::size_t maxBytes = 0u;
  std::size_t usedAttrs = 4u;  //!< Root `<svg>` emits xmlns, viewBox, width, and height.
  std::size_t maxAttrs =
      static_cast<std::size_t>(xml::XMLParser::Options::kDefaultMaximumTotalAttributes);
};

std::vector<double> NormalizeShadingCoords(bool isAxial, const std::vector<double>& coords,
                                           bool* reverseOut) {
  *reverseOut = false;
  if (!isAxial && coords[5] <= kNearZero && coords[2] > kNearZero) {
    *reverseOut = true;
    return {coords[3], coords[4], std::max(0.0, coords[5]), coords[0], coords[1], coords[2]};
  }
  return coords;
}

Expected<std::vector<PdfFunction>, AiImportError> ParseShadingFunctions(
    const PdfDocument& doc, const PdfValue& fnVal, std::size_t colorComps,
    std::size_t* remainingValues) {
  auto resolved = doc.resolve(fnVal);
  if (!resolved) {
    return Unexpected(resolved.error());
  }
  if (const PdfArray* arr = resolved->asArray()) {
    if (arr->items.empty() || arr->items.size() != colorComps) {
      return Unexpected(AiImportError{AiImportErrorCode::MalformedPdf,
                                      "Shading /Function array length mismatch", 0u});
    }
    std::vector<PdfFunction> fns;
    fns.reserve(arr->items.size());
    std::size_t parsedNodes = 0u;
    for (const PdfValue& item : arr->items) {
      auto fn = PdfFunction::Parse(doc, item, 0u, &parsedNodes, remainingValues);
      if (!fn) {
        return Unexpected(fn.error());
      }
      if (fn->outputCount() != 1u) {
        return Unexpected(AiImportError{AiImportErrorCode::MalformedPdf,
                                        "Invalid shading component function", 0u});
      }
      fns.push_back(std::move(*fn));
    }
    return fns;
  }
  auto single = PdfFunction::Parse(doc, fnVal, 0u, nullptr, remainingValues);
  if (!single) {
    return Unexpected(single.error());
  }
  std::vector<PdfFunction> fns;
  fns.push_back(std::move(*single));
  return fns;
}

std::vector<double> EvaluateShadingFunctions(const std::vector<PdfFunction>& fns, double t,
                                             const AiImportLimits& limits) {
  const std::span<const double> in(&t, 1u);
  if (fns.size() == 1u) {
    return fns[0].evaluate(in, limits);
  }
  std::vector<double> out;
  out.reserve(fns.size());
  for (const PdfFunction& fn : fns) {
    const std::vector<double> comp = fn.evaluate(in, limits);
    out.push_back(comp.empty() ? 0.0 : comp[0]);
  }
  return out;
}

std::pair<bool, bool> ReadShadingExtend(const PdfDocument& doc, const PdfDict& shDict) {
  const PdfValue* val = shDict.find("Extend");
  if (val == nullptr) {
    return {false, false};
  }
  auto resolved = doc.resolve(*val);
  if (!resolved || resolved->asArray() == nullptr || resolved->asArray()->items.size() != 2u) {
    return {false, false};
  }
  auto readBool = [&](const PdfValue& item) -> bool {
    auto r = doc.resolve(item);
    return r && r->asBool().has_value() && *r->asBool();
  };
  return {readBool(resolved->asArray()->items[0]), readBool(resolved->asArray()->items[1])};
}

void AppendCircleSubpath(std::string* d, double cx, double cy, double r) {
  if (!d->empty()) {
    d->push_back(' ');
  }
  d->push_back('M');
  AppendNumber(d, cx - r);
  d->push_back(' ');
  AppendNumber(d, cy);
  d->append(" A");
  AppendNumber(d, r);
  d->push_back(' ');
  AppendNumber(d, r);
  d->append(" 0 1 0 ");
  AppendNumber(d, cx + r);
  d->push_back(' ');
  AppendNumber(d, cy);
  d->append(" A");
  AppendNumber(d, r);
  d->push_back(' ');
  AppendNumber(d, r);
  d->append(" 0 1 0 ");
  AppendNumber(d, cx - r);
  d->push_back(' ');
  AppendNumber(d, cy);
  d->append(" Z");
}

void AppendQuadSubpath(std::string* d, const std::array<Vector2d, 4>& pts) {
  d->push_back('M');
  AppendNumber(d, pts[0].x);
  d->push_back(' ');
  AppendNumber(d, pts[0].y);
  for (std::size_t i = 1u; i < 4u; ++i) {
    d->append(" L");
    AppendNumber(d, pts[i].x);
    d->push_back(' ');
    AppendNumber(d, pts[i].y);
  }
  d->append(" Z");
}

std::optional<std::string> BuildAxialExtendPath(const std::vector<double>& coords, bool extendStart,
                                                bool extendEnd, const Transform2d& svgFromUser,
                                                double pageWidth, double pageHeight) {
  const double dx = coords[2] - coords[0];
  const double dy = coords[3] - coords[1];
  const double len = std::hypot(dx, dy);
  if (!std::isfinite(len) || len <= kNearZero) {
    return std::nullopt;
  }
  const Transform2d userFromSvg = svgFromUser.inverse();
  if (!IsFiniteTransform(userFromSvg)) {
    return std::nullopt;
  }
  const double ux = dx / len;
  const double uy = dy / len;
  const double nx = -uy;
  const double ny = ux;
  double minU = std::numeric_limits<double>::infinity();
  double maxU = -std::numeric_limits<double>::infinity();
  double minV = std::numeric_limits<double>::infinity();
  double maxV = -std::numeric_limits<double>::infinity();
  for (const Vector2d corner : {Vector2d(0.0, 0.0), Vector2d(pageWidth, 0.0),
                                Vector2d(pageWidth, pageHeight), Vector2d(0.0, pageHeight)}) {
    const Vector2d pt = userFromSvg.transformPosition(corner);
    const double rx = pt.x - coords[0];
    const double ry = pt.y - coords[1];
    const double pu = rx * ux + ry * uy;
    const double pv = rx * nx + ry * ny;
    minU = std::min(minU, pu);
    maxU = std::max(maxU, pu);
    minV = std::min(minV, pv);
    maxV = std::max(maxV, pv);
  }
  const double u0 = extendStart ? minU : 0.0;
  const double u1 = extendEnd ? maxU : len;
  if (u1 <= u0 || maxV <= minV) {
    return std::nullopt;
  }
  const auto toPt = [&](double u, double v) {
    return Vector2d(coords[0] + u * ux + v * nx, coords[1] + u * uy + v * ny);
  };
  std::string d;
  AppendQuadSubpath(&d, {toPt(u0, minV), toPt(u1, minV), toPt(u1, maxV), toPt(u0, maxV)});
  return d;
}

struct RadialExtendBounds {
  double outerX = 0.0;
  double outerY = 0.0;
  double outerR = 0.0;
  double innerX = 0.0;
  double innerY = 0.0;
  double innerR = 0.0;
  bool clampOuter = false;
  bool cutInner = false;
};

RadialExtendBounds ComputeRadialExtendBounds(const std::vector<double>& coords, bool extendStart,
                                             bool extendEnd) {
  const double r0 = std::max(0.0, coords[2]);
  const double r1 = std::max(0.0, coords[5]);
  if (r0 > r1) {
    return RadialExtendBounds{.outerX = coords[0],
                              .outerY = coords[1],
                              .outerR = r0,
                              .innerX = coords[3],
                              .innerY = coords[4],
                              .innerR = r1,
                              .clampOuter = !extendStart,
                              .cutInner = !extendEnd && r1 > kNearZero};
  }
  return RadialExtendBounds{.outerX = coords[3],
                            .outerY = coords[4],
                            .outerR = r1,
                            .innerX = coords[0],
                            .innerY = coords[1],
                            .innerR = r0,
                            .clampOuter = !extendEnd,
                            .cutInner = !extendStart && r0 > kNearZero};
}

bool AppendPageQuadInUserSpace(std::string* d, const Transform2d& svgFromUser, double pageWidth,
                               double pageHeight) {
  const Transform2d userFromSvg = svgFromUser.inverse();
  if (!IsFiniteTransform(userFromSvg)) {
    return false;
  }
  AppendQuadSubpath(d, {userFromSvg.transformPosition(Vector2d(0.0, 0.0)),
                        userFromSvg.transformPosition(Vector2d(pageWidth, 0.0)),
                        userFromSvg.transformPosition(Vector2d(pageWidth, pageHeight)),
                        userFromSvg.transformPosition(Vector2d(0.0, pageHeight))});
  return true;
}

void AppendNonNestedRadialHull(std::string* d, const RadialExtendBounds& b, double dist) {
  const double ux = (b.outerX - b.innerX) / dist;
  const double uy = (b.outerY - b.innerY) / dist;
  const double nx = -uy;
  const double ny = ux;
  const double cosA = (b.innerR - b.outerR) / dist;
  const double sinA = std::sqrt(std::max(0.0, 1.0 - cosA * cosA));
  const Vector2d n1(ux * cosA + nx * sinA, uy * cosA + ny * sinA);
  const Vector2d n2(ux * cosA - nx * sinA, uy * cosA - ny * sinA);
  const Vector2d p0a(b.innerX + b.innerR * n1.x, b.innerY + b.innerR * n1.y);
  const Vector2d p0b(b.innerX + b.innerR * n2.x, b.innerY + b.innerR * n2.y);
  const Vector2d p1a(b.outerX + b.outerR * n1.x, b.outerY + b.outerR * n1.y);
  const Vector2d p1b(b.outerX + b.outerR * n2.x, b.outerY + b.outerR * n2.y);
  AppendQuadSubpath(d, {p0a, p1a, p1b, p0b});
  if (b.innerR > kNearZero) {
    AppendCircleSubpath(d, b.innerX, b.innerY, b.innerR);
  }
  AppendCircleSubpath(d, b.outerX, b.outerY, b.outerR);
}

std::optional<std::string> BuildRadialExtendPath(const std::vector<double>& coords,
                                                 bool extendStart, bool extendEnd,
                                                 const Transform2d& svgFromUser, double pageWidth,
                                                 double pageHeight, bool* evenOddOut,
                                                 bool* unsupportedNonNestedOut) {
  *evenOddOut = false;
  *unsupportedNonNestedOut = false;
  const RadialExtendBounds b = ComputeRadialExtendBounds(coords, extendStart, extendEnd);
  const double dist = std::hypot(b.outerX - b.innerX, b.outerY - b.innerY);
  const bool nested = std::isfinite(dist) && dist + b.innerR <= b.outerR + 1e-6;
  std::string d;
  if (b.clampOuter) {
    if (b.outerR <= kNearZero) {
      return std::nullopt;
    }
    if (!nested && b.cutInner) {
      *unsupportedNonNestedOut = true;
      return std::nullopt;
    }
    if (!nested) {
      AppendNonNestedRadialHull(&d, b, dist);
      return d;
    }
    AppendCircleSubpath(&d, b.outerX, b.outerY, b.outerR);
  } else if (!AppendPageQuadInUserSpace(&d, svgFromUser, pageWidth, pageHeight)) {
    return std::nullopt;
  }
  if (b.cutInner) {
    AppendCircleSubpath(&d, b.innerX, b.innerY, b.innerR);
    *evenOddOut = true;
  }
  return d;
}

std::optional<std::string> ComputeShadingExtendPath(bool isAxial, const std::vector<double>& coords,
                                                    bool extendStart, bool extendEnd,
                                                    const Transform2d& svgFromUser,
                                                    double pageWidth, double pageHeight,
                                                    bool* evenOddOut,
                                                    bool* unsupportedNonNestedOut) {
  *evenOddOut = false;
  *unsupportedNonNestedOut = false;
  return isAxial ? BuildAxialExtendPath(coords, extendStart, extendEnd, svgFromUser, pageWidth,
                                        pageHeight)
                 : BuildRadialExtendPath(coords, extendStart, extendEnd, svgFromUser, pageWidth,
                                         pageHeight, evenOddOut, unsupportedNonNestedOut);
}

Expected<void, AiImportError> ChargeSvgBytes(std::size_t addBytes, std::size_t offset,
                                             SvgOutputBudget* budget) {
  if (addBytes > budget->maxBytes || budget->usedBytes > budget->maxBytes - addBytes) {
    return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                    "Generated SVG output exceeds maximum size", offset});
  }
  budget->usedBytes += addBytes;
  return {};
}

Expected<void, AiImportError> ChargeSvgAttr(std::size_t offset, SvgOutputBudget* budget) {
  if (budget->usedAttrs >= budget->maxAttrs) {
    return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                    "Generated SVG attribute count exceeds limit", offset});
  }
  ++budget->usedAttrs;
  return {};
}

std::size_t EstimatedXmlEscapedBytes(std::string_view text) {
  std::size_t total = text.size();
  for (char ch : text) {
    if (ch == '&') {
      total += 4u;
    } else if (ch == '<' || ch == '>') {
      total += 3u;
    } else if (ch == '"' || ch == '\'') {
      total += 5u;
    }
  }
  return total;
}

Expected<void, AiImportError> SetChargedAttr(XMLNode* node, std::string_view name,
                                             std::string_view value, std::size_t offset,
                                             SvgOutputBudget* budget) {
  if (auto ok = ChargeSvgAttr(offset, budget); !ok) {
    return ok;
  }
  if (auto ok = ChargeSvgBytes(name.size() + EstimatedXmlEscapedBytes(value) + 4u, offset, budget);
      !ok) {
    return ok;
  }
  node->setAttribute(name, value);
  return {};
}

Expected<void, AiImportError> SetChargedAttrs(
    XMLNode* node, std::initializer_list<std::pair<std::string_view, std::string_view>> attrs,
    std::size_t offset, SvgOutputBudget* budget) {
  for (const auto& [name, value] : attrs) {
    if (auto ok = SetChargedAttr(node, name, value, offset, budget); !ok) {
      return ok;
    }
  }
  return {};
}

Expected<void, AiImportError> ApplyBlendModeAndOpacity(XMLNode* node, const GraphicsState& state,
                                                       bool includeFill, bool includeStroke,
                                                       std::size_t offset,
                                                       SvgOutputBudget* budget) {
  if (includeFill && state.fillOpacity < 1.0 - kNearZero) {
    if (auto ok =
            SetChargedAttr(node, "fill-opacity",
                           FormatDouble(std::clamp(state.fillOpacity, 0.0, 1.0)), offset, budget);
        !ok) {
      return ok;
    }
  }
  if (includeStroke && state.strokeOpacity < 1.0 - kNearZero) {
    if (auto ok =
            SetChargedAttr(node, "stroke-opacity",
                           FormatDouble(std::clamp(state.strokeOpacity, 0.0, 1.0)), offset, budget);
        !ok) {
      return ok;
    }
  }
  if (!state.blendMode.empty()) {
    return SetChargedAttr(node, "style", "mix-blend-mode: " + state.blendMode, offset, budget);
  }
  return {};
}

Expected<void, AiImportError> ApplyImageOpacityAndBlendMode(XMLNode* node,
                                                            const GraphicsState& state,
                                                            std::size_t offset,
                                                            SvgOutputBudget* budget) {
  if (state.fillOpacity < 1.0 - kNearZero) {
    if (auto ok = SetChargedAttr(
            node, "opacity", FormatDouble(std::clamp(state.fillOpacity, 0.0, 1.0)), offset, budget);
        !ok) {
      return ok;
    }
  }
  if (!state.blendMode.empty()) {
    return SetChargedAttr(node, "style", "mix-blend-mode: " + state.blendMode, offset, budget);
  }
  return {};
}

Expected<void, AiImportError> ApplyLineCapJoinMiter(XMLNode* node, const GraphicsState& state,
                                                    std::size_t offset, SvgOutputBudget* budget) {
  if (state.lineCap == 1 || state.lineCap == 2) {
    const std::string_view cap = state.lineCap == 1 ? "round" : "square";
    if (auto ok = SetChargedAttr(node, "stroke-linecap", cap, offset, budget); !ok) {
      return ok;
    }
  }
  if (state.lineJoin == 1 || state.lineJoin == 2) {
    const std::string_view join = state.lineJoin == 1 ? "round" : "bevel";
    if (auto ok = SetChargedAttr(node, "stroke-linejoin", join, offset, budget); !ok) {
      return ok;
    }
  }
  if (std::abs(state.miterLimit - 4.0) > kNearZero) {
    const std::string miter = FormatDouble(std::max(1.0, state.miterLimit));
    if (auto ok = SetChargedAttr(node, "stroke-miterlimit", miter, offset, budget); !ok) {
      return ok;
    }
  }
  return {};
}

Expected<std::string, AiImportError> BuildChargedDashArray(const std::vector<double>& dashArray,
                                                           bool foldTransform, double uniformScale,
                                                           std::size_t offset,
                                                           SvgOutputBudget* budget) {
  if (auto ok = ChargeSvgAttr(offset, budget); !ok) {
    return Unexpected(ok.error());
  }
  if (auto ok = ChargeSvgBytes(20u, offset, budget); !ok) {
    return Unexpected(ok.error());
  }
  std::string dash;
  for (std::size_t i = 0u; i < dashArray.size(); ++i) {
    const double v = foldTransform ? dashArray[i] * uniformScale : dashArray[i];
    const std::string item = FormatDouble(std::max(0.0, v));
    const std::size_t addBytes = (i > 0u ? 1u : 0u) + item.size();
    if (auto ok = ChargeSvgBytes(addBytes, offset, budget); !ok) {
      return Unexpected(ok.error());
    }
    if (i > 0u) {
      dash.push_back(' ');
    }
    dash.append(item);
  }
  return dash;
}

Expected<void, AiImportError> ApplyStrokeDashStyle(XMLNode* node, const GraphicsState& state,
                                                   bool foldTransform, double uniformScale,
                                                   std::size_t offset, SvgOutputBudget* budget) {
  if (state.dashArray.empty()) {
    return {};
  }
  auto dash = BuildChargedDashArray(state.dashArray, foldTransform, uniformScale, offset, budget);
  if (!dash) {
    return Unexpected(dash.error());
  }
  node->setAttribute("stroke-dasharray", *dash);
  if (std::abs(state.dashPhase) > kNearZero) {
    const std::string dashOffset =
        FormatDouble(foldTransform ? state.dashPhase * uniformScale : state.dashPhase);
    if (auto ok = SetChargedAttr(node, "stroke-dashoffset", dashOffset, offset, budget); !ok) {
      return ok;
    }
  }
  return {};
}

Expected<void, AiImportError> ApplyStrokeStyle(XMLNode* node, const GraphicsState& state,
                                               bool foldTransform, double uniformScale,
                                               std::size_t offset, SvgOutputBudget* budget) {
  const std::string strokeHex = state.strokeColor.toHexString();
  // SPEC: PDF line width 0 requests a visible device hairline; approximate with 0.5 user units.
  const double width = state.lineWidth <= 0.0
                           ? 0.5
                           : (foldTransform ? state.lineWidth * uniformScale : state.lineWidth);
  if (auto ok = SetChargedAttr(node, "stroke", strokeHex, offset, budget); !ok) {
    return ok;
  }
  if (auto ok = SetChargedAttr(node, "stroke-width", FormatDouble(width), offset, budget); !ok) {
    return ok;
  }
  if (auto ok = ApplyLineCapJoinMiter(node, state, offset, budget); !ok) {
    return ok;
  }
  return ApplyStrokeDashStyle(node, state, foldTransform, uniformScale, offset, budget);
}

Expected<void, AiImportError> PushOperand(std::vector<Operand>* operands, Operand operand,
                                          std::size_t offset) {
  if (operands->size() >= kMaxPendingOperands) {
    return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                    "Too many consecutive operands in content stream", offset});
  }
  operands->push_back(std::move(operand));
  return {};
}

void CollectArrayElement(const PdfToken& elem, std::size_t depth, const AiImportLimits& limits,
                         Operand* out) {
  if (depth != 1u || out->mixedArray.size() >= limits.maxArrayElements) {
    return;
  }
  if (elem.kind == PdfToken::Kind::NumberInt || elem.kind == PdfToken::Kind::NumberReal) {
    const double v =
        elem.kind == PdfToken::Kind::NumberInt ? static_cast<double>(elem.intVal) : elem.realVal;
    out->numArray.push_back(v);
    out->mixedArray.push_back(ArrayElem{.isString = false, .num = v});
  } else if (elem.kind == PdfToken::Kind::String) {
    out->mixedArray.push_back(ArrayElem{.isString = true, .text = elem.text});
  }
}

Expected<void, AiImportError> ConsumeArrayOperand(std::span<const uint8_t> bytes, std::size_t* pos,
                                                  const AiImportLimits& limits,
                                                  std::vector<Operand>* operands,
                                                  std::size_t* operatorCount) {
  if (++(*operatorCount) > limits.maxOperators) {
    return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                    "Content stream operator count exceeds limit", *pos});
  }
  Operand out{.kind = Operand::Kind::Array};
  std::size_t depth = 1u;
  while (depth > 0u) {
    auto elem = ReadNextPdfToken(bytes, pos, limits);
    if (!elem || elem->kind == PdfToken::Kind::Eof) {
      return Unexpected(elem ? AiImportError{AiImportErrorCode::MalformedPdf,
                                             "Unterminated array in content stream", elem->offset}
                             : elem.error());
    }
    if (elem->kind == PdfToken::Kind::ArrayStart) {
      if (++depth > limits.maxNestingDepth) {
        return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                        "Nested array depth exceeds limit", elem->offset});
      }
    } else if (elem->kind == PdfToken::Kind::ArrayEnd) {
      --depth;
    } else {
      CollectArrayElement(*elem, depth, limits, &out);
    }
  }
  return PushOperand(operands, std::move(out), *pos);
}

Expected<void, AiImportError> ConsumeDictOperand(std::span<const uint8_t> bytes, std::size_t* pos,
                                                 const AiImportLimits& limits,
                                                 std::vector<Operand>* operands,
                                                 std::size_t* operatorCount) {
  if (++(*operatorCount) > limits.maxOperators) {
    return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                    "Content stream operator count exceeds limit", *pos});
  }
  std::size_t depth = 1u;
  while (depth > 0u) {
    auto inner = ReadNextPdfToken(bytes, pos, limits);
    if (!inner) {
      return Unexpected(inner.error());
    }
    if (inner->kind == PdfToken::Kind::Eof) {
      break;
    }
    if (inner->kind == PdfToken::Kind::DictStart) {
      if (++depth > limits.maxNestingDepth) {
        return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                        "Inline dict nesting exceeds limit", inner->offset});
      }
    } else if (inner->kind == PdfToken::Kind::DictEnd) {
      --depth;
    }
  }
  return PushOperand(operands, Operand{.kind = Operand::Kind::Dict}, *pos);
}

void ApplyStateConcatMatrix(const std::vector<Operand>& operands, GraphicsState* state) {
  if (operands.size() < 6u) {
    return;
  }
  const std::size_t base = operands.size() - 6u;
  if (!AllNumbers(operands, base, 6u)) {
    return;
  }
  Transform2d oldUserFromNewUser;
  for (std::size_t i = 0u; i < 6u; ++i) {
    oldUserFromNewUser.data[i] = operands[base + i].num;
  }
  // INVARIANT: Transform2::operator* is left-first, so oldUserFromNewUser * svgFromOldUser
  // produces svgFromNewUser.
  const Transform2d candidate = oldUserFromNewUser * state->svgFromUser;
  if (IsFiniteTransform(candidate)) {
    state->svgFromUser = candidate;
  }
}

void ApplyDashOperator(const std::vector<Operand>& operands, GraphicsState* state) {
  if (operands.size() < 2u || operands.back().kind != Operand::Kind::Number ||
      !std::isfinite(operands.back().num)) {
    return;
  }
  const Operand& arrOp = operands[operands.size() - 2u];
  if (arrOp.kind != Operand::Kind::Array) {
    return;
  }
  if (std::all_of(arrOp.numArray.begin(), arrOp.numArray.end(),
                  [](double v) { return std::isfinite(v); })) {
    state->dashArray = arrOp.numArray;
    state->dashPhase = operands.back().num;
  }
}

void ApplyStrokeScalarOp(std::string_view op, double v, GraphicsState* state) {
  if (op == "w" && v >= 0.0) {
    state->lineWidth = v;
  } else if (op == "J") {
    state->lineCap = static_cast<int>(std::clamp(v, 0.0, 2.0));
  } else if (op == "j") {
    state->lineJoin = static_cast<int>(std::clamp(v, 0.0, 2.0));
  } else if (op == "M" && v >= 1.0) {
    state->miterLimit = v;
  }
}

void ApplyStrokeOperator(std::string_view op, const std::vector<Operand>& operands,
                         GraphicsState* state) {
  if (op == "d") {
    ApplyDashOperator(operands, state);
  } else if (!operands.empty() && operands.back().kind == Operand::Kind::Number &&
             std::isfinite(operands.back().num)) {
    ApplyStrokeScalarOp(op, operands.back().num, state);
  }
}

void SetDeviceColor(bool isFill, AiColorSpaceKind kind, std::size_t count, const RgbColor& color,
                    GraphicsState* state) {
  if (isFill) {
    state->fillColorSpace = AiColorSpace{.kind = kind, .componentCount = count};
    state->fillColor = color;
  } else {
    state->strokeColorSpace = AiColorSpace{.kind = kind, .componentCount = count};
    state->strokeColor = color;
  }
}

Expected<void, AiImportError> SetResolvedDeviceColor(
    const PdfDocument& doc, const PdfDict& resources, bool isFill, std::string_view spaceName,
    std::span<const double> comps, const AiImportLimits& limits,
    std::size_t* remainingFunctionValues, GraphicsState* state) {
  auto cs = ParseColorSpace(doc, PdfValue{.data = PdfName{.value = std::string(spaceName)}},
                            resources, 0u, remainingFunctionValues);
  if (!cs && cs.error().code == AiImportErrorCode::LimitExceeded) {
    return Unexpected(cs.error());
  }
  if (!cs || cs->componentCount != comps.size()) {
    const AiColorSpaceKind kind = comps.size() == 1u   ? AiColorSpaceKind::DeviceGray
                                  : comps.size() == 3u ? AiColorSpaceKind::DeviceRGB
                                                       : AiColorSpaceKind::DeviceCMYK;
    const RgbColor color = comps.size() == 1u   ? GrayToRgb(comps[0])
                           : comps.size() == 3u ? ClampRgb(comps[0], comps[1], comps[2])
                                                : CmykToRgb(comps[0], comps[1], comps[2], comps[3]);
    SetDeviceColor(isFill, kind, comps.size(), color, state);
    return {};
  }
  const RgbColor color = EvaluateColor(*cs, comps, limits);
  if (isFill) {
    state->fillColorSpace = std::move(*cs);
    state->fillColor = color;
  } else {
    state->strokeColorSpace = std::move(*cs);
    state->strokeColor = color;
  }
  return {};
}

Expected<void, AiImportError> ApplyDeviceColorOp(const PdfDocument& doc, const PdfDict& resources,
                                                 std::string_view op,
                                                 const std::vector<Operand>& operands,
                                                 const AiImportLimits& limits,
                                                 std::size_t* remainingFunctionValues,
                                                 GraphicsState* state) {
  if (IsOneOf(op, {"g", "G"}) && !operands.empty() &&
      AllNumbers(operands, operands.size() - 1u, 1u)) {
    const double vals[1] = {operands.back().num};
    return SetResolvedDeviceColor(doc, resources, op == "g", "DeviceGray", vals, limits,
                                  remainingFunctionValues, state);
  }
  if (IsOneOf(op, {"rg", "RG"}) && operands.size() >= 3u &&
      AllNumbers(operands, operands.size() - 3u, 3u)) {
    const std::size_t b = operands.size() - 3u;
    const double vals[3] = {operands[b].num, operands[b + 1u].num, operands[b + 2u].num};
    return SetResolvedDeviceColor(doc, resources, op == "rg", "DeviceRGB", vals, limits,
                                  remainingFunctionValues, state);
  }
  if (IsOneOf(op, {"k", "K"}) && operands.size() >= 4u &&
      AllNumbers(operands, operands.size() - 4u, 4u)) {
    const std::size_t b = operands.size() - 4u;
    const double vals[4] = {operands[b].num, operands[b + 1u].num, operands[b + 2u].num,
                            operands[b + 3u].num};
    return SetResolvedDeviceColor(doc, resources, op == "k", "DeviceCMYK", vals, limits,
                                  remainingFunctionValues, state);
  }
  return {};
}

Expected<void, AiImportError> ApplyColorSpaceOp(const PdfDocument& doc, const PdfDict& resources,
                                                bool isFill, const std::vector<Operand>& operands,
                                                const AiImportLimits& limits,
                                                std::size_t* remainingFunctionValues,
                                                GraphicsState* state,
                                                std::vector<AiImportWarning>* warnings) {
  if (operands.empty() || operands.back().kind != Operand::Kind::Name) {
    return {};
  }
  auto cs = ParseColorSpace(doc, PdfValue{.data = PdfName{.value = operands.back().text}},
                            resources, 0u, remainingFunctionValues);
  if (!cs) {
    if (cs.error().code == AiImportErrorCode::LimitExceeded) {
      return Unexpected(cs.error());
    }
    warnings->push_back(AiImportWarning{cs.error().message});
    return {};
  }
  // SPEC: `cs`/`CS` reset the color to its space's initial value: `[0 0 0 1]` for DeviceCMYK,
  // `1` for Separation/DeviceN tint spaces, and `0` otherwise.
  const double initComp =
      (cs->kind == AiColorSpaceKind::Separation || cs->kind == AiColorSpaceKind::DeviceN) ? 1.0
                                                                                          : 0.0;
  std::vector<double> defaults(cs->componentCount, initComp);
  if (cs->kind == AiColorSpaceKind::DeviceCMYK && defaults.size() == 4u) {
    defaults[3] = 1.0;
  }
  const RgbColor initialColor = EvaluateColor(*cs, defaults, limits);
  if (isFill) {
    state->fillColorSpace = std::move(*cs);
    state->fillColor = initialColor;
  } else {
    state->strokeColorSpace = std::move(*cs);
    state->strokeColor = initialColor;
  }
  return {};
}

Expected<void, AiImportError> ApplySpaceOrGenericColorOp(
    const PdfDocument& doc, const PdfDict& resources, std::string_view op,
    const std::vector<Operand>& operands, const AiImportLimits& limits,
    std::size_t* remainingFunctionValues, GraphicsState* state,
    std::vector<AiImportWarning>* warnings) {
  if (IsOneOf(op, {"cs", "CS"})) {
    return ApplyColorSpaceOp(doc, resources, op == "cs", operands, limits, remainingFunctionValues,
                             state, warnings);
  }
  std::vector<double> comps;
  for (const Operand& opr : operands) {
    if (opr.kind == Operand::Kind::Number && std::isfinite(opr.num)) {
      comps.push_back(opr.num);
    }
  }
  if (IsOneOf(op, {"sc", "scn"})) {
    state->fillColor = EvaluateColor(state->fillColorSpace, comps, limits);
  } else {
    state->strokeColor = EvaluateColor(state->strokeColorSpace, comps, limits);
  }
  return {};
}

std::optional<double> ResolveFiniteDouble(const PdfDocument& doc, const PdfValue* val) {
  if (val == nullptr) {
    return std::nullopt;
  }
  auto r = doc.resolve(*val);
  if (!r || !r->asDouble() || !std::isfinite(*r->asDouble())) {
    return std::nullopt;
  }
  return *r->asDouble();
}

std::vector<double> ReadPdfDoubleArray(const PdfDocument& doc, const PdfValue* val,
                                       std::size_t maxItems = 6u) {
  std::vector<double> out;
  if (val == nullptr) {
    return out;
  }
  auto arr = doc.resolve(*val);
  if (!arr || arr->asArray() == nullptr || arr->asArray()->items.size() > maxItems) {
    return out;
  }
  out.reserve(arr->asArray()->items.size());
  for (const PdfValue& item : arr->asArray()->items) {
    if (auto d = ResolveFiniteDouble(doc, &item); d.has_value()) {
      out.push_back(*d);
    } else {
      return {};
    }
  }
  return out;
}

bool HasDefaultColorSpaceOverride(const PdfDocument& doc, const PdfDict& resources) {
  const PdfValue* csMapVal = resources.find("ColorSpace");
  if (csMapVal == nullptr) {
    return false;
  }
  auto csMap = doc.resolveDict(*csMapVal);
  if (!csMap || *csMap == nullptr) {
    return false;
  }
  return (*csMap)->find("DefaultGray") != nullptr || (*csMap)->find("DefaultRGB") != nullptr ||
         (*csMap)->find("DefaultCMYK") != nullptr;
}

bool IsResourceIndependentColorSpace(const PdfDocument& doc, const PdfValue* spec,
                                     std::size_t depth = 0u);

bool IsResourceIndependentColorSpaceArray(const PdfDocument& doc, const PdfArray& arr,
                                          std::size_t depth) {
  if (arr.items.empty()) {
    return false;
  }
  auto kindVal = doc.resolve(arr.items[0]);
  if (!kindVal || kindVal->asName() == nullptr) {
    return false;
  }
  const std::string& kind = *kindVal->asName();
  if (IsOneOf(kind, {"DeviceGray", "DeviceRGB", "DeviceCMYK", "CalGray", "CalRGB"})) {
    return true;
  }
  if (IsOneOf(kind, {"Separation", "DeviceN"}) && arr.items.size() >= 4u) {
    return IsResourceIndependentColorSpace(doc, &arr.items[2], depth + 1u);
  }
  return kind == "Indexed" && arr.items.size() >= 4u &&
         IsResourceIndependentColorSpace(doc, &arr.items[1], depth + 1u);
}

bool IsResourceIndependentColorSpace(const PdfDocument& doc, const PdfValue* spec,
                                     std::size_t depth) {
  if (spec == nullptr || depth > doc.limits().maxNestingDepth) {
    return false;
  }
  auto resolved = doc.resolve(*spec);
  if (!resolved) {
    return false;
  }
  if (const std::string* name = resolved->asName()) {
    return IsOneOf(*name, {"DeviceGray", "DeviceRGB", "DeviceCMYK", "G", "RGB", "CMYK"});
  }
  const PdfArray* arr = resolved->asArray();
  return arr != nullptr && IsResourceIndependentColorSpaceArray(doc, *arr, depth);
}

bool CanCacheForResources(const PdfDocument& doc, const PdfValue* csSpec,
                          const PdfDict& resources) {
  return !HasDefaultColorSpaceOverride(doc, resources) &&
         IsResourceIndependentColorSpace(doc, csSpec);
}

std::optional<std::string> ReadShadingBBoxPath(const PdfDocument& doc, const PdfDict& shDict,
                                               bool* validOut, bool* emptyOut) {
  *validOut = true;
  *emptyOut = false;
  const PdfValue* bboxVal = shDict.find("BBox");
  if (bboxVal == nullptr) {
    return std::nullopt;
  }
  const std::vector<double> vals = ReadPdfDoubleArray(doc, bboxVal);
  if (vals.size() != 4u) {
    *validOut = false;
    return std::nullopt;
  }
  const double minX = std::min(vals[0], vals[2]);
  const double maxX = std::max(vals[0], vals[2]);
  const double minY = std::min(vals[1], vals[3]);
  const double maxY = std::max(vals[1], vals[3]);
  if (maxX <= minX || maxY <= minY) {
    *emptyOut = true;
    return std::nullopt;
  }
  std::string d;
  AppendQuadSubpath(
      &d, {Vector2d(minX, minY), Vector2d(maxX, minY), Vector2d(maxX, maxY), Vector2d(minX, maxY)});
  return d;
}

void ApplyExtGStateBlendMode(const PdfDocument& doc, const PdfValue* bmVal, GraphicsState* state) {
  if (bmVal == nullptr) {
    return;
  }
  auto resolved = doc.resolve(*bmVal);
  if (!resolved) {
    return;
  }
  if (const std::string* name = resolved->asName()) {
    state->blendMode = std::string(MapPdfBlendModeToCss(*name));
    return;
  }
  if (const PdfArray* arr = resolved->asArray()) {
    for (const PdfValue& item : arr->items) {
      if (auto r = doc.resolve(item); r && r->asName() != nullptr) {
        const std::string_view css = MapPdfBlendModeToCss(*r->asName());
        if (!css.empty() || *r->asName() == "Normal" || *r->asName() == "Compatible") {
          state->blendMode = std::string(css);
          return;
        }
      }
    }
  }
}

constexpr std::size_t kMaxExtGStateDashElements = 256u;

bool ReadDashPatternArray(const PdfDocument& doc, const PdfValue& arraySpec,
                          std::vector<double>* out) {
  auto arrRes = doc.resolve(arraySpec);
  if (!arrRes || arrRes->asArray() == nullptr ||
      arrRes->asArray()->items.size() > kMaxExtGStateDashElements) {
    return false;
  }
  out->clear();
  out->reserve(arrRes->asArray()->items.size());
  for (const PdfValue& item : arrRes->asArray()->items) {
    auto v = ResolveFiniteDouble(doc, &item);
    if (!v.has_value()) {
      return false;
    }
    out->push_back(*v);
  }
  return true;
}

void ApplyExtGStateDashOverride(const PdfDocument& doc, const PdfValue* dashVal,
                                GraphicsState* state) {
  if (dashVal == nullptr) {
    return;
  }
  auto resolved = doc.resolve(*dashVal);
  if (!resolved || resolved->asArray() == nullptr || resolved->asArray()->items.size() != 2u) {
    return;
  }
  std::vector<double> pattern;
  auto phaseOpt = ResolveFiniteDouble(doc, &resolved->asArray()->items[1]);
  if (phaseOpt.has_value() && ReadDashPatternArray(doc, resolved->asArray()->items[0], &pattern)) {
    state->dashArray = std::move(pattern);
    state->dashPhase = *phaseOpt;
  }
}

void ApplyExtGStateStrokeOverrides(const PdfDocument& doc, const PdfDict& gsDict,
                                   GraphicsState* state) {
  if (auto v = ResolveFiniteDouble(doc, gsDict.find("LW")); v.has_value()) {
    ApplyStrokeScalarOp("w", *v, state);
  }
  if (auto v = ResolveFiniteDouble(doc, gsDict.find("LC")); v.has_value()) {
    ApplyStrokeScalarOp("J", *v, state);
  }
  if (auto v = ResolveFiniteDouble(doc, gsDict.find("LJ")); v.has_value()) {
    ApplyStrokeScalarOp("j", *v, state);
  }
  if (auto v = ResolveFiniteDouble(doc, gsDict.find("ML")); v.has_value()) {
    ApplyStrokeScalarOp("M", *v, state);
  }
  ApplyExtGStateDashOverride(doc, gsDict.find("D"), state);
}

void ApplyExtGStateOp(const PdfDocument& doc, const PdfDict& resources,
                      const std::vector<Operand>& operands, GraphicsState* state) {
  if (operands.empty() || operands.back().kind != Operand::Kind::Name) {
    return;
  }
  const PdfValue* gsMapVal = resources.find("ExtGState");
  if (gsMapVal == nullptr) {
    return;
  }
  auto gsMap = doc.resolveDict(*gsMapVal);
  const PdfValue* entry =
      (gsMap && *gsMap != nullptr) ? (*gsMap)->find(operands.back().text) : nullptr;
  if (entry == nullptr) {
    return;
  }
  auto gsDict = doc.resolveDict(*entry);
  if (!gsDict || *gsDict == nullptr) {
    return;
  }
  if (auto ca = ResolveFiniteDouble(doc, (*gsDict)->find("ca")); ca.has_value()) {
    state->fillOpacity = std::clamp(*ca, 0.0, 1.0);
  }
  if (auto bigCa = ResolveFiniteDouble(doc, (*gsDict)->find("CA")); bigCa.has_value()) {
    state->strokeOpacity = std::clamp(*bigCa, 0.0, 1.0);
  }
  ApplyExtGStateBlendMode(doc, (*gsDict)->find("BM"), state);
  ApplyExtGStateStrokeOverrides(doc, **gsDict, state);
}

bool TryApplyFormMatrix(const PdfDocument& doc, const PdfStream& stm, GraphicsState* formState) {
  const PdfValue* matVal = stm.dict.find("Matrix");
  if (matVal == nullptr) {
    return true;
  }
  const std::vector<double> vals = ReadPdfDoubleArray(doc, matVal);
  if (vals.size() != 6u) {
    return vals.empty();
  }
  Transform2d oldUserFromForm;
  for (std::size_t i = 0u; i < 6u; ++i) {
    oldUserFromForm.data[i] = vals[i];
  }
  const Transform2d candidate = oldUserFromForm * formState->svgFromUser;
  if (IsFiniteTransform(candidate)) {
    formState->svgFromUser = candidate;
  }
  return true;
}

void ApplyTextStateOp(std::string_view op, const std::vector<Operand>& operands,
                      GraphicsState* state) {
  if (!operands.empty() && AllNumbers(operands, operands.size() - 1u, 1u)) {
    if (op == "TL") {
      state->textLeading = operands.back().num;
    } else if (op == "Tr") {
      state->textRenderMode = static_cast<int>(std::clamp(operands.back().num, 0.0, 7.0));
    }
  }
}

void ApplyTextPositionOp(std::string_view op, StreamCursorState* cursor) {
  if (op == "Tm" && cursor->operands.size() >= 6u) {
    const std::size_t b = cursor->operands.size() - 6u;
    if (!AllNumbers(cursor->operands, b, 6u)) {
      return;
    }
    Transform2d m;
    for (std::size_t i = 0u; i < 6u; ++i) {
      m.data[i] = cursor->operands[b + i].num;
    }
    if (IsFiniteTransform(m)) {
      cursor->textMatrix = m;
      cursor->textLineMatrix = m;
    }
    return;
  }
  if (op == "T*") {
    cursor->textLineMatrix =
        Transform2d::Translate(0.0, -cursor->state.textLeading) * cursor->textLineMatrix;
    cursor->textMatrix = cursor->textLineMatrix;
    return;
  }
  double tx = 0.0;
  double ty = 0.0;
  if (PopCoords(cursor->operands, &tx, &ty)) {
    if (op == "TD") {
      cursor->state.textLeading = -ty;
    }
    cursor->textLineMatrix = Transform2d::Translate(tx, ty) * cursor->textLineMatrix;
    cursor->textMatrix = cursor->textLineMatrix;
  }
}

struct TextPaintFlags {
  bool doFill = false;
  bool doStroke = false;
};

TextPaintFlags ComputeTextPaintFlags(const GraphicsState& state) {
  const int mode = state.textRenderMode;
  return TextPaintFlags{
      .doFill = (mode == 0 || mode == 2 || mode == 4 || mode == 6) &&
                !state.fillColorSpace.isNoneSeparation,
      .doStroke = (mode == 1 || mode == 2 || mode == 5 || mode == 6) &&
                  !state.strokeColorSpace.isNoneSeparation,
  };
}

double TextStrokeInverseScale(const Transform2d& textMatrix) {
  const double det =
      std::abs(textMatrix.data[0] * textMatrix.data[3] - textMatrix.data[1] * textMatrix.data[2]);
  const double scale = std::sqrt(det);
  return (std::isfinite(scale) && scale > kNearZero) ? (1.0 / scale) : 1.0;
}

class Converter {
public:
  Converter(const PdfDocument& doc, const AiImportLimits& limits, XMLDocument* xmlDoc,
            XMLNode* svgRoot, double pageWidth, double pageHeight,
            std::vector<AiImportWarning>* warnings)
      : doc_(doc),
        limits_(limits),
        xmlDoc_(xmlDoc),
        pageWidth_(pageWidth),
        pageHeight_(pageHeight),
        warnings_(warnings),
        fontCache_(doc, limits, warnings),
        ocState_(doc),
        outputBudget_{.maxBytes = limits.maxSvgOutputBytes},
        remainingTextInputBytes_(limits.maxSvgOutputBytes >
                                         std::numeric_limits<std::size_t>::max() / 2u
                                     ? limits.maxSvgOutputBytes
                                     : std::max<std::size_t>(limits.maxSvgOutputBytes * 2u, 1024u)),
        remainingFunctionValues_(
            limits.maxArrayElements > std::numeric_limits<std::size_t>::max() / 4u
                ? limits.maxArrayElements
                : std::max<std::size_t>(limits.maxArrayElements * 4u, 4'096u)) {
    layerStack_.push_back(LayerFrame{.node = *svgRoot});
  }

  Expected<void, AiImportError> executeStream(std::span<const uint8_t> bytes,
                                              const PdfDict& resources,
                                              const GraphicsState& initialState,
                                              std::size_t depth) {
    if (depth > limits_.maxNestingDepth) {
      return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                      "Content stream nesting exceeds limit", 0u});
    }
    StreamCursorState cursor{
        .state = initialState, .entryLayers = layerStack_.size(), .entryClips = clipStack_.size()};
    std::size_t pos = 0u;
    while (pos < bytes.size()) {
      auto tok = ReadNextPdfToken(bytes, &pos, limits_);
      if (!tok) {
        return Unexpected(tok.error());
      }
      if (tok->kind == PdfToken::Kind::Eof) {
        break;
      }
      if (auto ok = consumeToken(bytes, &pos, &*tok, resources, &cursor, depth); !ok) {
        return ok;
      }
    }
    while (layerStack_.size() > cursor.entryLayers) {
      layerStack_.pop_back();
    }
    while (clipStack_.size() > cursor.entryClips) {
      clipStack_.pop_back();
    }
    return {};
  }

private:
  struct LayerFrame {
    XMLNode node;
    std::vector<std::pair<std::string, XMLNode>> openClipChain;
  };

  struct ActiveClip {
    std::string clipId;
    std::size_t saveDepth = 0u;
    bool isEmpty = false;
  };

  bool hasEmptyClip() const {
    return std::any_of(clipStack_.begin(), clipStack_.end(),
                       [](const ActiveClip& clip) { return clip.isEmpty; });
  }

  std::size_t matchingClipPrefix(const LayerFrame& layer) const {
    const std::size_t limit = std::min(layer.openClipChain.size(), clipStack_.size());
    std::size_t match = 0u;
    while (match < limit && layer.openClipChain[match].first == clipStack_[match].clipId) {
      ++match;
    }
    return match;
  }

  Expected<void, AiImportError> appendLeafToActiveParent(XMLNode child, std::size_t offset) {
    if (hasEmptyClip()) {
      return {};
    }
    LayerFrame& layer = layerStack_.back();
    const std::size_t keep = matchingClipPrefix(layer);
    while (layer.openClipChain.size() > keep) {
      layer.openClipChain.pop_back();
    }
    for (std::size_t i = layer.openClipChain.size(); i < clipStack_.size(); ++i) {
      if (elementCount_ >= limits_.maxElements) {
        return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                        "Generated SVG element count exceeds limit", offset});
      }
      if (auto ok = ChargeSvgBytes(24u, offset, &outputBudget_); !ok) {
        return ok;
      }
      XMLNode clipGroup = XMLNode::CreateElementNode(*xmlDoc_, "g");
      const std::string& clipId = clipStack_[i].clipId;
      if (auto ok = setChargedAttr(&clipGroup, "clip-path", "url(#" + clipId + ")", offset); !ok) {
        return ok;
      }
      XMLNode& parent =
          layer.openClipChain.empty() ? layer.node : layer.openClipChain.back().second;
      (void)parent.appendChild(clipGroup);
      ++elementCount_;
      layer.openClipChain.emplace_back(clipId, std::move(clipGroup));
    }
    if (elementCount_ >= limits_.maxElements) {
      return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                      "Generated SVG element count exceeds limit", offset});
    }
    XMLNode& parent = layer.openClipChain.empty() ? layer.node : layer.openClipChain.back().second;
    (void)parent.appendChild(child);
    ++elementCount_;
    return {};
  }

  bool hasNestingCapacity() const {
    return clipStack_.size() < limits_.maxNestingDepth &&
           layerStack_.size() < limits_.maxNestingDepth - clipStack_.size();
  }

  XMLNode* ensureDefs() {
    if (!defsNode_.has_value()) {
      XMLNode defs = XMLNode::CreateElementNode(*xmlDoc_, "defs");
      (void)layerStack_.front().node.appendChild(defs);
      defsNode_.emplace(std::move(defs));
      ++elementCount_;
    }
    return &(*defsNode_);
  }

  Expected<void, AiImportError> consumeToken(std::span<const uint8_t> bytes, std::size_t* pos,
                                             PdfToken* tok, const PdfDict& resources,
                                             StreamCursorState* cursor, std::size_t depth) {
    if (tok->kind == PdfToken::Kind::NumberInt || tok->kind == PdfToken::Kind::NumberReal) {
      const double val =
          tok->kind == PdfToken::Kind::NumberInt ? static_cast<double>(tok->intVal) : tok->realVal;
      return PushOperand(&cursor->operands, Operand{.kind = Operand::Kind::Number, .num = val},
                         tok->offset);
    }
    if (tok->kind == PdfToken::Kind::Name || tok->kind == PdfToken::Kind::String) {
      const Operand::Kind kind =
          tok->kind == PdfToken::Kind::Name ? Operand::Kind::Name : Operand::Kind::String;
      return PushOperand(&cursor->operands, Operand{.kind = kind, .text = std::move(tok->text)},
                         tok->offset);
    }
    if (tok->kind == PdfToken::Kind::ArrayStart) {
      return ConsumeArrayOperand(bytes, pos, limits_, &cursor->operands, &operatorCount_);
    }
    if (tok->kind == PdfToken::Kind::DictStart) {
      return ConsumeDictOperand(bytes, pos, limits_, &cursor->operands, &operatorCount_);
    }
    if (tok->kind != PdfToken::Kind::Keyword) {
      return {};
    }
    if (++operatorCount_ > limits_.maxOperators) {
      return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                      "Content stream operator count exceeds limit", tok->offset});
    }
    auto status = dispatchOperator(tok->text, tok->offset, resources, cursor, depth);
    cursor->operands.clear();
    return status;
  }

  UTILS_NOINLINE Expected<void, AiImportError> dispatchOperator(std::string_view op,
                                                                std::size_t offset,
                                                                const PdfDict& resources,
                                                                StreamCursorState* cursor,
                                                                std::size_t depth) {
    if (IsOneOf(op,
                {"BT", "ET", "Tm", "Td", "TD", "T*", "Tf", "TL", "Tr", "Tj", "TJ", "'", "\""})) {
      return handleTextOp(op, offset, resources, cursor);
    }
    if (IsOneOf(op, {"BMC", "BDC", "EMC"})) {
      return handleMarkedContentOp(op, offset, resources, cursor);
    }
    if (IsOneOf(op, {"q", "Q", "cm"})) {
      return handleGraphicsStateOp(op, offset, cursor);
    }
    if (IsOneOf(op, {"m", "l", "c", "v", "y", "h", "re"})) {
      return handlePathOp(op, offset, cursor);
    }
    if (IsOneOf(op, {"W", "W*"})) {
      cursor->pendingClipRule = (op == "W*") ? ClipRule::EvenOdd : ClipRule::NonZero;
      return {};
    }
    if (IsOneOf(op, {"S", "s", "f", "F", "f*", "B", "B*", "b", "b*", "n"})) {
      return handlePaintOp(op, offset, cursor);
    }
    return dispatchStyleOrResourceOp(op, offset, resources, cursor, depth);
  }

  UTILS_NOINLINE Expected<void, AiImportError> dispatchStyleOrResourceOp(std::string_view op,
                                                                         std::size_t offset,
                                                                         const PdfDict& resources,
                                                                         StreamCursorState* cursor,
                                                                         std::size_t depth) {
    if (IsOneOf(op, {"w", "J", "j", "M", "d"})) {
      ApplyStrokeOperator(op, cursor->operands, &cursor->state);
    } else if (IsOneOf(op, {"g", "G", "rg", "RG", "k", "K"})) {
      return ApplyDeviceColorOp(doc_, resources, op, cursor->operands, limits_,
                                &remainingFunctionValues_, &cursor->state);
    } else if (IsOneOf(op, {"cs", "CS", "sc", "SC", "scn", "SCN"})) {
      return ApplySpaceOrGenericColorOp(doc_, resources, op, cursor->operands, limits_,
                                        &remainingFunctionValues_, &cursor->state, warnings_);
    } else if (op == "gs") {
      ApplyExtGStateOp(doc_, resources, cursor->operands, &cursor->state);
    } else if (op == "sh" && !cursor->operands.empty() &&
               cursor->operands.back().kind == Operand::Kind::Name) {
      return emitShading(cursor->operands.back().text, offset, resources, cursor->state);
    } else if (op == "Do" && !cursor->operands.empty() &&
               cursor->operands.back().kind == Operand::Kind::Name) {
      return executeXObject(cursor->operands.back().text, offset, resources, cursor->state,
                            depth + 1u);
    }
    return {};
  }

  UTILS_NOINLINE Expected<void, AiImportError> openOptionalContentLayer(std::string_view name,
                                                                        bool visible,
                                                                        std::size_t offset,
                                                                        StreamCursorState* cursor) {
    if (!hasNestingCapacity()) {
      return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                      "Clip/layer container nesting exceeds limit", offset});
    }
    if (elementCount_ >= limits_.maxElements) {
      return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                      "Generated SVG element count exceeds limit", offset});
    }
    if (auto ok = ChargeSvgBytes(8u, offset, &outputBudget_); !ok) {
      return ok;
    }
    XMLNode g = XMLNode::CreateElementNode(*xmlDoc_, "g");
    if (auto ok = setChargedAttr(&g, "id", SanitizeSvgLayerId(name, &usedIds_, &layerIdNextSuffix_),
                                 offset);
        !ok) {
      return ok;
    }
    if (!visible) {
      if (auto ok = setChargedAttr(&g, "display", "none", offset); !ok) {
        return ok;
      }
    }
    layerStack_.back().openClipChain.clear();
    (void)layerStack_.back().node.appendChild(g);
    ++elementCount_;
    layerStack_.push_back(LayerFrame{.node = std::move(g)});
    cursor->markedContentOpenedLayer.push_back(true);
    return {};
  }

  UTILS_NOINLINE Expected<void, AiImportError> handleMarkedContentOp(std::string_view op,
                                                                     std::size_t offset,
                                                                     const PdfDict& resources,
                                                                     StreamCursorState* cursor) {
    if (op == "EMC") {
      closeMarkedContent(cursor);
      return {};
    }
    if (cursor->markedContentOpenedLayer.size() >= limits_.maxNestingDepth) {
      return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                      "Marked content nesting exceeds limit", offset});
    }
    if (op == "BDC" && cursor->operands.size() >= 2u &&
        cursor->operands[cursor->operands.size() - 2u].kind == Operand::Kind::Name &&
        cursor->operands[cursor->operands.size() - 2u].text == "OC" &&
        cursor->operands.back().kind == Operand::Kind::Name) {
      auto layerRes = ocState_.resolveLayer(doc_, cursor->operands.back().text, resources);
      if (!layerRes.has_value()) {
        return Unexpected(layerRes.error());
      }
      if (layerRes->has_value()) {
        return openOptionalContentLayer((*layerRes)->name, (*layerRes)->visible, offset, cursor);
      }
    }
    cursor->markedContentOpenedLayer.push_back(false);
    return {};
  }

  void closeMarkedContent(StreamCursorState* cursor) {
    if (cursor->markedContentOpenedLayer.empty()) {
      return;
    }
    const bool openedLayer = cursor->markedContentOpenedLayer.back();
    cursor->markedContentOpenedLayer.pop_back();
    if (openedLayer && layerStack_.size() > cursor->entryLayers) {
      layerStack_.pop_back();
    }
  }

  std::string allocateUniqueId(std::string_view prefix, std::size_t* counter) {
    while (true) {
      std::string id(prefix);
      id.append(std::to_string(++(*counter)));
      if (usedIds_.insert(id).second) {
        return id;
      }
    }
  }

  void unwindClipsAboveSaveDepth(std::size_t restoredSaveDepth, std::size_t entryClips) {
    // INVARIANT: Never unwind past the current stream's entry clips so a Form XObject's
    // balanced `q`/`Q` cannot pop the caller's active clipping path.
    while (clipStack_.size() > entryClips && clipStack_.back().saveDepth > restoredSaveDepth) {
      clipStack_.pop_back();
    }
  }

  UTILS_NOINLINE Expected<void, AiImportError> handleGraphicsStateOp(std::string_view op,
                                                                     std::size_t offset,
                                                                     StreamCursorState* cursor) {
    if (op == "q") {
      if (cursor->stateStack.size() >= limits_.maxNestingDepth) {
        return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                        "Graphics state stack exceeds depth limit", offset});
      }
      cursor->stateStack.push_back(cursor->state);
    } else if (op == "Q") {
      if (!cursor->stateStack.empty()) {
        cursor->state = std::move(cursor->stateStack.back());
        cursor->stateStack.pop_back();
      }
      unwindClipsAboveSaveDepth(cursor->stateStack.size(), cursor->entryClips);
    } else {
      ApplyStateConcatMatrix(cursor->operands, &cursor->state);
    }
    return {};
  }

  Expected<void, AiImportError> appendMoveOrLine(bool isMove, std::size_t offset,
                                                 StreamCursorState* cursor) {
    double x = 0.0;
    double y = 0.0;
    if ((!isMove && !cursor->hasCurrentPoint) || !PopCoords(cursor->operands, &x, &y)) {
      return {};
    }
    if (auto ok = reserveSegment(offset); !ok) {
      return ok;
    }
    cursor->currentPoint = ToPathSpace(Vector2d(x, y), cursor);
    if (isMove) {
      cursor->subpathStart = cursor->currentPoint;
      cursor->hasCurrentPoint = true;
    }
    cursor->path.push_back(PathCmd{.kind = isMove ? PathCmd::Kind::MoveTo : PathCmd::Kind::LineTo,
                                   .p1 = cursor->currentPoint});
    return {};
  }

  Expected<void, AiImportError> appendCubic(std::size_t count, bool implicitFirst,
                                            std::size_t offset, StreamCursorState* cursor) {
    if (!cursor->hasCurrentPoint || cursor->operands.size() < count ||
        !AllNumbers(cursor->operands, cursor->operands.size() - count, count)) {
      return {};
    }
    if (auto ok = reserveSegment(offset); !ok) {
      return ok;
    }
    const std::size_t b = cursor->operands.size() - count;
    const std::size_t mid = implicitFirst ? b : b + 2u;
    const bool duplicateEnd = (count == 4u && !implicitFirst);
    const Vector2d rawP2 =
        duplicateEnd ? Vector2d(cursor->operands[b + 2u].num, cursor->operands[b + 3u].num)
                     : Vector2d(cursor->operands[mid].num, cursor->operands[mid + 1u].num);
    const Vector2d rawP3 =
        duplicateEnd ? rawP2
                     : Vector2d(cursor->operands[mid + 2u].num, cursor->operands[mid + 3u].num);
    // INVARIANT: Transform rawP2/rawP3 before reading `cursor->currentPoint` so a mid-path `cm`
    // freezes `currentPoint` into SVG root space first when `implicitFirst` is true (`v`).
    const Vector2d p2 = ToPathSpace(rawP2, cursor);
    const Vector2d p3 = ToPathSpace(rawP3, cursor);
    const Vector2d p1 =
        implicitFirst
            ? cursor->currentPoint
            : ToPathSpace(Vector2d(cursor->operands[b].num, cursor->operands[b + 1u].num), cursor);
    cursor->path.push_back(PathCmd{.kind = PathCmd::Kind::CubicTo, .p1 = p1, .p2 = p2, .p3 = p3});
    cursor->currentPoint = p3;
    return {};
  }

  Expected<void, AiImportError> appendRect(std::size_t offset, StreamCursorState* cursor) {
    if (cursor->operands.size() < 4u) {
      return {};
    }
    const std::size_t b = cursor->operands.size() - 4u;
    if (!AllNumbers(cursor->operands, b, 4u)) {
      return {};
    }
    if (limits_.maxPathSegments < 5u || totalPathSegments_ > limits_.maxPathSegments - 5u) {
      return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                      "Path segment count exceeds limit", offset});
    }
    const double x = cursor->operands[b].num;
    const double y = cursor->operands[b + 1u].num;
    const double w = cursor->operands[b + 2u].num;
    const double h = cursor->operands[b + 3u].num;
    if (!std::isfinite(x + w) || !std::isfinite(y + h)) {
      return {};
    }
    totalPathSegments_ += 5u;
    const Vector2d p0 = ToPathSpace(Vector2d(x, y), cursor);
    cursor->path.push_back(PathCmd{.kind = PathCmd::Kind::MoveTo, .p1 = p0});
    cursor->path.push_back(
        PathCmd{.kind = PathCmd::Kind::LineTo, .p1 = ToPathSpace(Vector2d(x + w, y), cursor)});
    cursor->path.push_back(
        PathCmd{.kind = PathCmd::Kind::LineTo, .p1 = ToPathSpace(Vector2d(x + w, y + h), cursor)});
    cursor->path.push_back(
        PathCmd{.kind = PathCmd::Kind::LineTo, .p1 = ToPathSpace(Vector2d(x, y + h), cursor)});
    cursor->path.push_back(PathCmd{.kind = PathCmd::Kind::Close});
    cursor->currentPoint = p0;
    cursor->subpathStart = p0;
    cursor->hasCurrentPoint = true;
    return {};
  }

  UTILS_NOINLINE Expected<void, AiImportError> handlePathOp(std::string_view op, std::size_t offset,
                                                            StreamCursorState* cursor) {
    if (IsOneOf(op, {"m", "l"})) {
      return appendMoveOrLine(op == "m", offset, cursor);
    }
    if (op == "c") {
      return appendCubic(6u, false, offset, cursor);
    }
    if (op == "v") {
      return appendCubic(4u, true, offset, cursor);
    }
    if (op == "y") {
      return appendCubic(4u, false, offset, cursor);
    }
    if (op == "h" && cursor->hasCurrentPoint) {
      if (auto ok = reserveSegment(offset); !ok) {
        return ok;
      }
      cursor->path.push_back(PathCmd{.kind = PathCmd::Kind::Close});
      cursor->currentPoint = cursor->subpathStart;
      return {};
    }
    if (op == "re") {
      return appendRect(offset, cursor);
    }
    return {};
  }

  Expected<void, AiImportError> emitPaintedPath(std::string_view op, std::size_t offset,
                                                const StreamCursorState& cursor) {
    if (op == "n" || cursor.path.empty()) {
      return {};
    }
    const bool wantFill = IsOneOf(op, {"f", "F", "f*", "B", "B*", "b", "b*"}) &&
                          !cursor.state.fillColorSpace.isNoneSeparation;
    const bool wantStroke = IsOneOf(op, {"S", "s", "B", "B*", "b", "b*"}) &&
                            !cursor.state.strokeColorSpace.isNoneSeparation;
    if (!wantFill && !wantStroke) {
      return {};
    }
    if (elementCount_ >= limits_.maxElements) {
      return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                      "Generated SVG element count exceeds limit", offset});
    }
    return emitPath(cursor, wantFill, wantStroke, IsOneOf(op, {"f*", "B*", "b*"}), offset);
  }

  static Expected<void, AiImportError> PopulateClipPathNode(XMLNode* pathNode,
                                                            const StreamCursorState& cursor,
                                                            std::size_t offset,
                                                            SvgOutputBudget* budget) {
    const Transform2d pathTransform = cursor.hasPathCtm ? cursor.pathCtm : cursor.state.svgFromUser;
    double uniformScale = 1.0;
    const bool foldTransform = IsAxisAlignedUniformScale(pathTransform, &uniformScale);
    if (cursor.pathHasUniformCtm) {
      if (auto ok = SetChargedAttr(pathNode, "d",
                                   BuildPathData(cursor.path, pathTransform, foldTransform), offset,
                                   budget);
          !ok) {
        return ok;
      }
      if (!foldTransform && !pathTransform.isIdentity()) {
        if (auto ok = SetChargedAttr(pathNode, "transform", toSVGTransformString(pathTransform),
                                     offset, budget);
            !ok) {
          return ok;
        }
      }
    } else if (auto ok = SetChargedAttr(
                   pathNode, "d", BuildPathData(cursor.path, Transform2d{}, false), offset, budget);
               !ok) {
      return ok;
    }
    if (cursor.pendingClipRule == ClipRule::EvenOdd) {
      return SetChargedAttr(pathNode, "clip-rule", "evenodd", offset, budget);
    }
    return {};
  }

  UTILS_NOINLINE Expected<void, AiImportError> pushPendingClip(std::size_t offset,
                                                               StreamCursorState* cursor) {
    if (cursor->pendingClipRule == ClipRule::None) {
      return {};
    }
    if (!hasNestingCapacity()) {
      return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                      "Clip/layer container nesting exceeds limit", offset});
    }
    if (cursor->path.empty()) {
      clipStack_.push_back(
          ActiveClip{.clipId = "", .saveDepth = cursor->stateStack.size(), .isEmpty = true});
      cursor->pendingClipRule = ClipRule::None;
      return {};
    }
    if (!reserveElements(defsNode_.has_value() ? 2u : 3u)) {
      return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                      "Generated SVG element count exceeds limit", offset});
    }
    if (auto ok = ChargeSvgBytes(8u, offset, &outputBudget_); !ok) {
      return ok;
    }
    const std::string clipId = allocateUniqueId("clip", &clipCounter_);
    XMLNode clipNode = XMLNode::CreateElementNode(*xmlDoc_, "clipPath");
    if (auto ok = setChargedAttr(&clipNode, "id", clipId, offset); !ok) {
      return ok;
    }
    XMLNode pathNode = XMLNode::CreateElementNode(*xmlDoc_, "path");
    if (auto ok = PopulateClipPathNode(&pathNode, *cursor, offset, &outputBudget_); !ok) {
      return ok;
    }
    (void)clipNode.appendChild(pathNode);
    (void)ensureDefs()->appendChild(clipNode);
    elementCount_ += 2u;
    clipStack_.push_back(ActiveClip{.clipId = clipId, .saveDepth = cursor->stateStack.size()});
    cursor->pendingClipRule = ClipRule::None;
    return {};
  }

  UTILS_NOINLINE Expected<void, AiImportError> handlePaintOp(std::string_view op,
                                                             std::size_t offset,
                                                             StreamCursorState* cursor) {
    if (IsOneOf(op, {"s", "b", "b*"}) && cursor->hasCurrentPoint && !cursor->path.empty() &&
        cursor->path.back().kind != PathCmd::Kind::Close) {
      if (auto ok = reserveSegment(offset); !ok) {
        return ok;
      }
      cursor->path.push_back(PathCmd{.kind = PathCmd::Kind::Close});
    }
    // SPEC: PDF installs `W`/`W*` clipping after painting the current path.
    auto res = emitPaintedPath(op, offset, *cursor);
    if (res) {
      res = pushPendingClip(offset, cursor);
    }
    cursor->path.clear();
    cursor->hasCurrentPoint = false;
    cursor->hasPathCtm = false;
    cursor->pathHasUniformCtm = true;
    return res;
  }

  Expected<void, AiImportError> showTextWithAdvance(std::string_view utf8, double advanceTx,
                                                    std::size_t offset, StreamCursorState* cursor) {
    auto res = emitTextString(utf8, offset, cursor);
    if (std::isfinite(advanceTx) && std::abs(advanceTx) > kNearZero) {
      cursor->textMatrix = Transform2d::Translate(advanceTx, 0.0) * cursor->textMatrix;
    }
    return res;
  }

  bool checkTextRenderMode(int mode) {
    if (mode >= 4 && !warnedTextClip_) {
      warnedTextClip_ = true;
      warnings_->push_back(
          AiImportWarning{"Text clipping mode (Tr 4-7) is not supported; clipping skipped."});
    }
    return mode != 3 && mode != 7;
  }

  Expected<void, AiImportError> applyTextFontAttrs(XMLNode* textNode, const PdfFontInfo* font,
                                                   double fontSize, std::size_t offset) {
    if (auto ok =
            SetChargedAttrs(textNode,
                            {{"x", "0"},
                             {"y", "0"},
                             {"xml:space", "preserve"},
                             {"font-family", font != nullptr ? font->familyName : "sans-serif"},
                             {"font-size", FormatDouble(std::abs(fontSize))}},
                            offset, &outputBudget_);
        !ok) {
      return ok;
    }
    if (font == nullptr) {
      return {};
    }
    if (font->fontWeight >= 700) {
      if (auto ok = setChargedAttr(textNode, "font-weight", "bold", offset); !ok) {
        return ok;
      }
    }
    if (font->fontStyle != PdfFontInfo::FontStyle::Normal) {
      const std::string_view styleAttr =
          font->fontStyle == PdfFontInfo::FontStyle::Italic ? "italic" : "oblique";
      return setChargedAttr(textNode, "font-style", styleAttr, offset);
    }
    return {};
  }

  Expected<void, AiImportError> populateTextNodeAttrs(XMLNode* textNode, std::string_view utf8,
                                                      StreamCursorState* cursor,
                                                      TextPaintFlags paint, std::size_t offset) {
    const Transform2d uprightFlip = MakeTransform(1.0, 0.0, 0.0, -1.0, 0.0, 0.0);
    const Transform2d svgFromText = uprightFlip * cursor->textMatrix * cursor->state.svgFromUser;
    if (auto ok = applyTextFontAttrs(textNode, cursor->state.activeFont.get(),
                                     cursor->state.fontSize, offset);
        !ok) {
      return ok;
    }
    if (IsFiniteTransform(svgFromText) && !svgFromText.isIdentity()) {
      if (auto ok =
              setChargedAttr(textNode, "transform", toSVGTransformString(svgFromText), offset);
          !ok) {
        return ok;
      }
    }
    if (auto ok = applyTextPaint(textNode, cursor->state, cursor->textMatrix, paint, offset); !ok) {
      return ok;
    }
    (void)textNode->appendChild(XMLNode::CreateDataNode(*xmlDoc_, utf8));
    return {};
  }

  UTILS_NOINLINE Expected<void, AiImportError> emitTextString(std::string_view utf8,
                                                              std::size_t offset,
                                                              StreamCursorState* cursor) {
    if (utf8.empty() || !checkTextRenderMode(cursor->state.textRenderMode) || hasEmptyClip()) {
      return {};
    }
    const TextPaintFlags paint = ComputeTextPaintFlags(cursor->state);
    if (!paint.doFill && !paint.doStroke) {
      return {};
    }
    if (!reserveElements(2u)) {
      return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                      "Generated SVG element count exceeds limit", offset});
    }
    if (auto ok = ChargeSvgBytes(16u + EstimatedXmlEscapedBytes(utf8), offset, &outputBudget_);
        !ok) {
      return ok;
    }
    XMLNode textNode = XMLNode::CreateElementNode(*xmlDoc_, "text");
    if (auto ok = populateTextNodeAttrs(&textNode, utf8, cursor, paint, offset); !ok) {
      return ok;
    }
    if (auto ok = appendLeafToActiveParent(std::move(textNode), offset); !ok) {
      return ok;
    }
    if (elementCount_ >= limits_.maxElements) {
      return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                      "Generated SVG element count exceeds limit", offset});
    }
    ++elementCount_;
    return {};
  }

  Expected<void, AiImportError> applyTextPaint(XMLNode* textNode, const GraphicsState& state,
                                               const Transform2d& textMatrix, TextPaintFlags paint,
                                               std::size_t offset) {
    if (auto ok = setChargedAttr(textNode, "fill",
                                 paint.doFill ? state.fillColor.toHexString() : "none", offset);
        !ok) {
      return ok;
    }
    if (paint.doStroke) {
      // SPEC: ISO 32000-1 §9.3.6 applies text stroke metrics in user space, not text space.
      const double invScale = TextStrokeInverseScale(textMatrix);
      const bool rescale = std::abs(invScale - 1.0) > kNearZero;
      if (auto ok = ApplyStrokeStyle(textNode, state, rescale, invScale, offset, &outputBudget_);
          !ok) {
        return ok;
      }
    }
    return ApplyBlendModeAndOpacity(textNode, state, paint.doFill, paint.doStroke, offset,
                                    &outputBudget_);
  }

  Expected<std::string, AiImportError> decodeTextBounded(std::string_view raw,
                                                         const PdfFontInfo* font,
                                                         std::size_t offset) {
    if (raw.size() > remainingTextInputBytes_) {
      return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                      "Decoded PDF text exceeds SVG output limit", offset});
    }
    remainingTextInputBytes_ -= raw.size();
    return PdfFontCache::decodeString(raw, font, remainingOutputBytes(), offset);
  }

  std::size_t remainingOutputBytes() const {
    return outputBudget_.maxBytes > outputBudget_.usedBytes
               ? outputBudget_.maxBytes - outputBudget_.usedBytes
               : 0u;
  }

  Expected<void, AiImportError> emitTjOperator(const Operand& arrOp, std::size_t offset,
                                               StreamCursorState* cursor) {
    const PdfFontInfo* font = cursor->state.activeFont.get();
    for (const ArrayElem& elem : arrOp.mixedArray) {
      if (elem.isString) {
        auto piece = decodeTextBounded(elem.text, font, offset);
        if (!piece) {
          return Unexpected(piece.error());
        }
        const double advanceTx =
            PdfFontCache::measureAdvance(elem.text, font, cursor->state.fontSize);
        if (auto ok = showTextWithAdvance(*piece, advanceTx, offset, cursor); !ok) {
          return ok;
        }
      } else if (std::isfinite(elem.num) && std::abs(elem.num) > kNearZero) {
        const double shiftTx = -(elem.num / 1000.0) * cursor->state.fontSize;
        if (std::isfinite(shiftTx)) {
          cursor->textMatrix = Transform2d::Translate(shiftTx, 0.0) * cursor->textMatrix;
        }
      }
    }
    return {};
  }

  Expected<void, AiImportError> emitTextOperator(std::string_view op, std::size_t offset,
                                                 StreamCursorState* cursor) {
    if (cursor->operands.empty()) {
      return {};
    }
    const Operand& back = cursor->operands.back();
    if (op == "TJ" && back.kind == Operand::Kind::Array) {
      return emitTjOperator(back, offset, cursor);
    }
    if (back.kind != Operand::Kind::String) {
      return {};
    }
    if (IsOneOf(op, {"'", "\""})) {
      cursor->textLineMatrix =
          Transform2d::Translate(0.0, -cursor->state.textLeading) * cursor->textLineMatrix;
      cursor->textMatrix = cursor->textLineMatrix;
    }
    auto decoded = decodeTextBounded(back.text, cursor->state.activeFont.get(), offset);
    if (!decoded) {
      return Unexpected(decoded.error());
    }
    const double advanceTx = PdfFontCache::measureAdvance(back.text, cursor->state.activeFont.get(),
                                                          cursor->state.fontSize);
    return showTextWithAdvance(*decoded, advanceTx, offset, cursor);
  }

  Expected<void, AiImportError> applyTextFontOp(const PdfDict& resources,
                                                StreamCursorState* cursor) {
    const auto& operands = cursor->operands;
    if (operands.size() < 2u || operands[operands.size() - 2u].kind != Operand::Kind::Name ||
        !AllNumbers(operands, operands.size() - 1u, 1u)) {
      return {};
    }
    auto fontRes = fontCache_.getFont(operands[operands.size() - 2u].text, resources);
    if (!fontRes) {
      return Unexpected(fontRes.error());
    }
    cursor->state.activeFont = std::move(*fontRes);
    cursor->state.fontSize = operands.back().num;
    return {};
  }

  UTILS_NOINLINE Expected<void, AiImportError> handleTextOp(std::string_view op, std::size_t offset,
                                                            const PdfDict& resources,
                                                            StreamCursorState* cursor) {
    if (op == "BT") {
      cursor->textMatrix = Transform2d{};
      cursor->textLineMatrix = Transform2d{};
      return {};
    }
    if (op == "ET") {
      return {};
    }
    if (op == "Tf") {
      return applyTextFontOp(resources, cursor);
    }
    if (IsOneOf(op, {"TL", "Tr"})) {
      ApplyTextStateOp(op, cursor->operands, &cursor->state);
      return {};
    }
    if (IsOneOf(op, {"Tm", "Td", "TD", "T*"})) {
      ApplyTextPositionOp(op, cursor);
      return {};
    }
    return emitTextOperator(op, offset, cursor);
  }

  Expected<void, AiImportError> emitCachedShadingStops(
      XMLNode* gradNode, const std::vector<std::pair<std::string, std::string>>& stops,
      std::size_t offset) {
    if (elementCount_ > limits_.maxElements || stops.size() > limits_.maxElements - elementCount_) {
      return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                      "Generated SVG element count exceeds limit", offset});
    }
    for (const auto& [offsetStr, colorHex] : stops) {
      if (auto ok = ChargeSvgBytes(8u, offset, &outputBudget_); !ok) {
        return ok;
      }
      XMLNode stop = XMLNode::CreateElementNode(*xmlDoc_, "stop");
      if (auto ok = SetChargedAttrs(&stop, {{"offset", offsetStr}, {"stop-color", colorHex}},
                                    offset, &outputBudget_);
          !ok) {
        return ok;
      }
      (void)gradNode->appendChild(stop);
      ++elementCount_;
    }
    return {};
  }

  std::vector<std::pair<std::string, std::string>> evaluateShadingStopList(
      const std::vector<PdfFunction>& fns, const AiColorSpace& cs, double d0, double d1) const {
    const std::size_t stopCount = std::clamp<std::size_t>(limits_.maxShadingStops, 2u, 9u);
    std::vector<std::pair<std::string, std::string>> stops;
    stops.reserve(stopCount);
    for (std::size_t i = 0u; i < stopCount; ++i) {
      const double frac = static_cast<double>(i) / static_cast<double>(stopCount - 1u);
      const double t = d0 + frac * (d1 - d0);
      const std::vector<double> comps = EvaluateShadingFunctions(fns, t, limits_);
      stops.emplace_back(FormatDouble(frac), EvaluateColor(cs, comps, limits_).toHexString());
    }
    return stops;
  }

  const PdfDict* resolveShadingDict(const std::string& name, const PdfDict& resources,
                                    std::uint32_t* objIdOut) const {
    *objIdOut = 0u;
    const PdfValue* shMapVal = resources.find("Shading");
    if (shMapVal == nullptr) {
      return nullptr;
    }
    auto shMap = doc_.resolveDict(*shMapVal);
    const PdfValue* entry = (shMap && *shMap != nullptr) ? (*shMap)->find(name) : nullptr;
    if (entry == nullptr) {
      return nullptr;
    }
    if (const PdfRef* ref = entry->asRef()) {
      *objIdOut = ref->objNum;
    }
    auto shDict = doc_.resolveDict(*entry);
    return (shDict && *shDict != nullptr) ? *shDict : nullptr;
  }

  static Expected<void, AiImportError> PopulateGradientGeometry(XMLNode* gradNode, bool isAxial,
                                                                const std::vector<double>& coords,
                                                                const Transform2d& svgFromUser,
                                                                bool applyGradientTransform,
                                                                std::size_t offset,
                                                                SvgOutputBudget* budget) {
    if (applyGradientTransform && IsFiniteTransform(svgFromUser) && !svgFromUser.isIdentity()) {
      if (auto ok = SetChargedAttr(gradNode, "gradientTransform", toSVGTransformString(svgFromUser),
                                   offset, budget);
          !ok) {
        return ok;
      }
    }
    if (isAxial) {
      return SetChargedAttrs(gradNode,
                             {{"x1", FormatDouble(coords[0])},
                              {"y1", FormatDouble(coords[1])},
                              {"x2", FormatDouble(coords[2])},
                              {"y2", FormatDouble(coords[3])}},
                             offset, budget);
    }
    if (coords[2] > kNearZero) {
      if (auto ok = SetChargedAttr(gradNode, "fr", FormatDouble(coords[2]), offset, budget); !ok) {
        return ok;
      }
    }
    return SetChargedAttrs(gradNode,
                           {{"fx", FormatDouble(coords[0])},
                            {"fy", FormatDouble(coords[1])},
                            {"cx", FormatDouble(coords[3])},
                            {"cy", FormatDouble(coords[4])},
                            {"r", FormatDouble(std::max(0.0, coords[5]))}},
                           offset, budget);
  }

  bool reserveElements(std::size_t count) const {
    return limits_.maxElements >= count && elementCount_ <= limits_.maxElements - count;
  }

  Expected<void, AiImportError> appendShadingShapeWithBBox(XMLNode shape,
                                                           const std::string& bboxClipPath,
                                                           const GraphicsState& state,
                                                           std::size_t offset) {
    if (bboxClipPath.empty()) {
      return appendLeafToActiveParent(std::move(shape), offset);
    }
    if (!reserveElements(defsNode_.has_value() ? 4u : 5u)) {
      return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                      "Generated SVG element count exceeds limit", offset});
    }
    if (auto ok = ChargeSvgBytes(32u, offset, &outputBudget_); !ok) {
      return ok;
    }
    const std::string clipId = allocateUniqueId("clip", &clipCounter_);
    XMLNode clipNode = XMLNode::CreateElementNode(*xmlDoc_, "clipPath");
    if (auto ok = setChargedAttr(&clipNode, "id", clipId, offset); !ok) {
      return ok;
    }
    XMLNode pathNode = XMLNode::CreateElementNode(*xmlDoc_, "path");
    if (auto ok = setChargedAttr(&pathNode, "d", bboxClipPath, offset); !ok) {
      return ok;
    }
    if (IsFiniteTransform(state.svgFromUser) && !state.svgFromUser.isIdentity()) {
      if (auto ok = setChargedAttr(&pathNode, "transform", toSVGTransformString(state.svgFromUser),
                                   offset);
          !ok) {
        return ok;
      }
    }
    (void)clipNode.appendChild(pathNode);
    (void)ensureDefs()->appendChild(clipNode);
    elementCount_ += 2u;
    XMLNode clipGroup = XMLNode::CreateElementNode(*xmlDoc_, "g");
    if (auto ok = setChargedAttr(&clipGroup, "clip-path", "url(#" + clipId + ")", offset); !ok) {
      return ok;
    }
    (void)clipGroup.appendChild(shape);
    return appendLeafToActiveParent(std::move(clipGroup), offset);
  }

  Expected<void, AiImportError> populateGradientShapeAttrs(
      XMLNode* shape, const std::string& gradId, const GraphicsState& state, bool boundedShading,
      const std::string& boundedPath, bool evenOdd, std::size_t offset) {
    if (!boundedShading) {
      return SetChargedAttrs(shape,
                             {{"x", "0"},
                              {"y", "0"},
                              {"width", FormatDouble(pageWidth_)},
                              {"height", FormatDouble(pageHeight_)},
                              {"fill", "url(#" + gradId + ")"}},
                             offset, &outputBudget_);
    }
    Expected<void, AiImportError> attrRes = SetChargedAttrs(
        shape, {{"d", boundedPath}, {"fill", "url(#" + gradId + ")"}}, offset, &outputBudget_);
    if (attrRes && evenOdd) {
      attrRes = setChargedAttr(shape, "fill-rule", "evenodd", offset);
    }
    if (attrRes && IsFiniteTransform(state.svgFromUser) && !state.svgFromUser.isIdentity()) {
      attrRes = setChargedAttr(shape, "transform", toSVGTransformString(state.svgFromUser), offset);
    }
    return attrRes;
  }

  Expected<void, AiImportError> emitGradientShapeNode(const std::string& gradId,
                                                      const GraphicsState& state,
                                                      bool boundedShading,
                                                      const std::string& boundedPath, bool evenOdd,
                                                      const std::string& bboxClipPath,
                                                      std::size_t offset) {
    XMLNode shape = XMLNode::CreateElementNode(*xmlDoc_, boundedShading ? "path" : "rect");
    if (auto ok = populateGradientShapeAttrs(&shape, gradId, state, boundedShading, boundedPath,
                                             evenOdd, offset);
        !ok) {
      return ok;
    }
    if (auto ok = ApplyBlendModeAndOpacity(&shape, state, true, false, offset, &outputBudget_);
        !ok) {
      return ok;
    }
    if (auto ok = appendShadingShapeWithBBox(std::move(shape), bboxClipPath, state, offset); !ok) {
      return ok;
    }
    if (!bboxClipPath.empty()) {
      ++elementCount_;
    }
    return {};
  }

  Expected<void, AiImportError> buildGradientNode(XMLNode* gradNode, const CachedShading& shading,
                                                  const std::string& gradId,
                                                  const GraphicsState& state,
                                                  bool applyGradientTransform, std::size_t offset) {
    if (auto ok = ChargeSvgBytes(48u, offset, &outputBudget_); !ok) {
      return ok;
    }
    if (auto ok = SetChargedAttrs(gradNode, {{"id", gradId}, {"gradientUnits", "userSpaceOnUse"}},
                                  offset, &outputBudget_);
        !ok) {
      return ok;
    }
    if (auto ok = PopulateGradientGeometry(gradNode, shading.isAxial, shading.effectiveCoords,
                                           state.svgFromUser, applyGradientTransform, offset,
                                           &outputBudget_);
        !ok) {
      return ok;
    }
    return emitCachedShadingStops(gradNode, shading.stops, offset);
  }

  bool resolveCachedShadingGeometry(const CachedShading& shading, const GraphicsState& state,
                                    bool* boundedOut, std::string* pathOut, bool* evenOddOut,
                                    std::string* bboxClipOut) const {
    *boundedOut = !(shading.extendStart && shading.extendEnd);
    if (*boundedOut) {
      bool unsupportedNonNested = false;
      auto maybePath = ComputeShadingExtendPath(
          shading.isAxial, shading.effectiveCoords, shading.extendStart, shading.extendEnd,
          state.svgFromUser, pageWidth_, pageHeight_, evenOddOut, &unsupportedNonNested);
      if (!maybePath.has_value()) {
        if (unsupportedNonNested) {
          warnings_->push_back(AiImportWarning{"Skipped unsupported non-nested radial shading."});
        }
        return false;
      }
      *pathOut = std::move(*maybePath);
    }
    if (!shading.bboxPath.has_value()) {
      return true;
    }
    if (*boundedOut) {
      *bboxClipOut = *shading.bboxPath;
    } else {
      *boundedOut = true;
      *pathOut = *shading.bboxPath;
      *evenOddOut = false;
    }
    return true;
  }

  UTILS_NOINLINE Expected<void, AiImportError> emitParsedShading(const CachedShading& shading,
                                                                 const GraphicsState& state,
                                                                 std::size_t offset) {
    if (shading.skip) {
      return {};
    }
    bool bounded = false;
    std::string boundedPath;
    bool evenOdd = false;
    std::string bboxClipPath;
    if (!resolveCachedShadingGeometry(shading, state, &bounded, &boundedPath, &evenOdd,
                                      &bboxClipPath)) {
      return {};
    }
    const std::string gradId = allocateUniqueId("grad", &gradCounter_);
    XMLNode gradNode =
        XMLNode::CreateElementNode(*xmlDoc_, shading.isAxial ? "linearGradient" : "radialGradient");
    if (auto ok = buildGradientNode(&gradNode, shading, gradId, state, !bounded, offset); !ok) {
      return ok;
    }
    if (!reserveElements(defsNode_.has_value() ? 2u : 3u)) {
      return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                      "Generated SVG element count exceeds limit", offset});
    }
    (void)ensureDefs()->appendChild(gradNode);
    ++elementCount_;
    return emitGradientShapeNode(gradId, state, bounded, boundedPath, evenOdd, bboxClipPath,
                                 offset);
  }

  Expected<CachedShading, AiImportError> parseShadingFields(const PdfDict& shDict, bool isAxial,
                                                            const std::vector<double>& coords,
                                                            const PdfDict& resources,
                                                            std::optional<std::string> bboxPath) {
    const PdfValue* csVal = shDict.find("ColorSpace");
    const PdfValue* fnVal = shDict.find("Function");
    if (csVal == nullptr || fnVal == nullptr) {
      return CachedShading{.skip = true};
    }
    auto cs = ParseColorSpace(doc_, *csVal, resources, 0u, &remainingFunctionValues_);
    if (!cs) {
      if (cs.error().code == AiImportErrorCode::LimitExceeded) {
        return Unexpected(cs.error());
      }
      warnings_->push_back(AiImportWarning{"Skipped invalid PDF shading color or function."});
      return CachedShading{.skip = true};
    }
    if (cs->isNoneSeparation) {
      return CachedShading{.skip = true};
    }
    auto fns = ParseShadingFunctions(doc_, *fnVal, cs->componentCount, &remainingFunctionValues_);
    if (!fns) {
      if (fns.error().code == AiImportErrorCode::LimitExceeded) {
        return Unexpected(fns.error());
      }
      warnings_->push_back(AiImportWarning{"Skipped invalid PDF shading color or function."});
      return CachedShading{.skip = true};
    }
    bool reverseShading = false;
    std::vector<double> effectiveCoords = NormalizeShadingCoords(isAxial, coords, &reverseShading);
    auto [extendStart, extendEnd] = ReadShadingExtend(doc_, shDict);
    const std::vector<double> domain = ReadPdfDoubleArray(doc_, shDict.find("Domain"));
    double d0 = domain.size() == 2u ? domain[0] : 0.0;
    double d1 = domain.size() == 2u ? domain[1] : 1.0;
    if (reverseShading) {
      std::swap(extendStart, extendEnd);
      std::swap(d0, d1);
    }
    return CachedShading{.isAxial = isAxial,
                         .effectiveCoords = std::move(effectiveCoords),
                         .extendStart = extendStart,
                         .extendEnd = extendEnd,
                         .bboxPath = std::move(bboxPath),
                         .stops = evaluateShadingStopList(*fns, *cs, d0, d1)};
  }

  UTILS_NOINLINE Expected<CachedShading, AiImportError> parseShadingDict(const PdfDict& shDict,
                                                                         const PdfDict& resources) {
    const auto typeOpt = ResolveFiniteDouble(doc_, shDict.find("ShadingType"));
    if (!typeOpt.has_value() || (*typeOpt != 2.0 && *typeOpt != 3.0)) {
      warnings_->push_back(AiImportWarning{"Skipped unsupported PDF shading type."});
      return CachedShading{.skip = true};
    }
    const std::vector<double> coords = ReadPdfDoubleArray(doc_, shDict.find("Coords"));
    const bool isAxial = (*typeOpt == 2.0);
    if (coords.size() != (isAxial ? 4u : 6u)) {
      return CachedShading{.skip = true};
    }
    bool bboxValid = true;
    bool bboxEmpty = false;
    auto bboxPath = ReadShadingBBoxPath(doc_, shDict, &bboxValid, &bboxEmpty);
    if (!bboxValid) {
      warnings_->push_back(AiImportWarning{"Skipped PDF shading with invalid /BBox."});
      return CachedShading{.skip = true};
    }
    if (bboxEmpty) {
      return CachedShading{.skip = true};
    }
    return parseShadingFields(shDict, isAxial, coords, resources, std::move(bboxPath));
  }

  UTILS_NOINLINE Expected<void, AiImportError> emitShading(const std::string& name,
                                                           std::size_t offset,
                                                           const PdfDict& resources,
                                                           const GraphicsState& state) {
    if (hasEmptyClip()) {
      return {};
    }
    std::uint32_t objId = 0u;
    const PdfDict* shDict = resolveShadingDict(name, resources, &objId);
    if (shDict == nullptr) {
      return {};
    }
    const bool cacheable =
        objId != 0u && CanCacheForResources(doc_, shDict->find("ColorSpace"), resources);
    if (cacheable) {
      if (auto it = parsedShadingCache_.find(objId); it != parsedShadingCache_.end()) {
        return emitParsedShading(it->second, state, offset);
      }
    }
    auto parsed = parseShadingDict(*shDict, resources);
    if (!parsed) {
      return Unexpected(parsed.error());
    }
    if (cacheable && parsedShadingCache_.size() < kMaxCachedShadings) {
      auto [it, _] = parsedShadingCache_.emplace(objId, std::move(*parsed));
      return emitParsedShading(it->second, state, offset);
    }
    return emitParsedShading(*parsed, state, offset);
  }

  Expected<void, AiImportError> reserveSegment(std::size_t offset) {
    if (totalPathSegments_ >= limits_.maxPathSegments) {
      return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                      "Path segment count exceeds limit", offset});
    }
    ++totalPathSegments_;
    return {};
  }

  Expected<const std::vector<uint8_t>*, AiImportError> decodeFormCached(std::uint32_t objId,
                                                                        const PdfStream& stm) {
    if (objId != 0u) {
      if (auto it = decodedFormCache_.find(objId); it != decodedFormCache_.end()) {
        return &it->second;
      }
    }
    auto decoded = doc_.decodeStream(stm);
    if (!decoded) {
      return Unexpected(decoded.error());
    }
    if (objId != 0u) {
      auto [it, _] = decodedFormCache_.emplace(objId, std::move(*decoded));
      return &it->second;
    }
    lastTransientForm_ = std::move(*decoded);
    return &lastTransientForm_;
  }

  static std::string_view StreamSubtype(const PdfStream& stream UTILS_LIFETIME_BOUND) {
    const PdfValue* subtypeVal = stream.dict.find("Subtype");
    return (subtypeVal != nullptr && subtypeVal->asName() != nullptr) ? *subtypeVal->asName()
                                                                      : std::string_view{};
  }

  Expected<const PdfStream*, AiImportError> resolveXObject(const std::string& name,
                                                           const PdfDict& resources,
                                                           std::uint32_t* objIdOut) const {
    const PdfValue* xobjDictVal = resources.find("XObject");
    if (xobjDictVal == nullptr) {
      return nullptr;
    }
    auto xobjDictRes = doc_.resolveDict(*xobjDictVal);
    if (!xobjDictRes) {
      return Unexpected(xobjDictRes.error());
    }
    const PdfValue* targetVal = *xobjDictRes != nullptr ? (*xobjDictRes)->find(name) : nullptr;
    if (targetVal == nullptr) {
      return nullptr;
    }
    *objIdOut = targetVal->asRef() != nullptr ? targetVal->asRef()->objNum : 0u;
    if (*objIdOut != 0u && activeFormObjects_.count(*objIdOut) > 0u) {
      return Unexpected(
          AiImportError{AiImportErrorCode::MalformedPdf, "Recursive Form XObject detected", 0u});
    }
    return doc_.resolveStream(*targetVal);
  }

  Expected<const std::optional<std::string>*, AiImportError> resolveEncodedImageUri(
      const PdfStream& stm, std::uint32_t objId, const PdfDict& resources,
      std::optional<std::string>* transientOut) {
    const bool cacheable =
        objId != 0u && CanCacheForResources(doc_, stm.dict.find("ColorSpace"), resources);
    if (cacheable) {
      if (auto it = encodedImageCache_.find(objId); it != encodedImageCache_.end()) {
        return &it->second;
      }
    }
    auto uri = EncodeImageXObjectDataUri(doc_, stm, resources, limits_, warnings_,
                                         &remainingFunctionValues_);
    if (!uri.has_value()) {
      return Unexpected(uri.error());
    }
    const std::size_t uriBytes = uri->has_value() ? (*uri)->size() : 0u;
    const std::size_t cacheRoom = limits_.maxSvgOutputBytes > cachedImageBytes_
                                      ? limits_.maxSvgOutputBytes - cachedImageBytes_
                                      : 0u;
    if (cacheable && encodedImageCache_.size() < kMaxCachedImages && uriBytes <= cacheRoom) {
      cachedImageBytes_ += uriBytes;
      auto [it, _] = encodedImageCache_.emplace(objId, std::move(*uri));
      return &it->second;
    }
    *transientOut = std::move(*uri);
    return transientOut;
  }

  Expected<void, AiImportError> populateImageAttrs(XMLNode* img, const std::string& href,
                                                   const GraphicsState& state, std::size_t offset) {
    const Transform2d unitFlip = MakeTransform(1.0, 0.0, 0.0, -1.0, 0.0, 1.0);
    const Transform2d svgFromImage = unitFlip * state.svgFromUser;
    if (auto ok =
            SetChargedAttrs(img, {{"width", "1"}, {"height", "1"}, {"preserveAspectRatio", "none"}},
                            offset, &outputBudget_);
        !ok) {
      return ok;
    }
    if (IsFiniteTransform(svgFromImage) && !svgFromImage.isIdentity()) {
      if (auto ok = setChargedAttr(img, "transform", toSVGTransformString(svgFromImage), offset);
          !ok) {
        return ok;
      }
    }
    if (auto ok = setChargedAttr(img, "href", href, offset); !ok) {
      return ok;
    }
    return ApplyImageOpacityAndBlendMode(img, state, offset, &outputBudget_);
  }

  UTILS_NOINLINE Expected<void, AiImportError> emitImageXObject(const PdfStream& stm,
                                                                std::uint32_t objId,
                                                                std::size_t offset,
                                                                const PdfDict& resources,
                                                                const GraphicsState& state) {
    if (hasEmptyClip()) {
      return {};
    }
    std::optional<std::string> transientUri;
    auto uri = resolveEncodedImageUri(stm, objId, resources, &transientUri);
    if (!uri.has_value()) {
      return Unexpected(uri.error());
    }
    if (!(*uri)->has_value()) {
      return {};
    }
    if (elementCount_ >= limits_.maxElements) {
      return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                      "Generated SVG element count exceeds limit", offset});
    }
    if (auto ok = ChargeSvgBytes(12u, offset, &outputBudget_); !ok) {
      return ok;
    }
    XMLNode img = XMLNode::CreateElementNode(*xmlDoc_, "image");
    if (auto ok = populateImageAttrs(&img, ***uri, state, offset); !ok) {
      return ok;
    }
    return appendLeafToActiveParent(std::move(img), offset);
  }

  UTILS_NOINLINE Expected<void, AiImportError> executeXObject(const std::string& name,
                                                              std::size_t offset,
                                                              const PdfDict& resources,
                                                              const GraphicsState& state,
                                                              std::size_t depth) {
    std::uint32_t objId = 0u;
    auto stmRes = resolveXObject(name, resources, &objId);
    if (!stmRes) {
      return Unexpected(stmRes.error());
    }
    if (*stmRes == nullptr) {
      return {};
    }
    const std::string_view subtype = StreamSubtype(**stmRes);
    if (subtype == "Image") {
      return emitImageXObject(**stmRes, objId, offset, resources, state);
    }
    if (subtype != "Form") {
      return {};
    }
    GraphicsState formState = state;
    (void)TryApplyFormMatrix(doc_, **stmRes, &formState);
    PdfDict formResources = resources;
    if (const PdfValue* formResVal = (*stmRes)->dict.find("Resources"); formResVal != nullptr) {
      auto d = doc_.resolveDict(*formResVal);
      if (!d) {
        return Unexpected(d.error());
      }
      if (*d != nullptr) {
        formResources = **d;
      }
    }
    auto decoded = decodeFormCached(objId, **stmRes);
    if (!decoded) {
      return Unexpected(decoded.error());
    }
    if (objId != 0u) {
      activeFormObjects_.insert(objId);
    }
    auto res = executeStream(**decoded, formResources, formState, depth);
    if (objId != 0u) {
      activeFormObjects_.erase(objId);
    }
    return res;
  }

  Expected<void, AiImportError> setChargedAttr(XMLNode* node, std::string_view name,
                                               std::string_view value, std::size_t offset) {
    return SetChargedAttr(node, name, value, offset, &outputBudget_);
  }

  Expected<void, AiImportError> emitStoredPathInSvgRoot(XMLNode* node,
                                                        const StreamCursorState& cursor,
                                                        std::size_t offset) {
    const Transform2d svgFromStored = cursor.pathHasUniformCtm ? cursor.pathCtm : Transform2d{};
    const std::string d = BuildPathData(cursor.path, svgFromStored, cursor.pathHasUniformCtm);
    return setChargedAttr(node, "d", d, offset);
  }

  Expected<void, AiImportError> emitDirectPath(XMLNode* node, const StreamCursorState& cursor,
                                               const Transform2d& pathTransform,
                                               bool* foldTransformOut, double* uniformScaleOut,
                                               std::size_t offset) {
    const bool fold = IsAxisAlignedUniformScale(pathTransform, uniformScaleOut);
    *foldTransformOut = fold;
    if (auto ok =
            setChargedAttr(node, "d", BuildPathData(cursor.path, pathTransform, fold), offset);
        !ok) {
      return ok;
    }
    if (!fold && !pathTransform.isIdentity()) {
      return setChargedAttr(node, "transform", toSVGTransformString(pathTransform), offset);
    }
    return {};
  }

  Expected<void, AiImportError> emitTransformedStrokePath(XMLNode* node,
                                                          const StreamCursorState& cursor,
                                                          std::size_t offset) {
    const Transform2d& paintSvgFromUser = cursor.state.svgFromUser;
    const Transform2d userFromSvg = paintSvgFromUser.inverse();
    if (!IsFiniteTransform(userFromSvg)) {
      return emitStoredPathInSvgRoot(node, cursor, offset);
    }
    const Transform2d paintFromStored =
        cursor.pathHasUniformCtm ? (cursor.pathCtm * userFromSvg) : userFromSvg;
    if (auto ok =
            setChargedAttr(node, "d", BuildPathData(cursor.path, paintFromStored, true), offset);
        !ok) {
      return ok;
    }
    if (!paintSvgFromUser.isIdentity()) {
      return setChargedAttr(node, "transform", toSVGTransformString(paintSvgFromUser), offset);
    }
    return {};
  }

  Expected<void, AiImportError> emitPathGeometry(XMLNode* node, const StreamCursorState& cursor,
                                                 bool doStroke, bool* foldTransformOut,
                                                 double* uniformScaleOut, std::size_t offset) {
    const GraphicsState& state = cursor.state;
    if (!doStroke) {
      if (cursor.pathHasUniformCtm) {
        return emitDirectPath(node, cursor, cursor.pathCtm, foldTransformOut, uniformScaleOut,
                              offset);
      }
      *foldTransformOut = false;
      return emitStoredPathInSvgRoot(node, cursor, offset);
    }
    if (cursor.pathHasUniformCtm && TransformsEqual(cursor.pathCtm, state.svgFromUser)) {
      return emitDirectPath(node, cursor, state.svgFromUser, foldTransformOut, uniformScaleOut,
                            offset);
    }
    const bool fold = IsAxisAlignedUniformScale(state.svgFromUser, uniformScaleOut);
    *foldTransformOut = fold;
    return fold ? emitStoredPathInSvgRoot(node, cursor, offset)
                : emitTransformedStrokePath(node, cursor, offset);
  }

  Expected<void, AiImportError> applyPathFillStyle(XMLNode* node, const GraphicsState& state,
                                                   bool doFill, bool evenOdd, std::size_t offset) {
    if (!doFill) {
      return setChargedAttr(node, "fill", "none", offset);
    }
    if (auto ok = setChargedAttr(node, "fill", state.fillColor.toHexString(), offset); !ok) {
      return ok;
    }
    if (evenOdd) {
      return setChargedAttr(node, "fill-rule", "evenodd", offset);
    }
    return {};
  }

  UTILS_NOINLINE Expected<void, AiImportError> emitPath(const StreamCursorState& cursor,
                                                        bool doFill, bool doStroke, bool evenOdd,
                                                        std::size_t offset) {
    if (hasEmptyClip()) {
      return {};
    }
    const GraphicsState& state = cursor.state;
    if (auto ok = ChargeSvgBytes(8u, offset, &outputBudget_); !ok) {
      return ok;
    }
    XMLNode node = XMLNode::CreateElementNode(*xmlDoc_, "path");
    double uniformScale = 1.0;
    bool foldTransform = false;
    if (auto ok = emitPathGeometry(&node, cursor, doStroke, &foldTransform, &uniformScale, offset);
        !ok) {
      return ok;
    }
    if (auto ok = applyPathFillStyle(&node, state, doFill, evenOdd, offset); !ok) {
      return ok;
    }
    if (doStroke) {
      if (auto ok =
              ApplyStrokeStyle(&node, state, foldTransform, uniformScale, offset, &outputBudget_);
          !ok) {
        return ok;
      }
    }
    if (auto ok = ApplyBlendModeAndOpacity(&node, state, doFill, doStroke, offset, &outputBudget_);
        !ok) {
      return ok;
    }
    return appendLeafToActiveParent(std::move(node), offset);
  }

  const PdfDocument& doc_;
  const AiImportLimits& limits_;
  XMLDocument* xmlDoc_;
  double pageWidth_;
  double pageHeight_;
  std::vector<AiImportWarning>* warnings_;
  PdfFontCache fontCache_;
  OptionalContentState ocState_;
  std::vector<LayerFrame> layerStack_;
  std::vector<ActiveClip> clipStack_;
  std::optional<XMLNode> defsNode_;
  std::unordered_set<std::string> usedIds_;
  std::unordered_map<std::string, std::size_t> layerIdNextSuffix_;
  std::unordered_set<std::uint32_t> activeFormObjects_;
  std::unordered_map<std::uint32_t, std::vector<uint8_t>> decodedFormCache_;
  std::unordered_map<std::uint32_t, std::optional<std::string>> encodedImageCache_;
  std::unordered_map<std::uint32_t, CachedShading> parsedShadingCache_;
  std::size_t cachedImageBytes_ = 0u;
  std::vector<uint8_t> lastTransientForm_;
  std::size_t operatorCount_ = 0u;
  std::size_t totalPathSegments_ = 0u;
  std::size_t elementCount_ = 1u;  //!< Starts at 1 for the root `<svg>` element.
  SvgOutputBudget outputBudget_;
  std::size_t remainingTextInputBytes_ = 0u;
  std::size_t remainingFunctionValues_ = 0u;
  std::size_t clipCounter_ = 0u;
  std::size_t gradCounter_ = 0u;
  bool warnedTextClip_ = false;
};

Expected<std::vector<uint8_t>, AiImportError> AppendContentStream(const PdfDocument& doc,
                                                                  const PdfValue& item,
                                                                  std::vector<uint8_t>* combined) {
  auto stm = doc.resolveStream(item);
  if (!stm) {
    return Unexpected(stm.error());
  }
  if (*stm == nullptr) {
    return std::vector<uint8_t>{};
  }
  auto decoded = doc.decodeStream(**stm);
  if (!decoded) {
    return Unexpected(decoded.error());
  }
  const std::size_t sep = combined->empty() ? 0u : 1u;
  if (sep > doc.limits().maxTotalDecodedBytes ||
      decoded->size() > doc.limits().maxTotalDecodedBytes - sep ||
      combined->size() > doc.limits().maxTotalDecodedBytes - sep - decoded->size()) {
    return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                    "Combined page contents exceed decoded byte limit", 0u});
  }
  if (sep == 1u) {
    combined->push_back('\n');
  }
  combined->insert(combined->end(), decoded->begin(), decoded->end());
  return std::vector<uint8_t>{};
}

Expected<std::vector<uint8_t>, AiImportError> LoadPageContents(const PdfDocument& doc,
                                                               const PdfDict& pageDict) {
  const PdfValue* contentsVal = pageDict.find("Contents");
  if (contentsVal == nullptr) {
    return std::vector<uint8_t>{};
  }
  auto singleRes = doc.resolveStream(*contentsVal);
  if (!singleRes) {
    return Unexpected(singleRes.error());
  }
  if (*singleRes != nullptr) {
    return doc.decodeStream(**singleRes);
  }
  auto resolved = doc.resolve(*contentsVal);
  if (!resolved) {
    return Unexpected(resolved.error());
  }
  if (resolved->isNull()) {
    return std::vector<uint8_t>{};
  }
  if (resolved->asArray() == nullptr) {
    return Unexpected(AiImportError{AiImportErrorCode::MalformedPdf,
                                    "Page /Contents is not a stream or array", 0u});
  }
  std::vector<uint8_t> combined;
  for (const PdfValue& item : resolved->asArray()->items) {
    if (auto ok = AppendContentStream(doc, item, &combined); !ok) {
      return Unexpected(ok.error());
    }
  }
  return combined;
}

Expected<std::pair<double, double>, AiImportError> ResolvePhysicalPageSize(const PdfDocument& doc,
                                                                           const PdfDict& pageDict,
                                                                           double userWidth,
                                                                           double userHeight) {
  double userUnit = 1.0;
  if (const PdfValue* val = pageDict.find("UserUnit"); val != nullptr) {
    auto resolved = doc.resolve(*val);
    if (!resolved) {
      return Unexpected(resolved.error());
    }
    const std::optional<double> num = resolved->asDouble();
    if (num.has_value() && std::isfinite(*num) && *num > 0.0) {
      userUnit = *num;
    }
  }
  const double physicalWidth = userWidth * userUnit;
  const double physicalHeight = userHeight * userUnit;
  if (!std::isfinite(physicalWidth) || !std::isfinite(physicalHeight)) {
    return Unexpected(AiImportError{AiImportErrorCode::MalformedPdf,
                                    "Page /UserUnit overflowed page dimensions", 0u});
  }
  return std::pair<double, double>{physicalWidth, physicalHeight};
}

}  // namespace

Expected<AiImportResult, AiImportError> ConvertAiToSvg(std::span<const uint8_t> bytes,
                                                       const AiImportLimits& limits) {
  auto doc = PdfDocument::Parse(bytes, limits);
  if (!doc) {
    return Unexpected(doc.error());
  }
  auto page = doc->getPage(limits.pageIndex);
  if (!page) {
    return Unexpected(page.error());
  }
  AiImportResult result;
  if (page->usedDefaultBox) {
    result.warnings.push_back(AiImportWarning{
        "Page is missing /MediaBox and /CropBox; defaulted to US Letter (612x792)."});
  }
  double width = 0.0;
  double height = 0.0;
  const Transform2d svgFromUser =
      BuildInitialSvgFromUser(page->cropBox, page->rotateDegrees, &width, &height);
  auto physicalSize = ResolvePhysicalPageSize(*doc, page->pageDict, width, height);
  if (!physicalSize) {
    return Unexpected(physicalSize.error());
  }
  result.width = physicalSize->first;
  result.height = physicalSize->second;

  XMLDocument xmlDoc;
  XMLNode svgRoot = XMLNode::CreateElementNode(xmlDoc, "svg");
  svgRoot.setAttribute("xmlns", "http://www.w3.org/2000/svg");
  svgRoot.setAttribute("viewBox", "0 0 " + FormatDouble(width) + " " + FormatDouble(height));
  // SPEC: PDF user units are 1/72 in (pt) scaled by /UserUnit; viewBox stays in user units.
  svgRoot.setAttribute("width", FormatDouble(result.width) + "pt");
  svgRoot.setAttribute("height", FormatDouble(result.height) + "pt");
  (void)xmlDoc.root().appendChild(svgRoot);

  auto contentBytes = LoadPageContents(*doc, page->pageDict);
  if (!contentBytes) {
    return Unexpected(contentBytes.error());
  }
  GraphicsState initialState{.svgFromUser = svgFromUser};
  Converter converter(*doc, limits, &xmlDoc, &svgRoot, width, height, &result.warnings);
  if (auto ok = converter.executeStream(*contentBytes, page->resources, initialState, 0u); !ok) {
    return Unexpected(ok.error());
  }
  auto xml = xml::WriteXmlDocument(xmlDoc);
  if (!xml) {
    return Unexpected(AiImportError{AiImportErrorCode::SerializationFailed,
                                    std::string(xml.error().message), 0u});
  }
  if (xml->size() > limits.maxSvgOutputBytes) {
    return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                    "Generated SVG output exceeds maximum size", 0u});
  }
  result.svg = std::move(*xml);
  return result;
}

}  // namespace donner::editor::ai_import
