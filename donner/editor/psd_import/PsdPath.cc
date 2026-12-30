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

}  // namespace

Expected<PsdPath, PsdImportError> ParsePsdPathRecords(std::span<const uint8_t> recordsBytes,
                                                      const PsdImportLimits& limits,
                                                      size_t offset) {
  const size_t recordCount = recordsBytes.size() / kPathRecordSize;
  if (recordCount > limits.maxPathRecords) {
    return Unexpected(PsdImportError{PsdImportErrorCode::LimitExceeded, offset,
                                     "Path record count exceeds limit"});
  }

  PsdPath path;
  ByteReader reader(recordsBytes, offset);
  PsdSubpath current;
  bool inSubpath = false;
  uint16_t expectedKnots = 0;
  size_t totalKnots = 0;

  auto flushSubpath = [&]() {
    if (inSubpath && !current.knots.empty()) {
      path.subpaths.push_back(std::move(current));
    }
    current = PsdSubpath{};
    inSubpath = false;
    expectedKnots = 0;
  };

  for (size_t i = 0; i < recordCount; ++i) {
    auto recReaderOpt = reader.readSlice(kPathRecordSize);
    if (!recReaderOpt) {
      break;
    }
    ByteReader& rec = *recReaderOpt;
    const auto selectorOpt = rec.readI16BE();
    if (!selectorOpt) {
      break;
    }
    const int16_t selector = *selectorOpt;

    if (selector == 0 || selector == 3) {
      flushSubpath();
      if (path.subpaths.size() >= limits.maxPathSubpaths) {
        return Unexpected(PsdImportError{PsdImportErrorCode::LimitExceeded, rec.absoluteOffset(),
                                         "Path subpath count exceeds limit"});
      }
      const auto knotCount = rec.readU16BE();
      if (!knotCount) {
        return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection,
                                         rec.absoluteOffset(),
                                         "Truncated path subpath length record"});
      }
      current.closed = (selector == 0);
      expectedKnots = *knotCount;
      inSubpath = true;
    } else if (selector == 1 || selector == 2 || selector == 4 || selector == 5) {
      if (!inSubpath) {
        continue;
      }
      if (totalKnots >= limits.maxPathKnots) {
        return Unexpected(PsdImportError{PsdImportErrorCode::LimitExceeded, rec.absoluteOffset(),
                                         "Path knot count exceeds limit"});
      }
      const auto py = rec.readI32BE();
      const auto px = rec.readI32BE();
      const auto ay = rec.readI32BE();
      const auto ax = rec.readI32BE();
      const auto ly = rec.readI32BE();
      const auto lx = rec.readI32BE();
      if (!py || !px || !ay || !ax || !ly || !lx) {
        return Unexpected(PsdImportError{PsdImportErrorCode::MalformedLayerSection,
                                         rec.absoluteOffset(),
                                         "Truncated path Bezier knot record"});
      }
      PsdPathKnot knot;
      knot.precedingY = Fixed824ToDouble(*py);
      knot.precedingX = Fixed824ToDouble(*px);
      knot.anchorY = Fixed824ToDouble(*ay);
      knot.anchorX = Fixed824ToDouble(*ax);
      knot.leavingY = Fixed824ToDouble(*ly);
      knot.leavingX = Fixed824ToDouble(*lx);
      knot.linked = (selector == 1 || selector == 4);
      current.knots.push_back(knot);
      ++totalKnots;
      if (expectedKnots > 0 && current.knots.size() == expectedKnots) {
        flushSubpath();
      }
    }
  }

  flushSubpath();
  return path;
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

std::string PsdPathToSvgD(const PsdPath& path, uint32_t docWidth, uint32_t docHeight) {
  const double w = static_cast<double>(docWidth);
  const double h = static_cast<double>(docHeight);
  std::string out;

  for (const auto& subpath : path.subpaths) {
    if (subpath.knots.empty()) {
      continue;
    }
    if (!out.empty()) {
      out.push_back(' ');
    }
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
  }
  return out;
}

}  // namespace donner::editor::psd_import
