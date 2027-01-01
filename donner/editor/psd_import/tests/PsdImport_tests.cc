#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <zlib.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "donner/base/ParseWarningSink.h"
#include "donner/base/encoding/Base64.h"
#include "donner/base/encoding/Decompress.h"
#include "donner/base/tests/DomErrorTestUtils.h"
#include "donner/base/xml/XMLParser.h"
#include "donner/editor/psd_import/PsdCompression.h"
#include "donner/editor/psd_import/PsdImporter.h"
#include "donner/editor/psd_import/PsdPath.h"
#include "donner/svg/parser/SVGParser.h"

namespace donner::editor::psd_import {
namespace {

using testing::AllOf;
using testing::Contains;
using testing::ElementsAre;
using testing::Eq;
using testing::Field;
using testing::HasSubstr;
using testing::IsEmpty;
using testing::Not;

template <typename T>
void ExpectErrorCode(const Expected<T, PsdImportError>& result, PsdImportErrorCode expected) {
  ASSERT_FALSE(result.has_value()) << "Expected error " << expected << " but succeeded";
  EXPECT_EQ(result.error().code, expected) << "Full error: " << result.error();
}

/// Returns the names of the layers and groups in \p result, in the order of the SVG.
std::vector<std::string> LayerNames(const PsdImportResult& result) {
  constexpr std::string_view kAttribute = " data-name=\"";
  std::vector<std::string> names;
  size_t pos = result.svg.find(kAttribute);
  while (pos != std::string::npos) {
    const size_t start = pos + kAttribute.size();
    const size_t end = result.svg.find('"', start);
    names.push_back(result.svg.substr(start, end - start));
    pos = result.svg.find(kAttribute, end);
  }
  return names;
}

/// Adds the names of the layers and groups in \p parent to \p names, without the hidden ones.
void AddVisibleLayerNames(const xml::XMLNode& parent, std::vector<std::string>& names) {
  for (auto child = parent.firstChild(); child; child = child->nextSibling()) {
    if (child->getAttribute("display") == "none") {
      continue;
    }
    if (const auto name = child->getAttribute("data-name")) {
      names.push_back(name->str());
    }
    AddVisibleLayerNames(*child, names);
  }
}

/// Returns the names of the layers and groups that \p result shows, in the order of the SVG.
std::vector<std::string> VisibleLayerNames(const PsdImportResult& result) {
  const auto document = xml::XMLParser::Parse(result.svg);
  if (document.hasError()) {
    return {"invalid XML: " + document.error().reason.str()};
  }
  std::vector<std::string> names;
  AddVisibleLayerNames(document.result().root(), names);
  return names;
}

/// Returns the codes of the warnings of \p result.
std::vector<std::string> WarningCodes(const PsdImportResult& result) {
  std::vector<std::string> codes;
  for (const PsdImportWarning& warning : result.warnings) {
    codes.push_back(warning.code);
  }
  return codes;
}

/// Matches an import result whose layers and groups have names that match \p names.
template <typename Matcher>
auto HasLayers(const Matcher& names) {
  return testing::ResultOf("layer names", LayerNames, names);
}

/// Matches an import result that shows layers and groups with names that match \p names.
template <typename Matcher>
auto HasVisibleLayers(const Matcher& names) {
  return testing::ResultOf("names of visible layers", VisibleLayerNames, names);
}

/// Matches an import result whose warnings have codes that match \p codes.
template <typename Matcher>
auto HasWarnings(const Matcher& codes) {
  return testing::ResultOf("warning codes", WarningCodes, codes);
}

/// Matches an import result that shows the flat picture, and no layers.
auto IsFlatPicture() {
  return AllOf(Field(&PsdImportResult::svg, HasSubstr("<image id=\"background\"")),
               HasLayers(IsEmpty()));
}

uint32_t ReadU32BEAt(std::span<const uint8_t> bytes, size_t offset) {
  return (static_cast<uint32_t>(bytes[offset]) << 24) |
         (static_cast<uint32_t>(bytes[offset + 1]) << 16) |
         (static_cast<uint32_t>(bytes[offset + 2]) << 8) | static_cast<uint32_t>(bytes[offset + 3]);
}

bool ValidatePngChunkCrc(const std::vector<uint8_t>& png, size_t pos, uint32_t chunkLen,
                         std::string_view type) {
  const uint32_t actualCrc = ReadU32BEAt(png, pos + 8 + chunkLen);
  uLong expectedCrc = crc32(0L, Z_NULL, 0);
  expectedCrc = crc32(expectedCrc, png.data() + pos + 4, 4 + chunkLen);
  EXPECT_EQ(actualCrc, static_cast<uint32_t>(expectedCrc)) << "CRC mismatch on chunk " << type;
  return true;
}

void RecordPngChunk(std::string_view type, std::span<const uint8_t> payload, uint32_t expectedWidth,
                    uint32_t expectedHeight, bool* sawIhdr, bool* sawIdat, bool* sawIend,
                    std::vector<uint8_t>* idatBytes) {
  if (type == "IHDR") {
    *sawIhdr = true;
    ASSERT_EQ(payload.size(), 13u);
    EXPECT_EQ(ReadU32BEAt(payload, 0), expectedWidth);
    EXPECT_EQ(ReadU32BEAt(payload, 4), expectedHeight);
    EXPECT_EQ(payload[8], 8);
    EXPECT_EQ(payload[9], 6);
  } else if (type == "IDAT") {
    *sawIdat = true;
    idatBytes->insert(idatBytes->end(), payload.begin(), payload.end());
  } else if (type == "IEND") {
    *sawIend = true;
    EXPECT_TRUE(payload.empty());
  }
}

std::optional<std::vector<uint8_t>> DecodePngUri(std::string_view svg) {
  const std::string_view marker = "href=\"data:image/png;base64,";
  const size_t start = svg.find(marker);
  if (start == std::string_view::npos) {
    ADD_FAILURE() << "Missing embedded PNG data URI in SVG:\n" << svg;
    return std::nullopt;
  }
  const size_t b64Start = start + marker.size();
  const size_t b64End = svg.find('"', b64Start);
  if (b64End == std::string_view::npos) {
    ADD_FAILURE() << "Unterminated PNG data URI attribute";
    return std::nullopt;
  }
  auto decoded = DecodeBase64Data(svg.substr(b64Start, b64End - b64Start));
  if (!decoded.hasResult()) {
    ADD_FAILURE() << "Base64 decode failed: " << decoded.error().reason;
    return std::nullopt;
  }
  return decoded.result();
}

std::vector<uint8_t> ExtractAndVerifyPngScanline(std::string_view svg, uint32_t expectedWidth,
                                                 uint32_t expectedHeight) {
  const auto pngOpt = DecodePngUri(svg);
  if (!pngOpt || pngOpt->size() < 8) {
    ADD_FAILURE() << "PNG missing or shorter than 8-byte signature";
    return {};
  }
  const std::vector<uint8_t>& png = *pngOpt;
  EXPECT_THAT(std::span<const uint8_t>(png.data(), 8),
              ElementsAre(137, 'P', 'N', 'G', 13, 10, 26, 10));
  size_t pos = 8;
  bool sawIhdr = false;
  bool sawIdat = false;
  bool sawIend = false;
  std::vector<uint8_t> idatBytes;
  while (pos + 12 <= png.size()) {
    const uint32_t chunkLen = ReadU32BEAt(png, pos);
    if (pos + 12 + chunkLen > png.size()) {
      ADD_FAILURE() << "Truncated PNG chunk at offset " << pos;
      return {};
    }
    const std::string_view type(reinterpret_cast<const char*>(png.data() + pos + 4), 4);
    ValidatePngChunkCrc(png, pos, chunkLen, type);
    RecordPngChunk(type, std::span<const uint8_t>(png.data() + pos + 8, chunkLen), expectedWidth,
                   expectedHeight, &sawIhdr, &sawIdat, &sawIend, &idatBytes);
    pos += 12 + chunkLen;
  }
  EXPECT_EQ(pos, png.size());
  EXPECT_THAT((std::array<bool, 3>{sawIhdr, sawIdat, sawIend}), ElementsAre(true, true, true));
  if (!sawIdat) {
    return {};
  }
  const size_t expectedScanlineBytes =
      static_cast<size_t>(expectedHeight) * (1 + static_cast<size_t>(expectedWidth) * 4);
  auto scanline = Decompress::Zlib(
      std::string_view(reinterpret_cast<const char*>(idatBytes.data()), idatBytes.size()),
      expectedScanlineBytes);
  if (!scanline.hasResult()) {
    ADD_FAILURE() << "PNG IDAT zlib inflate failed: " << scanline.error().reason;
    return {};
  }
  return scanline.result();
}

class PsdBuilder {
public:
  void u8(uint8_t v) { bytes_.push_back(v); }
  void i16(int16_t v) { u16(static_cast<uint16_t>(v)); }
  void u16(uint16_t v) {
    bytes_.push_back(static_cast<uint8_t>((v >> 8) & 0xFFU));
    bytes_.push_back(static_cast<uint8_t>(v & 0xFFU));
  }
  void i32(int32_t v) { u32(static_cast<uint32_t>(v)); }
  void u32(uint32_t v) {
    bytes_.push_back(static_cast<uint8_t>((v >> 24) & 0xFFU));
    bytes_.push_back(static_cast<uint8_t>((v >> 16) & 0xFFU));
    bytes_.push_back(static_cast<uint8_t>((v >> 8) & 0xFFU));
    bytes_.push_back(static_cast<uint8_t>(v & 0xFFU));
  }
  void u64(uint64_t v) {
    for (int shift = 56; shift >= 0; shift -= 8) {
      bytes_.push_back(static_cast<uint8_t>((v >> shift) & 0xFFU));
    }
  }
  void f64(double v) { u64(std::bit_cast<uint64_t>(v)); }
  void raw(std::string_view sv) { bytes_.insert(bytes_.end(), sv.begin(), sv.end()); }
  void rawBytes(std::span<const uint8_t> data) {
    bytes_.insert(bytes_.end(), data.begin(), data.end());
  }
  void pascal(std::string_view sv, size_t padMultiple) {
    u8(static_cast<uint8_t>(sv.size()));
    raw(sv);
    const size_t consumed = 1 + sv.size();
    const size_t rem = consumed % padMultiple;
    if (rem != 0) {
      for (size_t i = 0; i < padMultiple - rem; ++i) {
        u8(0);
      }
    }
  }
  void unicodeString(std::string_view ascii) {
    u32(static_cast<uint32_t>(ascii.size()));
    for (char ch : ascii) {
      u8(0);
      u8(static_cast<uint8_t>(ch));
    }
  }
  void utf16Units(std::span<const uint16_t> units) {
    u32(static_cast<uint32_t>(units.size()));
    for (uint16_t unit : units) {
      u16(unit);
    }
  }
  void keyOrClass(std::string_view id) {
    if (id.size() == 4) {
      u32(0);
      raw(id);
    } else {
      u32(static_cast<uint32_t>(id.size()));
      raw(id);
    }
  }
  void unitFloat(std::string_view unit, double value) {
    raw("UntF");
    raw(unit);
    f64(value);
  }
  void section(std::span<const uint8_t> payload) {
    u32(static_cast<uint32_t>(payload.size()));
    rawBytes(payload);
  }
  void evenBlock(std::string_view sig, std::string_view key, std::span<const uint8_t> payload) {
    raw(sig);
    raw(key);
    u32(static_cast<uint32_t>(payload.size()));
    rawBytes(payload);
    if ((payload.size() & 1U) != 0) {
      u8(0);
    }
  }
  void header(uint16_t version, uint16_t channels, uint32_t height, uint32_t width,
              uint16_t bitDepth, uint16_t colorMode) {
    raw("8BPS");
    u16(version);
    for (int i = 0; i < 6; ++i) {
      u8(0);
    }
    u16(channels);
    u32(height);
    u32(width);
    u16(bitDepth);
    u16(colorMode);
  }
  void pathKnot(int16_t selector, double px, double py, double ax, double ay, double lx,
                double ly) {
    auto toFixed = [](double v) -> int32_t {
      return static_cast<int32_t>(std::lround(v * 16777216.0));
    };
    i16(selector);
    i32(toFixed(py));
    i32(toFixed(px));
    i32(toFixed(ay));
    i32(toFixed(ax));
    i32(toFixed(ly));
    i32(toFixed(lx));
  }
  void pathLength(int16_t selector, uint16_t count) {
    i16(selector);
    u16(count);
    for (int i = 0; i < 22; ++i) {
      u8(0);
    }
  }
  void colorDescriptor(double r, double g, double b) {
    unicodeString("");
    keyOrClass("RGBC");
    u32(3);
    keyOrClass("Rd  ");
    raw("doub");
    f64(r);
    keyOrClass("Grn ");
    raw("doub");
    f64(g);
    keyOrClass("Bl  ");
    raw("doub");
    f64(b);
  }

  const std::vector<uint8_t>& data() const { return bytes_; }

private:
  std::vector<uint8_t> bytes_;
};

std::vector<uint8_t> ZlibCompress(std::span<const uint8_t> input) {
  uLongf cap = compressBound(static_cast<uLong>(input.size()));
  std::vector<uint8_t> out(cap);
  const int ret = compress2(out.data(), &cap, input.data(), static_cast<uLong>(input.size()),
                            Z_DEFAULT_COMPRESSION);
  EXPECT_EQ(ret, Z_OK);
  out.resize(cap);
  return out;
}

std::vector<uint8_t> MakeLayerExtra(std::string_view pascalName, std::span<const uint8_t> extraInfo,
                                    std::span<const uint8_t> maskData = {}) {
  PsdBuilder b;
  b.section(maskData);
  b.u32(0);
  b.pascal(pascalName, 4);
  b.rawBytes(extraInfo);
  return b.data();
}

struct LayerSpec {
  std::string name;
  int32_t top = 0;
  int32_t left = 0;
  int32_t bottom = 0;
  int32_t right = 0;
  std::string blendMode = "norm";
  uint8_t opacity = 255;
  uint8_t clipping = 0;
  uint8_t flags = 0;
  std::vector<uint8_t> maskData;
  std::vector<std::pair<int16_t, std::vector<uint8_t>>> channels;
  std::vector<uint8_t> additionalInfo;
};

/// Encodes the layer count, records and channel data, without a leading section length.
std::vector<uint8_t> MakeLayerInfoBody(const std::vector<LayerSpec>& layers) {
  PsdBuilder layerInfo;
  layerInfo.i16(static_cast<int16_t>(layers.size()));
  for (const LayerSpec& layer : layers) {
    layerInfo.i32(layer.top);
    layerInfo.i32(layer.left);
    layerInfo.i32(layer.bottom);
    layerInfo.i32(layer.right);
    layerInfo.u16(static_cast<uint16_t>(layer.channels.size()));
    for (const auto& [chId, chData] : layer.channels) {
      layerInfo.i16(chId);
      layerInfo.u32(static_cast<uint32_t>(chData.size()));
    }
    layerInfo.raw("8BIM");
    layerInfo.raw(layer.blendMode);
    layerInfo.u8(layer.opacity);
    layerInfo.u8(layer.clipping);
    layerInfo.u8(layer.flags);
    layerInfo.u8(0);
    const auto extra = MakeLayerExtra(layer.name, layer.additionalInfo, layer.maskData);
    layerInfo.section(extra);
  }
  for (const LayerSpec& layer : layers) {
    for (const auto& [chId, chData] : layer.channels) {
      (void)chId;
      layerInfo.rawBytes(chData);
    }
  }
  return layerInfo.data();
}

std::vector<uint8_t> BuildPsdWithLayers(uint32_t width, uint32_t height, uint16_t headerChannels,
                                        uint16_t depth, uint16_t colorMode,
                                        const std::vector<LayerSpec>& layers,
                                        std::span<const uint8_t> imageResources = {},
                                        std::span<const uint8_t> mergedImageData = {}) {
  PsdBuilder psd;
  psd.header(1, headerChannels, height, width, depth, colorMode);
  psd.u32(0);
  psd.section(imageResources);

  if (layers.empty()) {
    psd.u32(0);
  } else {
    PsdBuilder lmi;
    lmi.section(MakeLayerInfoBody(layers));
    lmi.u32(0);
    psd.section(lmi.data());
  }

  psd.rawBytes(mergedImageData);
  return psd.data();
}

std::vector<uint8_t> MakeRawChannel(std::span<const uint8_t> payload) {
  PsdBuilder b;
  b.u16(0);
  b.rawBytes(payload);
  return b.data();
}

std::vector<uint8_t> MakeSolidColorBlock(double r, double g, double b) {
  PsdBuilder desc;
  desc.u32(16);
  desc.unicodeString("");
  desc.keyOrClass("null");
  desc.u32(1);
  desc.keyOrClass("Clr ");
  desc.raw("Objc");
  desc.colorDescriptor(r, g, b);
  PsdBuilder out;
  out.evenBlock("8BIM", "SoCo", desc.data());
  return out.data();
}

std::vector<uint8_t> MakeVectorMaskRectBlock(double x0, double y0, double x1, double y1,
                                             uint32_t flags = 0) {
  PsdBuilder body;
  body.u32(3);
  body.u32(flags);
  body.pathLength(0, 4);
  body.pathKnot(1, x0, y0, x0, y0, x0, y0);
  body.pathKnot(1, x1, y0, x1, y0, x1, y0);
  body.pathKnot(1, x1, y1, x1, y1, x1, y1);
  body.pathKnot(1, x0, y1, x0, y1, x0, y1);
  PsdBuilder out;
  out.evenBlock("8BIM", "vmsk", body.data());
  return out.data();
}

std::vector<uint8_t> MakeSectionDividerBlock(uint32_t type) {
  PsdBuilder body;
  body.u32(type);
  PsdBuilder out;
  out.evenBlock("8BIM", "lsct", body.data());
  return out.data();
}

std::vector<uint8_t> MakeUnicodeNameBlock(std::string_view ascii) {
  PsdBuilder body;
  body.unicodeString(ascii);
  PsdBuilder out;
  out.evenBlock("8BIM", "luni", body.data());
  return out.data();
}

void VerifySvgRoundTrips(std::string_view svg) {
  auto xmlDoc = xml::XMLParser::Parse(svg);
  ASSERT_TRUE(xmlDoc.hasResult()) << "XML parse failed: " << xmlDoc.error().reason << "\n" << svg;
  ParseWarningSink warnings;
  svg::parser::SVGParser::Options opts;
  auto svgDoc = svg::parser::SVGParser::ParseSVG(svg, warnings, opts);
  ASSERT_TRUE(svgDoc.hasResult()) << "SVG parse failed: " << svgDoc.error().reason << "\n" << svg;
}

TEST(PsdImportTest, RejectsInvalidAndUnsupportedHeaders) {
  ExpectErrorCode(ImportPsdToSvg({}), PsdImportErrorCode::EmptyInput);

  PsdBuilder badSig;
  badSig.raw("NOPE");
  badSig.u16(1);
  for (int i = 0; i < 20; ++i) {
    badSig.u8(0);
  }
  EXPECT_FALSE(IsPsdData(badSig.data()));
  ExpectErrorCode(ImportPsdToSvg(badSig.data()), PsdImportErrorCode::InvalidSignature);

  PsdBuilder psb;
  psb.header(2, 3, 4, 4, 8, 3);
  EXPECT_TRUE(IsPsdData(psb.data()));
  ExpectErrorCode(ImportPsdToSvg(psb.data()), PsdImportErrorCode::UnsupportedVersion);

  PsdBuilder lab;
  lab.header(1, 3, 4, 4, 8, 9);
  ExpectErrorCode(ImportPsdToSvg(lab.data()), PsdImportErrorCode::UnsupportedColorMode);

  PsdBuilder bit32;
  bit32.header(1, 3, 4, 4, 32, 3);
  ExpectErrorCode(ImportPsdToSvg(bit32.data()), PsdImportErrorCode::UnsupportedBitDepth);
}

TEST(PsdImportTest, EnforcesResourceLimits) {
  PsdBuilder wide;
  wide.header(1, 3, 10, 200, 8, 3);
  wide.u32(0);
  wide.u32(0);
  wide.u32(0);
  PsdImportOptions opts;
  opts.limits.maxWidth = 100;
  ExpectErrorCode(ImportPsdToSvg(wide.data(), opts), PsdImportErrorCode::LimitExceeded);

  PsdBuilder nested;
  nested.u32(16);
  for (int d = 0; d < 4; ++d) {
    nested.unicodeString("");
    nested.keyOrClass("null");
    nested.u32(1);
    nested.keyOrClass("sub ");
    nested.raw("Objc");
  }
  nested.unicodeString("");
  nested.keyOrClass("null");
  nested.u32(0);
  PsdBuilder info;
  info.evenBlock("8BIM", "SoCo", nested.data());
  LayerSpec layer{.name = "deep", .additionalInfo = info.data()};
  const auto psd = BuildPsdWithLayers(10, 10, 3, 8, 3, {layer});
  PsdImportOptions depthOpts;
  depthOpts.limits.maxDescriptorDepth = 3;
  ExpectErrorCode(ImportPsdToSvg(psd, depthOpts), PsdImportErrorCode::LimitExceeded);

  LayerSpec shape;
  shape.name = "Box";
  shape.additionalInfo = MakeVectorMaskRectBlock(0.1, 0.1, 0.9, 0.9);
  const auto soco = MakeSolidColorBlock(255, 0, 0);
  shape.additionalInfo.insert(shape.additionalInfo.end(), soco.begin(), soco.end());
  const auto shapePsd = BuildPsdWithLayers(100, 100, 3, 8, 3, {shape});
  PsdImportOptions smallOut;
  smallOut.limits.maxOutputSvgBytes = 16;
  ExpectErrorCode(ImportPsdToSvg(shapePsd, smallOut), PsdImportErrorCode::OutputTooLarge);

  // Oversized luni name must fail closed with LimitExceeded instead of silently falling back.
  LayerSpec longLuni{.name = "short", .additionalInfo = MakeUnicodeNameBlock("ABCDEFGHIJ")};
  const auto luniPsd = BuildPsdWithLayers(10, 10, 3, 8, 3, {longLuni});
  PsdImportOptions smallStr;
  smallStr.limits.maxStringBytes = 4;
  ExpectErrorCode(ImportPsdToSvg(luniPsd, smallStr), PsdImportErrorCode::LimitExceeded);

  // Oversized tdta raw blob must honor maxRawDescriptorBytes.
  PsdBuilder tdtaDesc;
  tdtaDesc.u32(16);
  tdtaDesc.unicodeString("");
  tdtaDesc.keyOrClass("null");
  tdtaDesc.u32(1);
  tdtaDesc.keyOrClass("data");
  tdtaDesc.raw("tdta");
  tdtaDesc.u32(128);
  for (int i = 0; i < 128; ++i) {
    tdtaDesc.u8(0x41);
  }
  PsdBuilder tdtaInfo;
  tdtaInfo.evenBlock("8BIM", "SoCo", tdtaDesc.data());
  LayerSpec tdtaLayer{.name = "raw", .additionalInfo = tdtaInfo.data()};
  const auto tdtaPsd = BuildPsdWithLayers(10, 10, 3, 8, 3, {tdtaLayer});
  PsdImportOptions smallRaw;
  smallRaw.limits.maxRawDescriptorBytes = 32;
  ExpectErrorCode(ImportPsdToSvg(tdtaPsd, smallRaw), PsdImportErrorCode::LimitExceeded);
}

TEST(PsdImportTest, ImportsGroupsShapeLayersBlendModesAndEscapesNames) {
  LayerSpec groupEnd;
  groupEnd.name = "</Layer group>";
  groupEnd.additionalInfo = MakeSectionDividerBlock(3);

  LayerSpec shape;
  shape.name = "orig";
  shape.opacity = 128;
  shape.blendMode = "mul ";
  shape.additionalInfo = MakeUnicodeNameBlock("Card <A> & \"B\"");
  PsdBuilder iopa;
  iopa.evenBlock("8BIM", "iOpa", std::array<uint8_t, 1>{128});
  const auto vmsk = MakeVectorMaskRectBlock(0.1, 0.2, 0.6, 0.8);
  const auto soco = MakeSolidColorBlock(255, 128, 0);
  shape.additionalInfo.insert(shape.additionalInfo.end(), iopa.data().begin(), iopa.data().end());
  shape.additionalInfo.insert(shape.additionalInfo.end(), vmsk.begin(), vmsk.end());
  shape.additionalInfo.insert(shape.additionalInfo.end(), soco.begin(), soco.end());

  LayerSpec groupStart;
  groupStart.name = "UI Group";
  groupStart.flags = 0x02;
  groupStart.additionalInfo = MakeSectionDividerBlock(1);

  const auto psd = BuildPsdWithLayers(200, 100, 4, 8, 3, {groupEnd, shape, groupStart});
  ASSERT_TRUE(IsPsdData(psd));

  auto res = ImportPsdToSvg(psd);
  ASSERT_TRUE(res.has_value()) << res.error();
  EXPECT_EQ(res->width, 200u);
  EXPECT_EQ(res->height, 100u);
  EXPECT_THAT(res->svg, HasSubstr("<g id=\"UI-Group\" data-name=\"UI Group\" display=\"none\" "
                                  "style=\"isolation: isolate\">"));
  EXPECT_THAT(res->svg, HasSubstr("data-name=\"Card &lt;A&gt; &amp; &quot;B&quot;\""));
  EXPECT_THAT(res->svg, HasSubstr("style=\"mix-blend-mode: multiply\""));
  EXPECT_THAT(res->svg, HasSubstr("fill=\"#ff8000\""));
  EXPECT_THAT(res->svg, HasSubstr("M20 20 L120 20 L120 80 L20 80 L20 20 Z"));
  VerifySvgRoundTrips(res->svg);
}

TEST(PsdImportTest, ImportsGradientVogkRoundedRectAndVectorStroke) {
  PsdBuilder gdfl;
  gdfl.u32(16);
  gdfl.unicodeString("");
  gdfl.keyOrClass("null");
  gdfl.u32(4);
  gdfl.keyOrClass("Type");
  gdfl.raw("enum");
  gdfl.keyOrClass("GrdT");
  gdfl.keyOrClass("Lnr ");
  gdfl.keyOrClass("Angl");
  gdfl.unitFloat("#Ang", 0.0);
  gdfl.keyOrClass("Scl ");
  gdfl.unitFloat("#Prc", 100.0);
  gdfl.keyOrClass("Grad");
  gdfl.raw("Objc");
  gdfl.unicodeString("");
  gdfl.keyOrClass("Grdn");
  gdfl.u32(2);
  gdfl.keyOrClass("Clrs");
  gdfl.raw("VlLs");
  gdfl.u32(2);
  for (auto [loc, r, g, b] : {std::tuple{0, 255.0, 0.0, 0.0}, std::tuple{4096, 0.0, 0.0, 255.0}}) {
    gdfl.raw("Objc");
    gdfl.unicodeString("");
    gdfl.keyOrClass("Clrt");
    gdfl.u32(2);
    gdfl.keyOrClass("Lctn");
    gdfl.raw("long");
    gdfl.i32(loc);
    gdfl.keyOrClass("Clr ");
    gdfl.raw("Objc");
    gdfl.colorDescriptor(r, g, b);
  }
  gdfl.keyOrClass("Trns");
  gdfl.raw("VlLs");
  gdfl.u32(3);
  for (auto [loc, op] : {std::tuple{0, 0.0}, std::tuple{2048, 100.0}, std::tuple{4096, 0.0}}) {
    gdfl.raw("Objc");
    gdfl.unicodeString("");
    gdfl.keyOrClass("TrnS");
    gdfl.u32(2);
    gdfl.keyOrClass("Lctn");
    gdfl.raw("long");
    gdfl.i32(loc);
    gdfl.keyOrClass("Opct");
    gdfl.unitFloat("#Prc", op);
  }

  PsdBuilder vstk;
  vstk.u32(16);
  vstk.unicodeString("");
  vstk.keyOrClass("null");
  vstk.u32(7);
  vstk.keyOrClass("strokeEnabled");
  vstk.raw("bool");
  vstk.u8(1);
  vstk.keyOrClass("fillEnabled");
  vstk.raw("bool");
  vstk.u8(1);
  vstk.keyOrClass("strokeStyleLineWidth");
  vstk.unitFloat("#Pxl", 3.0);
  vstk.keyOrClass("strokeStyleLineCapType");
  vstk.raw("enum");
  vstk.keyOrClass("strokeStyleLineCapType");
  vstk.keyOrClass("strokeStyleRoundCap");
  vstk.keyOrClass("strokeStyleLineJoinType");
  vstk.raw("enum");
  vstk.keyOrClass("strokeStyleLineJoinType");
  vstk.keyOrClass("strokeStyleBevelJoin");
  vstk.keyOrClass("strokeStyleLineDashSet");
  vstk.raw("VlLs");
  vstk.u32(2);
  // #Nne dash values are multiples of strokeStyleLineWidth (3px -> 15, 6).
  vstk.unitFloat("#Nne", 5.0);
  vstk.unitFloat("#Nne", 2.0);
  vstk.keyOrClass("strokeStyleContent");
  vstk.raw("Objc");
  vstk.unicodeString("");
  vstk.keyOrClass("solidColorLayer");
  vstk.u32(1);
  vstk.keyOrClass("Clr ");
  vstk.raw("Objc");
  vstk.colorDescriptor(0.0, 255.0, 0.0);

  PsdBuilder vogk;
  vogk.u32(1);
  vogk.u32(16);
  vogk.unicodeString("");
  vogk.keyOrClass("null");
  vogk.u32(1);
  vogk.keyOrClass("keyDescriptorList");
  vogk.raw("VlLs");
  vogk.u32(1);
  vogk.raw("Objc");
  vogk.unicodeString("");
  vogk.keyOrClass("shapeStyle");
  vogk.u32(4);
  vogk.keyOrClass("keyShapeInvalidated");
  vogk.raw("bool");
  vogk.u8(0);
  vogk.keyOrClass("keyOriginType");
  vogk.raw("long");
  vogk.i32(2);
  vogk.keyOrClass("keyOriginShapeBBox");
  vogk.raw("Objc");
  vogk.unicodeString("");
  vogk.keyOrClass("classFloatRect");
  vogk.u32(4);
  vogk.keyOrClass("Top ");
  vogk.unitFloat("#Pxl", 10.0);
  vogk.keyOrClass("Left");
  vogk.unitFloat("#Pxl", 20.0);
  vogk.keyOrClass("Btom");
  vogk.unitFloat("#Pxl", 70.0);
  vogk.keyOrClass("Rght");
  vogk.unitFloat("#Pxl", 120.0);
  vogk.keyOrClass("keyOriginRRectRadii");
  vogk.raw("Objc");
  vogk.unicodeString("");
  vogk.keyOrClass("radii");
  vogk.u32(4);
  for (std::string_view corner : {"topLeft", "topRight", "bottomRight", "bottomLeft"}) {
    vogk.keyOrClass(corner);
    vogk.unitFloat("#Pxl", 8.0);
  }

  PsdBuilder extras;
  extras.evenBlock("8BIM", "GdFl", gdfl.data());
  extras.evenBlock("8BIM", "vstk", vstk.data());
  extras.evenBlock("8BIM", "vogk", vogk.data());

  LayerSpec layer{.name = "Badge", .additionalInfo = extras.data()};
  const auto psd = BuildPsdWithLayers(160, 100, 3, 8, 3, {layer});
  auto res = ImportPsdToSvg(psd);
  ASSERT_TRUE(res.has_value()) << res.error();
  EXPECT_THAT(res->svg, HasSubstr("<linearGradient id=\"grad-1\""));
  EXPECT_THAT(res->svg, HasSubstr("stop-color=\"#ff0000\""));
  EXPECT_THAT(res->svg, HasSubstr("offset=\"0.5\""));
  EXPECT_THAT(res->svg, HasSubstr("stop-color=\"#0000ff\""));
  EXPECT_THAT(res->svg, HasSubstr("<rect "));
  EXPECT_THAT(res->svg, HasSubstr("rx=\"8\" ry=\"8\""));
  EXPECT_THAT(res->svg, HasSubstr("stroke=\"#00ff00\""));
  EXPECT_THAT(res->svg, HasSubstr("stroke-linecap=\"round\""));
  EXPECT_THAT(res->svg, HasSubstr("stroke-linejoin=\"bevel\""));
  EXPECT_THAT(res->svg, HasSubstr("stroke-dasharray=\"15 6\""));
  VerifySvgRoundTrips(res->svg);
}

TEST(PsdImportTest, DecodesPackBitsZipAndZipPredictionChannels) {
  const std::vector<uint8_t> expected = {10, 10, 10, 10, 10, 20, 30, 40};
  size_t totalDecomp = 0;
  PsdImportLimits limits;

  const std::vector<uint8_t> rleEncoded = {0x00, 0x02, 0x00, 0x05, static_cast<uint8_t>(-3), 10, 3,
                                           10,   20,   30,   40};
  auto rleRes = DecodePsdChannel(1, rleEncoded, 4, 2, 8, limits, &totalDecomp, 0);
  ASSERT_TRUE(rleRes.has_value()) << rleRes.error();
  EXPECT_THAT(*rleRes, Eq(expected));

  const auto zipEncoded = ZlibCompress(expected);
  auto zipRes = DecodePsdChannel(2, zipEncoded, 4, 2, 8, limits, &totalDecomp, 0);
  ASSERT_TRUE(zipRes.has_value()) << zipRes.error();
  EXPECT_THAT(*zipRes, Eq(expected));

  const std::vector<uint8_t> delta = {10, 0, 0, 0, 10, 10, 10, 10};
  const auto zipPredEncoded = ZlibCompress(delta);
  auto zipPredRes = DecodePsdChannel(3, zipPredEncoded, 4, 2, 8, limits, &totalDecomp, 0);
  ASSERT_TRUE(zipPredRes.has_value()) << zipPredRes.error();
  EXPECT_THAT(*zipPredRes, Eq(expected));

  const std::vector<uint8_t> badRle = {0x00, 0x01, 0x00, 0x01, 0x00};
  ExpectErrorCode(DecodePsdChannel(1, badRle, 4, 2, 8, limits, &totalDecomp, 0),
                  PsdImportErrorCode::DecompressionFailed);
}

TEST(PsdImportTest, ImportsRasterLayerAndValidatesEmbeddedPngAndCmyk) {
  const std::vector<uint8_t> merged = {
      0x00, 0x00,  // Raw compression.
      0,    255,   // C plane (inverted).
      255,  0,     // M plane (inverted).
      255,  0,     // Y plane (inverted).
      255,  255,   // K plane (inverted).
  };
  const auto psd = BuildPsdWithLayers(2, 1, 4, 8, 4, {}, {}, merged);
  auto res = ImportPsdToSvg(psd);
  ASSERT_TRUE(res.has_value()) << res.error();
  VerifySvgRoundTrips(res->svg);

  const auto scanline = ExtractAndVerifyPngScanline(res->svg, 2, 1);
  EXPECT_THAT(scanline, ElementsAre(0, 0, 255, 255, 255, 255, 0, 0, 255));
}

TEST(PsdImportTest, ImportsClippingMaskGlobalPathsBasicTextAndEmptyEffects) {
  LayerSpec base;
  base.name = "Base";
  base.additionalInfo = MakeVectorMaskRectBlock(0.0, 0.0, 0.5, 1.0);
  const auto baseColor = MakeSolidColorBlock(20, 40, 60);
  base.additionalInfo.insert(base.additionalInfo.end(), baseColor.begin(), baseColor.end());

  LayerSpec clipped;
  clipped.name = "Clipped";
  clipped.top = 0;
  clipped.left = 0;
  clipped.bottom = 1;
  clipped.right = 1;
  clipped.clipping = 1;
  clipped.channels = {
      {0, MakeRawChannel(std::array<uint8_t, 1>{200})},
      {1, MakeRawChannel(std::array<uint8_t, 1>{100})},
      {2, MakeRawChannel(std::array<uint8_t, 1>{50})},
      {-1, MakeRawChannel(std::array<uint8_t, 1>{255})},
  };
  PsdBuilder lfxPayload;
  lfxPayload.u32(0);
  lfxPayload.u32(16);
  lfxPayload.unicodeString("");
  lfxPayload.keyOrClass("Lefx");
  lfxPayload.u32(0);
  PsdBuilder lfxBlock;
  lfxBlock.evenBlock("8BIM", "lfx2", lfxPayload.data());
  clipped.additionalInfo = lfxBlock.data();

  PsdBuilder tyshBody;
  tyshBody.u16(1);
  tyshBody.f64(1.0);
  tyshBody.f64(0.0);
  tyshBody.f64(0.0);
  tyshBody.f64(1.0);
  tyshBody.f64(12.0);
  tyshBody.f64(34.0);
  tyshBody.u16(50);
  tyshBody.u32(16);
  tyshBody.unicodeString("");
  tyshBody.keyOrClass("TxLr");
  tyshBody.u32(2);
  tyshBody.keyOrClass("Txt ");
  tyshBody.raw("TEXT");
  tyshBody.unicodeString("Hi <SVG>");
  const std::string_view engine =
      "<< /StyleSheetSet [ << /StyleSheetData << /FontSize 24 /FillColor << /Values [ 0.5 1 0 0 ] "
      ">> >> >> ] >>";
  tyshBody.keyOrClass("EngineData");
  tyshBody.raw("tdta");
  tyshBody.u32(static_cast<uint32_t>(engine.size()));
  tyshBody.raw(engine);
  PsdBuilder tyshBlock;
  tyshBlock.evenBlock("8BIM", "TySh", tyshBody.data());
  PsdBuilder iopa;
  iopa.evenBlock("8BIM", "iOpa", std::array<uint8_t, 1>{128});
  LayerSpec textLayer{.name = "Title", .additionalInfo = tyshBlock.data()};
  textLayer.additionalInfo.insert(textLayer.additionalInfo.end(), iopa.data().begin(),
                                  iopa.data().end());

  PsdBuilder pathRecs;
  pathRecs.pathLength(0, 2);
  pathRecs.pathKnot(1, 0.0, 0.0, 0.2, 0.0, 0.2, 0.5);
  pathRecs.pathKnot(1, 1.0, 1.0, 0.8, 0.5, 0.8, 1.0);
  PsdBuilder resources;
  resources.raw("8BIM");
  resources.u16(2000);
  resources.pascal("Work Path", 2);
  resources.section(pathRecs.data());

  const auto psd =
      BuildPsdWithLayers(100, 50, 4, 8, 3, {base, clipped, textLayer}, resources.data());
  PsdImportOptions opts;
  opts.importGlobalPathsAsHidden = true;
  auto res = ImportPsdToSvg(psd, opts);
  ASSERT_TRUE(res.has_value()) << res.error();
  EXPECT_THAT(res->svg, HasSubstr("<clipPath id=\"clip-1\">"));
  EXPECT_THAT(res->svg, HasSubstr("<g clip-path=\"url(#clip-1)\">"));
  EXPECT_THAT(res->svg, HasSubstr("<text "));
  EXPECT_THAT(res->svg, HasSubstr("Hi &lt;SVG&gt;"));
  EXPECT_THAT(res->svg, HasSubstr("font-size=\"24\""));
  EXPECT_THAT(res->svg, HasSubstr("fill=\"#ff0000\""));
  // Combined fill-opacity = (128/255) * (128/255) = 0.252 emitted once.
  EXPECT_THAT(res->svg, HasSubstr("fill-opacity=\"0.252\""));
  EXPECT_THAT(res->svg, HasSubstr("<g id=\"psd-paths\" display=\"none\">"));
  VerifySvgRoundTrips(res->svg);
}

TEST(PsdImportTest, LowersCompatibleLayerEffectsToSvgFiltersAndWarnsOnUnsupported) {
  auto writeEffectHeader = [](PsdBuilder* b, std::string_view key, std::string_view classId,
                              uint32_t itemCount) {
    b->keyOrClass(key);
    b->raw("Objc");
    b->unicodeString("");
    b->keyOrClass(classId);
    b->u32(itemCount);
  };
  auto writeCommon = [](PsdBuilder* b, bool enabled, double opacity, double angle, double dist,
                        double blur, double r, double g, double bl) {
    b->keyOrClass("enab");
    b->raw("bool");
    b->u8(enabled ? 1 : 0);
    b->keyOrClass("Opct");
    b->unitFloat("#Prc", opacity);
    b->keyOrClass("lagl");
    b->unitFloat("#Ang", angle);
    b->keyOrClass("Dstn");
    b->unitFloat("#Pxl", dist);
    b->keyOrClass("blur");
    b->unitFloat("#Pxl", blur);
    b->keyOrClass("Clr ");
    b->raw("Objc");
    b->colorDescriptor(r, g, bl);
  };

  PsdBuilder lfx;
  lfx.u32(0);   // lfx2 version.
  lfx.u32(16);  // descriptor version.
  lfx.unicodeString("");
  lfx.keyOrClass("Lefx");
  lfx.u32(11);
  lfx.keyOrClass("masterFXSwitch");
  lfx.raw("bool");
  lfx.u8(1);

  // DrSh (Drop Shadow)
  writeEffectHeader(&lfx, "DrSh", "DrSh", 6);
  writeCommon(&lfx, true, 50.0, 120.0, 10.0, 8.0, 0.0, 0.0, 0.0);

  // OrGl (Outer Glow)
  writeEffectHeader(&lfx, "OrGl", "OrGl", 6);
  writeCommon(&lfx, true, 75.0, 0.0, 0.0, 6.0, 255.0, 255.0, 0.0);

  // IrSh (Inner Shadow)
  writeEffectHeader(&lfx, "IrSh", "IrSh", 6);
  writeCommon(&lfx, true, 40.0, 120.0, 4.0, 4.0, 0.0, 0.0, 0.0);

  // IrGl (Inner Glow, from center)
  writeEffectHeader(&lfx, "IrGl", "IrGl", 7);
  writeCommon(&lfx, true, 60.0, 0.0, 0.0, 4.0, 255.0, 255.0, 255.0);
  lfx.keyOrClass("glwS");
  lfx.raw("enum");
  lfx.keyOrClass("IGSr");
  lfx.keyOrClass("SrcC");

  // SoFi (Color Overlay with Multiply blend mode)
  writeEffectHeader(&lfx, "SoFi", "SoFi", 4);
  lfx.keyOrClass("enab");
  lfx.raw("bool");
  lfx.u8(1);
  lfx.keyOrClass("Opct");
  lfx.unitFloat("#Prc", 50.0);
  lfx.keyOrClass("Md  ");
  lfx.raw("enum");
  lfx.keyOrClass("BlnM");
  lfx.keyOrClass("Mltp");
  lfx.keyOrClass("Clr ");
  lfx.raw("Objc");
  lfx.colorDescriptor(255.0, 0.0, 0.0);

  // GrFl (Gradient Overlay)
  writeEffectHeader(&lfx, "GrFl", "GrFl", 5);
  lfx.keyOrClass("enab");
  lfx.raw("bool");
  lfx.u8(1);
  lfx.keyOrClass("Opct");
  lfx.unitFloat("#Prc", 80.0);
  lfx.keyOrClass("Type");
  lfx.raw("enum");
  lfx.keyOrClass("GrdT");
  lfx.keyOrClass("Lnr ");
  lfx.keyOrClass("Angl");
  lfx.unitFloat("#Ang", 90.0);
  lfx.keyOrClass("Grad");
  lfx.raw("Objc");
  lfx.unicodeString("");
  lfx.keyOrClass("Grdn");
  lfx.u32(1);
  lfx.keyOrClass("Clrs");
  lfx.raw("VlLs");
  lfx.u32(2);
  for (auto [loc, r, g, bl] : {std::tuple{0, 255.0, 0.0, 0.0}, std::tuple{4096, 0.0, 0.0, 255.0}}) {
    lfx.raw("Objc");
    lfx.unicodeString("");
    lfx.keyOrClass("Clrt");
    lfx.u32(2);
    lfx.keyOrClass("Lctn");
    lfx.raw("long");
    lfx.i32(loc);
    lfx.keyOrClass("Clr ");
    lfx.raw("Objc");
    lfx.colorDescriptor(r, g, bl);
  }

  // FrFX (Stroke, Outside)
  writeEffectHeader(&lfx, "FrFX", "FrFX", 5);
  lfx.keyOrClass("enab");
  lfx.raw("bool");
  lfx.u8(1);
  lfx.keyOrClass("Opct");
  lfx.unitFloat("#Prc", 100.0);
  lfx.keyOrClass("Sz  ");
  lfx.unitFloat("#Pxl", 3.0);
  lfx.keyOrClass("Styl");
  lfx.raw("enum");
  lfx.keyOrClass("FStl");
  lfx.keyOrClass("OutF");
  lfx.keyOrClass("Clr ");
  lfx.raw("Objc");
  lfx.colorDescriptor(0.0, 255.0, 0.0);

  // Unsupported Photoshop-only effects emit warnings.
  for (std::string_view key : {"ebbl", "ChFX", "patternFill"}) {
    writeEffectHeader(&lfx, key, key, 1);
    lfx.keyOrClass("enab");
    lfx.raw("bool");
    lfx.u8(1);
  }

  PsdBuilder info;
  info.evenBlock("8BIM", "lfx2", lfx.data());
  const auto vmsk = MakeVectorMaskRectBlock(0.2, 0.2, 0.8, 0.8);
  const auto soco = MakeSolidColorBlock(32, 64, 128);
  info.rawBytes(vmsk);
  info.rawBytes(soco);

  LayerSpec layer{.name = "Styled", .additionalInfo = info.data()};
  const auto psd = BuildPsdWithLayers(100, 100, 3, 8, 3, {layer});
  auto res = ImportPsdToSvg(psd);
  ASSERT_TRUE(res.has_value()) << res.error();
  EXPECT_THAT(res->svg, HasSubstr("<filter id=\"filter-1\""));
  EXPECT_THAT(res->svg, HasSubstr("color-interpolation-filters=\"sRGB\""));
  EXPECT_THAT(res->svg, HasSubstr("filter=\"url(#filter-1)\""));
  EXPECT_THAT(res->svg, HasSubstr("<feOffset in=\"SourceAlpha\" dx=\"5\" dy=\"8.6603\""));
  EXPECT_THAT(res->svg, HasSubstr("<feGaussianBlur "));
  EXPECT_THAT(res->svg, HasSubstr("result=\"fx_drsh_"));
  EXPECT_THAT(res->svg, HasSubstr("result=\"fx_orgl_"));
  EXPECT_THAT(res->svg, HasSubstr("result=\"fx_irsh_"));
  EXPECT_THAT(res->svg, HasSubstr("result=\"fx_irgl_"));
  EXPECT_THAT(res->svg,
              HasSubstr("operator=\"arithmetic\" k1=\"0.5\" k2=\"0\" k3=\"0.5\" k4=\"0\""));
  EXPECT_THAT(res->svg, HasSubstr("operator=\"atop\" result=\"fx_ovcomp_"));
  EXPECT_THAT(res->svg, HasSubstr("<feImage href=\"data:image/png;base64,"));
  EXPECT_THAT(res->svg,
              HasSubstr("<feMorphology in=\"SourceAlpha\" operator=\"dilate\" radius=\"3\""));
  EXPECT_THAT(res->svg, HasSubstr("result=\"fx_frfx_"));
  EXPECT_THAT(res->svg, HasSubstr("<feFlood flood-color=\"#000000\" flood-opacity=\"1\""));
  EXPECT_THAT(res->warnings,
              Contains(Field(&PsdImportWarning::code, Eq("unsupported_layer_effect_type"))));
  VerifySvgRoundTrips(res->svg);

  // Disabled masterFXSwitch emits no filter and no warnings.
  PsdBuilder off;
  off.u32(0);
  off.u32(16);
  off.unicodeString("");
  off.keyOrClass("Lefx");
  off.u32(2);
  off.keyOrClass("masterFXSwitch");
  off.raw("bool");
  off.u8(0);
  writeEffectHeader(&off, "ebbl", "ebbl", 1);
  off.keyOrClass("enab");
  off.raw("bool");
  off.u8(1);
  PsdBuilder offInfo;
  offInfo.evenBlock("8BIM", "lmfx", off.data());
  offInfo.rawBytes(vmsk);
  offInfo.rawBytes(soco);
  LayerSpec offLayer{.name = "Unstyled", .additionalInfo = offInfo.data()};
  const auto offPsd = BuildPsdWithLayers(100, 100, 3, 8, 3, {offLayer});
  auto offRes = ImportPsdToSvg(offPsd);
  ASSERT_TRUE(offRes.has_value()) << offRes.error();
  EXPECT_THAT(offRes->svg, Not(HasSubstr("<filter ")));
  EXPECT_THAT(offRes->warnings, testing::IsEmpty());
  VerifySvgRoundTrips(offRes->svg);

  // Exercise Inside/Centered FrFX, pattern FrFX warning, and noise GrFl warning.
  PsdBuilder extraFx;
  extraFx.u32(16);  // Start directly at descriptor version 16.
  extraFx.unicodeString("");
  extraFx.keyOrClass("Lefx");
  extraFx.u32(3);
  extraFx.keyOrClass("frameFXMulti");
  extraFx.raw("VlLs");
  extraFx.u32(3);
  for (std::string_view styl : {"InsF", "CtrF", "OutF"}) {
    extraFx.raw("Objc");
    extraFx.unicodeString("");
    extraFx.keyOrClass("FrFX");
    extraFx.u32(styl == "OutF" ? 5 : 4);
    extraFx.keyOrClass("enab");
    extraFx.raw("bool");
    extraFx.u8(1);
    extraFx.keyOrClass("Opct");
    extraFx.unitFloat("#Prc", 100.0);
    extraFx.keyOrClass("Sz  ");
    extraFx.unitFloat("#Pxl", 2.0);
    extraFx.keyOrClass("Styl");
    extraFx.raw("enum");
    extraFx.keyOrClass("FStl");
    extraFx.keyOrClass(styl);
    if (styl == "OutF") {
      extraFx.keyOrClass("PntT");
      extraFx.raw("enum");
      extraFx.keyOrClass("FrFl");
      extraFx.keyOrClass("Ptrn");
    }
  }
  writeEffectHeader(&extraFx, "GrFl", "GrFl", 2);
  extraFx.keyOrClass("enab");
  extraFx.raw("bool");
  extraFx.u8(1);
  extraFx.keyOrClass("Grad");
  extraFx.raw("Objc");
  extraFx.unicodeString("");
  extraFx.keyOrClass("Grdn");
  extraFx.u32(1);
  extraFx.keyOrClass("GrdF");
  extraFx.raw("enum");
  extraFx.keyOrClass("GrdF");
  extraFx.keyOrClass("ClNs");
  writeEffectHeader(&extraFx, "OrGl", "OrGl", 3);
  extraFx.keyOrClass("enab");
  extraFx.raw("bool");
  extraFx.u8(1);
  extraFx.keyOrClass("blur");
  extraFx.unitFloat("#Pxl", 4.0);
  extraFx.keyOrClass("Grad");
  extraFx.raw("Objc");
  extraFx.unicodeString("");
  extraFx.keyOrClass("Grdn");
  extraFx.u32(1);
  extraFx.keyOrClass("Clrs");
  extraFx.raw("VlLs");
  extraFx.u32(1);
  extraFx.raw("Objc");
  extraFx.unicodeString("");
  extraFx.keyOrClass("Clrt");
  extraFx.u32(2);
  extraFx.keyOrClass("Lctn");
  extraFx.raw("long");
  extraFx.i32(0);
  extraFx.keyOrClass("Clr ");
  extraFx.raw("Objc");
  extraFx.colorDescriptor(255.0, 128.0, 0.0);

  PsdBuilder extraFxInfo;
  extraFxInfo.evenBlock("8BIM", "lmfx", extraFx.data());
  extraFxInfo.rawBytes(vmsk);
  extraFxInfo.rawBytes(soco);
  LayerSpec extraFxLayer{.name = "ExtraFx", .additionalInfo = extraFxInfo.data()};
  const auto extraFxPsd = BuildPsdWithLayers(100, 100, 3, 8, 3, {extraFxLayer});
  auto extraFxRes = ImportPsdToSvg(extraFxPsd);
  ASSERT_TRUE(extraFxRes.has_value()) << extraFxRes.error();
  EXPECT_THAT(extraFxRes->svg, HasSubstr("operator=\"erode\""));
  EXPECT_THAT(extraFxRes->svg, HasSubstr("operator=\"dilate\""));
  EXPECT_THAT(extraFxRes->svg, HasSubstr("flood-color=\"#ff8000\""));
  EXPECT_THAT(extraFxRes->warnings,
              Contains(Field(&PsdImportWarning::code, Eq("approximated_effect_gradient"))));
  EXPECT_THAT(extraFxRes->warnings,
              Contains(Field(&PsdImportWarning::code, Eq("unsupported_layer_effect_type"))));
  VerifySvgRoundTrips(extraFxRes->svg);
}

/// A 1x1 gray layer whose single raw channel holds \p sample.
LayerSpec MakeGrayPixelLayer(std::string name, std::span<const uint8_t> sample) {
  LayerSpec layer;
  layer.name = std::move(name);
  layer.bottom = 1;
  layer.right = 1;
  layer.channels = {{int16_t{0}, MakeRawChannel(sample)}};
  return layer;
}

/// Encodes a global `Lr16` block, which starts at a 4-byte boundary and is padded to one.
std::vector<uint8_t> MakeLr16Block(std::vector<uint8_t> body) {
  PsdBuilder block;
  block.raw("8BIM");
  block.raw("Lr16");
  block.u32(static_cast<uint32_t>(body.size()));
  body.resize((body.size() + 3) / 4 * 4);
  block.rawBytes(body);
  return block.data();
}

/// Builds a gray file with \p globalBlocks. \p sectionLayers go in the ordinary layer section, and
/// the flat picture is black.
std::vector<uint8_t> BuildPsdWithGlobalBlocks(uint32_t size, uint16_t depth,
                                              std::span<const uint8_t> globalBlocks,
                                              const std::vector<LayerSpec>& sectionLayers = {},
                                              std::span<const uint8_t> imageResources = {}) {
  PsdBuilder lmi;
  if (sectionLayers.empty()) {
    lmi.u32(0);
  } else {
    const std::vector<uint8_t> section = MakeLayerInfoBody(sectionLayers);
    lmi.section(section);
    if (section.size() % 2 != 0) {
      lmi.u8(0);
    }
  }
  lmi.u32(0);
  lmi.rawBytes(globalBlocks);

  PsdBuilder psd;
  psd.header(1, 1, size, size, depth, 1);
  psd.u32(0);
  psd.section(imageResources);
  psd.section(lmi.data());
  psd.u16(0);
  psd.rawBytes(std::vector<uint8_t>(static_cast<size_t>(size) * size * (depth / 8)));
  return psd.data();
}

/// Encodes a 16-bit channel in which every sample is \p sample, as ZIP with prediction.
std::vector<uint8_t> MakeFlatZip16Channel(uint32_t size, uint16_t sample) {
  PsdBuilder rows;
  for (uint32_t y = 0; y < size; ++y) {
    for (uint32_t x = 0; x < size; ++x) {
      rows.u16(x == 0 ? sample : 0);
    }
  }
  PsdBuilder channel;
  channel.u16(3);
  channel.rawBytes(ZlibCompress(rows.data()));
  return channel.data();
}

/// An opaque gray layer of \p size by \p size pixels with 16-bit samples.
LayerSpec MakeFlatZip16Layer(std::string name, uint32_t size) {
  LayerSpec layer;
  layer.name = std::move(name);
  layer.bottom = static_cast<int32_t>(size);
  layer.right = static_cast<int32_t>(size);
  layer.channels = {{int16_t{-1}, MakeFlatZip16Channel(size, 0xFFFF)},
                    {int16_t{0}, MakeFlatZip16Channel(size, 0x8000)}};
  return layer;
}

TEST(PsdImportTest, ReadsTheLayersOf16BitFilesFromTheirGlobalBlock) {
  const std::array<uint8_t, 2> dark = {0x20, 0x00};
  const std::array<uint8_t, 2> light = {0xE0, 0x00};
  const auto psd = BuildPsdWithGlobalBlocks(
      1, 16,
      MakeLr16Block(MakeLayerInfoBody(
          {MakeGrayPixelLayer("Lower", dark), MakeGrayPixelLayer("Upper", light)})));
  const auto result = ImportPsdToSvg(psd);
  ASSERT_THAT(result,
              HoldsValue(AllOf(HasLayers(ElementsAre("Lower", "Upper")), HasWarnings(IsEmpty()))));
  EXPECT_THAT(ExtractAndVerifyPngScanline(result->svg, 1, 1), ElementsAre(0, 32, 32, 32, 255));
  VerifySvgRoundTrips(result->svg);
}

TEST(PsdImportTest, PrefersTheGlobal16BitLayersOverTheCompatibilityCopy) {
  const std::array<uint8_t, 2> deep = {0x20, 0x00};
  const std::array<uint8_t, 1> shallow = {0x20};
  const auto psd = BuildPsdWithGlobalBlocks(
      1, 16, MakeLr16Block(MakeLayerInfoBody({MakeGrayPixelLayer("Deep", deep)})),
      {MakeGrayPixelLayer("Shallow", shallow)});
  const auto result = ImportPsdToSvg(psd);
  EXPECT_THAT(result, HoldsValue(HasLayers(ElementsAre("Deep"))));
}

TEST(PsdImportTest, SkipsGlobalLayerBlocksOfAnotherBitDepth) {
  const std::array<uint8_t, 1> shallow = {0x20};
  const std::array<uint8_t, 2> deep = {0xE0, 0x00};
  const auto psd = BuildPsdWithGlobalBlocks(
      1, 8, MakeLr16Block(MakeLayerInfoBody({MakeGrayPixelLayer("Deep", deep)})),
      {MakeGrayPixelLayer("Shallow", shallow)});
  const auto result = ImportPsdToSvg(psd);
  EXPECT_THAT(result, HoldsValue(AllOf(HasLayers(ElementsAre("Shallow")),
                                       HasWarnings(ElementsAre("unsupported_lr16_block")))));
}

TEST(PsdImportTest, ReadsHighlyCompressed16BitLayers) {
  const LayerSpec layer = MakeFlatZip16Layer("Opaque", 256);
  const size_t decodedBytes = 256u * 256u * 2u;
  EXPECT_GT(decodedBytes / layer.channels[0].second.size(), 128u);
  const auto result =
      ImportPsdToSvg(BuildPsdWithGlobalBlocks(256, 16, MakeLr16Block(MakeLayerInfoBody({layer}))));
  EXPECT_THAT(result, HoldsValue(AllOf(HasLayers(ElementsAre("Opaque")), HasWarnings(IsEmpty()))));
}

TEST(PsdImportTest, FallsBackToTheFlatPictureWhenThe16BitLayersCannotBeRead) {
  const std::array<uint8_t, 2> sample = {0x20, 0x00};
  LayerSpec cut = MakeGrayPixelLayer("Cut", sample);
  cut.channels[0].second.pop_back();
  PsdImportOptions options;
  options.limits.maxTotalLayerPixelBytes = 256u * 256u * 4u;
  options.limits.maxTotalDecompressedBytes = 256u * 256u * 2u * 4u;
  const std::vector<std::vector<uint8_t>> files = {
      BuildPsdWithGlobalBlocks(1, 16, MakeLr16Block(MakeLayerInfoBody({cut}))),
      BuildPsdWithGlobalBlocks(256, 16,
                               MakeLr16Block(MakeLayerInfoBody(
                                   {MakeFlatZip16Layer("A", 256), MakeFlatZip16Layer("B", 256)}))),
  };
  for (const std::vector<uint8_t>& file : files) {
    const auto result = ImportPsdToSvg(file, options);
    EXPECT_THAT(result,
                HoldsValue(AllOf(IsFlatPicture(), HasWarnings(ElementsAre("unreadable_layers")))));
  }
}

TEST(PsdImportTest, FallsBackToTheFlatPictureWhenThe16BitLayersMakeTooLargeAnSvg) {
  const std::array<uint8_t, 2> sample = {0x20, 0x00};
  std::vector<LayerSpec> layers;
  for (int i = 0; i < 40; ++i) {
    layers.push_back(MakeGrayPixelLayer("Layer", sample));
  }
  const auto psd = BuildPsdWithGlobalBlocks(1, 16, MakeLr16Block(MakeLayerInfoBody(layers)));
  PsdImportOptions options;
  options.limits.maxOutputSvgBytes = 2048;
  const auto result = ImportPsdToSvg(psd, options);
  EXPECT_THAT(result,
              HoldsValue(AllOf(IsFlatPicture(), HasWarnings(ElementsAre("oversized_layers")))));

  options.limits.maxOutputSvgBytes = 64;
  ExpectErrorCode(ImportPsdToSvg(psd, options), PsdImportErrorCode::OutputTooLarge);
}

TEST(PsdImportTest, FlatPictureOfA16BitFileKeepsItsTransparency) {
  const std::array<uint8_t, 2> sample = {0x20, 0x00};
  LayerSpec cut = MakeGrayPixelLayer("Cut", sample);
  cut.channels[0].second.pop_back();
  const struct {
    std::string_view warning;
    std::vector<LayerSpec> layers;
  } cases[] = {
      {"unreadable_layers", {cut}},
      {"oversized_layers", std::vector<LayerSpec>(40, MakeGrayPixelLayer("Layer", sample))},
  };
  for (const auto& testCase : cases) {
    SCOPED_TRACE(testCase.warning);
    std::vector<uint8_t> body = MakeLayerInfoBody(testCase.layers);
    // A negative layer count marks the last channel of the flat picture as transparency.
    const auto count = static_cast<uint16_t>(-static_cast<int>(testCase.layers.size()));
    body[0] = static_cast<uint8_t>(count >> 8);
    body[1] = static_cast<uint8_t>(count & 0xFFu);

    PsdBuilder lmi;
    lmi.u32(0);
    lmi.u32(0);
    lmi.rawBytes(MakeLr16Block(body));
    PsdBuilder psd;
    psd.header(1, 2, 1, 1, 16, 1);
    psd.u32(0);
    psd.u32(0);
    psd.section(lmi.data());
    psd.u16(0);
    psd.u16(0x2000);
    psd.u16(0x8000);

    PsdImportOptions options;
    options.limits.maxOutputSvgBytes = 2048;
    const auto result = ImportPsdToSvg(psd.data(), options);
    ASSERT_THAT(result,
                HoldsValue(AllOf(IsFlatPicture(), HasWarnings(ElementsAre(Eq(testCase.warning))))));
    EXPECT_THAT(ExtractAndVerifyPngScanline(result->svg, 1, 1), ElementsAre(0, 32, 32, 32, 128));
  }
}

/// Limits under which the flat picture of a file of 32 by 32 pixels is too large to embed.
PsdImportOptions OptionsWithoutFlatPicture() {
  PsdImportOptions options;
  options.limits.maxRasterEmbedPixels = 32u * 32u - 1u;
  return options;
}

TEST(PsdImportTest, ReportsUnreadable16BitLayersWithoutAFlatPicture) {
  const std::array<uint8_t, 2> sample = {0x20, 0x00};
  LayerSpec cut = MakeGrayPixelLayer("Cut", sample);
  cut.channels[0].second.pop_back();
  ExpectErrorCode(
      ImportPsdToSvg(BuildPsdWithGlobalBlocks(32, 16, MakeLr16Block(MakeLayerInfoBody({cut}))),
                     OptionsWithoutFlatPicture()),
      PsdImportErrorCode::DecompressionFailed);
}

TEST(PsdImportTest, ReportsOversized16BitLayersWithoutAFlatPicture) {
  const std::array<uint8_t, 2> sample = {0x20, 0x00};
  const std::vector<LayerSpec> layers(40, MakeGrayPixelLayer("Layer", sample));
  PsdImportOptions options = OptionsWithoutFlatPicture();
  options.limits.maxOutputSvgBytes = 2048;
  const auto result = ImportPsdToSvg(
      BuildPsdWithGlobalBlocks(32, 16, MakeLr16Block(MakeLayerInfoBody(layers))), options);
  ExpectErrorCode(result, PsdImportErrorCode::OutputTooLarge);
}

TEST(PsdImportTest, DropsTheWarningsOfDiscarded16BitLayers) {
  const std::array<uint8_t, 2> sample = {0x20, 0x00};
  LayerSpec adjustment = MakeGrayPixelLayer("Levels", sample);
  PsdBuilder levels;
  levels.evenBlock("8BIM", "levl", std::array<uint8_t, 4>{0, 0, 0, 0});
  adjustment.additionalInfo = levels.data();
  adjustment.flags = 0x02;
  LayerSpec cut = MakeGrayPixelLayer("Cut", sample);
  cut.channels[0].second.pop_back();
  const auto readable = ImportPsdToSvg(
      BuildPsdWithGlobalBlocks(1, 16, MakeLr16Block(MakeLayerInfoBody({adjustment}))));
  ASSERT_THAT(readable, HoldsValue(HasWarnings(ElementsAre("unsupported_adjustment_layer"))));

  const auto result = ImportPsdToSvg(
      BuildPsdWithGlobalBlocks(1, 16, MakeLr16Block(MakeLayerInfoBody({adjustment, cut}))));
  EXPECT_THAT(result, HoldsValue(HasWarnings(ElementsAre("unreadable_layers"))));
}

std::vector<uint8_t> MakeUserMaskMeta(int32_t top, int32_t left, int32_t bottom, int32_t right,
                                      uint8_t defaultColor, uint8_t flags = 0) {
  PsdBuilder b;
  b.i32(top);
  b.i32(left);
  b.i32(bottom);
  b.i32(right);
  b.u8(defaultColor);
  b.u8(flags);
  b.u16(0);
  return b.data();
}

/// A layer that has the info block \p key, and no pixels.
LayerSpec MakeInfoBlockLayer(std::string name, std::string_view key) {
  PsdBuilder info;
  info.evenBlock("8BIM", key, std::array<uint8_t, 4>{0, 0, 0, 0});
  LayerSpec layer;
  layer.name = std::move(name);
  layer.additionalInfo = info.data();
  return layer;
}

TEST(PsdImportTest, UsesTheFlatPictureWhenAVisible16BitLayerWouldBeMissing) {
  const std::array<uint8_t, 2> sample = {0x20, 0x00};
  LayerSpec masked = MakeGrayPixelLayer("LargeMask", sample);
  masked.maskData = MakeUserMaskMeta(0, 0, 32, 32, 0);
  masked.channels.emplace_back(int16_t{-2}, MakeFlatZip16Channel(32, 0xFFFF));
  PsdImportOptions options;
  options.limits.maxRasterEmbedPixels = 16;
  for (const LayerSpec& missing :
       {MakeFlatZip16Layer("LargeLayer", 32), masked, MakeInfoBlockLayer("Adjustment", "levl"),
        MakeInfoBlockLayer("Pattern", "PtFl")}) {
    SCOPED_TRACE(missing.name);
    const std::vector<LayerSpec> layers = {MakeGrayPixelLayer("Small", sample), missing};
    const auto result = ImportPsdToSvg(
        BuildPsdWithGlobalBlocks(4, 16, MakeLr16Block(MakeLayerInfoBody(layers))), options);
    EXPECT_THAT(result,
                HoldsValue(AllOf(IsFlatPicture(), HasWarnings(ElementsAre("omitted_layers")))));
  }
}

TEST(PsdImportTest, UsesTheFlatPictureWhenAll16BitLayersTogetherExceedTheImageBudget) {
  const std::array<uint8_t, 2> sample = {0x20, 0x00};
  const auto psd = BuildPsdWithGlobalBlocks(
      1, 16,
      MakeLr16Block(MakeLayerInfoBody(
          {MakeGrayPixelLayer("Lower", sample), MakeGrayPixelLayer("Upper", sample)})));
  // A PNG of one pixel takes about 70 bytes, so the limit has room for one.
  PsdImportOptions options;
  options.limits.maxTotalRasterEmbedBytes = 100;
  const auto result = ImportPsdToSvg(psd, options);
  EXPECT_THAT(result,
              HoldsValue(AllOf(IsFlatPicture(), HasWarnings(ElementsAre("omitted_layers")))));
}

TEST(PsdImportTest, KeepsThe16BitLayersWhenTheMissingOneIsHiddenOrThereIsNoFlatPicture) {
  const std::array<uint8_t, 2> sample = {0x20, 0x00};
  const LayerSpec small = MakeGrayPixelLayer("Small", sample);
  const LayerSpec large = MakeFlatZip16Layer("LargeLayer", 32);
  LayerSpec hidden = large;
  hidden.flags = 0x02;
  LayerSpec groupStart;
  groupStart.name = "</Layer group>";
  groupStart.additionalInfo = MakeSectionDividerBlock(3);
  LayerSpec hiddenGroup;
  hiddenGroup.name = "HiddenGroup";
  hiddenGroup.flags = 0x02;
  hiddenGroup.additionalInfo = MakeSectionDividerBlock(1);
  const struct {
    std::string_view name;
    std::vector<LayerSpec> layers;
    uint32_t canvasSize;
    std::vector<std::string> remaining;
  } cases[] = {
      {"hidden layer", {small, hidden}, 4, {"Small"}},
      {"layer in a hidden group",
       {small, groupStart, large, hiddenGroup},
       4,
       {"Small", "HiddenGroup"}},
      {"flat picture too large as well", {small, large}, 32, {"Small"}},
  };
  PsdImportOptions options;
  options.limits.maxRasterEmbedPixels = 16;
  for (const auto& testCase : cases) {
    SCOPED_TRACE(testCase.name);
    const auto result =
        ImportPsdToSvg(BuildPsdWithGlobalBlocks(testCase.canvasSize, 16,
                                                MakeLr16Block(MakeLayerInfoBody(testCase.layers))),
                       options);
    EXPECT_THAT(result, HoldsValue(AllOf(HasLayers(Eq(testCase.remaining)),
                                         HasWarnings(ElementsAre("raster_layer_too_large")))));
  }
}

TEST(PsdImportTest, UsesTheFlatPictureWhen16BitGroupsAreNestedTooDeep) {
  LayerSpec divider;
  divider.name = "Divider";
  divider.additionalInfo = MakeSectionDividerBlock(3);
  PsdImportOptions options;
  options.limits.maxGroupDepth = 2;
  const auto result = ImportPsdToSvg(
      BuildPsdWithGlobalBlocks(
          1, 16, MakeLr16Block(MakeLayerInfoBody(std::vector<LayerSpec>(3, divider)))),
      options);
  EXPECT_THAT(result,
              HoldsValue(AllOf(IsFlatPicture(), HasWarnings(ElementsAre("unreadable_layers")))));
}

TEST(PsdImportTest, ReportsTheErrorOfThe16BitLayersWhenTheFlatPictureIsDamagedToo) {
  const std::array<uint8_t, 2> sample = {0x20, 0x00};
  LayerSpec cut = MakeGrayPixelLayer("Cut", sample);
  cut.channels[0].second.pop_back();
  const std::vector<uint8_t> complete =
      BuildPsdWithGlobalBlocks(1, 16, MakeLr16Block(MakeLayerInfoBody({cut})));
  // The flat picture takes the last four bytes: its compression, then one sample.
  for (const size_t missingBytes : {4u, 3u, 1u}) {
    SCOPED_TRACE(missingBytes);
    const auto result = ImportPsdToSvg(std::span(complete).first(complete.size() - missingBytes));
    ExpectErrorCode(result, PsdImportErrorCode::DecompressionFailed);
    EXPECT_THAT(result.error().message, Eq("Truncated raw channel data"));
  }
}

TEST(PsdImportTest, ReadsOnlyTheColorAndAlphaPlanesOfTheFlatPicture) {
  const std::array<uint8_t, 8> planes = {10, 20, 30, 40, 50, 60, 70, 80};
  const std::array<uint8_t, 8> differences = {10, 10, 30, 10, 50, 10, 70, 10};
  PsdBuilder raw;
  raw.u16(0);
  raw.rawBytes(planes);
  PsdBuilder packBits;
  packBits.u16(1);
  for (int row = 0; row < 4; ++row) {
    packBits.u16(3);
  }
  for (size_t row = 0; row < 4; ++row) {
    packBits.u8(1);
    packBits.rawBytes(std::span(planes).subspan(row * 2, 2));
  }
  PsdBuilder zip;
  zip.u16(2);
  zip.rawBytes(ZlibCompress(planes));
  PsdBuilder zipWithPrediction;
  zipWithPrediction.u16(3);
  zipWithPrediction.rawBytes(ZlibCompress(differences));

  PsdImportOptions options;
  options.limits.maxTotalDecompressedBytes = 2;
  for (const PsdBuilder& picture : {raw, packBits, zip, zipWithPrediction}) {
    SCOPED_TRACE(testing::Message() << "compression " << int{picture.data()[1]});
    const auto result =
        ImportPsdToSvg(BuildPsdWithLayers(2, 1, 4, 8, 1, {}, {}, picture.data()), options);
    ASSERT_THAT(result, HoldsValue(IsFlatPicture()));
    EXPECT_THAT(ExtractAndVerifyPngScanline(result->svg, 2, 1),
                ElementsAre(0, 10, 10, 10, 255, 20, 20, 20, 255));
  }
}

TEST(PsdImportTest, TheErrorForTooLargeAnSvgFitsFilesWithoutLayers) {
  const std::array<uint8_t, 3> picture = {0, 0, 0x40};
  PsdImportOptions options;
  options.limits.maxOutputSvgBytes = 64;
  const auto result = ImportPsdToSvg(BuildPsdWithLayers(1, 1, 1, 8, 1, {}, {}, picture), options);
  ExpectErrorCode(result, PsdImportErrorCode::OutputTooLarge);
  EXPECT_THAT(result.error().message, HasSubstr("Make the picture smaller"));
  EXPECT_THAT(result.error().message, Not(HasSubstr("layers")));
}

TEST(PsdImportTest, UsesTheFirst16BitBlockThatHasLayers) {
  const std::array<uint8_t, 2> sample = {0x20, 0x00};
  std::vector<uint8_t> blocks = MakeLr16Block({});
  for (const std::vector<uint8_t>& block :
       {MakeLr16Block(MakeLayerInfoBody({})),
        MakeLr16Block(MakeLayerInfoBody({MakeGrayPixelLayer("First", sample)})),
        MakeLr16Block(MakeLayerInfoBody({MakeGrayPixelLayer("Second", sample)}))}) {
    blocks.insert(blocks.end(), block.begin(), block.end());
  }
  const auto result = ImportPsdToSvg(BuildPsdWithGlobalBlocks(1, 16, blocks));
  EXPECT_THAT(result, HoldsValue(HasLayers(ElementsAre("First"))));

  const auto sectionOnly = ImportPsdToSvg(BuildPsdWithGlobalBlocks(
      1, 16, MakeLr16Block(MakeLayerInfoBody({})), {MakeGrayPixelLayer("Section", sample)}));
  EXPECT_THAT(sectionOnly, HoldsValue(HasLayers(ElementsAre("Section"))));
}

/// \p count opaque gray layers of \p size by \p size pixels, made of 128-pixel PackBits runs.
std::vector<LayerSpec> MakeFlatLayers(int32_t size, size_t count) {
  PsdBuilder channel;
  channel.u16(1);
  const int32_t runsPerRow = size / 128;
  for (int32_t y = 0; y < size; ++y) {
    channel.u16(static_cast<uint16_t>(runsPerRow * 2));
  }
  for (int32_t run = 0; run < size * runsPerRow; ++run) {
    channel.u8(0x81);
    channel.u8(0x40);
  }
  LayerSpec layer;
  layer.name = "Flat";
  layer.bottom = size;
  layer.right = size;
  layer.channels = {{int16_t{0}, channel.data()}};
  return std::vector<LayerSpec>(count, layer);
}

TEST(PsdImportTest, BrowserLimitsRejectSmallFilesThatNeedTooMuchMemory) {
  PsdImportOptions options;
  options.limits = BrowserPsdImportLimits();
  const auto large = BuildPsdWithLayers(2048, 2048, 1, 8, 1, MakeFlatLayers(2048, 5));
  EXPECT_LT(large.size(), 512u * 1024u);
  const auto rejected = ImportPsdToSvg(large, options);
  ExpectErrorCode(rejected, PsdImportErrorCode::LimitExceeded);
  EXPECT_THAT(rejected.error().message, HasSubstr("Layer pixels"));
}

TEST(PsdImportTest, StandaloneUserMasksCountTowardTheLayerPixelLimit) {
  LayerSpec layer = MakeFlatLayers(256, 1).front();
  PsdBuilder mask;
  mask.i32(0);
  mask.i32(0);
  mask.i32(256);
  mask.i32(256);
  mask.u8(0);
  mask.u8(0);
  mask.u16(0);
  layer.maskData = mask.data();
  layer.channels = {{int16_t{-2}, layer.channels[0].second}};
  layer.additionalInfo = MakeSolidColorBlock(255, 0, 0);
  const auto vectorMask = MakeVectorMaskRectBlock(0, 0, 1, 1);
  layer.additionalInfo.insert(layer.additionalInfo.end(), vectorMask.begin(), vectorMask.end());

  PsdImportOptions options;
  options.limits.maxTotalLayerPixelBytes = 256u * 256u * 4u;
  const auto one = ImportPsdToSvg(BuildPsdWithLayers(256, 256, 1, 8, 1, {layer}), options);
  EXPECT_THAT(one, HoldsValue(HasLayers(ElementsAre("Flat"))));
  ExpectErrorCode(ImportPsdToSvg(BuildPsdWithLayers(256, 256, 1, 8, 1, {layer, layer}), options),
                  PsdImportErrorCode::LimitExceeded);
}

/// An 8-bit gray layer of one pixel.
LayerSpec MakeSmall8BitLayer(std::string name) {
  const std::array<uint8_t, 1> sample = {0x20};
  return MakeGrayPixelLayer(std::move(name), sample);
}

/// An 8-bit gray layer of one pixel whose channel data is cut off.
LayerSpec MakeCut8BitLayer() {
  LayerSpec cut = MakeSmall8BitLayer("Cut");
  cut.channels[0].second.pop_back();
  return cut;
}

/// A global block that is longer than its data.
std::vector<uint8_t> MakeCutGlobalBlock() {
  PsdBuilder block;
  block.raw("8BIM");
  block.raw("Patt");
  block.u32(100);
  block.u32(0);
  return block.data();
}

TEST(PsdImportTest, UsesTheFlatPictureWhenThe8BitLayersCannotBeUsed) {
  const LayerSpec small = MakeSmall8BitLayer("Small");
  LayerSpec divider;
  divider.name = "Divider";
  divider.additionalInfo = MakeSectionDividerBlock(3);
  const PsdImportOptions defaults;
  PsdImportOptions fewPixels;
  fewPixels.limits.maxRasterEmbedPixels = 16;
  PsdImportOptions fewImageBytes;
  fewImageBytes.limits.maxTotalRasterEmbedBytes = 100;
  PsdImportOptions fewLayerBytes;
  fewLayerBytes.limits.maxTotalLayerPixelBytes = 4;
  PsdImportOptions shortSection;
  shortSection.limits.maxLayerAndMaskBytes = 8;
  PsdImportOptions shallowGroups;
  shallowGroups.limits.maxGroupDepth = 1;
  PsdImportOptions smallSvg;
  smallSvg.limits.maxOutputSvgBytes = 2048;
  const struct {
    std::string_view name;
    std::vector<LayerSpec> layers;
    PsdImportOptions options;
    std::string_view warning;
  } cases[] = {
      {"layer too large", {small, MakeFlatLayers(128, 1).front()}, fewPixels, "omitted_layers"},
      {"images too large together", {small, small}, fewImageBytes, "omitted_layers"},
      {"layer pixels over the limit", {small, small}, fewLayerBytes, "unreadable_layers"},
      {"layer section over the limit", {small}, shortSection, "unreadable_layers"},
      {"cut channel", {small, MakeCut8BitLayer()}, defaults, "unreadable_layers"},
      {"groups too deep", {divider, divider}, shallowGroups, "unreadable_layers"},
      {"SVG too large", std::vector<LayerSpec>(40, small), smallSvg, "oversized_layers"},
  };
  for (const auto& testCase : cases) {
    SCOPED_TRACE(testCase.name);
    const auto result =
        ImportPsdToSvg(BuildPsdWithGlobalBlocks(4, 8, {}, testCase.layers), testCase.options);
    EXPECT_THAT(result,
                HoldsValue(AllOf(IsFlatPicture(), HasWarnings(ElementsAre(Eq(testCase.warning))))));
  }
}

TEST(PsdImportTest, Keeps8BitLayersNextToAnAdjustmentLayerOrWithoutAFlatPicture) {
  const LayerSpec small = MakeSmall8BitLayer("Small");
  EXPECT_THAT(ImportPsdToSvg(BuildPsdWithGlobalBlocks(
                  4, 8, {}, {small, MakeInfoBlockLayer("Adjustment", "levl")})),
              HoldsValue(AllOf(HasLayers(ElementsAre("Small")),
                               HasWarnings(ElementsAre("unsupported_adjustment_layer")))));
  EXPECT_THAT(
      ImportPsdToSvg(BuildPsdWithGlobalBlocks(32, 8, {}, {small, MakeFlatLayers(128, 1).front()}),
                     OptionsWithoutFlatPicture()),
      HoldsValue(AllOf(HasLayers(ElementsAre("Small")),
                       HasWarnings(ElementsAre("raster_layer_too_large")))));
}

/// Encodes image resource 1057, which holds a 4-byte version and then says with one byte whether
/// the flat picture is real.
std::vector<uint8_t> MakeVersionInfoResource(std::span<const uint8_t> payload) {
  PsdBuilder resource;
  resource.raw("8BIM");
  resource.u16(1057);
  resource.pascal("", 2);
  resource.section(payload);
  if (payload.size() % 2 != 0) {
    resource.u8(0);
  }
  return resource.data();
}

constexpr std::array<uint8_t, 5> kVersionInfoWithoutRealPicture = {0, 0, 0, 1, 0};
constexpr std::array<uint8_t, 5> kVersionInfoWithRealPicture = {0, 0, 0, 1, 1};

TEST(PsdImportTest, KeepsTheLayersWhenTheFlatPictureIsAPlaceholder) {
  const std::array<uint8_t, 2> deepSample = {0x20, 0x00};
  const std::vector<uint8_t> deepBlocks = MakeLr16Block(MakeLayerInfoBody(
      {MakeGrayPixelLayer("Small", deepSample), MakeFlatZip16Layer("Large", 128)}));
  const std::vector<LayerSpec> shallow = {MakeSmall8BitLayer("Small"),
                                          MakeFlatLayers(128, 1).front()};
  const auto resources = MakeVersionInfoResource(kVersionInfoWithoutRealPicture);
  PsdImportOptions options;
  options.limits.maxRasterEmbedPixels = 16;
  for (const std::vector<uint8_t>& file :
       {BuildPsdWithGlobalBlocks(4, 8, {}, shallow, resources),
        BuildPsdWithGlobalBlocks(4, 16, deepBlocks, {}, resources)}) {
    SCOPED_TRACE(testing::Message() << int{file[23]} << " bits");
    EXPECT_THAT(ImportPsdToSvg(file, options),
                HoldsValue(AllOf(HasLayers(ElementsAre("Small")),
                                 HasWarnings(ElementsAre("raster_layer_too_large")))));
  }
}

TEST(PsdImportTest, ReportsTheErrorOfTheLayersWhenTheFlatPictureIsAPlaceholder) {
  const auto resources = MakeVersionInfoResource(kVersionInfoWithoutRealPicture);
  ExpectErrorCode(
      ImportPsdToSvg(BuildPsdWithGlobalBlocks(4, 8, {}, {MakeCut8BitLayer()}, resources)),
      PsdImportErrorCode::DecompressionFailed);
  ExpectErrorCode(ImportPsdToSvg(BuildPsdWithGlobalBlocks(
                      4, 8, MakeCutGlobalBlock(), {MakeSmall8BitLayer("Small")}, resources)),
                  PsdImportErrorCode::MalformedLayerSection);
}

TEST(PsdImportTest, UsesTheFlatPictureUnlessTheFileCallsItAPlaceholder) {
  const auto realPicture = MakeVersionInfoResource(kVersionInfoWithRealPicture);
  const auto cutResource =
      MakeVersionInfoResource(std::span(kVersionInfoWithoutRealPicture).first(4));
  const std::vector<LayerSpec> layers = {MakeSmall8BitLayer("Small"),
                                         MakeFlatLayers(128, 1).front()};
  PsdImportOptions options;
  options.limits.maxRasterEmbedPixels = 16;
  const struct {
    std::string_view name;
    std::vector<uint8_t> resources;
  } cases[] = {{"real picture", realPicture}, {"cut resource", cutResource}, {"no resource", {}}};
  for (const auto& testCase : cases) {
    SCOPED_TRACE(testCase.name);
    EXPECT_THAT(
        ImportPsdToSvg(BuildPsdWithGlobalBlocks(4, 8, {}, layers, testCase.resources), options),
        HoldsValue(AllOf(IsFlatPicture(), HasWarnings(ElementsAre("omitted_layers")))));
  }
}

TEST(PsdImportTest, ShowsThePlaceholderOfAFileWithoutLayers) {
  const auto resources = MakeVersionInfoResource(kVersionInfoWithoutRealPicture);
  EXPECT_THAT(ImportPsdToSvg(BuildPsdWithGlobalBlocks(4, 8, {}, {}, resources)),
              HoldsValue(AllOf(IsFlatPicture(), HasWarnings(IsEmpty()))));
}

TEST(PsdImportTest, UsesTheFlatPictureWhenTheWarningAboutAMissingImageIsDropped) {
  const PsdImportOptions defaults;
  // Each adjustment layer gives one warning, so none is left for the image over the limit.
  std::vector<LayerSpec> layers(defaults.limits.maxWarnings,
                                MakeInfoBlockLayer("Adjustment", "levl"));
  layers.push_back(MakeSmall8BitLayer("Small"));
  layers.push_back(MakeSmall8BitLayer("Small"));
  EXPECT_THAT(ImportPsdToSvg(BuildPsdWithGlobalBlocks(4, 8, {}, layers)),
              HoldsValue(AllOf(HasLayers(ElementsAre("Small", "Small")),
                               HasWarnings(AllOf(testing::SizeIs(defaults.limits.maxWarnings),
                                                 testing::Each("unsupported_adjustment_layer"))))));

  PsdImportOptions fewImageBytes;
  fewImageBytes.limits.maxTotalRasterEmbedBytes = 100;
  EXPECT_THAT(ImportPsdToSvg(BuildPsdWithGlobalBlocks(4, 8, {}, layers), fewImageBytes),
              HoldsValue(AllOf(IsFlatPicture(), HasWarnings(ElementsAre("omitted_layers")))));
}

TEST(PsdImportTest, KeepsTheLayersWhenOnlyHiddenOnesAreMissing) {
  const LayerSpec small = MakeSmall8BitLayer("Small");
  LayerSpec hidden = MakeSmall8BitLayer("Hidden");
  hidden.flags = 0x02;
  const LayerSpec large = MakeFlatLayers(128, 1).front();
  LayerSpec hiddenLarge = large;
  hiddenLarge.flags = 0x02;
  LayerSpec clippedLarge = large;
  clippedLarge.clipping = 1;
  PsdImportOptions fewPixels;
  fewPixels.limits.maxRasterEmbedPixels = 16;
  PsdImportOptions fewImageBytes;
  fewImageBytes.limits.maxTotalRasterEmbedBytes = 100;
  const struct {
    std::string_view name;
    std::vector<LayerSpec> layers;
    PsdImportOptions options;
    std::vector<std::string> remaining;
    std::string_view warning;
  } cases[] = {
      {"too large", {small, hiddenLarge}, fewPixels, {"Small"}, "raster_layer_too_large"},
      {"clipped to a hidden layer",
       {small, hidden, clippedLarge},
       fewPixels,
       {"Small", "Hidden"},
       "raster_layer_too_large"},
      {"over the image limit", {small, hidden}, fewImageBytes, {"Small"}, "raster_encode_skipped"},
  };
  for (const auto& testCase : cases) {
    SCOPED_TRACE(testCase.name);
    const auto result =
        ImportPsdToSvg(BuildPsdWithGlobalBlocks(4, 8, {}, testCase.layers), testCase.options);
    EXPECT_THAT(result, HoldsValue(AllOf(HasLayers(Eq(testCase.remaining)),
                                         HasWarnings(ElementsAre(Eq(testCase.warning))))));
  }
}

TEST(PsdImportTest, HidesClippedLayersWithAHiddenBaseThatGivesNoClipShape) {
  const LayerSpec small = MakeSmall8BitLayer("Small");
  LayerSpec clipped = MakeSmall8BitLayer("Clipped");
  clipped.clipping = 1;
  LayerSpec hiddenLarge = MakeFlatLayers(128, 1).front();
  hiddenLarge.flags = 0x02;
  LayerSpec groupStart;
  groupStart.name = "</Layer group>";
  groupStart.additionalInfo = MakeSectionDividerBlock(3);
  LayerSpec group;
  group.name = "Group";
  group.additionalInfo = MakeSectionDividerBlock(1);
  LayerSpec hiddenGroup = group;
  hiddenGroup.flags = 0x02;
  const LayerSpec inner = MakeSmall8BitLayer("Inner");
  const struct {
    std::string_view name;
    std::vector<LayerSpec> layers;
    std::vector<std::string> all;
    std::vector<std::string> visible;
  } cases[] = {
      {"hidden layer that is too large",
       {small, hiddenLarge, clipped},
       {"Small", "Clipped"},
       {"Small"}},
      {"hidden group",
       {small, groupStart, inner, hiddenGroup, clipped},
       {"Small", "Group", "Inner", "Clipped"},
       {"Small"}},
      {"visible group",
       {small, groupStart, inner, group, clipped},
       {"Small", "Group", "Inner", "Clipped"},
       {"Small", "Group", "Inner", "Clipped"}},
  };
  PsdImportOptions options;
  options.limits.maxRasterEmbedPixels = 16;
  for (const auto& testCase : cases) {
    SCOPED_TRACE(testCase.name);
    EXPECT_THAT(
        ImportPsdToSvg(BuildPsdWithGlobalBlocks(4, 8, {}, testCase.layers), options),
        HoldsValue(AllOf(HasLayers(Eq(testCase.all)), HasVisibleLayers(Eq(testCase.visible)),
                         HasWarnings(Contains("clipping_base_unavailable")))));
  }
}

TEST(PsdImportTest, UsesTheFlatPictureWhenAGlobalBlockIsDamaged) {
  const std::array<uint8_t, 2> sample = {0x20, 0x00};
  std::vector<uint8_t> deepBlocks =
      MakeLr16Block(MakeLayerInfoBody({MakeGrayPixelLayer("Deep", sample)}));
  const std::vector<uint8_t> cutBlock = MakeCutGlobalBlock();
  deepBlocks.insert(deepBlocks.end(), cutBlock.begin(), cutBlock.end());
  for (const std::vector<uint8_t>& file :
       {BuildPsdWithGlobalBlocks(1, 16, deepBlocks),
        BuildPsdWithGlobalBlocks(1, 8, cutBlock, {MakeSmall8BitLayer("Shallow")})}) {
    SCOPED_TRACE(testing::Message() << int{file[23]} << " bits");
    EXPECT_THAT(ImportPsdToSvg(file),
                HoldsValue(AllOf(IsFlatPicture(), HasWarnings(ElementsAre("unreadable_layers")))));
  }
}

TEST(PsdImportTest, FlatPictureOfAnUnreadable8BitFileKeepsItsTransparency) {
  const struct {
    std::string_view name;
    LayerSpec layer;
    std::vector<uint8_t> globalBlocks;
  } cases[] = {{"cut channel", MakeCut8BitLayer(), {}},
               {"cut global block", MakeSmall8BitLayer("Small"), MakeCutGlobalBlock()}};
  for (const auto& testCase : cases) {
    SCOPED_TRACE(testCase.name);
    std::vector<uint8_t> body = MakeLayerInfoBody({testCase.layer});
    // A layer count of -1 marks the last channel of the flat picture as transparency.
    body[0] = 0xFF;
    body[1] = 0xFF;
    body.resize((body.size() + 1) / 2 * 2);
    PsdBuilder lmi;
    lmi.section(body);
    lmi.u32(0);
    lmi.rawBytes(testCase.globalBlocks);
    PsdBuilder psd;
    psd.header(1, 2, 1, 1, 8, 1);
    psd.u32(0);
    psd.u32(0);
    psd.section(lmi.data());
    psd.u16(0);
    psd.u8(0x20);
    psd.u8(0x80);
    const auto result = ImportPsdToSvg(psd.data());
    ASSERT_THAT(result,
                HoldsValue(AllOf(IsFlatPicture(), HasWarnings(ElementsAre("unreadable_layers")))));
    EXPECT_THAT(ExtractAndVerifyPngScanline(result->svg, 1, 1), ElementsAre(0, 32, 32, 32, 128));
  }
}

/// Returns \p file with a flat picture of \p samples, which take the place of its last bytes.
std::vector<uint8_t> WithFlatPicture(std::vector<uint8_t> file, std::span<const uint8_t> samples) {
  std::ranges::copy(samples, file.end() - static_cast<std::ptrdiff_t>(samples.size()));
  return file;
}

/// Returns \p count samples that compress badly.
std::vector<uint8_t> MakeNoise(size_t count) {
  std::vector<uint8_t> noise(count);
  uint32_t state = 1;
  for (uint8_t& sample : noise) {
    state = state * 1664525u + 1013904223u;
    sample = static_cast<uint8_t>(state >> 24);
  }
  return noise;
}

TEST(PsdImportTest, UsesTheLayersWhenTheFlatPictureExceedsTheImageBudget) {
  // A PNG of one pixel takes about 70 bytes, so the limit has room for one.
  PsdImportOptions options;
  options.limits.maxTotalRasterEmbedBytes = 100;
  const std::vector<uint8_t> noise = MakeNoise(16u * 16u);

  const auto twoLayers = BuildPsdWithGlobalBlocks(
      16, 8, {}, {MakeSmall8BitLayer("First"), MakeSmall8BitLayer("Second")});
  EXPECT_THAT(ImportPsdToSvg(WithFlatPicture(twoLayers, noise), options),
              HoldsValue(AllOf(HasLayers(ElementsAre("First")),
                               HasWarnings(ElementsAre("raster_encode_skipped")))));

  const auto cutLayer = BuildPsdWithGlobalBlocks(16, 8, {}, {MakeCut8BitLayer()});
  ExpectErrorCode(ImportPsdToSvg(WithFlatPicture(cutLayer, noise), options),
                  PsdImportErrorCode::DecompressionFailed);
}

/// A file of one gray pixel whose flat picture has a second channel with the value 128.
std::vector<uint8_t> BuildPsdWithExtraChannel(uint16_t depth, std::span<const uint8_t> layerInfo,
                                              std::span<const uint8_t> globalBlocks) {
  PsdBuilder lmi;
  lmi.section(layerInfo);
  lmi.u32(0);
  lmi.rawBytes(globalBlocks);
  PsdBuilder psd;
  psd.header(1, 2, 1, 1, depth, 1);
  psd.u32(0);
  psd.u32(0);
  psd.section(lmi.data());
  psd.u16(0);
  const std::vector<uint8_t> padding(depth / 8u - 1u);
  psd.u8(0x20);
  psd.rawBytes(padding);
  psd.u8(0x80);
  psd.rawBytes(padding);
  return psd.data();
}

/// A layer info structure with one layer. Its count of -1 marks the last channel of the flat
/// picture as transparency.
std::vector<uint8_t> MakeTransparentLayerInfoBody(const LayerSpec& layer) {
  std::vector<uint8_t> body = MakeLayerInfoBody({layer});
  body[0] = 0xFF;
  body[1] = 0xFF;
  body.resize((body.size() + 1) / 2 * 2);
  return body;
}

TEST(PsdImportTest, FlatPictureKeepsItsTransparencyWhenTheLayerSectionIsTooLarge) {
  const std::array<uint8_t, 2> deepSample = {0x20, 0x00};
  const auto shallow = MakeTransparentLayerInfoBody(MakeSmall8BitLayer("Small"));
  const auto deep =
      MakeLr16Block(MakeTransparentLayerInfoBody(MakeGrayPixelLayer("Small", deepSample)));
  PsdImportOptions options;
  options.limits.maxLayerAndMaskBytes = 8;
  for (const std::vector<uint8_t>& file :
       {BuildPsdWithExtraChannel(8, shallow, {}), BuildPsdWithExtraChannel(16, {}, deep)}) {
    SCOPED_TRACE(testing::Message() << int{file[23]} << " bits");
    const auto result = ImportPsdToSvg(file, options);
    ASSERT_THAT(result,
                HoldsValue(AllOf(IsFlatPicture(), HasWarnings(ElementsAre("unreadable_layers")))));
    EXPECT_THAT(ExtractAndVerifyPngScanline(result->svg, 1, 1), ElementsAre(0, 32, 32, 32, 128));
  }
}

TEST(PsdImportTest, ReportsTheErrorOfTheLayersWhenTheTransparencyIsUnknown) {
  // The length of the layer info follows the header, two empty sections and the section length.
  constexpr size_t kLayerInfoLengthOffset = 26 + 4 + 4 + 4;
  auto tooLong =
      BuildPsdWithExtraChannel(8, MakeTransparentLayerInfoBody(MakeSmall8BitLayer("Small")), {});
  tooLong[kLayerInfoLengthOffset + 2] = 0xFF;
  for (const std::vector<uint8_t>& file :
       {tooLong, BuildPsdWithExtraChannel(16, {}, MakeCutGlobalBlock())}) {
    SCOPED_TRACE(testing::Message() << int{file[23]} << " bits");
    ExpectErrorCode(ImportPsdToSvg(file), PsdImportErrorCode::MalformedLayerSection);
  }
}

TEST(PsdImportTest, DoesNotGuessWhereTheFlatPictureStarts) {
  const std::vector<uint8_t> file =
      BuildPsdWithGlobalBlocks(1, 8, {}, {MakeSmall8BitLayer("Small")});
  // The length of the layer section follows the header and two empty sections.
  constexpr size_t kLengthOffset = 26 + 4 + 4;
  std::vector<uint8_t> tooLong = file;
  tooLong[kLengthOffset + 2] = 0xFF;
  const std::span<const uint8_t> cut = std::span(file).first(kLengthOffset + 2);
  for (const std::span<const uint8_t> bytes : {std::span<const uint8_t>(tooLong), cut}) {
    SCOPED_TRACE(bytes.size());
    const auto result = ImportPsdToSvg(bytes);
    ExpectErrorCode(result, PsdImportErrorCode::MalformedLayerSection);
    EXPECT_THAT(result.error().message, HasSubstr("the start of the flat picture is unknown"));
  }
}

TEST(PsdImportTest, Normalizes16BitGrayscaleAndHandlesCubicCurves) {
  const std::vector<uint8_t> merged = {
      0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF,
  };
  const auto psd = BuildPsdWithLayers(2, 1, 1, 16, 1, {}, {}, merged);
  auto res = ImportPsdToSvg(psd);
  ASSERT_TRUE(res.has_value()) << res.error();
  VerifySvgRoundTrips(res->svg);
  const auto scanline = ExtractAndVerifyPngScanline(res->svg, 2, 1);
  EXPECT_THAT(scanline, ElementsAre(0, 0, 0, 0, 255, 255, 255, 255, 255));

  PsdBuilder vmsk;
  vmsk.u32(3);
  vmsk.u32(0);
  vmsk.pathLength(3, 2);
  vmsk.pathKnot(4, 0.0, 0.0, 0.0, 0.0, 0.25, 0.5);
  vmsk.pathKnot(4, 0.75, 0.5, 1.0, 1.0, 1.0, 1.0);
  PsdBuilder info;
  info.evenBlock("8BIM", "vmsk", vmsk.data());
  const auto soco = MakeSolidColorBlock(0, 0, 255);
  info.rawBytes(soco);
  LayerSpec curveLayer{.name = "Curve", .additionalInfo = info.data()};
  const auto curvePsd = BuildPsdWithLayers(100, 100, 3, 8, 3, {curveLayer});
  auto curveRes = ImportPsdToSvg(curvePsd);
  ASSERT_TRUE(curveRes.has_value()) << curveRes.error();
  EXPECT_THAT(curveRes->svg, HasSubstr("M0 0 C25 50 75 50 100 100"));
  EXPECT_THAT(curveRes->svg, Not(HasSubstr(" Z\"")));
  VerifySvgRoundTrips(curveRes->svg);
}

TEST(PsdImportTest, ImportsRasterUserMaskAndAlphaClippingMaskAndVectorMaskOnRaster) {
  PsdBuilder extraBase;
  extraBase.u32(20);
  extraBase.i32(0);
  extraBase.i32(0);
  extraBase.i32(1);
  extraBase.i32(2);
  extraBase.u8(255);
  extraBase.u8(0);
  extraBase.u16(0);
  extraBase.u32(0);
  extraBase.pascal("MaskedBase", 4);

  PsdBuilder baseLayerInfo;
  baseLayerInfo.i16(2);
  baseLayerInfo.i32(0);
  baseLayerInfo.i32(0);
  baseLayerInfo.i32(1);
  baseLayerInfo.i32(2);
  baseLayerInfo.u16(5);
  const std::vector<std::pair<int16_t, std::vector<uint8_t>>> baseCh = {
      {0, MakeRawChannel(std::array<uint8_t, 2>{255, 255})},
      {1, MakeRawChannel(std::array<uint8_t, 2>{0, 0})},
      {2, MakeRawChannel(std::array<uint8_t, 2>{0, 0})},
      {-1, MakeRawChannel(std::array<uint8_t, 2>{255, 255})},
      {-2, MakeRawChannel(std::array<uint8_t, 2>{0, 255})},
  };
  for (const auto& [id, data] : baseCh) {
    baseLayerInfo.i16(id);
    baseLayerInfo.u32(static_cast<uint32_t>(data.size()));
  }
  baseLayerInfo.raw("8BIMnorm");
  baseLayerInfo.u8(255);
  baseLayerInfo.u8(0);
  baseLayerInfo.u8(0);
  baseLayerInfo.u8(0);
  baseLayerInfo.section(extraBase.data());

  const auto vmsk = MakeVectorMaskRectBlock(0.0, 0.0, 1.0, 1.0);
  const auto extraClip = MakeLayerExtra("ClippedRaster", vmsk);
  const std::vector<std::pair<int16_t, std::vector<uint8_t>>> clipCh = {
      {0, MakeRawChannel(std::array<uint8_t, 1>{0})},
      {1, MakeRawChannel(std::array<uint8_t, 1>{255})},
      {2, MakeRawChannel(std::array<uint8_t, 1>{0})},
      {-1, MakeRawChannel(std::array<uint8_t, 1>{255})},
  };
  baseLayerInfo.i32(0);
  baseLayerInfo.i32(0);
  baseLayerInfo.i32(1);
  baseLayerInfo.i32(1);
  baseLayerInfo.u16(4);
  for (const auto& [id, data] : clipCh) {
    baseLayerInfo.i16(id);
    baseLayerInfo.u32(static_cast<uint32_t>(data.size()));
  }
  baseLayerInfo.raw("8BIMnorm");
  baseLayerInfo.u8(255);
  baseLayerInfo.u8(1);
  baseLayerInfo.u8(0);
  baseLayerInfo.u8(0);
  baseLayerInfo.section(extraClip);

  for (const auto& [id, data] : baseCh) {
    (void)id;
    baseLayerInfo.rawBytes(data);
  }
  for (const auto& [id, data] : clipCh) {
    (void)id;
    baseLayerInfo.rawBytes(data);
  }

  PsdBuilder lmi;
  lmi.section(baseLayerInfo.data());
  lmi.u32(0);
  PsdBuilder psd;
  psd.header(1, 4, 1, 2, 8, 3);
  psd.u32(0);
  psd.u32(0);
  psd.section(lmi.data());

  auto res = ImportPsdToSvg(psd.data());
  ASSERT_TRUE(res.has_value()) << res.error();
  EXPECT_THAT(res->svg, HasSubstr("<mask id=\"mask-1\" mask-type=\"alpha\""));
  EXPECT_THAT(res->svg, HasSubstr("<g mask=\"url(#mask-1)\">"));
  EXPECT_THAT(res->svg, HasSubstr("<clipPath id=\"vmask-2\">"));
  EXPECT_THAT(res->svg, HasSubstr("clip-path=\"url(#vmask-2)\""));
  VerifySvgRoundTrips(res->svg);
  const auto scanline = ExtractAndVerifyPngScanline(res->svg, 2, 1);
  EXPECT_THAT(scanline, ElementsAre(0, 255, 0, 0, 0, 255, 0, 0, 255));
}

TEST(PsdImportTest, ImportsRadialReversedGradientStrokeWithoutFillAndWarnings) {
  PsdBuilder gdfl;
  gdfl.u32(16);
  gdfl.unicodeString("");
  gdfl.keyOrClass("null");
  gdfl.u32(4);
  gdfl.keyOrClass("Type");
  gdfl.raw("enum");
  gdfl.keyOrClass("GrdT");
  gdfl.keyOrClass("Rdl ");
  gdfl.keyOrClass("Rvrs");
  gdfl.raw("bool");
  gdfl.u8(1);
  gdfl.keyOrClass("Scl ");
  gdfl.unitFloat("#Prc", 150.0);
  gdfl.keyOrClass("Grad");
  gdfl.raw("Objc");
  gdfl.unicodeString("");
  gdfl.keyOrClass("Grdn");
  gdfl.u32(2);
  gdfl.keyOrClass("Clrs");
  gdfl.raw("VlLs");
  gdfl.u32(2);
  for (auto [loc, r, g, b] :
       {std::tuple{0, 255.0, 255.0, 255.0}, std::tuple{4096, 0.0, 0.0, 0.0}}) {
    gdfl.raw("Objc");
    gdfl.unicodeString("");
    gdfl.keyOrClass("Clrt");
    gdfl.u32(2);
    gdfl.keyOrClass("Lctn");
    gdfl.raw("long");
    gdfl.i32(loc);
    gdfl.keyOrClass("Clr ");
    gdfl.raw("Objc");
    gdfl.colorDescriptor(r, g, b);
  }
  gdfl.keyOrClass("Trns");
  gdfl.raw("VlLs");
  gdfl.u32(2);
  for (auto [loc, op] : {std::tuple{0, 50.0}, std::tuple{4096, 100.0}}) {
    gdfl.raw("Objc");
    gdfl.unicodeString("");
    gdfl.keyOrClass("TrnS");
    gdfl.u32(2);
    gdfl.keyOrClass("Lctn");
    gdfl.raw("long");
    gdfl.i32(loc);
    gdfl.keyOrClass("Opct");
    gdfl.unitFloat("#Prc", op);
  }

  PsdBuilder vstk;
  vstk.u32(16);
  vstk.unicodeString("");
  vstk.keyOrClass("null");
  vstk.u32(3);
  vstk.keyOrClass("strokeEnabled");
  vstk.raw("bool");
  vstk.u8(1);
  vstk.keyOrClass("fillEnabled");
  vstk.raw("bool");
  vstk.u8(0);
  vstk.keyOrClass("strokeStyleLineWidth");
  vstk.unitFloat("#Pxl", 2.0);

  PsdBuilder gradInfo;
  gradInfo.evenBlock("8BIM", "GdFl", gdfl.data());
  gradInfo.evenBlock("8BIM", "vstk", vstk.data());
  const auto vmsk = MakeVectorMaskRectBlock(0.2, 0.2, 0.8, 0.8);
  gradInfo.rawBytes(vmsk);

  LayerSpec gradLayer{.name = "RadialNoFill", .additionalInfo = gradInfo.data()};
  LayerSpec adjLayer{.name = "Levels", .blendMode = "diss"};
  PsdBuilder adjInfo;
  adjInfo.evenBlock("8BIM", "levl", std::array<uint8_t, 4>{0, 0, 0, 0});
  adjInfo.evenBlock("8BIM", "PtFl", std::array<uint8_t, 4>{0, 0, 0, 0});
  adjLayer.additionalInfo = adjInfo.data();

  PsdBuilder resources;
  resources.raw("8BIM");
  resources.u16(1039);
  resources.pascal("ICC", 2);
  resources.section(std::array<uint8_t, 4>{1, 2, 3, 4});

  const auto psd = BuildPsdWithLayers(100, 100, 3, 8, 3, {gradLayer, adjLayer}, resources.data());
  auto res = ImportPsdToSvg(psd);
  ASSERT_TRUE(res.has_value()) << res.error();
  EXPECT_THAT(res->svg, HasSubstr("fill=\"none\""));
  EXPECT_THAT(res->svg, HasSubstr("stroke=\"#000000\""));
  EXPECT_THAT(res->warnings, Contains(Field(&PsdImportWarning::code, Eq("icc_profile_ignored"))));
  EXPECT_THAT(res->warnings,
              Contains(Field(&PsdImportWarning::code, Eq("unsupported_blend_mode"))));
  EXPECT_THAT(res->warnings,
              Contains(Field(&PsdImportWarning::code, Eq("unsupported_adjustment_layer"))));
  EXPECT_THAT(res->warnings,
              Contains(Field(&PsdImportWarning::code, Eq("unsupported_pattern_fill"))));
  VerifySvgRoundTrips(res->svg);

  PsdBuilder fillOnlyInfo;
  fillOnlyInfo.evenBlock("8BIM", "GdFl", gdfl.data());
  fillOnlyInfo.rawBytes(vmsk);
  LayerSpec fillGradLayer{.name = "RadialFill", .additionalInfo = fillOnlyInfo.data()};
  const auto psd2 = BuildPsdWithLayers(100, 100, 3, 8, 3, {fillGradLayer});
  auto res2 = ImportPsdToSvg(psd2);
  ASSERT_TRUE(res2.has_value()) << res2.error();
  EXPECT_THAT(res2->svg, HasSubstr("<radialGradient id=\"grad-1\""));
  EXPECT_THAT(res2->svg, HasSubstr("stop-opacity=\"0.502\""));
  VerifySvgRoundTrips(res2->svg);
}

TEST(PsdImportTest, EnforcesExpansionRatioGroupDepthAndRejects8B64) {
  PsdImportLimits limits;
  limits.maxExpansionRatio = 1;
  size_t totalDecomp = 0;
  const std::vector<uint8_t> tiny = {0x78};
  ExpectErrorCode(DecodePsdChannel(2, tiny, 64, 32, 8, limits, &totalDecomp, 0),
                  PsdImportErrorCode::LimitExceeded);

  // Merged image PackBits expansion ratio must fail closed.
  PsdBuilder mergedRle;
  mergedRle.u16(1);
  for (int row = 0; row < 32 * 3; ++row) {
    mergedRle.u16(2);
  }
  for (int row = 0; row < 32 * 3; ++row) {
    mergedRle.u8(static_cast<uint8_t>(-63));
    mergedRle.u8(0xAA);
  }
  const auto rlePsd = BuildPsdWithLayers(64, 32, 3, 8, 3, {}, {}, mergedRle.data());
  PsdImportOptions mergedRatioOpts;
  mergedRatioOpts.limits.maxExpansionRatio = 2;
  ExpectErrorCode(ImportPsdToSvg(rlePsd, mergedRatioOpts), PsdImportErrorCode::LimitExceeded);

  LayerSpec open1{.name = "d1", .additionalInfo = MakeSectionDividerBlock(3)};
  LayerSpec open2{.name = "d2", .additionalInfo = MakeSectionDividerBlock(3)};
  const auto deepPsd = BuildPsdWithLayers(10, 10, 3, 8, 3, {open1, open2});
  PsdImportOptions depthOpts;
  depthOpts.limits.maxGroupDepth = 1;
  ExpectErrorCode(ImportPsdToSvg(deepPsd, depthOpts), PsdImportErrorCode::LimitExceeded);

  PsdBuilder badInfo;
  badInfo.evenBlock("8B64", "luni", std::array<uint8_t, 4>{0, 0, 0, 0});
  LayerSpec badLayer{.name = "b64", .additionalInfo = badInfo.data()};
  const auto badPsd = BuildPsdWithLayers(10, 10, 3, 8, 3, {badLayer});
  ExpectErrorCode(ImportPsdToSvg(badPsd), PsdImportErrorCode::MalformedLayerSection);
}

TEST(PsdImportTest, HandlesExtremeNumbersRelativeMaskOverflowAndResolutionPxCm) {
  // Extreme finite transform values must not overflow a stack formatting buffer.
  PsdBuilder tyshBody;
  tyshBody.u16(1);
  tyshBody.f64(1e100);
  tyshBody.f64(0.0);
  tyshBody.f64(0.0);
  tyshBody.f64(-1e308);
  tyshBody.f64(5.0);
  tyshBody.f64(20.0);
  tyshBody.u16(50);
  tyshBody.u32(16);
  tyshBody.unicodeString("");
  tyshBody.keyOrClass("TxLr");
  tyshBody.u32(1);
  tyshBody.keyOrClass("Txt ");
  tyshBody.raw("TEXT");
  tyshBody.unicodeString("Big");
  PsdBuilder tyshBlock;
  tyshBlock.evenBlock("8BIM", "TySh", tyshBody.data());

  // ResolutionInfo 10 px/cm = 25.4 dpi.
  PsdBuilder resInfo;
  resInfo.u32(10u << 16);
  resInfo.u16(2);  // px/cm
  resInfo.u16(1);
  resInfo.u32(10u << 16);
  resInfo.u16(2);
  resInfo.u16(1);
  PsdBuilder resources;
  resources.raw("8BIM");
  resources.u16(1005);
  resources.pascal("", 2);
  resources.section(resInfo.data());

  LayerSpec textLayer{.name = "Extreme", .additionalInfo = tyshBlock.data()};
  const auto psd = BuildPsdWithLayers(100, 50, 3, 8, 3, {textLayer}, resources.data());
  auto out = ImportPsdToSvg(psd);
  ASSERT_TRUE(out.has_value()) << out.error();
  EXPECT_THAT(out->svg, HasSubstr("font-size=\"16\""));
  VerifySvgRoundTrips(out->svg);

  // Relative raster mask near INT32_MAX must not trigger signed overflow.
  PsdBuilder extraRel;
  extraRel.u32(20);
  extraRel.i32(0);
  extraRel.i32(10);
  extraRel.i32(1);
  extraRel.i32(11);
  extraRel.u8(255);
  extraRel.u8(0x01);  // relative to layer
  extraRel.u16(0);
  extraRel.u32(0);
  extraRel.pascal("RelMask", 4);

  PsdBuilder li;
  li.i16(1);
  li.i32(0);
  li.i32(2147483640);
  li.i32(1);
  li.i32(2147483641);
  li.u16(3);
  const std::vector<std::pair<int16_t, std::vector<uint8_t>>> ch = {
      {0, MakeRawChannel(std::array<uint8_t, 1>{10})},
      {1, MakeRawChannel(std::array<uint8_t, 1>{20})},
      {2, MakeRawChannel(std::array<uint8_t, 1>{30})},
  };
  for (const auto& [id, d] : ch) {
    li.i16(id);
    li.u32(static_cast<uint32_t>(d.size()));
  }
  li.raw("8BIMnorm");
  li.u8(255);
  li.u8(0);
  li.u8(0);
  li.u8(0);
  li.section(extraRel.data());
  for (const auto& [id, d] : ch) {
    (void)id;
    li.rawBytes(d);
  }
  PsdBuilder lmi;
  lmi.section(li.data());
  lmi.u32(0);
  PsdBuilder relPsd;
  relPsd.header(1, 3, 1, 1, 8, 3);
  relPsd.u32(0);
  relPsd.u32(0);
  relPsd.section(lmi.data());
  auto relRes = ImportPsdToSvg(relPsd.data());
  ASSERT_TRUE(relRes.has_value()) << relRes.error();
  VerifySvgRoundTrips(relRes->svg);
}

TEST(PsdImportTest, Handles16BitZipPredictionMultilineTextSurrogatesAndInvertedMask) {
  const std::vector<uint8_t> delta = {0x01, 0x00, 0x02, 0x00};
  const auto encoded = ZlibCompress(delta);
  size_t totalDecomp = 0;
  PsdImportLimits limits;
  auto res = DecodePsdChannel(3, encoded, 2, 1, 16, limits, &totalDecomp, 0);
  ASSERT_TRUE(res.has_value()) << res.error();
  EXPECT_THAT(*res, ElementsAre(0x01, 0x00, 0x03, 0x00));

  PsdBuilder tyshBody;
  tyshBody.u16(1);
  tyshBody.f64(1.0);
  tyshBody.f64(0.0);
  tyshBody.f64(0.0);
  tyshBody.f64(1.0);
  tyshBody.f64(5.0);
  tyshBody.f64(20.0);
  tyshBody.u16(50);
  tyshBody.u32(16);
  tyshBody.unicodeString("");
  tyshBody.keyOrClass("TxLr");
  tyshBody.u32(1);
  tyshBody.keyOrClass("Txt ");
  tyshBody.raw("TEXT");
  const std::string lineWithCtrl = std::string("Line1\rLine2") + static_cast<char>(0x01);
  tyshBody.unicodeString(lineWithCtrl);
  PsdBuilder tyshBlock;
  tyshBlock.evenBlock("8BIM", "TySh", tyshBody.data());

  // Inverted vector mask shape + hidden clipping base layer.
  LayerSpec invShape;
  invShape.name = "background";  // Collides with reserved ID if unguarded.
  invShape.flags = 0x02;         // Hidden base.
  invShape.additionalInfo = MakeVectorMaskRectBlock(0.25, 0.25, 0.75, 0.75, /*flags=*/1);
  const auto soco = MakeSolidColorBlock(255, 0, 0);
  invShape.additionalInfo.insert(invShape.additionalInfo.end(), soco.begin(), soco.end());

  LayerSpec clipped;
  clipped.name = "Top";
  clipped.clipping = 1;
  clipped.additionalInfo = MakeVectorMaskRectBlock(0.0, 0.0, 1.0, 1.0);
  const auto c2 = MakeSolidColorBlock(0, 0, 255);
  clipped.additionalInfo.insert(clipped.additionalInfo.end(), c2.begin(), c2.end());

  // UTF-16BE surrogate pair (U+1F600) + lone high surrogate (0xD800 -> U+FFFD).
  PsdBuilder luniBody;
  luniBody.utf16Units(std::array<uint16_t, 3>{0xD83D, 0xDE00, 0xD800});
  PsdBuilder luniInfo;
  luniInfo.evenBlock("8BIM", "luni", luniBody.data());
  LayerSpec textLayer{.name = "Multi", .additionalInfo = tyshBlock.data()};
  textLayer.additionalInfo.insert(textLayer.additionalInfo.end(), luniInfo.data().begin(),
                                  luniInfo.data().end());

  const auto psd = BuildPsdWithLayers(100, 50, 3, 8, 3, {invShape, clipped, textLayer});
  auto out = ImportPsdToSvg(psd);
  ASSERT_TRUE(out.has_value()) << out.error();
  EXPECT_THAT(out->svg, HasSubstr("<tspan x=\"0\" dy=\"0\">Line1</tspan>"));
  EXPECT_THAT(out->svg, HasSubstr("<tspan x=\"0\" dy=\"19.2\">Line2"));
  EXPECT_THAT(out->svg, HasSubstr("M0 0 H100 V50 H0 Z M25 12.5"));
  EXPECT_THAT(out->svg, HasSubstr("fill-rule=\"evenodd\""));
  EXPECT_THAT(out->svg, HasSubstr("clip-rule=\"evenodd\""));
  EXPECT_THAT(out->svg, HasSubstr("display=\"none\""));
  EXPECT_THAT(out->svg, HasSubstr("id=\"background-2\""));
  EXPECT_THAT(out->warnings, Contains(Field(&PsdImportWarning::code, Eq("xml_char_sanitized"))));
  EXPECT_THAT(out->warnings,
              Contains(Field(&PsdImportWarning::code, Eq("invalid_layer_name_char"))));
  VerifySvgRoundTrips(out->svg);
}

TEST(PsdImportTest, FallsBackFromAsymmetricVogkToVectorMask) {
  PsdBuilder vogk;
  vogk.u32(1);
  vogk.u32(16);
  vogk.unicodeString("");
  vogk.keyOrClass("null");
  vogk.u32(1);
  vogk.keyOrClass("keyDescriptorList");
  vogk.raw("VlLs");
  vogk.u32(1);
  vogk.raw("Objc");
  vogk.unicodeString("");
  vogk.keyOrClass("shapeStyle");
  vogk.u32(4);
  vogk.keyOrClass("keyShapeInvalidated");
  vogk.raw("bool");
  vogk.u8(0);
  vogk.keyOrClass("keyOriginType");
  vogk.raw("long");
  vogk.i32(2);
  vogk.keyOrClass("keyOriginShapeBBox");
  vogk.raw("Objc");
  vogk.unicodeString("");
  vogk.keyOrClass("classFloatRect");
  vogk.u32(4);
  vogk.keyOrClass("Top ");
  vogk.unitFloat("#Pxl", 0.0);
  vogk.keyOrClass("Left");
  vogk.unitFloat("#Pxl", 0.0);
  vogk.keyOrClass("Btom");
  vogk.unitFloat("#Pxl", 50.0);
  vogk.keyOrClass("Rght");
  vogk.unitFloat("#Pxl", 50.0);
  vogk.keyOrClass("keyOriginRRectRadii");
  vogk.raw("Objc");
  vogk.unicodeString("");
  vogk.keyOrClass("radii");
  vogk.u32(4);
  vogk.keyOrClass("topLeft");
  vogk.unitFloat("#Pxl", 10.0);
  vogk.keyOrClass("topRight");
  vogk.unitFloat("#Pxl", 0.0);
  vogk.keyOrClass("bottomRight");
  vogk.unitFloat("#Pxl", 0.0);
  vogk.keyOrClass("bottomLeft");
  vogk.unitFloat("#Pxl", 0.0);

  PsdBuilder info;
  info.evenBlock("8BIM", "vogk", vogk.data());
  const auto vmsk = MakeVectorMaskRectBlock(0.1, 0.1, 0.9, 0.9);
  const auto soco = MakeSolidColorBlock(10, 20, 30);
  info.rawBytes(vmsk);
  info.rawBytes(soco);
  LayerSpec layer{.name = "Asym", .additionalInfo = info.data()};
  const auto psd = BuildPsdWithLayers(100, 100, 3, 8, 3, {layer});
  auto res = ImportPsdToSvg(psd);
  ASSERT_TRUE(res.has_value()) << res.error();
  EXPECT_THAT(res->svg, HasSubstr("<path "));
  EXPECT_THAT(res->svg, Not(HasSubstr("<rect ")));
  VerifySvgRoundTrips(res->svg);
}

TEST(PsdImportTest, ConvertsCmykGrayscaleAndHsbColorDescriptors) {
  auto makeDescColor = [](std::string_view classId, std::string_view k1, double v1,
                          std::string_view k2, double v2, std::string_view k3, double v3,
                          std::string_view k4 = "", double v4 = 0.0) {
    PsdBuilder desc;
    desc.u32(16);
    desc.unicodeString("");
    desc.keyOrClass("null");
    desc.u32(1);
    desc.keyOrClass("Clr ");
    desc.raw("Objc");
    desc.unicodeString("");
    desc.keyOrClass(classId);
    desc.u32(k4.empty() ? (k2.empty() ? 1 : 3) : 4);
    desc.keyOrClass(k1);
    desc.raw("doub");
    desc.f64(v1);
    if (!k2.empty()) {
      desc.keyOrClass(k2);
      desc.raw("doub");
      desc.f64(v2);
      desc.keyOrClass(k3);
      desc.raw("doub");
      desc.f64(v3);
    }
    if (!k4.empty()) {
      desc.keyOrClass(k4);
      desc.raw("doub");
      desc.f64(v4);
    }
    PsdBuilder out;
    out.evenBlock("8BIM", "SoCo", desc.data());
    return out.data();
  };

  LayerSpec cmykLayer{.name = "Cmyk",
                      .additionalInfo = makeDescColor("CMYC", "Cyn ", 0.0, "Mgnt", 100.0, "Ylw ",
                                                      100.0, "Blck", 0.0)};
  LayerSpec grayLayer{.name = "Gray",
                      .additionalInfo = makeDescColor("Grsc", "Gry ", 100.0, "", 0.0, "", 0.0)};
  LayerSpec hsbLayer{
      .name = "Hsb",
      .additionalInfo = makeDescColor("HSBC", "H   ", 120.0, "Strt", 100.0, "Brgh", 100.0)};
  const auto psd = BuildPsdWithLayers(10, 10, 3, 8, 3, {cmykLayer, grayLayer, hsbLayer});
  auto res = ImportPsdToSvg(psd);
  ASSERT_TRUE(res.has_value()) << res.error();
  EXPECT_THAT(res->svg, HasSubstr("id=\"Cmyk\" data-name=\"Cmyk\" fill=\"#ff0000\""));
  EXPECT_THAT(res->svg, HasSubstr("id=\"Gray\" data-name=\"Gray\" fill=\"#000000\""));
  EXPECT_THAT(res->svg, HasSubstr("id=\"Hsb\" data-name=\"Hsb\" fill=\"#00ff00\""));
  VerifySvgRoundTrips(res->svg);
}

TEST(PsdImportTest, ImportsEmptyCanvasAndReportsUnbalancedDividers) {
  LayerSpec strayClose{.name = "Stray", .additionalInfo = MakeSectionDividerBlock(1)};
  LayerSpec strayOpen{.name = "Unclosed", .additionalInfo = MakeSectionDividerBlock(3)};
  const auto psd = BuildPsdWithLayers(32, 16, 3, 8, 3, {strayClose, strayOpen});
  auto res = ImportPsdToSvg(psd);
  ASSERT_TRUE(res.has_value()) << res.error();
  EXPECT_THAT(res->warnings,
              Contains(Field(&PsdImportWarning::code, Eq("unmatched_group_divider"))));
  EXPECT_THAT(res->warnings,
              Contains(Field(&PsdImportWarning::code, Eq("unclosed_group_divider"))));
  VerifySvgRoundTrips(res->svg);
}

TEST(PsdImportTest, PreservesRasterFillOpacityClippingOpacityFolderIsolationAndEvenOdd) {
  // Raster layer with iOpa = 0 should emit opacity="0".
  PsdBuilder iopa;
  iopa.evenBlock("8BIM", "iOpa", std::array<uint8_t, 1>{0});
  LayerSpec raster{
      .name = "ZeroFill",
      .top = 0,
      .left = 0,
      .bottom = 1,
      .right = 1,
      .channels =
          {
              {0, MakeRawChannel(std::array<uint8_t, 1>{255})},
              {1, MakeRawChannel(std::array<uint8_t, 1>{0})},
              {2, MakeRawChannel(std::array<uint8_t, 1>{0})},
              {-1, MakeRawChannel(std::array<uint8_t, 1>{255})},
          },
      .additionalInfo = iopa.data(),
  };

  // Clipping base with opacity 128 wraps both base and clipped sibling in outer opacity group.
  PsdBuilder baseInfo;
  baseInfo.rawBytes(MakeVectorMaskRectBlock(0.0, 0.0, 0.5, 0.5));
  baseInfo.rawBytes(MakeSolidColorBlock(255, 0, 0));
  LayerSpec clipBase{.name = "Base", .opacity = 128, .additionalInfo = baseInfo.data()};
  PsdBuilder clipInfo;
  clipInfo.rawBytes(MakeVectorMaskRectBlock(0.0, 0.0, 1.0, 1.0));
  clipInfo.rawBytes(MakeSolidColorBlock(0, 255, 0));
  LayerSpec clipped{.name = "Clipped", .clipping = 1, .additionalInfo = clipInfo.data()};

  // Normal folder isolates blend modes; pass-through folder does not.
  LayerSpec normEnd{.name = "end", .additionalInfo = MakeSectionDividerBlock(3)};
  LayerSpec normStart{
      .name = "NormFolder", .blendMode = "norm", .additionalInfo = MakeSectionDividerBlock(1)};
  LayerSpec passEnd{.name = "end2", .additionalInfo = MakeSectionDividerBlock(3)};
  LayerSpec passStart{
      .name = "PassFolder", .blendMode = "pass", .additionalInfo = MakeSectionDividerBlock(1)};

  const auto psd = BuildPsdWithLayers(
      100, 100, 3, 8, 3, {raster, clipBase, clipped, normEnd, normStart, passEnd, passStart});
  auto res = ImportPsdToSvg(psd);
  ASSERT_TRUE(res.has_value()) << res.error();
  EXPECT_THAT(res->svg, HasSubstr("id=\"ZeroFill\" data-name=\"ZeroFill\" opacity=\"0\""));
  EXPECT_THAT(res->svg, HasSubstr("<g opacity=\"0.502\">\n    <path id=\"Base\""));
  EXPECT_THAT(res->svg, HasSubstr("fill-rule=\"evenodd\""));
  EXPECT_THAT(res->svg, HasSubstr("clip-rule=\"evenodd\""));
  EXPECT_THAT(res->svg, HasSubstr("id=\"NormFolder\" data-name=\"NormFolder\" style=\"isolation: "
                                  "isolate\""));
  EXPECT_THAT(res->svg, HasSubstr("id=\"PassFolder\" data-name=\"PassFolder\">"));
  VerifySvgRoundTrips(res->svg);
}

TEST(PsdImportTest, TreatsExtraMergedChannelAsOpaqueUnlessLayerCountIsNegative) {
  const std::vector<uint8_t> merged = {
      0,   0,  // Raw compression header.
      255, 255, 0, 0, 0, 0, 0, 0,
  };
  const auto psd = BuildPsdWithLayers(2, 1, 4, 8, 3, {}, {}, merged);
  auto res = ImportPsdToSvg(psd);
  ASSERT_TRUE(res.has_value()) << res.error();
  const auto scanline = ExtractAndVerifyPngScanline(res->svg, 2, 1);
  EXPECT_THAT(scanline, ElementsAre(0, 255, 0, 0, 255, 255, 0, 0, 255));
}

TEST(PsdImportTest, RejectsTransformedLivePrimitiveAndUsesCanvasAlignedGradient) {
  PsdBuilder trnf;
  trnf.unicodeString("");
  trnf.keyOrClass("Trnf");
  trnf.u32(2);
  trnf.keyOrClass("xx  ");
  trnf.raw("doub");
  trnf.f64(0.0);
  trnf.keyOrClass("xy  ");
  trnf.raw("doub");
  trnf.f64(1.0);

  PsdBuilder item;
  item.unicodeString("");
  item.keyOrClass("null");
  item.u32(4);
  item.keyOrClass("keyShapeInvalidated");
  item.raw("bool");
  item.u8(0);
  item.keyOrClass("keyOriginType");
  item.raw("long");
  item.i32(1);
  item.keyOrClass("keyOriginShapeBBox");
  item.raw("Objc");
  item.unicodeString("");
  item.keyOrClass("classFloatRect");
  item.u32(4);
  item.keyOrClass("Top ");
  item.raw("doub");
  item.f64(10.0);
  item.keyOrClass("Left");
  item.raw("doub");
  item.f64(10.0);
  item.keyOrClass("Btom");
  item.raw("doub");
  item.f64(50.0);
  item.keyOrClass("Rght");
  item.raw("doub");
  item.f64(50.0);
  item.keyOrClass("Trnf");
  item.raw("Objc");
  item.rawBytes(trnf.data());

  PsdBuilder vogkDesc;
  vogkDesc.u32(1);
  vogkDesc.u32(16);
  vogkDesc.unicodeString("");
  vogkDesc.keyOrClass("null");
  vogkDesc.u32(1);
  vogkDesc.keyOrClass("keyDescriptorList");
  vogkDesc.raw("VlLs");
  vogkDesc.u32(1);
  vogkDesc.raw("Objc");
  vogkDesc.rawBytes(item.data());

  PsdBuilder info;
  info.evenBlock("8BIM", "vogk", vogkDesc.data());
  info.rawBytes(MakeVectorMaskRectBlock(0.1, 0.1, 0.5, 0.5));
  info.rawBytes(MakeSolidColorBlock(0, 0, 255));
  LayerSpec shape{.name = "RotatedRect", .additionalInfo = info.data()};

  PsdBuilder grad;
  grad.u32(16);
  grad.unicodeString("");
  grad.keyOrClass("GrFl");
  grad.u32(4);
  grad.keyOrClass("Type");
  grad.raw("enum");
  grad.keyOrClass("GrdT");
  grad.keyOrClass("Lnr ");
  grad.keyOrClass("Angl");
  grad.unitFloat("#Ang", 0.0);
  grad.keyOrClass("Algn");
  grad.raw("bool");
  grad.u8(0);
  grad.keyOrClass("Grad");
  grad.raw("Objc");
  grad.unicodeString("");
  grad.keyOrClass("Grdn");
  grad.u32(1);
  grad.keyOrClass("Clrs");
  grad.raw("VlLs");
  grad.u32(2);
  for (int i = 0; i < 2; ++i) {
    grad.raw("Objc");
    grad.unicodeString("");
    grad.keyOrClass("Clrt");
    grad.u32(2);
    grad.keyOrClass("Lctn");
    grad.raw("long");
    grad.i32(i == 0 ? 0 : 4096);
    grad.keyOrClass("Clr ");
    grad.raw("Objc");
    grad.colorDescriptor(i == 0 ? 255.0 : 0.0, 0.0, i == 0 ? 0.0 : 255.0);
  }
  PsdBuilder gradInfo;
  gradInfo.evenBlock("8BIM", "GdFl", grad.data());
  gradInfo.rawBytes(MakeVectorMaskRectBlock(0.2, 0.2, 0.4, 0.4));
  LayerSpec gradLayer{.name = "CanvasGrad", .additionalInfo = gradInfo.data()};

  const auto psd = BuildPsdWithLayers(200, 100, 3, 8, 3, {shape, gradLayer});
  auto res = ImportPsdToSvg(psd);
  ASSERT_TRUE(res.has_value()) << res.error();
  EXPECT_THAT(res->svg, HasSubstr("<path id=\"RotatedRect\""));
  EXPECT_THAT(res->svg, HasSubstr("gradientUnits=\"userSpaceOnUse\""));
  EXPECT_THAT(res->svg, HasSubstr("x1=\"0\" y1=\"50\" x2=\"200\" y2=\"50\""));
  VerifySvgRoundTrips(res->svg);
}

std::vector<uint8_t> MakeVscgSolidBlock(double r, double g, double bl) {
  PsdBuilder body;
  body.raw("SoCo");
  body.u32(16);
  body.unicodeString("");
  body.keyOrClass("null");
  body.u32(1);
  body.keyOrClass("Clr ");
  body.raw("Objc");
  body.colorDescriptor(r, g, bl);
  PsdBuilder block;
  block.evenBlock("8BIM", "vscg", body.data());
  return block.data();
}

std::vector<uint8_t> MakeAlignedStrokeBlock(std::string_view alignEnum, double widthPx) {
  PsdBuilder vstk;
  vstk.u32(16);
  vstk.unicodeString("");
  vstk.keyOrClass("strokeStyle");
  vstk.u32(4);
  vstk.keyOrClass("strokeEnabled");
  vstk.raw("bool");
  vstk.u8(1);
  vstk.keyOrClass("fillEnabled");
  vstk.raw("bool");
  vstk.u8(1);
  vstk.keyOrClass("strokeStyleLineWidth");
  vstk.unitFloat("#Pxl", widthPx);
  vstk.keyOrClass("strokeStyleLineAlignment");
  vstk.raw("enum");
  vstk.keyOrClass("strokeStyleLineAlignment");
  vstk.keyOrClass(alignEnum);
  PsdBuilder block;
  block.evenBlock("8BIM", "vstk", vstk.data());
  return block.data();
}

std::vector<uint8_t> MakePreservedTextBlock(std::string_view text) {
  PsdBuilder td;
  td.u32(16);
  td.unicodeString("");
  td.keyOrClass("TxLr");
  td.u32(1);
  td.keyOrClass("Txt ");
  td.raw("TEXT");
  td.unicodeString(text);
  PsdBuilder tysh;
  tysh.u16(1);
  tysh.f64(1.0);
  tysh.f64(0.0);
  tysh.f64(0.0);
  tysh.f64(1.0);
  tysh.f64(0.0);
  tysh.f64(0.0);
  tysh.u16(50);
  tysh.rawBytes(td.data());
  PsdBuilder block;
  block.evenBlock("8BIM", "TySh", tysh.data());
  return block.data();
}

TEST(PsdImportTest, HandlesVscgUserMasksRasterVectorClipTextWhitespaceAndStrokeAlignment) {
  // 1. Shape layer with vscg fill, inside stroke, and standalone black-default user mask.
  PsdBuilder insideInfo;
  insideInfo.rawBytes(MakeVectorMaskRectBlock(0.1, 0.1, 0.5, 0.5));
  insideInfo.rawBytes(MakeVscgSolidBlock(0, 128, 255));
  insideInfo.rawBytes(MakeAlignedStrokeBlock("strokeStyleAlignInside", 5.0));
  LayerSpec insideShape{.name = "InsideVscg",
                        .maskData = MakeUserMaskMeta(0, 0, 2, 2, 0),
                        .channels = {{-2, MakeRawChannel(std::array<uint8_t, 4>{0, 0, 255, 255})}},
                        .additionalInfo = insideInfo.data()};

  // 2. Shape layer with outside stroke.
  PsdBuilder outsideInfo;
  outsideInfo.rawBytes(MakeVectorMaskRectBlock(0.2, 0.2, 0.6, 0.6));
  outsideInfo.rawBytes(MakeVscgSolidBlock(255, 0, 0));
  outsideInfo.rawBytes(MakeAlignedStrokeBlock("strokeStyleAlignOutside", 4.0));
  LayerSpec outsideShape{.name = "OutsideShape", .additionalInfo = outsideInfo.data()};

  // 3. Raster clipping base that also carries a vector mask -> alpha mask intersects both.
  PsdBuilder baseInfo;
  baseInfo.rawBytes(MakeVectorMaskRectBlock(0.0, 0.0, 0.5, 0.5));
  LayerSpec rasterBase{
      .name = "MaskedBase",
      .top = 0,
      .left = 0,
      .bottom = 1,
      .right = 1,
      .channels =
          {
              {0, MakeRawChannel(std::array<uint8_t, 1>{255})},
              {1, MakeRawChannel(std::array<uint8_t, 1>{0})},
              {2, MakeRawChannel(std::array<uint8_t, 1>{0})},
              {-1, MakeRawChannel(std::array<uint8_t, 1>{255})},
          },
      .additionalInfo = baseInfo.data(),
  };
  PsdBuilder clipInfo;
  clipInfo.rawBytes(MakeVectorMaskRectBlock(0.0, 0.0, 1.0, 1.0));
  clipInfo.rawBytes(MakeSolidColorBlock(0, 255, 0));
  LayerSpec clipped{.name = "Clipped", .clipping = 1, .additionalInfo = clipInfo.data()};

  // 4. Multiline text with consecutive spaces.
  LayerSpec textLayer{.name = "SpacedText",
                      .additionalInfo = MakePreservedTextBlock("  A  B\rLine2")};

  const auto psd = BuildPsdWithLayers(100, 100, 3, 8, 3,
                                      {insideShape, outsideShape, rasterBase, clipped, textLayer});
  auto res = ImportPsdToSvg(psd);
  ASSERT_TRUE(res.has_value()) << res.error();
  EXPECT_THAT(res->svg, HasSubstr("<mask id=\"umask-"));
  EXPECT_THAT(res->svg, HasSubstr("fill=\"#0080ff\""));
  EXPECT_THAT(res->svg, HasSubstr("<clipPath id=\"sclip-"));
  EXPECT_THAT(res->svg, HasSubstr("stroke-width=\"10\""));
  EXPECT_THAT(res->svg, HasSubstr("<mask id=\"smask-"));
  EXPECT_THAT(res->svg, HasSubstr("stroke-width=\"8\""));
  EXPECT_THAT(res->svg, HasSubstr("<image clip-path=\"url(#vmask-"));
  EXPECT_THAT(res->svg, HasSubstr("xml:space=\"preserve\"><tspan x=\"0\" dy=\"0\">  A  "
                                  "B</tspan><tspan x=\"0\" dy=\""));
  VerifySvgRoundTrips(res->svg);
}

void AppendRectSubpathRecords(PsdBuilder* b, double x0, double y0, double x1, double y1,
                              uint16_t operation) {
  auto toFixed = [](double v) -> int32_t {
    return static_cast<int32_t>(std::lround(v * 16777216.0));
  };
  b->i16(0);
  b->u16(4);
  b->u16(operation);
  for (int i = 0; i < 20; ++i) {
    b->u8(0);
  }
  const std::array<std::pair<double, double>, 4> pts = {{{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}}};
  for (const auto& [px, py] : pts) {
    b->i16(2);
    for (int k = 0; k < 3; ++k) {
      b->i32(toFixed(py));
      b->i32(toFixed(px));
    }
  }
}

std::vector<uint8_t> MakeBooleanMaskBlock() {
  PsdBuilder vmsk;
  vmsk.u32(3);
  vmsk.u32(0);
  AppendRectSubpathRecords(&vmsk, 0.0, 0.0, 0.6, 0.6, 1);  // Combine.
  AppendRectSubpathRecords(&vmsk, 0.3, 0.3, 0.9, 0.9, 1);  // Combine (overlapping union).
  AppendRectSubpathRecords(&vmsk, 0.4, 0.4, 0.5, 0.5, 2);  // Subtract hole.
  AppendRectSubpathRecords(&vmsk, 0.1, 0.1, 0.8, 0.8, 3);  // Intersect.
  AppendRectSubpathRecords(&vmsk, 0.2, 0.2, 0.7, 0.7, 0);  // Exclude.
  PsdBuilder block;
  block.evenBlock("8BIM", "vmsk", vmsk.data());
  return block.data();
}

std::vector<uint8_t> MakeAligned45GradBlock() {
  PsdBuilder grad;
  grad.u32(16);
  grad.unicodeString("");
  grad.keyOrClass("GrFl");
  grad.u32(4);
  grad.keyOrClass("Type");
  grad.raw("enum");
  grad.keyOrClass("GrdT");
  grad.keyOrClass("Lnr ");
  grad.keyOrClass("Angl");
  grad.unitFloat("#Ang", 45.0);
  grad.keyOrClass("Algn");
  grad.raw("bool");
  grad.u8(1);
  grad.keyOrClass("Grad");
  grad.raw("Objc");
  grad.unicodeString("");
  grad.keyOrClass("Grdn");
  grad.u32(1);
  grad.keyOrClass("Clrs");
  grad.raw("VlLs");
  grad.u32(2);
  for (int i = 0; i < 2; ++i) {
    grad.raw("Objc");
    grad.unicodeString("");
    grad.keyOrClass("Clrt");
    grad.u32(2);
    grad.keyOrClass("Lctn");
    grad.raw("long");
    grad.i32(i == 0 ? 0 : 4096);
    grad.keyOrClass("Clr ");
    grad.raw("Objc");
    grad.colorDescriptor(i == 0 ? 255.0 : 0.0, 0.0, i == 0 ? 0.0 : 255.0);
  }
  PsdBuilder block;
  block.evenBlock("8BIM", "GdFl", grad.data());
  return block.data();
}

TEST(PsdImportTest, HandlesTextVectorMaskStrokeFillOpacityAlignedGradBooleanOpsAndMergedZip) {
  // 1. Text layer carrying an enabled vector mask wraps <text> in document-space clip-path.
  PsdBuilder textInfo;
  textInfo.rawBytes(MakePreservedTextBlock("ClippedText"));
  textInfo.rawBytes(MakeVectorMaskRectBlock(0.1, 0.1, 0.9, 0.9));
  LayerSpec maskedText{.name = "MaskedText", .additionalInfo = textInfo.data()};

  // 2. Shape with native stroke and iOpa = 0 fades both fill and stroke via opacity="0".
  PsdBuilder strokeInfo;
  strokeInfo.evenBlock("8BIM", "iOpa", std::array<uint8_t, 1>{0});
  strokeInfo.rawBytes(MakeVectorMaskRectBlock(0.0, 0.0, 0.5, 0.5));
  strokeInfo.rawBytes(MakeSolidColorBlock(255, 0, 0));
  strokeInfo.rawBytes(MakeAlignedStrokeBlock("strokeStyleAlignCenter", 4.0));
  LayerSpec zeroFillStroked{.name = "ZeroFillStroke", .additionalInfo = strokeInfo.data()};

  // 3. Full-canvas aligned 45-degree linear gradient matches corner-to-corner endpoints.
  LayerSpec alignedGrad{.name = "Aligned45", .additionalInfo = MakeAligned45GradBlock()};

  // 4. Boolean subpaths + enabled raster user mask emit nested <g mask="url(#umask-...)"><rect
  // mask="url(#bool-...)"/>.
  PsdBuilder boolInfo;
  boolInfo.rawBytes(MakeBooleanMaskBlock());
  boolInfo.rawBytes(MakeSolidColorBlock(0, 200, 0));
  LayerSpec boolShape{.name = "BoolShape",
                      .maskData = MakeUserMaskMeta(0, 0, 1, 1, 255),
                      .channels = {{-2, MakeRawChannel(std::array<uint8_t, 1>{200})}},
                      .additionalInfo = boolInfo.data()};

  const auto psd =
      BuildPsdWithLayers(100, 100, 3, 8, 3, {maskedText, zeroFillStroked, alignedGrad, boolShape});
  auto res = ImportPsdToSvg(psd);
  ASSERT_TRUE(res.has_value()) << res.error();
  EXPECT_THAT(res->svg, HasSubstr("<g clip-path=\"url(#vmask-"));
  EXPECT_THAT(res->svg,
              HasSubstr("id=\"ZeroFillStroke\" data-name=\"ZeroFillStroke\" opacity=\"0\""));
  EXPECT_THAT(res->svg, HasSubstr("x1=\"0\" y1=\"100\" x2=\"100\" y2=\"0\""));
  EXPECT_THAT(res->svg, HasSubstr("<mask id=\"bool-"));
  EXPECT_THAT(res->svg, HasSubstr("<clipPath id=\"isect-"));
  EXPECT_THAT(res->svg, HasSubstr("<mask id=\"xnotb-"));
  EXPECT_THAT(res->svg, HasSubstr("fill=\"#000000\" fill-rule=\"evenodd\""));
  VerifySvgRoundTrips(res->svg);

  // 5. Flattened ZIP (code 2) and ZIP-with-prediction (code 3) RGB Image Data decode cleanly.
  const std::vector<uint8_t> rawPlanes = {255, 0, 0, 255, 0, 0};
  const std::vector<uint8_t> zBytes = ZlibCompress(rawPlanes);
  PsdBuilder mergedZip;
  mergedZip.u16(2);
  mergedZip.rawBytes(zBytes);
  const auto zipPsd = BuildPsdWithLayers(2, 1, 3, 8, 3, {}, {}, mergedZip.data());
  auto zipRes = ImportPsdToSvg(zipPsd);
  ASSERT_TRUE(zipRes.has_value()) << zipRes.error();
  const auto scanline = ExtractAndVerifyPngScanline(zipRes->svg, 2, 1);
  EXPECT_THAT(scanline, ElementsAre(0, 255, 0, 0, 255, 0, 255, 0, 255));

  // Prediction deltas per 2-pixel row: R=[255, 1] -> [255, 0], G=[0, 255] -> [0, 255], B=[0, 0].
  const std::vector<uint8_t> predPlanes = {255, 1, 0, 255, 0, 0};
  PsdBuilder mergedZipPred;
  mergedZipPred.u16(3);
  mergedZipPred.rawBytes(ZlibCompress(predPlanes));
  const auto zipPredPsd = BuildPsdWithLayers(2, 1, 3, 8, 3, {}, {}, mergedZipPred.data());
  auto zipPredRes = ImportPsdToSvg(zipPredPsd);
  ASSERT_TRUE(zipPredRes.has_value()) << zipPredRes.error();
  EXPECT_THAT(ExtractAndVerifyPngScanline(zipPredRes->svg, 2, 1),
              ElementsAre(0, 255, 0, 0, 255, 0, 255, 0, 255));
}

std::vector<uint8_t> MakeMidpointGradientBlock(int32_t mdpn) {
  PsdBuilder grad;
  grad.u32(16);
  grad.unicodeString("");
  grad.keyOrClass("GrFl");
  grad.u32(3);
  grad.keyOrClass("Type");
  grad.raw("enum");
  grad.keyOrClass("GrdT");
  grad.keyOrClass("Lnr ");
  grad.keyOrClass("Angl");
  grad.unitFloat("#Ang", 0.0);
  grad.keyOrClass("Grad");
  grad.raw("Objc");
  grad.unicodeString("");
  grad.keyOrClass("Grdn");
  grad.u32(1);
  grad.keyOrClass("Clrs");
  grad.raw("VlLs");
  grad.u32(2);
  for (int i = 0; i < 2; ++i) {
    grad.raw("Objc");
    grad.unicodeString("");
    grad.keyOrClass("Clrt");
    grad.u32(3);
    grad.keyOrClass("Lctn");
    grad.raw("long");
    grad.i32(i == 0 ? 0 : 4096);
    grad.keyOrClass("Mdpn");
    grad.raw("long");
    grad.i32(mdpn);
    grad.keyOrClass("Clr ");
    grad.raw("Objc");
    grad.colorDescriptor(i == 0 ? 0.0 : 255.0, i == 0 ? 0.0 : 255.0, i == 0 ? 0.0 : 255.0);
  }
  PsdBuilder block;
  block.evenBlock("8BIM", "GdFl", grad.data());
  return block.data();
}

TEST(PsdImportTest, HandlesPaintedClipAlphaDisabledMaskGlobal4BytePadMidpointsAndPixelFontSize) {
  // 1. Stroke-only clipping base emits alpha <mask> with stroke instead of opaque <clipPath>.
  PsdBuilder strokeOnlyInfo;
  strokeOnlyInfo.rawBytes(MakeVectorMaskRectBlock(0.1, 0.1, 0.9, 0.9));
  PsdBuilder vstk;
  vstk.u32(16);
  vstk.unicodeString("");
  vstk.keyOrClass("strokeStyle");
  vstk.u32(3);
  vstk.keyOrClass("strokeEnabled");
  vstk.raw("bool");
  vstk.u8(1);
  vstk.keyOrClass("fillEnabled");
  vstk.raw("bool");
  vstk.u8(0);
  vstk.keyOrClass("strokeStyleLineWidth");
  vstk.unitFloat("#Pxl", 6.0);
  strokeOnlyInfo.evenBlock("8BIM", "vstk", vstk.data());
  LayerSpec strokeBase{.name = "StrokeBase", .additionalInfo = strokeOnlyInfo.data()};
  PsdBuilder clippedInfo;
  clippedInfo.rawBytes(MakeVectorMaskRectBlock(0.0, 0.0, 1.0, 1.0));
  clippedInfo.rawBytes(MakeSolidColorBlock(0, 255, 0));
  LayerSpec clipped{.name = "Clipped", .clipping = 1, .additionalInfo = clippedInfo.data()};

  // 2. Disabled vmsk suppresses valid vogk primitive so canvas fill rect is emitted.
  PsdBuilder disabledVmsk;
  disabledVmsk.u32(3);
  disabledVmsk.u32(0x04U);
  AppendRectSubpathRecords(&disabledVmsk, 0.2, 0.2, 0.4, 0.4, 1);
  PsdBuilder disabledInfo;
  disabledInfo.evenBlock("8BIM", "vmsk", disabledVmsk.data());
  disabledInfo.rawBytes(MakeSolidColorBlock(255, 0, 0));
  LayerSpec disabledShape{.name = "DisabledMask", .additionalInfo = disabledInfo.data()};

  // 3. Gradient midpoint Mdpn=25 emits an extra stop at offset 0.25 with #808080.
  LayerSpec mdpnGrad{.name = "MidpointGrad", .additionalInfo = MakeMidpointGradientBlock(25)};

  // 4. Text size stays in pixels regardless of 300 PPI resolution metadata.
  PsdBuilder resInfo;
  resInfo.u32(300U << 16);
  resInfo.u16(1);
  resInfo.u16(1);
  resInfo.u32(300U << 16);
  resInfo.u16(1);
  resInfo.u16(1);
  PsdBuilder resources;
  resources.raw("8BIM");
  resources.u16(1005);
  resources.pascal("", 2);
  resources.section(resInfo.data());
  LayerSpec text300{.name = "Text300", .additionalInfo = MakePreservedTextBlock("Hi")};

  // Global additional info block with 10-byte payload (2 mod 4) uses 4-byte padding.
  PsdBuilder layerInfo;
  const std::vector<LayerSpec> layers = {strokeBase, clipped, disabledShape, mdpnGrad, text300};
  layerInfo.i16(static_cast<int16_t>(layers.size()));
  for (const LayerSpec& layer : layers) {
    layerInfo.i32(layer.top);
    layerInfo.i32(layer.left);
    layerInfo.i32(layer.bottom);
    layerInfo.i32(layer.right);
    layerInfo.u16(0);
    layerInfo.raw("8BIM");
    layerInfo.raw(layer.blendMode);
    layerInfo.u8(layer.opacity);
    layerInfo.u8(layer.clipping);
    layerInfo.u8(layer.flags);
    layerInfo.u8(0);
    layerInfo.section(MakeLayerExtra(layer.name, layer.additionalInfo, layer.maskData));
  }
  PsdBuilder lmi;
  lmi.section(layerInfo.data());
  lmi.u32(0);
  lmi.raw("8BIM");
  lmi.raw("FMsk");
  lmi.u32(10);
  for (int i = 0; i < 12; ++i) {  // 10 payload bytes + 2 bytes padding to 4-byte alignment.
    lmi.u8(0);
  }
  lmi.raw("8BIM");
  lmi.raw("Txt2");
  lmi.u32(0);
  PsdBuilder psd;
  psd.header(1, 3, 100, 100, 8, 3);
  psd.u32(0);
  psd.section(resources.data());
  psd.section(lmi.data());

  auto res = ImportPsdToSvg(psd.data());
  ASSERT_TRUE(res.has_value()) << res.error();
  EXPECT_THAT(res->svg, HasSubstr("<g mask=\"url(#mask-1)\">"));
  EXPECT_THAT(res->svg, HasSubstr("stroke-width=\"6\""));
  EXPECT_THAT(res->svg, HasSubstr("id=\"DisabledMask\""));
  EXPECT_THAT(res->svg, HasSubstr("<rect id=\"DisabledMask\" data-name=\"DisabledMask\" "
                                  "fill=\"#ff0000\" x=\"0\" y=\"0\" width=\"100\" height=\"100\""));
  EXPECT_THAT(res->svg, HasSubstr("<stop offset=\"0.25\" stop-color=\"#808080\"/>"));
  EXPECT_THAT(res->svg, HasSubstr("font-size=\"16\""));
  VerifySvgRoundTrips(res->svg);
}

TEST(PsdImportTest, HandlesTextClipBaseTextMaskOutsideTransformClipBlendAndEngineDataFontColor) {
  // 1. Transformed text layer with EngineData /Font 1, CMYK FillColor red, and raster user mask.
  const std::string engineData =
      "<< /EngineDict << /StyleRun << /RunArray [ << /StyleSheet << /StyleSheetData "
      "<< /Font 1 /FontSize 20 /FillColor << /Type 2 /Values [1 0 1 1 0] >> >> >> >> ] >> >> "
      "/ResourceDict << /FontSet [ << /Name (UnusedFont) >> << /Name (SelectedFont) >> ] >> >>";
  PsdBuilder td;
  td.u32(16);
  td.unicodeString("");
  td.keyOrClass("TxLr");
  td.u32(2);
  td.keyOrClass("Txt ");
  td.raw("TEXT");
  td.unicodeString("Clip");
  td.keyOrClass("EngineData");
  td.raw("tdta");
  td.u32(static_cast<uint32_t>(engineData.size()));
  td.raw(engineData);
  PsdBuilder tysh;
  tysh.u16(1);
  tysh.f64(1.0);
  tysh.f64(0.0);
  tysh.f64(0.0);
  tysh.f64(1.0);
  tysh.f64(50.0);
  tysh.f64(50.0);
  tysh.u16(50);
  tysh.rawBytes(td.data());
  PsdBuilder textInfo;
  textInfo.evenBlock("8BIM", "TySh", tysh.data());
  LayerSpec textBase{.name = "TextBase",
                     .blendMode = "mul ",
                     .maskData = MakeUserMaskMeta(50, 50, 52, 52, 255),
                     .channels = {{-2, MakeRawChannel(std::array<uint8_t, 4>{255, 255, 0, 0})}},
                     .additionalInfo = textInfo.data()};
  PsdBuilder clippedInfo;
  clippedInfo.rawBytes(MakeVectorMaskRectBlock(0.0, 0.0, 1.0, 1.0));
  clippedInfo.rawBytes(MakeSolidColorBlock(0, 255, 0));
  LayerSpec clipped{.name = "Clipped", .clipping = 1, .additionalInfo = clippedInfo.data()};

  // 2. Grayscale EngineData fill color (/Type 0 /Values [0.5 1]).
  const std::string grayEngine =
      "<< /EngineDict << /StyleRun << /RunArray [ << /StyleSheet << /StyleSheetData "
      "<< /FillColor << /Type 0 /Values [0.5 1] >> >> >> >> ] >> >> >>";
  PsdBuilder grayTd;
  grayTd.u32(16);
  grayTd.unicodeString("");
  grayTd.keyOrClass("TxLr");
  grayTd.u32(2);
  grayTd.keyOrClass("Txt ");
  grayTd.raw("TEXT");
  grayTd.unicodeString("Gray");
  grayTd.keyOrClass("EngineData");
  grayTd.raw("tdta");
  grayTd.u32(static_cast<uint32_t>(grayEngine.size()));
  grayTd.raw(grayEngine);
  PsdBuilder grayTysh;
  grayTysh.u16(1);
  grayTysh.f64(1.0);
  grayTysh.f64(0.0);
  grayTysh.f64(0.0);
  grayTysh.f64(1.0);
  grayTysh.f64(0.0);
  grayTysh.f64(0.0);
  grayTysh.u16(50);
  grayTysh.rawBytes(grayTd.data());
  PsdBuilder grayInfo;
  grayInfo.evenBlock("8BIM", "TySh", grayTysh.data());
  LayerSpec grayText{.name = "GrayText", .additionalInfo = grayInfo.data()};

  const auto psd = BuildPsdWithLayers(100, 100, 3, 8, 3, {textBase, clipped, grayText});
  auto res = ImportPsdToSvg(psd);
  ASSERT_TRUE(res.has_value()) << res.error();
  EXPECT_THAT(res->svg, HasSubstr("<g style=\"mix-blend-mode: multiply\">"));
  EXPECT_THAT(res->svg, HasSubstr("<g mask=\"url(#umask-"));
  EXPECT_THAT(res->svg, HasSubstr("<g mask=\"url(#mask-"));
  EXPECT_THAT(res->svg, HasSubstr("font-family=\"SelectedFont\""));
  EXPECT_THAT(res->svg, HasSubstr("fill=\"#ff0000\""));
  EXPECT_THAT(res->svg, HasSubstr("fill=\"#ffffff\" fill-opacity=\"0.502\""));
  VerifySvgRoundTrips(res->svg);
}

TEST(PsdImportTest, HandlesInitialFillMaskCoincidentOpacityTruncatedFlatAndStrokeRes) {
  // 1. Empty vector mask with selector 8 (Initial Fill Rule = 1) reveals full canvas.
  PsdBuilder initVmsk;
  initVmsk.u32(3);
  initVmsk.u32(0);
  initVmsk.u16(8);
  initVmsk.u16(1);
  for (int i = 0; i < 22; ++i) {
    initVmsk.u8(0);
  }
  PsdBuilder initInfo;
  initInfo.evenBlock("8BIM", "vmsk", initVmsk.data());
  initInfo.rawBytes(MakeSolidColorBlock(12, 34, 56));
  const auto initPsd = BuildPsdWithLayers(
      64, 48, 3, 8, 3, {LayerSpec{.name = "RevealAll", .additionalInfo = initInfo.data()}});
  auto initRes = ImportPsdToSvg(initPsd);
  ASSERT_TRUE(initRes.has_value()) << initRes.error();
  EXPECT_THAT(initRes->svg, HasSubstr("<rect"));
  EXPECT_THAT(initRes->svg, HasSubstr("width=\"64\" height=\"48\""));
  EXPECT_THAT(initRes->svg, HasSubstr("fill=\"#0c2238\""));
  VerifySvgRoundTrips(initRes->svg);

  // 2. Coincident transparency stops at a color-stop location preserve hard opacity steps.
  PsdBuilder gradDesc;
  gradDesc.u32(16);
  gradDesc.unicodeString("");
  gradDesc.keyOrClass("GrdL");
  gradDesc.u32(2);
  gradDesc.keyOrClass("Type");
  gradDesc.raw("enum");
  gradDesc.keyOrClass("GrdT");
  gradDesc.keyOrClass("Lnr ");
  gradDesc.keyOrClass("Grad");
  gradDesc.raw("Objc");
  gradDesc.unicodeString("");
  gradDesc.keyOrClass("Grdn");
  gradDesc.u32(2);
  gradDesc.keyOrClass("Clrs");
  gradDesc.raw("VlLs");
  gradDesc.u32(3);
  const std::array<int32_t, 3> colorLocs = {0, 2048, 4096};
  for (size_t i = 0; i < colorLocs.size(); ++i) {
    gradDesc.raw("Objc");
    gradDesc.unicodeString("");
    gradDesc.keyOrClass("Clrt");
    gradDesc.u32(2);
    gradDesc.keyOrClass("Lctn");
    gradDesc.raw("long");
    gradDesc.i32(colorLocs[i]);
    gradDesc.keyOrClass("Clr ");
    gradDesc.raw("Objc");
    gradDesc.colorDescriptor(i == 0 ? 255.0 : 0.0, 0.0, i == 2 ? 255.0 : 0.0);
  }
  gradDesc.keyOrClass("Trns");
  gradDesc.raw("VlLs");
  gradDesc.u32(4);
  const std::array<std::pair<int32_t, double>, 4> trnsStops = {
      {{0, 100.0}, {2048, 100.0}, {2048, 0.0}, {4096, 0.0}}};
  for (const auto& [loc, opct] : trnsStops) {
    gradDesc.raw("Objc");
    gradDesc.unicodeString("");
    gradDesc.keyOrClass("TrnS");
    gradDesc.u32(2);
    gradDesc.keyOrClass("Lctn");
    gradDesc.raw("long");
    gradDesc.i32(loc);
    gradDesc.keyOrClass("Opct");
    gradDesc.unitFloat("#Prc", opct);
  }
  PsdBuilder gradInfo;
  gradInfo.evenBlock("8BIM", "GdFl", gradDesc.data());
  const auto gradPsd = BuildPsdWithLayers(
      40, 20, 3, 8, 3, {LayerSpec{.name = "HardFade", .additionalInfo = gradInfo.data()}});
  auto gradRes = ImportPsdToSvg(gradPsd);
  ASSERT_TRUE(gradRes.has_value()) << gradRes.error();
  const size_t firstHalfStop = gradRes->svg.find("offset=\"0.5\"");
  ASSERT_NE(firstHalfStop, std::string::npos);
  const size_t secondHalfStop = gradRes->svg.find("offset=\"0.5\"", firstHalfStop + 1);
  ASSERT_NE(secondHalfStop, std::string::npos);
  EXPECT_THAT(gradRes->svg.substr(firstHalfStop, secondHalfStop - firstHalfStop),
              Not(HasSubstr("stop-opacity=\"0\"")));
  EXPECT_THAT(gradRes->svg.substr(secondHalfStop), HasSubstr("stop-opacity=\"0\""));
  VerifySvgRoundTrips(gradRes->svg);

  // 3. Flattened PSD missing or truncating its Image Data header fails closed.
  const auto flatMissing = BuildPsdWithLayers(2, 2, 3, 8, 3, {}, {}, {});
  ExpectErrorCode(ImportPsdToSvg(flatMissing), PsdImportErrorCode::MalformedHeader);
  const std::array<uint8_t, 1> oneByte = {0};
  const auto flatOneByte = BuildPsdWithLayers(2, 2, 3, 8, 3, {}, {}, oneByte);
  ExpectErrorCode(ImportPsdToSvg(flatOneByte), PsdImportErrorCode::MalformedHeader);

  // 4. Point-based vstk stroke width uses strokeStyleResolution rather than document DPI.
  PsdBuilder resInfo;
  resInfo.u32(300u << 16);
  resInfo.u16(1);
  resInfo.u16(1);
  resInfo.u32(300u << 16);
  resInfo.u16(1);
  resInfo.u16(1);
  PsdBuilder resources;
  resources.raw("8BIM");
  resources.u16(1005);
  resources.pascal("", 2);
  resources.section(resInfo.data());

  PsdBuilder vstk;
  vstk.u32(16);
  vstk.unicodeString("");
  vstk.keyOrClass("strokeStyle");
  vstk.u32(4);
  vstk.keyOrClass("strokeEnabled");
  vstk.raw("bool");
  vstk.u8(1);
  vstk.keyOrClass("fillEnabled");
  vstk.raw("bool");
  vstk.u8(1);
  vstk.keyOrClass("strokeStyleLineWidth");
  vstk.unitFloat("#Pnt", 6.0);
  vstk.keyOrClass("strokeStyleResolution");
  vstk.raw("doub");
  vstk.f64(72.0);
  PsdBuilder strokeInfo;
  strokeInfo.rawBytes(MakeVectorMaskRectBlock(0.1, 0.1, 0.9, 0.9));
  strokeInfo.rawBytes(MakeSolidColorBlock(20, 40, 60));
  strokeInfo.evenBlock("8BIM", "vstk", vstk.data());
  const auto strokePsd = BuildPsdWithLayers(
      100, 100, 3, 8, 3, {LayerSpec{.name = "ResStroke", .additionalInfo = strokeInfo.data()}},
      resources.data());
  auto strokeRes = ImportPsdToSvg(strokePsd);
  ASSERT_TRUE(strokeRes.has_value()) << strokeRes.error();
  EXPECT_THAT(strokeRes->svg, HasSubstr("stroke-width=\"6\""));
  VerifySvgRoundTrips(strokeRes->svg);
}

TEST(PsdImportTest, PreservesConcealAllMaskAndAppliesBooleanMasksToRasterAndGroups) {
  auto writeRectSubpath = [](PsdBuilder* b, uint16_t op, double l, double t, double r, double bt) {
    auto writeFixed = [](PsdBuilder* out, double v) {
      out->i32(static_cast<int32_t>(std::llround(v * 16777216.0)));
    };
    b->u16(0);
    b->u16(4);
    b->u16(op);
    for (int i = 0; i < 20; ++i) {
      b->u8(0);
    }
    const std::array<std::pair<double, double>, 4> pts = {{{l, t}, {r, t}, {r, bt}, {l, bt}}};
    for (const auto& [x, y] : pts) {
      b->u16(2);
      for (int k = 0; k < 3; ++k) {
        writeFixed(b, y);
        writeFixed(b, x);
      }
    }
  };
  PsdBuilder boolVmsk;
  boolVmsk.u32(3);
  boolVmsk.u32(0);
  writeRectSubpath(&boolVmsk, 1, 0.1, 0.1, 0.7, 0.7);
  writeRectSubpath(&boolVmsk, 1, 0.3, 0.3, 0.9, 0.9);
  PsdBuilder boolInfo;
  boolInfo.evenBlock("8BIM", "vmsk", boolVmsk.data());

  // 1. Empty conceal-all mask (selector 8 = 0) on a text layer emits an empty clipPath.
  PsdBuilder emptyVmsk;
  emptyVmsk.u32(3);
  emptyVmsk.u32(0);
  emptyVmsk.u16(8);
  emptyVmsk.u16(0);
  for (int i = 0; i < 22; ++i) {
    emptyVmsk.u8(0);
  }
  PsdBuilder textInfo;
  textInfo.evenBlock("8BIM", "vmsk", emptyVmsk.data());
  PsdBuilder textTd;
  textTd.u32(16);
  textTd.unicodeString("");
  textTd.keyOrClass("TxLr");
  textTd.u32(1);
  textTd.keyOrClass("Txt ");
  textTd.raw("TEXT");
  textTd.unicodeString("Hidden");
  PsdBuilder tysh;
  tysh.u16(1);
  tysh.f64(1.0);
  tysh.f64(0.0);
  tysh.f64(0.0);
  tysh.f64(1.0);
  tysh.f64(10.0);
  tysh.f64(20.0);
  tysh.u16(50);
  tysh.rawBytes(textTd.data());
  textInfo.evenBlock("8BIM", "TySh", tysh.data());
  LayerSpec concealedText{.name = "ConcealedText", .additionalInfo = textInfo.data()};

  // 2. Raster layer and raster clipping base with overlapping Combine Boolean vector mask.
  LayerSpec boolRaster{
      .name = "BoolRaster",
      .top = 0,
      .left = 0,
      .bottom = 1,
      .right = 1,
      .channels =
          {
              {0, MakeRawChannel(std::array<uint8_t, 1>{200})},
              {1, MakeRawChannel(std::array<uint8_t, 1>{10})},
              {2, MakeRawChannel(std::array<uint8_t, 1>{20})},
              {-1, MakeRawChannel(std::array<uint8_t, 1>{255})},
          },
      .additionalInfo = boolInfo.data(),
  };
  LayerSpec clippedRect{
      .name = "Clipped",
      .clipping = 1,
      .additionalInfo = MakeSolidColorBlock(0, 255, 0),
  };

  // 3. Group with overlapping Combine Boolean vector mask and user mask (no duplicate mask=).
  LayerSpec groupEnd{.name = "</Layer group>", .additionalInfo = MakeSectionDividerBlock(3)};
  LayerSpec groupChild{.name = "Child", .additionalInfo = MakeSolidColorBlock(0, 0, 255)};
  LayerSpec groupStart{.name = "BoolGroup"};
  const auto div = MakeSectionDividerBlock(1);
  groupStart.additionalInfo.insert(groupStart.additionalInfo.end(), div.begin(), div.end());
  groupStart.additionalInfo.insert(groupStart.additionalInfo.end(), boolInfo.data().begin(),
                                   boolInfo.data().end());
  PsdBuilder uMaskData;
  uMaskData.i32(0);
  uMaskData.i32(0);
  uMaskData.i32(1);
  uMaskData.i32(1);
  uMaskData.u8(255);
  uMaskData.u8(0);
  uMaskData.u16(0);
  groupStart.maskData = uMaskData.data();
  groupStart.channels.push_back({-2, MakeRawChannel(std::array<uint8_t, 1>{128})});

  const auto psd = BuildPsdWithLayers(
      100, 100, 3, 8, 3,
      {concealedText, boolRaster, clippedRect, groupEnd, groupChild, groupStart});
  auto res = ImportPsdToSvg(psd);
  ASSERT_TRUE(res.has_value()) << res.error();
  EXPECT_THAT(res->svg, HasSubstr("<rect x=\"0\" y=\"0\" width=\"0\" height=\"0\"/>"));
  EXPECT_THAT(res->svg, HasSubstr("<g clip-path=\"url(#vmask-"));
  EXPECT_THAT(res->svg, HasSubstr("<image mask=\"url(#bool-"));
  EXPECT_THAT(res->svg, HasSubstr("mask=\"url(#umask-"));
  VerifySvgRoundTrips(res->svg);
}

TEST(PsdImportTest, PreservesBlankLinesInMultilineTextTspanAdvances) {
  auto makeTextLayer = [](std::string_view name, std::string_view content) {
    PsdBuilder td;
    td.u32(16);
    td.unicodeString("");
    td.keyOrClass("TxLr");
    td.u32(1);
    td.keyOrClass("Txt ");
    td.raw("TEXT");
    td.unicodeString(content);
    PsdBuilder tysh;
    tysh.u16(1);
    tysh.f64(1.0);
    tysh.f64(0.0);
    tysh.f64(0.0);
    tysh.f64(1.0);
    tysh.f64(0.0);
    tysh.f64(0.0);
    tysh.u16(50);
    tysh.rawBytes(td.data());
    PsdBuilder info;
    info.evenBlock("8BIM", "TySh", tysh.data());
    return LayerSpec{.name = std::string(name), .additionalInfo = info.data()};
  };

  const auto psd = BuildPsdWithLayers(
      100, 100, 3, 8, 3, {makeTextLayer("MidBlank", "A\r\rB"), makeTextLayer("LeadBlank", "\rC")});
  auto res = ImportPsdToSvg(psd);
  ASSERT_TRUE(res.has_value()) << res.error();
  EXPECT_THAT(res->svg,
              HasSubstr("<tspan x=\"0\" dy=\"0\">A</tspan><tspan x=\"0\" dy=\"38.4\">B</tspan>"));
  EXPECT_THAT(res->svg, HasSubstr("<tspan x=\"0\" dy=\"19.2\">C</tspan>"));
  VerifySvgRoundTrips(res->svg);
}

TEST(PsdImportTest, AppliesClipBaseCoverageOnceCoversUnmaskedFillAndIgnoresResDisplayUnit) {
  // 1. 50%-alpha raster clipping base + clipped solid layer applies mask once around both.
  LayerSpec halfAlphaBase{
      .name = "HalfBase",
      .top = 0,
      .left = 0,
      .bottom = 1,
      .right = 1,
      .channels =
          {
              {0, MakeRawChannel(std::array<uint8_t, 1>{255})},
              {1, MakeRawChannel(std::array<uint8_t, 1>{0})},
              {2, MakeRawChannel(std::array<uint8_t, 1>{0})},
              {-1, MakeRawChannel(std::array<uint8_t, 1>{128})},
          },
  };
  LayerSpec clippedTop{
      .name = "ClippedTop", .clipping = 1, .additionalInfo = MakeSolidColorBlock(0, 0, 255)};

  // 2. Unmasked translucent gradient fill base emits full-canvas alpha mask for clipped sibling.
  PsdBuilder gradDesc;
  gradDesc.u32(16);
  gradDesc.unicodeString("");
  gradDesc.keyOrClass("GrdL");
  gradDesc.u32(2);
  gradDesc.keyOrClass("Type");
  gradDesc.raw("enum");
  gradDesc.keyOrClass("GrdT");
  gradDesc.keyOrClass("Lnr ");
  gradDesc.keyOrClass("Grad");
  gradDesc.raw("Objc");
  gradDesc.unicodeString("");
  gradDesc.keyOrClass("Grdn");
  gradDesc.u32(2);
  gradDesc.keyOrClass("Clrs");
  gradDesc.raw("VlLs");
  gradDesc.u32(2);
  for (int i = 0; i < 2; ++i) {
    gradDesc.raw("Objc");
    gradDesc.unicodeString("");
    gradDesc.keyOrClass("Clrt");
    gradDesc.u32(2);
    gradDesc.keyOrClass("Lctn");
    gradDesc.raw("long");
    gradDesc.i32(i == 0 ? 0 : 4096);
    gradDesc.keyOrClass("Clr ");
    gradDesc.raw("Objc");
    gradDesc.colorDescriptor(255.0, 0.0, 0.0);
  }
  gradDesc.keyOrClass("Trns");
  gradDesc.raw("VlLs");
  gradDesc.u32(2);
  for (int i = 0; i < 2; ++i) {
    gradDesc.raw("Objc");
    gradDesc.unicodeString("");
    gradDesc.keyOrClass("TrnS");
    gradDesc.u32(2);
    gradDesc.keyOrClass("Lctn");
    gradDesc.raw("long");
    gradDesc.i32(i == 0 ? 0 : 4096);
    gradDesc.keyOrClass("Opct");
    gradDesc.unitFloat("#Prc", i == 0 ? 0.0 : 100.0);
  }
  PsdBuilder gradInfo;
  gradInfo.evenBlock("8BIM", "GdFl", gradDesc.data());
  LayerSpec gradBase{.name = "GradBase", .additionalInfo = gradInfo.data()};
  LayerSpec gradClipped{
      .name = "GradClipped", .clipping = 1, .additionalInfo = MakeSolidColorBlock(0, 255, 0)};

  // 3. ResolutionInfo with hResUnit=2 (px/cm display unit) still keeps hRes in px/inch.
  PsdBuilder resInfo;
  resInfo.u32(300u << 16);
  resInfo.u16(2);
  resInfo.u16(1);
  resInfo.u32(300u << 16);
  resInfo.u16(2);
  resInfo.u16(1);
  PsdBuilder resources;
  resources.raw("8BIM");
  resources.u16(1005);
  resources.pascal("", 2);
  resources.section(resInfo.data());
  PsdBuilder vstk;
  vstk.u32(16);
  vstk.unicodeString("");
  vstk.keyOrClass("strokeStyle");
  vstk.u32(3);
  vstk.keyOrClass("strokeEnabled");
  vstk.raw("bool");
  vstk.u8(1);
  vstk.keyOrClass("fillEnabled");
  vstk.raw("bool");
  vstk.u8(1);
  vstk.keyOrClass("strokeStyleLineWidth");
  vstk.unitFloat("#Pnt", 6.0);
  PsdBuilder strokeInfo;
  strokeInfo.rawBytes(MakeVectorMaskRectBlock(0.1, 0.1, 0.9, 0.9));
  strokeInfo.rawBytes(MakeSolidColorBlock(20, 40, 60));
  strokeInfo.evenBlock("8BIM", "vstk", vstk.data());
  LayerSpec resStroke{.name = "CmDisplayStroke", .additionalInfo = strokeInfo.data()};

  const auto psd = BuildPsdWithLayers(40, 20, 3, 8, 3,
                                      {halfAlphaBase, clippedTop, gradBase, gradClipped, resStroke},
                                      resources.data());
  auto res = ImportPsdToSvg(psd);
  ASSERT_TRUE(res.has_value()) << res.error();
  EXPECT_THAT(res->svg, HasSubstr("<g mask=\"url(#mask-1)\">\n    <image id=\"HalfBase\""));
  EXPECT_THAT(res->svg, HasSubstr("<g mask=\"url(#mask-3)\">\n    <rect id=\"GradBase\""));
  EXPECT_THAT(res->svg, Not(HasSubstr("clipping_base_unavailable")));
  EXPECT_THAT(res->svg, HasSubstr("stroke-width=\"25\""));
  VerifySvgRoundTrips(res->svg);
}

TEST(PsdImportTest, RetainsRasterFillOpacityAndAlignedStrokeInClippingBaseMasks) {
  // 1. Raster clipping base with iOpa=0 carries opacity="0" in its outer alpha mask.
  PsdBuilder zeroIopa;
  zeroIopa.evenBlock("8BIM", "iOpa", std::array<uint8_t, 1>{0});
  LayerSpec rasterBase{
      .name = "ZeroFillBase",
      .top = 0,
      .left = 0,
      .bottom = 1,
      .right = 1,
      .channels =
          {
              {0, MakeRawChannel(std::array<uint8_t, 1>{255})},
              {1, MakeRawChannel(std::array<uint8_t, 1>{0})},
              {2, MakeRawChannel(std::array<uint8_t, 1>{0})},
              {-1, MakeRawChannel(std::array<uint8_t, 1>{255})},
          },
      .additionalInfo = zeroIopa.data(),
  };
  LayerSpec clippedRaster{
      .name = "Clipped", .clipping = 1, .additionalInfo = MakeSolidColorBlock(0, 255, 0)};

  // 2. Outside-aligned 10px stroke clipping base emits cutout mask + doubled stroke width 20.
  PsdBuilder vstk;
  vstk.u32(16);
  vstk.unicodeString("");
  vstk.keyOrClass("strokeStyle");
  vstk.u32(4);
  vstk.keyOrClass("strokeEnabled");
  vstk.raw("bool");
  vstk.u8(1);
  vstk.keyOrClass("fillEnabled");
  vstk.raw("bool");
  vstk.u8(0);
  vstk.keyOrClass("strokeStyleLineWidth");
  vstk.unitFloat("#Pxl", 10.0);
  vstk.keyOrClass("strokeStyleLineAlignment");
  vstk.raw("enum");
  vstk.keyOrClass("strokeStyleLineAlignment");
  vstk.keyOrClass("strokeStyleAlignOutside");
  PsdBuilder strokeInfo;
  strokeInfo.rawBytes(MakeVectorMaskRectBlock(0.2, 0.2, 0.8, 0.8));
  strokeInfo.evenBlock("8BIM", "vstk", vstk.data());
  LayerSpec strokeBase{.name = "OutStrokeBase", .additionalInfo = strokeInfo.data()};
  LayerSpec clippedStroke{
      .name = "Clipped2", .clipping = 1, .additionalInfo = MakeSolidColorBlock(0, 0, 255)};

  const auto psd =
      BuildPsdWithLayers(100, 100, 3, 8, 3, {rasterBase, clippedRaster, strokeBase, clippedStroke});
  auto res = ImportPsdToSvg(psd);
  ASSERT_TRUE(res.has_value()) << res.error();
  EXPECT_THAT(res->svg, HasSubstr("<image opacity=\"0\""));
  EXPECT_THAT(res->svg, HasSubstr("<mask id=\"smask-"));
  EXPECT_THAT(res->svg, HasSubstr("stroke-width=\"20\""));
  VerifySvgRoundTrips(res->svg);
}

TEST(PsdImportTest, PreservesMergedSubpathHolesAndInitialSubtractSubpath) {
  auto writeRectSubpath = [](PsdBuilder* b, uint16_t op, double l, double t, double r, double bt) {
    auto writeFixed = [](PsdBuilder* out, double v) {
      out->i32(static_cast<int32_t>(std::llround(v * 16777216.0)));
    };
    b->u16(0);
    b->u16(4);
    b->u16(op);
    for (int i = 0; i < 20; ++i) {
      b->u8(0);
    }
    const std::array<std::pair<double, double>, 4> pts = {{{l, t}, {r, t}, {r, bt}, {l, bt}}};
    for (const auto& [x, y] : pts) {
      b->u16(2);
      for (int k = 0; k < 3; ++k) {
        writeFixed(b, y);
        writeFixed(b, x);
      }
    }
  };

  // 1. Compound ring (Combine + Merge 0xFFFF hole) unioned with separate rect keeps hole in one
  //    even-odd <path>.
  PsdBuilder ringVmsk;
  ringVmsk.u32(3);
  ringVmsk.u32(0);
  writeRectSubpath(&ringVmsk, 1, 0.1, 0.1, 0.7, 0.7);
  writeRectSubpath(&ringVmsk, 0xFFFF, 0.25, 0.25, 0.55, 0.55);
  writeRectSubpath(&ringVmsk, 1, 0.6, 0.6, 0.9, 0.9);
  PsdBuilder ringInfo;
  ringInfo.evenBlock("8BIM", "vmsk", ringVmsk.data());
  ringInfo.rawBytes(MakeSolidColorBlock(255, 0, 0));

  // 2. Single initial Subtract subpath seeds full-canvas white coverage and subtracts the rect.
  PsdBuilder subVmsk;
  subVmsk.u32(3);
  subVmsk.u32(0);
  writeRectSubpath(&subVmsk, 2, 0.2, 0.2, 0.8, 0.8);
  PsdBuilder subInfo;
  subInfo.evenBlock("8BIM", "vmsk", subVmsk.data());
  subInfo.rawBytes(MakeSolidColorBlock(0, 0, 255));

  const auto psd =
      BuildPsdWithLayers(100, 100, 3, 8, 3,
                         {LayerSpec{.name = "RingUnion", .additionalInfo = ringInfo.data()},
                          LayerSpec{.name = "InitSubtract", .additionalInfo = subInfo.data()}});
  auto res = ImportPsdToSvg(psd);
  ASSERT_TRUE(res.has_value()) << res.error();
  EXPECT_THAT(
      res->svg,
      HasSubstr("M10 10 L70 10 L70 70 L10 70 L10 10 Z M25 25 L55 25 L55 55 L25 55 L25 25 Z"));
  EXPECT_THAT(res->svg, HasSubstr("<rect x=\"0\" y=\"0\" width=\"100\" height=\"100\" "
                                  "fill=\"#ffffff\"/>\n      <path d=\"M20 20"));
  EXPECT_THAT(res->svg, HasSubstr("fill=\"#000000\" fill-rule=\"evenodd\""));
  VerifySvgRoundTrips(res->svg);
}

TEST(PsdImportTest, PreservesBooleanMaskAlphaAndOverlappingTranslucentStrokeColors) {
  auto writeRectSubpath = [](PsdBuilder* b, uint16_t op, double l, double t, double r, double bt) {
    auto writeFixed = [](PsdBuilder* out, double v) {
      out->i32(static_cast<int32_t>(std::llround(v * 16777216.0)));
    };
    b->u16(0);
    b->u16(4);
    b->u16(op);
    for (int i = 0; i < 20; ++i) {
      b->u8(0);
    }
    const std::array<std::pair<double, double>, 4> pts = {{{l, t}, {r, t}, {r, bt}, {l, bt}}};
    for (const auto& [x, y] : pts) {
      b->u16(2);
      for (int k = 0; k < 3; ++k) {
        writeFixed(b, y);
        writeFixed(b, x);
      }
    }
  };

  auto makeStrokeInfo = [](double opacityPct) {
    PsdBuilder vstk;
    vstk.u32(16);
    vstk.unicodeString("");
    vstk.keyOrClass("null");
    vstk.u32(5);
    vstk.keyOrClass("strokeEnabled");
    vstk.raw("bool");
    vstk.u8(1);
    vstk.keyOrClass("fillEnabled");
    vstk.raw("bool");
    vstk.u8(1);
    vstk.keyOrClass("strokeStyleLineWidth");
    vstk.unitFloat("#Pxl", 10.0);
    vstk.keyOrClass("strokeStyleOpacity");
    vstk.unitFloat("#Prc", opacityPct);
    vstk.keyOrClass("strokeStyleContent");
    vstk.raw("Objc");
    vstk.unicodeString("");
    vstk.keyOrClass("solidColorLayer");
    vstk.u32(1);
    vstk.keyOrClass("Clr ");
    vstk.raw("Objc");
    vstk.colorDescriptor(0.0, 0.0, 255.0);
    return vstk.data();
  };

  // 1. Boolean shape with fillOpacity=0 and a hidden clipped sibling stays transparent in the mask.
  PsdBuilder boolVmsk;
  boolVmsk.u32(3);
  boolVmsk.u32(0);
  writeRectSubpath(&boolVmsk, 1, 0.1, 0.1, 0.5, 0.5);
  writeRectSubpath(&boolVmsk, 1, 0.4, 0.4, 0.8, 0.8);
  PsdBuilder boolInfo;
  boolInfo.evenBlock("8BIM", "vmsk", boolVmsk.data());
  boolInfo.evenBlock("8BIM", "iOpa", std::array<uint8_t, 1>{0});
  boolInfo.rawBytes(MakeSolidColorBlock(255, 0, 0));

  // 2. Red fill + 50% blue stroke + hidden clipped sibling normalizes base coverage via clipnorm.
  PsdBuilder halfInfo;
  halfInfo.rawBytes(MakeVectorMaskRectBlock(0.2, 0.2, 0.8, 0.8));
  halfInfo.rawBytes(MakeSolidColorBlock(255, 0, 0));
  halfInfo.evenBlock("8BIM", "vstk", makeStrokeInfo(50.0));

  // 3. Red fill + 0% blue stroke + hidden clipped sibling keeps stroke-opacity="0".
  PsdBuilder zeroInfo;
  zeroInfo.rawBytes(MakeVectorMaskRectBlock(0.2, 0.2, 0.8, 0.8));
  zeroInfo.rawBytes(MakeSolidColorBlock(255, 0, 0));
  zeroInfo.evenBlock("8BIM", "vstk", makeStrokeInfo(0.0));

  const auto psd =
      BuildPsdWithLayers(100, 100, 3, 8, 3,
                         {LayerSpec{.name = "BoolBase", .additionalInfo = boolInfo.data()},
                          LayerSpec{.name = "BoolHiddenClip", .clipping = 1, .flags = 0x02},
                          LayerSpec{.name = "HalfStrokeBase", .additionalInfo = halfInfo.data()},
                          LayerSpec{.name = "HalfHiddenClip", .clipping = 1, .flags = 0x02},
                          LayerSpec{.name = "ZeroStrokeBase", .additionalInfo = zeroInfo.data()},
                          LayerSpec{.name = "ZeroHiddenClip", .clipping = 1, .flags = 0x02}});
  auto res = ImportPsdToSvg(psd);
  ASSERT_TRUE(res.has_value()) << res.error();
  EXPECT_THAT(res->svg, HasSubstr("<g opacity=\"0\"><rect fill=\"#ff0000\" mask=\"url(#bool-"));
  EXPECT_THAT(res->svg, HasSubstr("<filter id=\"clipnorm-"));
  EXPECT_THAT(res->svg, HasSubstr("color-interpolation-filters=\"sRGB\""));
  EXPECT_THAT(res->svg, HasSubstr("<feFuncA type=\"linear\" slope=\"255\" intercept=\"0\"/>"));
  EXPECT_THAT(res->svg, HasSubstr("filter=\"url(#clipnorm-"));
  EXPECT_THAT(res->svg, HasSubstr("stroke-opacity=\"0.5\""));
  EXPECT_THAT(res->svg, HasSubstr("stroke-opacity=\"0\""));
  VerifySvgRoundTrips(res->svg);
}

TEST(PsdImportTest, EnforcesLayerEffectsLimitsClampsValuesAndWrapsFilteredMaskedRaster) {
  auto writeEffectHeader = [](PsdBuilder* b, std::string_view key, std::string_view classId,
                              uint32_t itemCount) {
    b->keyOrClass(key);
    b->raw("Objc");
    b->unicodeString("");
    b->keyOrClass(classId);
    b->u32(itemCount);
  };
  auto buildLfxBlock = [&](const PsdBuilder& body) {
    PsdBuilder lfx;
    lfx.u32(0);
    lfx.u32(16);
    lfx.unicodeString("");
    lfx.keyOrClass("Lefx");
    lfx.rawBytes(body.data());
    PsdBuilder info;
    info.evenBlock("8BIM", "lfx2", lfx.data());
    return info.data();
  };

  PsdBuilder badVersion;
  badVersion.u32(99);
  badVersion.u32(16);
  PsdBuilder badInfo;
  badInfo.evenBlock("8BIM", "lfx2", badVersion.data());
  const auto badPsd = BuildPsdWithLayers(
      32, 32, 3, 8, 3, {LayerSpec{.name = "BadVer", .additionalInfo = badInfo.data()}});
  auto badRes = ImportPsdToSvg(badPsd);
  ASSERT_TRUE(badRes.has_value()) << badRes.error();
  EXPECT_THAT(badRes->warnings,
              Contains(Field(&PsdImportWarning::code, Eq("malformed_layer_effects"))));

  // Hostile blur/distance/stroke, unknown blend mode (Dslv), edge-based InnerGlow, and 2 DrSh.
  PsdBuilder hostile;
  hostile.u32(4);
  writeEffectHeader(&hostile, "DrSh", "DrSh", 5);
  hostile.keyOrClass("enab");
  hostile.raw("bool");
  hostile.u8(1);
  hostile.keyOrClass("Dstn");
  hostile.unitFloat("#Pxl", 1e300);
  hostile.keyOrClass("blur");
  hostile.unitFloat("#Pxl", 5e307);
  hostile.keyOrClass("lagl");
  hostile.unitFloat("#Ang", 180.0);
  hostile.keyOrClass("Clr ");
  hostile.raw("Objc");
  hostile.colorDescriptor(10.0, 20.0, 30.0);

  writeEffectHeader(&hostile, "IrGl", "IrGl", 5);
  hostile.keyOrClass("enab");
  hostile.raw("bool");
  hostile.u8(1);
  hostile.keyOrClass("blur");
  hostile.unitFloat("#Pxl", 4.0);
  hostile.keyOrClass("glwS");
  hostile.raw("enum");
  hostile.keyOrClass("IGSr");
  hostile.keyOrClass("SrcE");
  hostile.keyOrClass("Md  ");
  hostile.raw("enum");
  hostile.keyOrClass("BlnM");
  hostile.keyOrClass("Dslv");
  hostile.keyOrClass("Clr ");
  hostile.raw("Objc");
  hostile.colorDescriptor(255.0, 255.0, 0.0);

  writeEffectHeader(&hostile, "FrFX", "FrFX", 3);
  hostile.keyOrClass("enab");
  hostile.raw("bool");
  hostile.u8(1);
  hostile.keyOrClass("Sz  ");
  hostile.unitFloat("#Pxl", 9e307);
  hostile.keyOrClass("Styl");
  hostile.raw("enum");
  hostile.keyOrClass("FStl");
  hostile.keyOrClass("OutF");

  writeEffectHeader(&hostile, "SoFi", "SoFi", 3);
  hostile.keyOrClass("enab");
  hostile.raw("bool");
  hostile.u8(1);
  hostile.keyOrClass("Opct");
  hostile.unitFloat("#Prc", 50.0);
  hostile.keyOrClass("Md  ");
  hostile.raw("enum");
  hostile.keyOrClass("BlnM");
  hostile.keyOrClass("Nrml");

  const auto vmsk = MakeVectorMaskRectBlock(0.0, 0.0, 1.0, 1.0);
  PsdBuilder rasterInfo;
  rasterInfo.rawBytes(buildLfxBlock(hostile));
  rasterInfo.rawBytes(vmsk);
  LayerSpec rasterFx{
      .name = "MaskedFxRaster",
      .top = 0,
      .left = 0,
      .bottom = 1,
      .right = 1,
      .channels =
          {
              {0, MakeRawChannel(std::array<uint8_t, 1>{10})},
              {1, MakeRawChannel(std::array<uint8_t, 1>{20})},
              {2, MakeRawChannel(std::array<uint8_t, 1>{30})},
              {-1, MakeRawChannel(std::array<uint8_t, 1>{255})},
          },
      .additionalInfo = rasterInfo.data(),
  };
  const auto hostilePsd = BuildPsdWithLayers(32, 32, 3, 8, 3, {rasterFx});
  auto hostileRes = ImportPsdToSvg(hostilePsd);
  ASSERT_TRUE(hostileRes.has_value()) << hostileRes.error();
  EXPECT_THAT(hostileRes->svg, HasSubstr("dx=\"30000\""));
  EXPECT_THAT(hostileRes->svg, HasSubstr("stdDeviation=\"125\""));
  EXPECT_THAT(hostileRes->svg, HasSubstr("radius=\"250\""));
  EXPECT_THAT(hostileRes->svg, HasSubstr("<g id=\"MaskedFxRaster\" data-name=\"MaskedFxRaster\" "
                                         "filter=\"url(#filter-1)\">\n    <image clip-path="));
  EXPECT_THAT(hostileRes->warnings,
              Contains(Field(&PsdImportWarning::code, Eq("unsupported_effect_blend_mode"))));
  VerifySvgRoundTrips(hostileRes->svg);

  PsdImportOptions capEffectOpts;
  capEffectOpts.limits.maxEffectsPerLayer = 1;
  auto capEffectRes = ImportPsdToSvg(hostilePsd, capEffectOpts);
  ASSERT_TRUE(capEffectRes.has_value()) << capEffectRes.error();
  EXPECT_THAT(capEffectRes->warnings,
              Contains(Field(&PsdImportWarning::code, Eq("effect_limit_reached"))));

  PsdImportOptions capPrimOpts;
  capPrimOpts.limits.maxFilterPrimitives = 6;
  auto capPrimRes = ImportPsdToSvg(hostilePsd, capPrimOpts);
  ASSERT_TRUE(capPrimRes.has_value()) << capPrimRes.error();
  EXPECT_THAT(capPrimRes->warnings,
              Contains(Field(&PsdImportWarning::code, Eq("filter_primitive_limit_reached"))));
  EXPECT_THAT(capPrimRes->svg, Not(HasSubstr("fx_irgl")));
}

TEST(PsdImportTest, UsesUserSpaceFilterRegionLayerAlignedGradFillOpacityAndOuterBlendModes) {
  auto writeEffectHeader = [](PsdBuilder* b, std::string_view key, std::string_view classId,
                              uint32_t itemCount) {
    b->keyOrClass(key);
    b->raw("Objc");
    b->unicodeString("");
    b->keyOrClass(classId);
    b->u32(itemCount);
  };
  PsdBuilder body;
  body.u32(3);
  writeEffectHeader(&body, "DrSh", "DrSh", 5);
  body.keyOrClass("enab");
  body.raw("bool");
  body.u8(1);
  body.keyOrClass("Dstn");
  body.unitFloat("#Pxl", 30.0);
  body.keyOrClass("blur");
  body.unitFloat("#Pxl", 0.0);
  body.keyOrClass("lagl");
  body.unitFloat("#Ang", 180.0);
  body.keyOrClass("Md  ");
  body.raw("enum");
  body.keyOrClass("BlnM");
  body.keyOrClass("Dslv");

  writeEffectHeader(&body, "OrGl", "OrGl", 3);
  body.keyOrClass("enab");
  body.raw("bool");
  body.u8(1);
  body.keyOrClass("blur");
  body.unitFloat("#Pxl", 0.0);
  body.keyOrClass("Md  ");
  body.raw("enum");
  body.keyOrClass("BlnM");
  body.keyOrClass("Mltp");

  writeEffectHeader(&body, "GrFl", "GrFl", 4);
  body.keyOrClass("enab");
  body.raw("bool");
  body.u8(1);
  body.keyOrClass("Algn");
  body.raw("bool");
  body.u8(1);
  body.keyOrClass("Type");
  body.raw("enum");
  body.keyOrClass("GrdT");
  body.keyOrClass("Lnr ");
  body.keyOrClass("Grad");
  body.raw("Objc");
  body.unicodeString("");
  body.keyOrClass("Grdn");
  body.u32(1);
  body.keyOrClass("Clrs");
  body.raw("VlLs");
  body.u32(2);
  for (int i = 0; i < 2; ++i) {
    body.raw("Objc");
    body.unicodeString("");
    body.keyOrClass("Clrt");
    body.u32(2);
    body.keyOrClass("Lctn");
    body.raw("long");
    body.i32(i == 0 ? 0 : 4096);
    body.keyOrClass("Clr ");
    body.raw("Objc");
    body.colorDescriptor(i == 0 ? 255.0 : 0.0, 0.0, i == 0 ? 0.0 : 255.0);
  }

  PsdBuilder lfx;
  lfx.u32(0);
  lfx.u32(16);
  lfx.unicodeString("");
  lfx.keyOrClass("Lefx");
  lfx.rawBytes(body.data());

  // Small 10x10 shape at (50, 50) in a 200x200 document with iOpa = 0.
  PsdBuilder info;
  info.evenBlock("8BIM", "lfx2", lfx.data());
  info.evenBlock("8BIM", "iOpa", std::array<uint8_t, 1>{0});
  info.rawBytes(MakeVectorMaskRectBlock(0.25, 0.25, 0.30, 0.30));
  info.rawBytes(MakeSolidColorBlock(255, 0, 0));
  const auto psd = BuildPsdWithLayers(200, 200, 3, 8, 3,
                                      {LayerSpec{.name = "TinyFx", .additionalInfo = info.data()}});
  auto res = ImportPsdToSvg(psd);
  ASSERT_TRUE(res.has_value()) << res.error();
  // 10x10 at (50,50) with pad=34 => x=16, y=16; 0.30 rounds up in 8.24 fixed point, so ceil gives
  // width=79, height=79.
  EXPECT_THAT(
      res->svg,
      HasSubstr("filterUnits=\"userSpaceOnUse\" x=\"16\" y=\"16\" width=\"79\" height=\"79\""));
  EXPECT_THAT(res->svg, HasSubstr("values=\"1 0 0 0 0 0 1 0 0 0 0 0 1 0 0 0 0 0 0 0\""));
  EXPECT_THAT(res->svg, HasSubstr("x=\"50\" y=\"50\" width=\"10\" height=\"10\""));
  EXPECT_THAT(res->svg, HasSubstr("mode=\"multiply\""));
  EXPECT_THAT(res->svg, Not(HasSubstr("fill-opacity=\"0\"")));
  EXPECT_THAT(res->warnings,
              Contains(Field(&PsdImportWarning::code, Eq("unsupported_effect_blend_mode"))));
  VerifySvgRoundTrips(res->svg);
}

TEST(PsdImportTest, OrdersOverlaysPreservesAlphaAndClampsFilterGraphTo32Nodes) {
  auto writeEffectHeader = [](PsdBuilder* b, std::string_view key, std::string_view classId,
                              uint32_t itemCount) {
    b->keyOrClass(key);
    b->raw("Objc");
    b->unicodeString("");
    b->keyOrClass(classId);
    b->u32(itemCount);
  };
  auto buildLfxBlock = [](const PsdBuilder& body) {
    PsdBuilder lfx;
    lfx.u32(0);
    lfx.u32(16);
    lfx.unicodeString("");
    lfx.keyOrClass("Lefx");
    lfx.rawBytes(body.data());
    PsdBuilder info;
    info.evenBlock("8BIM", "lfx2", lfx.data());
    return info.data();
  };

  PsdBuilder stackBody;
  stackBody.u32(3);
  writeEffectHeader(&stackBody, "IrSh", "IrSh", 2);
  stackBody.keyOrClass("enab");
  stackBody.raw("bool");
  stackBody.u8(1);
  stackBody.keyOrClass("Dstn");
  stackBody.unitFloat("#Pxl", 4.0);

  writeEffectHeader(&stackBody, "SoFi", "SoFi", 3);
  stackBody.keyOrClass("enab");
  stackBody.raw("bool");
  stackBody.u8(1);
  stackBody.keyOrClass("Opct");
  stackBody.unitFloat("#Prc", 100.0);
  stackBody.keyOrClass("Clr ");
  stackBody.raw("Objc");
  stackBody.colorDescriptor(0.0, 0.0, 255.0);

  writeEffectHeader(&stackBody, "FrFX", "FrFX", 3);
  stackBody.keyOrClass("enab");
  stackBody.raw("bool");
  stackBody.u8(1);
  stackBody.keyOrClass("Sz  ");
  stackBody.unitFloat("#Pxl", 2.0);
  stackBody.keyOrClass("Styl");
  stackBody.raw("enum");
  stackBody.keyOrClass("FStl");
  stackBody.keyOrClass("InsF");

  PsdBuilder stackInfo;
  stackInfo.rawBytes(buildLfxBlock(stackBody));
  stackInfo.rawBytes(MakeVectorMaskRectBlock(0.0, 0.0, 1.0, 1.0));
  stackInfo.rawBytes(MakeSolidColorBlock(255, 0, 0));
  const auto stackPsd = BuildPsdWithLayers(
      32, 32, 3, 8, 3, {LayerSpec{.name = "Stacked", .additionalInfo = stackInfo.data()}});
  auto stackRes = ImportPsdToSvg(stackPsd);
  ASSERT_TRUE(stackRes.has_value()) << stackRes.error();
  const size_t overlayPos = stackRes->svg.find("operator=\"atop\"");
  const size_t innerShadowPos = stackRes->svg.find("fx_irsh");
  const size_t insideStrokePos = stackRes->svg.find("fx_frfx");
  ASSERT_NE(overlayPos, std::string::npos);
  ASSERT_NE(innerShadowPos, std::string::npos);
  ASSERT_NE(insideStrokePos, std::string::npos);
  EXPECT_LT(overlayPos, innerShadowPos);
  EXPECT_LT(innerShadowPos, insideStrokePos);
  VerifySvgRoundTrips(stackRes->svg);

  PsdBuilder mulBody;
  mulBody.u32(1);
  writeEffectHeader(&mulBody, "SoFi", "SoFi", 4);
  mulBody.keyOrClass("enab");
  mulBody.raw("bool");
  mulBody.u8(1);
  mulBody.keyOrClass("Opct");
  mulBody.unitFloat("#Prc", 50.0);
  mulBody.keyOrClass("Md  ");
  mulBody.raw("enum");
  mulBody.keyOrClass("BlnM");
  mulBody.keyOrClass("Mltp");
  mulBody.keyOrClass("Clr ");
  mulBody.raw("Objc");
  mulBody.colorDescriptor(0.0, 0.0, 255.0);
  PsdBuilder mulInfo;
  mulInfo.rawBytes(buildLfxBlock(mulBody));
  mulInfo.rawBytes(MakeVectorMaskRectBlock(0.0, 0.0, 1.0, 1.0));
  mulInfo.rawBytes(MakeSolidColorBlock(255, 0, 0));
  const auto mulPsd = BuildPsdWithLayers(
      32, 32, 3, 8, 3, {LayerSpec{.name = "MulOverlay", .additionalInfo = mulInfo.data()}});
  auto mulRes = ImportPsdToSvg(mulPsd);
  ASSERT_TRUE(mulRes.has_value()) << mulRes.error();
  EXPECT_THAT(mulRes->svg,
              HasSubstr("operator=\"arithmetic\" k1=\"0.5\" k2=\"0\" k3=\"0.5\" k4=\"0\""));
  VerifySvgRoundTrips(mulRes->svg);

  PsdBuilder manyBody;
  manyBody.u32(1);
  manyBody.keyOrClass("dropShadowMulti");
  manyBody.raw("VlLs");
  manyBody.u32(8);
  for (int i = 0; i < 8; ++i) {
    manyBody.raw("Objc");
    manyBody.unicodeString("");
    manyBody.keyOrClass("DrSh");
    manyBody.u32(4);
    manyBody.keyOrClass("enab");
    manyBody.raw("bool");
    manyBody.u8(1);
    manyBody.keyOrClass("Dstn");
    manyBody.unitFloat("#Pxl", 4.0);
    manyBody.keyOrClass("Ckmt");
    manyBody.unitFloat("#Prc", 10.0);
    manyBody.keyOrClass("blur");
    manyBody.unitFloat("#Pxl", 4.0);
  }
  PsdBuilder manyInfo;
  manyInfo.rawBytes(buildLfxBlock(manyBody));
  manyInfo.rawBytes(MakeVectorMaskRectBlock(0.0, 0.0, 1.0, 1.0));
  manyInfo.rawBytes(MakeSolidColorBlock(255, 0, 0));
  const auto manyPsd = BuildPsdWithLayers(
      32, 32, 3, 8, 3, {LayerSpec{.name = "ManyFx", .additionalInfo = manyInfo.data()}});
  PsdImportOptions generousOpts;
  generousOpts.limits.maxFilterPrimitives = 256;
  auto manyRes = ImportPsdToSvg(manyPsd, generousOpts);
  ASSERT_TRUE(manyRes.has_value()) << manyRes.error();
  EXPECT_THAT(manyRes->warnings,
              Contains(Field(&PsdImportWarning::code, Eq("filter_primitive_limit_reached"))));
  size_t primCount = 0;
  for (const std::string_view tag :
       {"<feOffset ", "<feMorphology ", "<feGaussianBlur ", "<feFlood ", "<feComposite ",
        "<feBlend ", "<feMerge ", "<feColorMatrix ", "<feImage "}) {
    size_t pos = 0;
    while ((pos = manyRes->svg.find(tag, pos)) != std::string::npos) {
      ++primCount;
      pos += tag.size();
    }
  }
  EXPECT_LE(primCount, 32u);
  VerifySvgRoundTrips(manyRes->svg);
}

TEST(PsdImportTest, FiltersTextInDocumentSpaceExtendsStrokeGradientAndAppliesInnerChoke) {
  auto writeEffectHeader = [](PsdBuilder* b, std::string_view key, std::string_view classId,
                              uint32_t itemCount) {
    b->keyOrClass(key);
    b->raw("Objc");
    b->unicodeString("");
    b->keyOrClass(classId);
    b->u32(itemCount);
  };
  auto buildLfxBlock = [](const PsdBuilder& body) {
    PsdBuilder lfx;
    lfx.u32(0);
    lfx.u32(16);
    lfx.unicodeString("");
    lfx.keyOrClass("Lefx");
    lfx.rawBytes(body.data());
    PsdBuilder info;
    info.evenBlock("8BIM", "lfx2", lfx.data());
    return info.data();
  };

  // 1. Transformed text with Color Overlay wraps <text> in document-space <g filter=...>.
  PsdBuilder textBody;
  textBody.u32(1);
  writeEffectHeader(&textBody, "SoFi", "SoFi", 2);
  textBody.keyOrClass("enab");
  textBody.raw("bool");
  textBody.u8(1);
  textBody.keyOrClass("Clr ");
  textBody.raw("Objc");
  textBody.colorDescriptor(255.0, 0.0, 0.0);

  PsdBuilder textTd;
  textTd.u32(16);
  textTd.unicodeString("");
  textTd.keyOrClass("TxLr");
  textTd.u32(1);
  textTd.keyOrClass("Txt ");
  textTd.raw("TEXT");
  textTd.unicodeString("Hi");
  PsdBuilder tysh;
  tysh.u16(1);
  tysh.f64(1.0);
  tysh.f64(0.0);
  tysh.f64(0.0);
  tysh.f64(1.0);
  tysh.f64(10.0);
  tysh.f64(40.0);
  tysh.u16(50);
  tysh.rawBytes(textTd.data());
  PsdBuilder textInfo;
  textInfo.rawBytes(buildLfxBlock(textBody));
  textInfo.evenBlock("8BIM", "TySh", tysh.data());
  const auto textPsd = BuildPsdWithLayers(
      100, 100, 3, 8, 3, {LayerSpec{.name = "StyledText", .additionalInfo = textInfo.data()}});
  auto textRes = ImportPsdToSvg(textPsd);
  ASSERT_TRUE(textRes.has_value()) << textRes.error();
  EXPECT_THAT(textRes->svg, HasSubstr("<g filter=\"url(#filter-1)\"><text"));
  VerifySvgRoundTrips(textRes->svg);

  // 2. Layer-aligned outside gradient stroke expands paint rect beyond [40, 40, 20, 20].
  PsdBuilder strokeBody;
  strokeBody.u32(3);
  writeEffectHeader(&strokeBody, "FrFX", "FrFX", 6);
  strokeBody.keyOrClass("enab");
  strokeBody.raw("bool");
  strokeBody.u8(1);
  strokeBody.keyOrClass("Sz  ");
  strokeBody.unitFloat("#Pxl", 6.0);
  strokeBody.keyOrClass("Styl");
  strokeBody.raw("enum");
  strokeBody.keyOrClass("FStl");
  strokeBody.keyOrClass("OutF");
  strokeBody.keyOrClass("PntT");
  strokeBody.raw("enum");
  strokeBody.keyOrClass("FrFl");
  strokeBody.keyOrClass("GrFl");
  strokeBody.keyOrClass("Algn");
  strokeBody.raw("bool");
  strokeBody.u8(1);
  strokeBody.keyOrClass("Grad");
  strokeBody.raw("Objc");
  strokeBody.unicodeString("");
  strokeBody.keyOrClass("Grdn");
  strokeBody.u32(1);
  strokeBody.keyOrClass("Clrs");
  strokeBody.raw("VlLs");
  strokeBody.u32(2);
  for (int i = 0; i < 2; ++i) {
    strokeBody.raw("Objc");
    strokeBody.unicodeString("");
    strokeBody.keyOrClass("Clrt");
    strokeBody.u32(2);
    strokeBody.keyOrClass("Lctn");
    strokeBody.raw("long");
    strokeBody.i32(i == 0 ? 0 : 4096);
    strokeBody.keyOrClass("Clr ");
    strokeBody.raw("Objc");
    strokeBody.colorDescriptor(i == 0 ? 255.0 : 0.0, 0.0, i == 0 ? 0.0 : 255.0);
  }

  // 3. Inner Shadow and edge-based Inner Glow honor Ckmt (choke).
  writeEffectHeader(&strokeBody, "IrSh", "IrSh", 4);
  strokeBody.keyOrClass("enab");
  strokeBody.raw("bool");
  strokeBody.u8(1);
  strokeBody.keyOrClass("Dstn");
  strokeBody.unitFloat("#Pxl", 0.0);
  strokeBody.keyOrClass("blur");
  strokeBody.unitFloat("#Pxl", 8.0);
  strokeBody.keyOrClass("Ckmt");
  strokeBody.unitFloat("#Prc", 50.0);

  writeEffectHeader(&strokeBody, "IrGl", "IrGl", 4);
  strokeBody.keyOrClass("enab");
  strokeBody.raw("bool");
  strokeBody.u8(1);
  strokeBody.keyOrClass("blur");
  strokeBody.unitFloat("#Pxl", 6.0);
  strokeBody.keyOrClass("Ckmt");
  strokeBody.unitFloat("#Prc", 100.0);
  strokeBody.keyOrClass("glwS");
  strokeBody.raw("enum");
  strokeBody.keyOrClass("IGSr");
  strokeBody.keyOrClass("SrcE");

  PsdBuilder shapeInfo;
  shapeInfo.rawBytes(buildLfxBlock(strokeBody));
  shapeInfo.rawBytes(MakeVectorMaskRectBlock(0.4, 0.4, 0.6, 0.6));
  shapeInfo.rawBytes(MakeSolidColorBlock(20, 40, 60));
  const auto shapePsd = BuildPsdWithLayers(
      100, 100, 3, 8, 3,
      {LayerSpec{.name = "GradStrokeChoke", .additionalInfo = shapeInfo.data()}});
  auto shapeRes = ImportPsdToSvg(shapePsd);
  ASSERT_TRUE(shapeRes.has_value()) << shapeRes.error();
  EXPECT_THAT(shapeRes->svg, HasSubstr("x=\"34\" y=\"34\" width=\"32\" height=\"32\""));
  EXPECT_THAT(shapeRes->svg, HasSubstr("operator=\"dilate\" radius=\"2\""));
  EXPECT_THAT(shapeRes->svg, HasSubstr("operator=\"dilate\" radius=\"3\""));
  VerifySvgRoundTrips(shapeRes->svg);
}

TEST(PsdImportTest, MovesTextCompositingOutsideEffectsAndFiltersMaskedGroupsAfterMasking) {
  auto writeEffectHeader = [](PsdBuilder* b, std::string_view key, std::string_view classId,
                              uint32_t itemCount) {
    b->keyOrClass(key);
    b->raw("Objc");
    b->unicodeString("");
    b->keyOrClass(classId);
    b->u32(itemCount);
  };
  auto buildLfxBlock = [](const PsdBuilder& body) {
    PsdBuilder lfx;
    lfx.u32(0);
    lfx.u32(16);
    lfx.unicodeString("");
    lfx.keyOrClass("Lefx");
    lfx.rawBytes(body.data());
    PsdBuilder info;
    info.evenBlock("8BIM", "lfx2", lfx.data());
    return info.data();
  };

  // 1. Half-opaque multiply text with outside Stroke keeps opacity/blend on the outer <g>.
  PsdBuilder textBody;
  textBody.u32(1);
  writeEffectHeader(&textBody, "FrFX", "FrFX", 3);
  textBody.keyOrClass("enab");
  textBody.raw("bool");
  textBody.u8(1);
  textBody.keyOrClass("Sz  ");
  textBody.unitFloat("#Pxl", 3.0);
  textBody.keyOrClass("Styl");
  textBody.raw("enum");
  textBody.keyOrClass("FStl");
  textBody.keyOrClass("OutF");
  PsdBuilder textTd;
  textTd.u32(16);
  textTd.unicodeString("");
  textTd.keyOrClass("TxLr");
  textTd.u32(1);
  textTd.keyOrClass("Txt ");
  textTd.raw("TEXT");
  textTd.unicodeString("Fx");
  PsdBuilder tysh;
  tysh.u16(1);
  tysh.f64(1.0);
  tysh.f64(0.0);
  tysh.f64(0.0);
  tysh.f64(1.0);
  tysh.f64(10.0);
  tysh.f64(40.0);
  tysh.u16(50);
  tysh.rawBytes(textTd.data());
  PsdBuilder textInfo;
  textInfo.rawBytes(buildLfxBlock(textBody));
  textInfo.evenBlock("8BIM", "TySh", tysh.data());
  LayerSpec styledText{
      .name = "BlendFxText",
      .blendMode = "mul ",
      .opacity = 128,
      .additionalInfo = textInfo.data(),
  };

  // 2. Masked groups (clip-path and Boolean) wrap the mask in a separate outer filtered <g>.
  PsdBuilder dropBody;
  dropBody.u32(1);
  writeEffectHeader(&dropBody, "DrSh", "DrSh", 2);
  dropBody.keyOrClass("enab");
  dropBody.raw("bool");
  dropBody.u8(1);
  dropBody.keyOrClass("Dstn");
  dropBody.unitFloat("#Pxl", 6.0);
  const auto dropLfx = buildLfxBlock(dropBody);
  const auto divStart = MakeSectionDividerBlock(1);
  const auto divEnd = MakeSectionDividerBlock(3);

  LayerSpec clipGroupEnd{.name = "</Layer group>", .additionalInfo = divEnd};
  LayerSpec clipGroupChild{.name = "Child1", .additionalInfo = MakeSolidColorBlock(255, 0, 0)};
  LayerSpec clipGroupStart{.name = "ClipFxGroup"};
  clipGroupStart.additionalInfo.insert(clipGroupStart.additionalInfo.end(), divStart.begin(),
                                       divStart.end());
  clipGroupStart.additionalInfo.insert(clipGroupStart.additionalInfo.end(), dropLfx.begin(),
                                       dropLfx.end());
  const auto rectVmsk = MakeVectorMaskRectBlock(0.1, 0.1, 0.5, 0.5);
  clipGroupStart.additionalInfo.insert(clipGroupStart.additionalInfo.end(), rectVmsk.begin(),
                                       rectVmsk.end());

  auto writeRectSubpath = [](PsdBuilder* b, uint16_t op, double l, double t, double r, double bt) {
    auto writeFixed = [](PsdBuilder* out, double v) {
      out->i32(static_cast<int32_t>(std::llround(v * 16777216.0)));
    };
    b->u16(0);
    b->u16(4);
    b->u16(op);
    for (int i = 0; i < 20; ++i) {
      b->u8(0);
    }
    const std::array<std::pair<double, double>, 4> pts = {{{l, t}, {r, t}, {r, bt}, {l, bt}}};
    for (const auto& [x, y] : pts) {
      b->u16(2);
      for (int k = 0; k < 3; ++k) {
        writeFixed(b, y);
        writeFixed(b, x);
      }
    }
  };
  PsdBuilder boolVmsk;
  boolVmsk.u32(3);
  boolVmsk.u32(0);
  writeRectSubpath(&boolVmsk, 1, 0.1, 0.1, 0.6, 0.6);
  writeRectSubpath(&boolVmsk, 1, 0.3, 0.3, 0.8, 0.8);
  PsdBuilder boolInfo;
  boolInfo.evenBlock("8BIM", "vmsk", boolVmsk.data());

  LayerSpec boolGroupEnd{.name = "</Layer group>", .additionalInfo = divEnd};
  LayerSpec boolGroupChild{.name = "Child2", .additionalInfo = MakeSolidColorBlock(0, 0, 255)};
  LayerSpec boolGroupStart{.name = "BoolFxGroup"};
  boolGroupStart.additionalInfo.insert(boolGroupStart.additionalInfo.end(), divStart.begin(),
                                       divStart.end());
  boolGroupStart.additionalInfo.insert(boolGroupStart.additionalInfo.end(), dropLfx.begin(),
                                       dropLfx.end());
  boolGroupStart.additionalInfo.insert(boolGroupStart.additionalInfo.end(), boolInfo.data().begin(),
                                       boolInfo.data().end());

  const auto psd = BuildPsdWithLayers(100, 100, 3, 8, 3,
                                      {styledText, clipGroupEnd, clipGroupChild, clipGroupStart,
                                       boolGroupEnd, boolGroupChild, boolGroupStart});
  auto res = ImportPsdToSvg(psd);
  ASSERT_TRUE(res.has_value()) << res.error();
  EXPECT_THAT(res->svg, HasSubstr("<g opacity=\"0.502\" style=\"mix-blend-mode: multiply\" "
                                  "filter=\"url(#filter-1)\"><text"));
  EXPECT_THAT(res->svg,
              HasSubstr("id=\"ClipFxGroup\" data-name=\"ClipFxGroup\" style=\"isolation: isolate\" "
                        "filter=\"url(#filter-2)\">\n    <g clip-path=\"url(#vmask-"));
  EXPECT_THAT(res->svg,
              HasSubstr("id=\"BoolFxGroup\" data-name=\"BoolFxGroup\" style=\"isolation: isolate\" "
                        "filter=\"url(#filter-4)\">\n    <g mask=\"url(#bool-"));
  VerifySvgRoundTrips(res->svg);
}

TEST(PsdImportTest, WrapsMaskedShapesInFilterPadsNativeStrokeRegionAndSamplesDocSpaceGradients) {
  auto writeEffectHeader = [](PsdBuilder* b, std::string_view key, std::string_view classId,
                              uint32_t itemCount) {
    b->keyOrClass(key);
    b->raw("Objc");
    b->unicodeString("");
    b->keyOrClass(classId);
    b->u32(itemCount);
  };
  auto buildLfxBlock = [](const PsdBuilder& body) {
    PsdBuilder lfx;
    lfx.u32(0);
    lfx.u32(16);
    lfx.unicodeString("");
    lfx.keyOrClass("Lefx");
    lfx.rawBytes(body.data());
    PsdBuilder info;
    info.evenBlock("8BIM", "lfx2", lfx.data());
    return info.data();
  };

  // 1. Shape with user mask and DropShadow wraps the masked shape inside <g filter=...>.
  PsdBuilder dropBody;
  dropBody.u32(1);
  writeEffectHeader(&dropBody, "DrSh", "DrSh", 2);
  dropBody.keyOrClass("enab");
  dropBody.raw("bool");
  dropBody.u8(1);
  dropBody.keyOrClass("Dstn");
  dropBody.unitFloat("#Pxl", 6.0);
  PsdBuilder maskedShapeInfo;
  maskedShapeInfo.rawBytes(buildLfxBlock(dropBody));
  maskedShapeInfo.rawBytes(MakeVectorMaskRectBlock(0.1, 0.1, 0.5, 0.5));
  maskedShapeInfo.rawBytes(MakeSolidColorBlock(255, 0, 0));
  PsdBuilder uMaskData;
  uMaskData.i32(0);
  uMaskData.i32(0);
  uMaskData.i32(50);
  uMaskData.i32(50);
  uMaskData.u8(0);
  uMaskData.u8(0);
  uMaskData.u16(0);
  LayerSpec maskedShape{
      .name = "MaskedFxShape",
      .maskData = uMaskData.data(),
      .channels = {{-2, MakeRawChannel(std::vector<uint8_t>(50 * 50, 255))}},
      .additionalInfo = maskedShapeInfo.data(),
  };

  // 2. Non-square 200x100 shape with 10px centered native stroke and Color Overlay only pads the
  //    filter region by 5px beyond the geometry bounds (x=45, y=45, width=210, height=110).
  PsdBuilder overlayBody;
  overlayBody.u32(1);
  writeEffectHeader(&overlayBody, "SoFi", "SoFi", 2);
  overlayBody.keyOrClass("enab");
  overlayBody.raw("bool");
  overlayBody.u8(1);
  overlayBody.keyOrClass("Clr ");
  overlayBody.raw("Objc");
  overlayBody.colorDescriptor(0.0, 0.0, 255.0);
  PsdBuilder vstk;
  vstk.u32(16);
  vstk.unicodeString("");
  vstk.keyOrClass("strokeStyle");
  vstk.u32(3);
  vstk.keyOrClass("strokeEnabled");
  vstk.raw("bool");
  vstk.u8(1);
  vstk.keyOrClass("fillEnabled");
  vstk.raw("bool");
  vstk.u8(1);
  vstk.keyOrClass("strokeStyleLineWidth");
  vstk.unitFloat("#Pxl", 10.0);
  PsdBuilder strokedInfo;
  strokedInfo.rawBytes(buildLfxBlock(overlayBody));
  strokedInfo.rawBytes(
      MakeVectorMaskRectBlock(50.0 / 300.0, 50.0 / 200.0, 250.0 / 300.0, 150.0 / 200.0));
  strokedInfo.rawBytes(MakeSolidColorBlock(255, 0, 0));
  strokedInfo.evenBlock("8BIM", "vstk", vstk.data());
  LayerSpec strokedOverlay{.name = "StrokedOverlay", .additionalInfo = strokedInfo.data()};

  // 3. Radial Gradient Overlay on a 200x100 layer samples symmetrically in document pixels.
  PsdBuilder radBody;
  radBody.u32(1);
  writeEffectHeader(&radBody, "GrFl", "GrFl", 4);
  radBody.keyOrClass("enab");
  radBody.raw("bool");
  radBody.u8(1);
  radBody.keyOrClass("Algn");
  radBody.raw("bool");
  radBody.u8(1);
  radBody.keyOrClass("Type");
  radBody.raw("enum");
  radBody.keyOrClass("GrdT");
  radBody.keyOrClass("Rdl ");
  radBody.keyOrClass("Grad");
  radBody.raw("Objc");
  radBody.unicodeString("");
  radBody.keyOrClass("Grdn");
  radBody.u32(1);
  radBody.keyOrClass("Clrs");
  radBody.raw("VlLs");
  radBody.u32(2);
  for (int i = 0; i < 2; ++i) {
    radBody.raw("Objc");
    radBody.unicodeString("");
    radBody.keyOrClass("Clrt");
    radBody.u32(2);
    radBody.keyOrClass("Lctn");
    radBody.raw("long");
    radBody.i32(i == 0 ? 0 : 4096);
    radBody.keyOrClass("Clr ");
    radBody.raw("Objc");
    radBody.colorDescriptor(i == 0 ? 255.0 : 0.0, 0.0, i == 0 ? 0.0 : 255.0);
  }
  PsdBuilder radInfo;
  radInfo.rawBytes(buildLfxBlock(radBody));
  radInfo.rawBytes(MakeVectorMaskRectBlock(0.0, 0.0, 200.0 / 300.0, 100.0 / 200.0));
  radInfo.rawBytes(MakeSolidColorBlock(255, 255, 255));
  LayerSpec radialLayer{.name = "RadialNonSquare", .additionalInfo = radInfo.data()};

  const auto psd =
      BuildPsdWithLayers(300, 200, 3, 8, 3, {maskedShape, strokedOverlay, radialLayer});
  auto res = ImportPsdToSvg(psd);
  ASSERT_TRUE(res.has_value()) << res.error();
  EXPECT_THAT(res->svg, HasSubstr("id=\"MaskedFxShape\" data-name=\"MaskedFxShape\" "
                                  "filter=\"url(#filter-1)\">\n    <path mask=\"url(#umask-"));
  EXPECT_THAT(res->svg, HasSubstr("filterUnits=\"userSpaceOnUse\" x=\"45\" y=\"45\" "
                                  "width=\"210\" height=\"110\""));
  const size_t feImagePos = res->svg.find("<feImage ");
  ASSERT_NE(feImagePos, std::string::npos);
  const auto scanlines =
      ExtractAndVerifyPngScanline(std::string_view(res->svg).substr(feImagePos), 64, 64);
  ASSERT_EQ(scanlines.size(), 64u * (1u + 64u * 4u));
  // 200x100 sampled into 64x64: +25px X (~+8 cols) and +25px Y (~+16 rows) share equal radius.
  const auto pixelAt = [&](size_t x, size_t y) -> std::array<uint8_t, 3> {
    const size_t idx = y * (1u + 64u * 4u) + 1u + x * 4u;
    return {scanlines[idx], scanlines[idx + 1], scanlines[idx + 2]};
  };
  const auto horiz = pixelAt(40, 32);
  const auto vert = pixelAt(32, 48);
  EXPECT_NEAR(horiz[0], vert[0], 16);
  EXPECT_NEAR(horiz[2], vert[2], 16);
  VerifySvgRoundTrips(res->svg);
}

TEST(PsdImportTest, EmitsClippingBaseLayerEffectsOutsideSharedAlphaMask) {
  PsdBuilder dropBody;
  dropBody.u32(1);
  dropBody.keyOrClass("DrSh");
  dropBody.raw("Objc");
  dropBody.unicodeString("");
  dropBody.keyOrClass("DrSh");
  dropBody.u32(2);
  dropBody.keyOrClass("enab");
  dropBody.raw("bool");
  dropBody.u8(1);
  dropBody.keyOrClass("Dstn");
  dropBody.unitFloat("#Pxl", 8.0);
  PsdBuilder lfx;
  lfx.u32(0);
  lfx.u32(16);
  lfx.unicodeString("");
  lfx.keyOrClass("Lefx");
  lfx.rawBytes(dropBody.data());
  PsdBuilder baseInfo;
  baseInfo.evenBlock("8BIM", "lfx2", lfx.data());
  baseInfo.evenBlock("8BIM", "iOpa", std::array<uint8_t, 1>{0});

  LayerSpec rasterBase{
      .name = "FxClipBase",
      .top = 0,
      .left = 0,
      .bottom = 1,
      .right = 1,
      .channels =
          {
              {0, MakeRawChannel(std::array<uint8_t, 1>{255})},
              {1, MakeRawChannel(std::array<uint8_t, 1>{0})},
              {2, MakeRawChannel(std::array<uint8_t, 1>{0})},
              {-1, MakeRawChannel(std::array<uint8_t, 1>{128})},
          },
      .additionalInfo = baseInfo.data(),
  };
  LayerSpec clipped{
      .name = "Clipped",
      .clipping = 1,
      .additionalInfo = MakeSolidColorBlock(0, 0, 255),
  };

  const auto psd = BuildPsdWithLayers(32, 32, 3, 8, 3, {rasterBase, clipped});
  auto res = ImportPsdToSvg(psd);
  ASSERT_TRUE(res.has_value()) << res.error();
  EXPECT_THAT(res->svg, HasSubstr("<g filter=\"url(#filter-2)\">\n    <g mask=\"url(#mask-1)\">\n  "
                                  "    <image id=\"FxClipBase\""));
  EXPECT_THAT(res->svg, HasSubstr("values=\"1 0 0 0 0 0 1 0 0 0 0 0 1 0 0 0 0 0 0 0\""));
  VerifySvgRoundTrips(res->svg);
}

TEST(PsdImportTest, UsesCanvasBoundsForInvertedMaskEffectsAndWarnsOnUnsupportedEffectGradients) {
  auto writeFixed = [](PsdBuilder* out, double v) {
    out->i32(static_cast<int32_t>(std::llround(v * 16777216.0)));
  };
  auto makeGradObj = [](std::string_view typeId) {
    PsdBuilder grad;
    grad.keyOrClass("Type");
    grad.raw("enum");
    grad.keyOrClass("GrdT");
    grad.keyOrClass(typeId);
    grad.keyOrClass("Grad");
    grad.raw("Objc");
    grad.unicodeString("");
    grad.keyOrClass("Grdn");
    grad.u32(1);
    grad.keyOrClass("Clrs");
    grad.raw("VlLs");
    grad.u32(2);
    for (int i = 0; i < 2; ++i) {
      grad.raw("Objc");
      grad.unicodeString("");
      grad.keyOrClass("Clrt");
      grad.u32(2);
      grad.keyOrClass("Lctn");
      grad.raw("long");
      grad.i32(i == 0 ? 0 : 4096);
      grad.keyOrClass("Clr ");
      grad.raw("Objc");
      grad.colorDescriptor(i == 0 ? 255.0 : 0.0, 0.0, i == 0 ? 0.0 : 255.0);
    }
    return grad.data();
  };

  // Inverted vector mask (flag bit 0x01) with Color Overlay only must use full canvas bounds.
  PsdBuilder invVmsk;
  invVmsk.u32(3);
  invVmsk.u32(1);
  invVmsk.u16(0);
  invVmsk.u16(4);
  invVmsk.u16(1);
  for (int i = 0; i < 20; ++i) {
    invVmsk.u8(0);
  }
  const std::array<std::pair<double, double>, 4> pts = {
      {{0.3, 0.3}, {0.6, 0.3}, {0.6, 0.6}, {0.3, 0.6}}};
  for (const auto& [x, y] : pts) {
    invVmsk.u16(2);
    for (int k = 0; k < 3; ++k) {
      writeFixed(&invVmsk, y);
      writeFixed(&invVmsk, x);
    }
  }

  PsdBuilder sofiBody;
  sofiBody.u32(1);
  sofiBody.keyOrClass("SoFi");
  sofiBody.raw("Objc");
  sofiBody.unicodeString("");
  sofiBody.keyOrClass("SoFi");
  sofiBody.u32(2);
  sofiBody.keyOrClass("enab");
  sofiBody.raw("bool");
  sofiBody.u8(1);
  sofiBody.keyOrClass("Clr ");
  sofiBody.raw("Objc");
  sofiBody.colorDescriptor(0.0, 255.0, 0.0);

  PsdBuilder sofiLfx;
  sofiLfx.u32(0);
  sofiLfx.u32(16);
  sofiLfx.unicodeString("");
  sofiLfx.keyOrClass("Lefx");
  sofiLfx.rawBytes(sofiBody.data());

  PsdBuilder invInfo;
  invInfo.evenBlock("8BIM", "vmsk", invVmsk.data());
  invInfo.evenBlock("8BIM", "lfx2", sofiLfx.data());
  invInfo.rawBytes(MakeSolidColorBlock(255, 0, 0));

  PsdBuilder gradBody;
  gradBody.u32(2);
  gradBody.keyOrClass("GrFl");
  gradBody.raw("Objc");
  gradBody.unicodeString("");
  gradBody.keyOrClass("GrFl");
  gradBody.u32(3);
  gradBody.keyOrClass("enab");
  gradBody.raw("bool");
  gradBody.u8(1);
  gradBody.rawBytes(makeGradObj("Angl"));

  gradBody.keyOrClass("FrFX");
  gradBody.raw("Objc");
  gradBody.unicodeString("");
  gradBody.keyOrClass("FrFX");
  gradBody.u32(4);
  gradBody.keyOrClass("enab");
  gradBody.raw("bool");
  gradBody.u8(1);
  gradBody.keyOrClass("PntT");
  gradBody.raw("enum");
  gradBody.keyOrClass("FrFl");
  gradBody.keyOrClass("GrFl");
  gradBody.rawBytes(makeGradObj("Dmnd"));

  PsdBuilder gradLfx;
  gradLfx.u32(0);
  gradLfx.u32(16);
  gradLfx.unicodeString("");
  gradLfx.keyOrClass("Lefx");
  gradLfx.rawBytes(gradBody.data());

  PsdBuilder gradInfo;
  gradInfo.evenBlock("8BIM", "lfx2", gradLfx.data());
  gradInfo.rawBytes(MakeSolidColorBlock(0, 0, 255));

  const auto psd = BuildPsdWithLayers(
      100, 100, 3, 8, 3,
      {LayerSpec{.name = "InvertedMaskFx", .additionalInfo = invInfo.data()},
       LayerSpec{.name = "UnsupportedGradFx", .additionalInfo = gradInfo.data()}});
  auto res = ImportPsdToSvg(psd);
  ASSERT_TRUE(res.has_value()) << res.error();
  EXPECT_THAT(
      res->svg,
      HasSubstr("filterUnits=\"userSpaceOnUse\" x=\"0\" y=\"0\" width=\"100\" height=\"100\""));
  size_t gradWarnCount = 0;
  for (const auto& w : res->warnings) {
    if (w.code == "approximated_gradient_type") {
      ++gradWarnCount;
    }
  }
  EXPECT_EQ(gradWarnCount, 2u);
  VerifySvgRoundTrips(res->svg);
}

TEST(PsdImportTest, PreservesIntrinsicAlphaWhenCompositingInnerEffects) {
  PsdBuilder body;
  body.u32(3);
  body.keyOrClass("DrSh");
  body.raw("Objc");
  body.unicodeString("");
  body.keyOrClass("DrSh");
  body.u32(2);
  body.keyOrClass("enab");
  body.raw("bool");
  body.u8(1);
  body.keyOrClass("Dstn");
  body.unitFloat("#Pxl", 4.0);

  body.keyOrClass("IrSh");
  body.raw("Objc");
  body.unicodeString("");
  body.keyOrClass("IrSh");
  body.u32(4);
  body.keyOrClass("enab");
  body.raw("bool");
  body.u8(1);
  body.keyOrClass("Opct");
  body.unitFloat("#Prc", 100.0);
  body.keyOrClass("Dstn");
  body.unitFloat("#Pxl", 0.0);
  body.keyOrClass("blur");
  body.unitFloat("#Pxl", 0.0);

  body.keyOrClass("IrGl");
  body.raw("Objc");
  body.unicodeString("");
  body.keyOrClass("IrGl");
  body.u32(3);
  body.keyOrClass("enab");
  body.raw("bool");
  body.u8(1);
  body.keyOrClass("Md  ");
  body.raw("enum");
  body.keyOrClass("BlnM");
  body.keyOrClass("Mltp");
  body.keyOrClass("blur");
  body.unitFloat("#Pxl", 0.0);

  PsdBuilder lfx;
  lfx.u32(0);
  lfx.u32(16);
  lfx.unicodeString("");
  lfx.keyOrClass("Lefx");
  lfx.rawBytes(body.data());

  PsdBuilder info;
  info.evenBlock("8BIM", "lfx2", lfx.data());
  info.rawBytes(MakeVectorMaskRectBlock(0.1, 0.1, 0.9, 0.9));
  info.rawBytes(MakeSolidColorBlock(255, 0, 0));

  const auto psd = BuildPsdWithLayers(
      64, 64, 3, 8, 3, {LayerSpec{.name = "TranslucentInnerFx", .additionalInfo = info.data()}});
  auto res = ImportPsdToSvg(psd);
  ASSERT_TRUE(res.has_value()) << res.error();
  // Inner glow (multiply) blends and composites atop currentTop before feMerge.
  const size_t irglPos = res->svg.find("result=\"fx_irgl_");
  const size_t inbldPos = res->svg.find("mode=\"multiply\" result=\"fx_inbld_");
  const size_t irshPos = res->svg.find("result=\"fx_irsh_");
  const size_t mergePos = res->svg.find("<feMerge result=\"fx_base_");
  ASSERT_NE(irglPos, std::string::npos);
  ASSERT_NE(inbldPos, std::string::npos);
  ASSERT_NE(irshPos, std::string::npos);
  ASSERT_NE(mergePos, std::string::npos);
  EXPECT_LT(irglPos, inbldPos);
  EXPECT_LT(inbldPos, irshPos);
  EXPECT_LT(irshPos, mergePos);
  EXPECT_THAT(res->svg, HasSubstr("in=\"fx_inbld_"));
  EXPECT_THAT(res->svg, HasSubstr("in2=\"SourceGraphic\" operator=\"atop\" result=\"fx_comp_"));
  EXPECT_THAT(res->svg, HasSubstr("in=\"fx_irsh_"));
  EXPECT_THAT(res->svg, HasSubstr("operator=\"atop\" result=\"fx_comp_"));
  VerifySvgRoundTrips(res->svg);
}

TEST(PsdImportTest, ExtendsGradientOverlayPaintRectOverNativeStroke) {
  PsdBuilder body;
  body.u32(1);
  body.keyOrClass("GrFl");
  body.raw("Objc");
  body.unicodeString("");
  body.keyOrClass("GrFl");
  body.u32(4);
  body.keyOrClass("enab");
  body.raw("bool");
  body.u8(1);
  body.keyOrClass("Algn");
  body.raw("bool");
  body.u8(1);
  body.keyOrClass("Type");
  body.raw("enum");
  body.keyOrClass("GrdT");
  body.keyOrClass("Lnr ");
  body.keyOrClass("Grad");
  body.raw("Objc");
  body.unicodeString("");
  body.keyOrClass("Grdn");
  body.u32(1);
  body.keyOrClass("Clrs");
  body.raw("VlLs");
  body.u32(2);
  for (int i = 0; i < 2; ++i) {
    body.raw("Objc");
    body.unicodeString("");
    body.keyOrClass("Clrt");
    body.u32(2);
    body.keyOrClass("Lctn");
    body.raw("long");
    body.i32(i == 0 ? 0 : 4096);
    body.keyOrClass("Clr ");
    body.raw("Objc");
    body.colorDescriptor(i == 0 ? 255.0 : 0.0, 0.0, i == 0 ? 0.0 : 255.0);
  }
  PsdBuilder lfx;
  lfx.u32(0);
  lfx.u32(16);
  lfx.unicodeString("");
  lfx.keyOrClass("Lefx");
  lfx.rawBytes(body.data());

  PsdBuilder vstk;
  vstk.u32(16);
  vstk.unicodeString("");
  vstk.keyOrClass("strokeStyle");
  vstk.u32(3);
  vstk.keyOrClass("strokeEnabled");
  vstk.raw("bool");
  vstk.u8(1);
  vstk.keyOrClass("fillEnabled");
  vstk.raw("bool");
  vstk.u8(1);
  vstk.keyOrClass("strokeStyleLineWidth");
  vstk.unitFloat("#Pxl", 10.0);

  PsdBuilder info;
  info.evenBlock("8BIM", "lfx2", lfx.data());
  info.rawBytes(MakeVectorMaskRectBlock(0.25, 0.25, 0.75, 0.75));
  info.rawBytes(MakeSolidColorBlock(0, 255, 0));
  info.evenBlock("8BIM", "vstk", vstk.data());

  const auto psd = BuildPsdWithLayers(
      200, 200, 3, 8, 3, {LayerSpec{.name = "StrokedGradOverlay", .additionalInfo = info.data()}});
  auto res = ImportPsdToSvg(psd);
  ASSERT_TRUE(res.has_value()) << res.error();
  // Geometry [50,50,150,150] expanded by 5px half-stroke pad => x=45, y=45, width=110, height=110.
  EXPECT_THAT(res->svg, HasSubstr("x=\"45\" y=\"45\" width=\"110\" height=\"110\" "
                                  "preserveAspectRatio=\"none\" result=\"fx_gimg_"));
  VerifySvgRoundTrips(res->svg);
}

}  // namespace
}  // namespace donner::editor::psd_import
