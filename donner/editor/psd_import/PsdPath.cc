#include "donner/editor/psd_import/PsdPath.h"

#include <cmath>

#include "donner/base/FormatNumber.h"
#include "donner/editor/psd_import/PsdReader.h"

namespace donner::editor::psd_import {

namespace {

constexpr size_t kPathRecordSize = 26;
constexpr double kFixedPoint824Scale = 16777216.0;

double Fixed824ToDouble(int32_t raw) {
  return static_cast<double>(raw) / kFixedPoint824Scale;
}

bool NearEqual(double a, double b) {
  return std::abs(a - b) < 1e-4;
}

void AppendCoord(double value, std::string* out) {
  if (!std::isfinite(value) || std::abs(value) < 1e-6) {
    out->push_back('0');
    return;
  }
  const double formatted = (std::abs(value) < 1e12) ? std::round(value * 1000.0) / 1000.0 : value;
  out->append(detail::FormatNumberForSVG(formatted));
}

void AppendSegment(const PsdPathKnot& prev, const PsdPathKnot& next, double w, double h,
                   std::string* out) {
  const double x0 = prev.anchorX * w;
  const double y0 = prev.anchorY * h;
  const double cx1 = prev.leavingX * w;
  const double cy1 = prev.leavingY * h;
  const double cx2 = next.precedingX * w;
  const double cy2 = next.precedingY * h;
  const double x1 = next.anchorX * w;
  const double y1 = next.anchorY * h;

  if (NearEqual(cx1, x0) && NearEqual(cy1, y0) && NearEqual(cx2, x1) && NearEqual(cy2, y1)) {
    out->append(" L");
    AppendCoord(x1, out);
    out->push_back(' ');
    AppendCoord(y1, out);
    return;
  }
  out->append(" C");
  AppendCoord(cx1, out);
  out->push_back(' ');
  AppendCoord(cy1, out);
  out->push_back(' ');
  AppendCoord(cx2, out);
  out->push_back(' ');
  AppendCoord(cy2, out);
  out->push_back(' ');
  AppendCoord(x1, out);
  out->push_back(' ');
  AppendCoord(y1, out);
}

struct PathParseState {
  PsdPath path;
  PsdSubpath current;
  bool inSubpath = false;
  uint16_t expectedKnots = 0;
  size_t totalKnots = 0;

  void flushSubpath() {
    if (inSubpath && !current.knots.empty()) {
      path.subpaths.push_back(std::move(current));
    }
    current = PsdSubpath{};
    inSubpath = false;
    expectedKnots = 0;
  }
};

PsdPathOperation MapSubpathOperation(uint16_t rawOp) {
  switch (rawOp) {
    case 1: return PsdPathOperation::Combine;
    case 2: return PsdPathOperation::Subtract;
    case 3: return PsdPathOperation::Intersect;
    case 0xFFFF: return PsdPathOperation::Merge;
    default: return PsdPathOperation::Exclude;
  }
}

Expected<void, PsdImportError> ParseSubpathHeader(ByteReader* rec, int16_t selector,
                                                  const PsdImportLimits& limits,
                                                  PathParseState* state) {
  state->flushSubpath();
  if (state->path.subpaths.size() >= limits.maxPathSubpaths) {
    return Unexpected(PsdImportError{PsdImportErrorCode::LimitExceeded, rec->absoluteOffset(),
                                     "Path subpath count exceeds limit"});
  }
  const auto knotCount = rec->readU16BE();
  if (!knotCount) {
    return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection,
                                     rec->absoluteOffset(),
                                     "Truncated path subpath length record"});
  }
  // SPEC: In PSD subpath length records, bytes 4..5 encode the Boolean operation
  // (0=XOR,1=OR,2=SUB,3=AND).
  const uint16_t rawOp = rec->readU16BE().value_or(0);
  state->current.closed = (selector == 0);
  state->current.operation = MapSubpathOperation(rawOp);
  state->expectedKnots = *knotCount;
  state->inSubpath = true;
  return {};
}

std::optional<PsdPathKnot> ReadKnotCoords(ByteReader* rec, bool linked) {
  const auto py = rec->readI32BE();
  const auto px = rec->readI32BE();
  const auto ay = rec->readI32BE();
  const auto ax = rec->readI32BE();
  const auto ly = rec->readI32BE();
  const auto lx = rec->readI32BE();
  if (!py || !px || !ay || !ax || !ly || !lx) {
    return std::nullopt;
  }
  return PsdPathKnot{
      .precedingX = Fixed824ToDouble(*px),
      .precedingY = Fixed824ToDouble(*py),
      .anchorX = Fixed824ToDouble(*ax),
      .anchorY = Fixed824ToDouble(*ay),
      .leavingX = Fixed824ToDouble(*lx),
      .leavingY = Fixed824ToDouble(*ly),
      .linked = linked,
  };
}

Expected<void, PsdImportError> ParseBezierKnot(ByteReader* rec, int16_t selector,
                                               const PsdImportLimits& limits,
                                               PathParseState* state) {
  if (!state->inSubpath) {
    return {};
  }
  if (state->totalKnots >= limits.maxPathKnots) {
    return Unexpected(PsdImportError{PsdImportErrorCode::LimitExceeded, rec->absoluteOffset(),
                                     "Path knot count exceeds limit"});
  }
  const auto knot = ReadKnotCoords(rec, selector == 1 || selector == 4);
  if (!knot) {
    return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection,
                                     rec->absoluteOffset(), "Truncated path Bezier knot record"});
  }
  state->current.knots.push_back(*knot);
  ++state->totalKnots;
  if (state->expectedKnots > 0 && state->current.knots.size() == state->expectedKnots) {
    state->flushSubpath();
  }
  return {};
}

bool IsSubpathSelector(int16_t selector) {
  return selector == 0 || selector == 3;
}

bool IsKnotSelector(int16_t selector) {
  return selector == 1 || selector == 2 || selector == 4 || selector == 5;
}

}  // namespace

Expected<PsdPath, PsdImportError> ParsePsdPathRecords(std::span<const uint8_t> recordsBytes,
                                                      const PsdImportLimits& limits,
                                                      size_t offset) {
  const size_t recordCount = recordsBytes.size() / kPathRecordSize;
  if (recordCount > limits.maxPathRecords) {
    return Unexpected(PsdImportError{PsdImportErrorCode::LimitExceeded, offset,
                                     "Path record count exceeds limit"});
  }

  PathParseState state;
  ByteReader reader(recordsBytes, offset);
  for (size_t i = 0; i < recordCount; ++i) {
    auto recOpt = reader.readSlice(kPathRecordSize);
    if (!recOpt) {
      break;
    }
    const auto selector = recOpt->readI16BE();
    if (!selector) {
      break;
    }
    Expected<void, PsdImportError> status = {};
    if (IsSubpathSelector(*selector)) {
      status = ParseSubpathHeader(&*recOpt, *selector, limits, &state);
    } else if (IsKnotSelector(*selector)) {
      status = ParseBezierKnot(&*recOpt, *selector, limits, &state);
    } else if (*selector == 8) {
      if (const auto fillRule = recOpt->readU16BE(); fillRule) {
        state.path.initialFillAll = (*fillRule != 0);
      }
    }
    if (!status) {
      return Unexpected(std::move(status).error());
    }
  }
  state.flushSubpath();
  return std::move(state.path);
}

Expected<PsdPath, PsdImportError> ParseVectorMaskBlock(std::span<const uint8_t> blockBytes,
                                                       const PsdImportLimits& limits,
                                                       size_t offset) {
  if (blockBytes.size() < 8) {
    return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection, offset,
                                     "Truncated vector mask header"});
  }
  ByteReader reader(blockBytes, offset);
  const auto version = reader.readU32BE();
  const auto flags = reader.readU32BE();
  if (!version || !flags || *version != 3) {
    return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection, offset,
                                     "Unsupported vector mask version"});
  }
  const std::span<const uint8_t> recordBytes = blockBytes.subspan(8);
  auto path = ParsePsdPathRecords(recordBytes, limits, offset + 8);
  if (!path) {
    return Unexpected(std::move(path).error());
  }
  path->invert = (*flags & 0x01U) != 0;
  path->disabled = (*flags & 0x04U) != 0;
  return path;
}

std::string PsdSubpathToSvgD(const PsdSubpath& subpath, uint32_t docWidth, uint32_t docHeight) {
  if (subpath.knots.empty()) {
    return {};
  }
  const double w = static_cast<double>(docWidth);
  const double h = static_cast<double>(docHeight);
  std::string out;
  out.push_back('M');
  AppendCoord(subpath.knots.front().anchorX * w, &out);
  out.push_back(' ');
  AppendCoord(subpath.knots.front().anchorY * h, &out);
  for (size_t i = 1; i < subpath.knots.size(); ++i) {
    AppendSegment(subpath.knots[i - 1], subpath.knots[i], w, h, &out);
  }
  if (subpath.closed) {
    if (subpath.knots.size() >= 2) {
      AppendSegment(subpath.knots.back(), subpath.knots.front(), w, h, &out);
    }
    out.append(" Z");
  }
  return out;
}

std::string PsdPathToSvgD(const PsdPath& path, uint32_t docWidth, uint32_t docHeight) {
  std::string out;
  for (const auto& subpath : path.subpaths) {
    const std::string seg = PsdSubpathToSvgD(subpath, docWidth, docHeight);
    if (seg.empty()) {
      continue;
    }
    if (!out.empty()) {
      out.push_back(' ');
    }
    out.append(seg);
  }
  return out;
}

}  // namespace donner::editor::psd_import
