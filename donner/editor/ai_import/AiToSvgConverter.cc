#include "donner/editor/ai_import/AiToSvgConverter.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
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
#include "donner/base/Vector2.h"
#include "donner/base/xml/XMLDocument.h"
#include "donner/base/xml/XMLNode.h"
#include "donner/base/xml/XMLParser.h"
#include "donner/base/xml/XMLWriter.h"
#include "donner/editor/ai_import/AiColor.h"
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
      svgFromBoxOrigin.data[0] = 0.0;
      svgFromBoxOrigin.data[1] = 1.0;
      svgFromBoxOrigin.data[2] = 1.0;
      svgFromBoxOrigin.data[3] = 0.0;
      svgFromBoxOrigin.data[4] = 0.0;
      svgFromBoxOrigin.data[5] = 0.0;
      break;
    case 180:
      *widthOut = w;
      *heightOut = h;
      svgFromBoxOrigin.data[0] = -1.0;
      svgFromBoxOrigin.data[1] = 0.0;
      svgFromBoxOrigin.data[2] = 0.0;
      svgFromBoxOrigin.data[3] = 1.0;
      svgFromBoxOrigin.data[4] = w;
      svgFromBoxOrigin.data[5] = 0.0;
      break;
    case 270:
      *widthOut = h;
      *heightOut = w;
      svgFromBoxOrigin.data[0] = 0.0;
      svgFromBoxOrigin.data[1] = -1.0;
      svgFromBoxOrigin.data[2] = -1.0;
      svgFromBoxOrigin.data[3] = 0.0;
      svgFromBoxOrigin.data[4] = h;
      svgFromBoxOrigin.data[5] = w;
      break;
    default:
      *widthOut = w;
      *heightOut = h;
      svgFromBoxOrigin.data[0] = 1.0;
      svgFromBoxOrigin.data[1] = 0.0;
      svgFromBoxOrigin.data[2] = 0.0;
      svgFromBoxOrigin.data[3] = -1.0;
      svgFromBoxOrigin.data[4] = 0.0;
      svgFromBoxOrigin.data[5] = h;
      break;
  }
  return boxOriginFromUser * svgFromBoxOrigin;
}

struct PathCmd {
  enum class Kind : std::uint8_t { MoveTo, LineTo, CubicTo, Close };
  Kind kind = Kind::MoveTo;
  Vector2d p1;
  Vector2d p2;
  Vector2d p3;
};

struct GraphicsState {
  Transform2d svgFromUser;
  AiColorSpace fillColorSpace{.kind = AiColorSpaceKind::DeviceGray, .componentCount = 1u};
  AiColorSpace strokeColorSpace{.kind = AiColorSpaceKind::DeviceGray, .componentCount = 1u};
  RgbColor fillColor{0.0, 0.0, 0.0};
  RgbColor strokeColor{0.0, 0.0, 0.0};
  double lineWidth = 1.0;
  int lineCap = 0;   //!< 0=butt, 1=round, 2=square.
  int lineJoin = 0;  //!< 0=miter, 1=round, 2=bevel.
  double miterLimit = 10.0;
  std::vector<double> dashArray;
  double dashPhase = 0.0;
};

struct Operand {
  enum class Kind : std::uint8_t { Number, Name, String, Array, Dict };
  Kind kind = Kind::Number;
  double num = 0.0;
  std::string text;
  std::vector<double> numArray;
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
  std::vector<Operand> operands;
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

Expected<void, AiImportError> SetChargedAttr(XMLNode* node, std::string_view name,
                                             std::string_view value, std::size_t offset,
                                             SvgOutputBudget* budget) {
  if (auto ok = ChargeSvgAttr(offset, budget); !ok) {
    return ok;
  }
  if (auto ok = ChargeSvgBytes(name.size() + value.size() + 4u, offset, budget); !ok) {
    return ok;
  }
  node->setAttribute(name, value);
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

void MaybeCollectArrayNumber(const PdfToken& elem, std::size_t depth, const AiImportLimits& limits,
                             std::vector<double>* nums) {
  if (depth != 1u || nums->size() >= limits.maxArrayElements) {
    return;
  }
  if (elem.kind == PdfToken::Kind::NumberInt) {
    nums->push_back(static_cast<double>(elem.intVal));
  } else if (elem.kind == PdfToken::Kind::NumberReal) {
    nums->push_back(elem.realVal);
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
  std::vector<double> nums;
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
      MaybeCollectArrayNumber(*elem, depth, limits, &nums);
    }
  }
  return PushOperand(operands, Operand{.kind = Operand::Kind::Array, .numArray = std::move(nums)},
                     *pos);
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

void SetResolvedDeviceColor(const PdfDocument& doc, const PdfDict& resources, bool isFill,
                            std::string_view spaceName, std::span<const double> comps,
                            const AiImportLimits& limits, GraphicsState* state) {
  auto cs =
      ParseColorSpace(doc, PdfValue{.data = PdfName{.value = std::string(spaceName)}}, resources);
  if (!cs || cs->componentCount != comps.size()) {
    const AiColorSpaceKind kind = comps.size() == 1u   ? AiColorSpaceKind::DeviceGray
                                  : comps.size() == 3u ? AiColorSpaceKind::DeviceRGB
                                                       : AiColorSpaceKind::DeviceCMYK;
    const RgbColor color = comps.size() == 1u   ? GrayToRgb(comps[0])
                           : comps.size() == 3u ? ClampRgb(comps[0], comps[1], comps[2])
                                                : CmykToRgb(comps[0], comps[1], comps[2], comps[3]);
    SetDeviceColor(isFill, kind, comps.size(), color, state);
    return;
  }
  const RgbColor color = EvaluateColor(*cs, comps, limits);
  if (isFill) {
    state->fillColorSpace = std::move(*cs);
    state->fillColor = color;
  } else {
    state->strokeColorSpace = std::move(*cs);
    state->strokeColor = color;
  }
}

void ApplyDeviceColorOp(const PdfDocument& doc, const PdfDict& resources, std::string_view op,
                        const std::vector<Operand>& operands, const AiImportLimits& limits,
                        GraphicsState* state) {
  if (IsOneOf(op, {"g", "G"}) && !operands.empty() &&
      AllNumbers(operands, operands.size() - 1u, 1u)) {
    const double vals[1] = {operands.back().num};
    SetResolvedDeviceColor(doc, resources, op == "g", "DeviceGray", vals, limits, state);
  } else if (IsOneOf(op, {"rg", "RG"}) && operands.size() >= 3u &&
             AllNumbers(operands, operands.size() - 3u, 3u)) {
    const std::size_t b = operands.size() - 3u;
    const double vals[3] = {operands[b].num, operands[b + 1u].num, operands[b + 2u].num};
    SetResolvedDeviceColor(doc, resources, op == "rg", "DeviceRGB", vals, limits, state);
  } else if (IsOneOf(op, {"k", "K"}) && operands.size() >= 4u &&
             AllNumbers(operands, operands.size() - 4u, 4u)) {
    const std::size_t b = operands.size() - 4u;
    const double vals[4] = {operands[b].num, operands[b + 1u].num, operands[b + 2u].num,
                            operands[b + 3u].num};
    SetResolvedDeviceColor(doc, resources, op == "k", "DeviceCMYK", vals, limits, state);
  }
}

void ApplyColorSpaceOp(const PdfDocument& doc, const PdfDict& resources, bool isFill,
                       const std::vector<Operand>& operands, const AiImportLimits& limits,
                       GraphicsState* state, std::vector<AiImportWarning>* warnings) {
  if (operands.empty() || operands.back().kind != Operand::Kind::Name) {
    return;
  }
  auto cs =
      ParseColorSpace(doc, PdfValue{.data = PdfName{.value = operands.back().text}}, resources);
  if (!cs) {
    warnings->push_back(AiImportWarning{cs.error().message});
    return;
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
}

void ApplySpaceOrGenericColorOp(const PdfDocument& doc, const PdfDict& resources,
                                std::string_view op, const std::vector<Operand>& operands,
                                const AiImportLimits& limits, GraphicsState* state,
                                std::vector<AiImportWarning>* warnings) {
  if (IsOneOf(op, {"cs", "CS"})) {
    ApplyColorSpaceOp(doc, resources, op == "cs", operands, limits, state, warnings);
    return;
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
}

bool TryApplyFormMatrix(const PdfDocument& doc, const PdfStream& stm, GraphicsState* formState) {
  const PdfValue* matVal = stm.dict.find("Matrix");
  if (matVal == nullptr) {
    return true;
  }
  auto matResolved = doc.resolve(*matVal);
  if (!matResolved || matResolved->asArray() == nullptr ||
      matResolved->asArray()->items.size() != 6u) {
    return true;
  }
  Transform2d oldUserFromForm;
  for (std::size_t i = 0u; i < 6u; ++i) {
    auto v = doc.resolve(matResolved->asArray()->items[i]);
    if (!v || !v->asDouble() || !std::isfinite(*v->asDouble())) {
      return false;
    }
    oldUserFromForm.data[i] = *v->asDouble();
  }
  const Transform2d candidate = oldUserFromForm * formState->svgFromUser;
  if (IsFiniteTransform(candidate)) {
    formState->svgFromUser = candidate;
  }
  return true;
}

class Converter {
public:
  Converter(const PdfDocument& doc, const AiImportLimits& limits, XMLDocument* xmlDoc,
            XMLNode* svgRoot, std::vector<AiImportWarning>* warnings)
      : doc_(doc),
        limits_(limits),
        xmlDoc_(xmlDoc),
        svgRoot_(svgRoot),
        warnings_(warnings),
        outputBudget_{.maxBytes = limits.maxSvgOutputBytes} {}

  Expected<void, AiImportError> executeStream(std::span<const uint8_t> bytes,
                                              const PdfDict& resources,
                                              const GraphicsState& initialState,
                                              std::size_t depth) {
    if (depth > limits_.maxNestingDepth) {
      return Unexpected(AiImportError{AiImportErrorCode::LimitExceeded,
                                      "Content stream nesting exceeds limit", 0u});
    }
    StreamCursorState cursor{.state = initialState};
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
    return {};
  }

private:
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

  Expected<void, AiImportError> dispatchOperator(std::string_view op, std::size_t offset,
                                                 const PdfDict& resources,
                                                 StreamCursorState* cursor, std::size_t depth) {
    if (IsOneOf(op, {"BT", "ET", "Tc", "Tw", "Tz", "TL", "Tf", "Tr", "Ts", "Td", "TD", "Tm", "T*",
                     "Tj", "TJ", "'", "\""})) {
      return {};
    }
    if (IsOneOf(op, {"q", "Q", "cm"})) {
      return handleGraphicsStateOp(op, offset, cursor);
    }
    if (IsOneOf(op, {"m", "l", "c", "v", "y", "h", "re"})) {
      return handlePathOp(op, offset, cursor);
    }
    if (IsOneOf(op, {"S", "s", "f", "F", "f*", "B", "B*", "b", "b*", "n"})) {
      return handlePaintOp(op, offset, cursor);
    }
    return dispatchStyleOrXObjectOp(op, resources, cursor, depth);
  }

  Expected<void, AiImportError> dispatchStyleOrXObjectOp(std::string_view op,
                                                         const PdfDict& resources,
                                                         StreamCursorState* cursor,
                                                         std::size_t depth) {
    if (IsOneOf(op, {"w", "J", "j", "M", "d"})) {
      ApplyStrokeOperator(op, cursor->operands, &cursor->state);
    } else if (IsOneOf(op, {"g", "G", "rg", "RG", "k", "K"})) {
      ApplyDeviceColorOp(doc_, resources, op, cursor->operands, limits_, &cursor->state);
    } else if (IsOneOf(op, {"cs", "CS", "sc", "SC", "scn", "SCN"})) {
      ApplySpaceOrGenericColorOp(doc_, resources, op, cursor->operands, limits_, &cursor->state,
                                 warnings_);
    } else if (op == "Do" && !cursor->operands.empty() &&
               cursor->operands.back().kind == Operand::Kind::Name) {
      return executeXObject(cursor->operands.back().text, resources, cursor->state, depth + 1u);
    }
    return {};
  }

  Expected<void, AiImportError> handleGraphicsStateOp(std::string_view op, std::size_t offset,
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

  Expected<void, AiImportError> handlePathOp(std::string_view op, std::size_t offset,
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
    if (auto ok = emitPath(cursor, wantFill, wantStroke, IsOneOf(op, {"f*", "B*", "b*"}), offset);
        !ok) {
      return ok;
    }
    ++elementCount_;
    return {};
  }

  Expected<void, AiImportError> handlePaintOp(std::string_view op, std::size_t offset,
                                              StreamCursorState* cursor) {
    if (IsOneOf(op, {"s", "b", "b*"}) && cursor->hasCurrentPoint && !cursor->path.empty() &&
        cursor->path.back().kind != PathCmd::Kind::Close) {
      if (auto ok = reserveSegment(offset); !ok) {
        return ok;
      }
      cursor->path.push_back(PathCmd{.kind = PathCmd::Kind::Close});
    }
    auto res = emitPaintedPath(op, offset, *cursor);
    cursor->path.clear();
    cursor->hasCurrentPoint = false;
    cursor->hasPathCtm = false;
    cursor->pathHasUniformCtm = true;
    return res;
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

  static bool IsFormStream(const PdfStream& stream) {
    const PdfValue* subtypeVal = stream.dict.find("Subtype");
    return subtypeVal != nullptr && subtypeVal->asName() != nullptr &&
           *subtypeVal->asName() == "Form";
  }

  Expected<const PdfStream*, AiImportError> resolveFormXObject(const std::string& name,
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
    auto stmRes = doc_.resolveStream(*targetVal);
    if (!stmRes) {
      return Unexpected(stmRes.error());
    }
    return (*stmRes != nullptr && IsFormStream(**stmRes)) ? *stmRes : nullptr;
  }

  Expected<void, AiImportError> executeXObject(const std::string& name, const PdfDict& resources,
                                               const GraphicsState& state, std::size_t depth) {
    std::uint32_t objId = 0u;
    auto formRes = resolveFormXObject(name, resources, &objId);
    if (!formRes) {
      return Unexpected(formRes.error());
    }
    if (*formRes == nullptr) {
      return {};
    }
    GraphicsState formState = state;
    (void)TryApplyFormMatrix(doc_, **formRes, &formState);
    PdfDict formResources = resources;
    if (const PdfValue* formResVal = (*formRes)->dict.find("Resources"); formResVal != nullptr) {
      auto d = doc_.resolveDict(*formResVal);
      if (!d) {
        return Unexpected(d.error());
      }
      if (*d != nullptr) {
        formResources = **d;
      }
    }
    auto decoded = decodeFormCached(objId, **formRes);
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

  Expected<void, AiImportError> emitPath(const StreamCursorState& cursor, bool doFill,
                                         bool doStroke, bool evenOdd, std::size_t offset) {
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
    if (doFill) {
      if (auto ok = setChargedAttr(&node, "fill", state.fillColor.toHexString(), offset); !ok) {
        return ok;
      }
      if (evenOdd) {
        if (auto ok = setChargedAttr(&node, "fill-rule", "evenodd", offset); !ok) {
          return ok;
        }
      }
    } else if (auto ok = setChargedAttr(&node, "fill", "none", offset); !ok) {
      return ok;
    }
    if (doStroke) {
      if (auto ok =
              ApplyStrokeStyle(&node, state, foldTransform, uniformScale, offset, &outputBudget_);
          !ok) {
        return ok;
      }
    }
    (void)svgRoot_->appendChild(node);
    return {};
  }

  const PdfDocument& doc_;
  const AiImportLimits& limits_;
  XMLDocument* xmlDoc_;
  XMLNode* svgRoot_;
  std::vector<AiImportWarning>* warnings_;
  std::unordered_set<std::uint32_t> activeFormObjects_;
  std::unordered_map<std::uint32_t, std::vector<uint8_t>> decodedFormCache_;
  std::vector<uint8_t> lastTransientForm_;
  std::size_t operatorCount_ = 0u;
  std::size_t totalPathSegments_ = 0u;
  std::size_t elementCount_ = 1u;  //!< Starts at 1 for the root `<svg>` element.
  SvgOutputBudget outputBudget_;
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
  Converter converter(*doc, limits, &xmlDoc, &svgRoot, &result.warnings);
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
