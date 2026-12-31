#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <zlib.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "donner/base/xml/XMLParser.h"
#include "donner/editor/ai_import/AiColor.h"
#include "donner/editor/ai_import/AiTextAndLayers.h"
#include "donner/editor/ai_import/AiToSvgConverter.h"
#include "donner/editor/ai_import/PdfDocument.h"
#include "donner/editor/ai_import/PdfStreamFilters.h"

namespace donner::editor::ai_import {
namespace {

using ::testing::ElementsAre;
using ::testing::ElementsAreArray;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;

std::vector<uint8_t> ToBytes(std::string_view s) {
  return std::vector<uint8_t>(s.begin(), s.end());
}

std::vector<uint8_t> ZlibCompress(std::span<const uint8_t> input) {
  uLongf bound = compressBound(static_cast<uLong>(input.size()));
  std::vector<uint8_t> out(bound);
  const int rc = compress2(out.data(), &bound, input.data(), static_cast<uLong>(input.size()),
                           Z_DEFAULT_COMPRESSION);
  EXPECT_EQ(rc, Z_OK);
  out.resize(bound);
  return out;
}

std::string Ascii85Encode(std::span<const uint8_t> input) {
  std::string out;
  std::size_t i = 0u;
  while (i < input.size()) {
    const std::size_t chunk = std::min<std::size_t>(4u, input.size() - i);
    uint32_t word = 0u;
    for (std::size_t j = 0u; j < 4u; ++j) {
      word = (word << 8u) | (j < chunk ? input[i + j] : 0u);
    }
    if (chunk == 4u && word == 0u) {
      out.push_back('z');
    } else {
      char encoded[5]{};
      for (int k = 4; k >= 0; --k) {
        encoded[k] = static_cast<char>('!' + (word % 85u));
        word /= 85u;
      }
      out.append(encoded, chunk + 1u);
    }
    i += chunk;
  }
  out.append("~>");
  return out;
}

std::vector<uint8_t> LzwCompress9Bit(std::span<const uint8_t> input, bool earlyChange) {
  std::vector<uint8_t> out;
  uint32_t bitBuf = 0u;
  int bitCount = 0;
  auto writeBits = [&](int code, int width) {
    bitBuf = (bitBuf << static_cast<unsigned>(width)) | static_cast<uint32_t>(code);
    bitCount += width;
    while (bitCount >= 8) {
      bitCount -= 8;
      out.push_back(static_cast<uint8_t>((bitBuf >> static_cast<unsigned>(bitCount)) & 0xFFu));
    }
  };
  writeBits(256, 9);
  int nextCode = 258;
  int width = 9;
  bool first = true;
  for (uint8_t b : input) {
    writeBits(b, width);
    if (!first) {
      ++nextCode;
      const int threshold = (1 << width) - (earlyChange ? 1 : 0);
      if (nextCode >= threshold && width < 12) {
        ++width;
      }
    }
    first = false;
  }
  writeBits(257, width);
  if (bitCount > 0) {
    out.push_back(static_cast<uint8_t>((bitBuf << static_cast<unsigned>(8 - bitCount)) & 0xFFu));
  }
  return out;
}

std::vector<uint8_t> LzwZeroBomb(int steps) {
  std::vector<uint8_t> out;
  uint32_t bitBuf = 0u;
  int bitCount = 0;
  auto writeBits = [&](int code, int width) {
    bitBuf = (bitBuf << static_cast<unsigned>(width)) | static_cast<uint32_t>(code);
    bitCount += width;
    while (bitCount >= 8) {
      bitCount -= 8;
      out.push_back(static_cast<uint8_t>((bitBuf >> static_cast<unsigned>(bitCount)) & 0xFFu));
    }
  };
  writeBits(256, 9);
  writeBits(0, 9);
  int nextCode = 258;
  int width = 9;
  for (int i = 0; i < steps && nextCode < 4095; ++i) {
    writeBits(nextCode, width);
    ++nextCode;
    if (nextCode >= (1 << width) - 1 && width < 12) {
      ++width;
    }
  }
  writeBits(257, width);
  if (bitCount > 0) {
    out.push_back(static_cast<uint8_t>((bitBuf << static_cast<unsigned>(8 - bitCount)) & 0xFFu));
  }
  return out;
}

std::string BuildClassicPdf(const std::vector<std::string>& objects,
                            std::string_view extraTrailer = "") {
  std::string pdf = "%PDF-1.6\n";
  std::vector<std::size_t> offsets;
  offsets.push_back(0u);
  for (std::size_t i = 0u; i < objects.size(); ++i) {
    offsets.push_back(pdf.size());
    pdf += std::to_string(i + 1u) + " 0 obj\n" + objects[i] + "\nendobj\n";
  }
  const std::size_t xrefOffset = pdf.size();
  pdf += "xref\n0 " + std::to_string(objects.size() + 1u) + "\n";
  pdf += "0000000000 65535 f \n";
  for (std::size_t i = 1u; i < offsets.size(); ++i) {
    std::ostringstream line;
    line.width(10);
    line.fill('0');
    line << offsets[i] << " 00000 n \n";
    pdf += line.str();
  }
  pdf += "trailer\n<< /Size " + std::to_string(objects.size() + 1u) + " /Root 1 0 R";
  if (!extraTrailer.empty()) {
    pdf += " ";
    pdf += extraTrailer;
  }
  pdf += " >>\nstartxref\n" + std::to_string(xrefOffset) + "\n%%EOF\n";
  return pdf;
}

std::string MakeStreamObj(std::string_view dictExtra, std::string_view payload) {
  std::string obj = "<< /Length " + std::to_string(payload.size());
  if (!dictExtra.empty()) {
    obj += " ";
    obj += dictExtra;
  }
  obj += " >>\nstream\n";
  obj.append(payload.data(), payload.size());
  obj += "\nendstream";
  return obj;
}

void AppendBigEndian(std::string* out, std::uint64_t val, std::size_t width) {
  for (std::size_t i = width; i > 0u; --i) {
    out->push_back(static_cast<char>((val >> ((i - 1u) * 8u)) & 0xFFu));
  }
}

std::string BuildXrefStreamAndObjStmPdf(std::string_view contentStream) {
  const std::string obj1 = "<< /Type /Catalog /Pages 2 0 R >>";
  const std::string obj2 = "<< /Type /Pages /Count 1 /Kids [3 0 R] >>";
  const std::string objStmHeader = "1 0 2 " + std::to_string(obj1.size() + 1u) + "\n";
  const std::string objStmBody = objStmHeader + obj1 + "\n" + obj2;

  std::string pdf = "%PDF-1.7\n";
  const std::size_t off3 = pdf.size();
  pdf +=
      "3 0 obj\n<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 100] /Contents 4 0 R >>\nendobj\n";
  const std::size_t off4 = pdf.size();
  pdf += "4 0 obj\n" + MakeStreamObj("", contentStream) + "\nendobj\n";
  const std::size_t off5 = pdf.size();
  pdf += "5 0 obj\n" +
         MakeStreamObj("/Type /ObjStm /N 2 /First " + std::to_string(objStmHeader.size()),
                       objStmBody) +
         "\nendobj\n";

  const std::size_t off6 = pdf.size();
  std::string xrefData;
  AppendBigEndian(&xrefData, 0, 1);
  AppendBigEndian(&xrefData, 0, 4);
  AppendBigEndian(&xrefData, 65535, 2);
  AppendBigEndian(&xrefData, 2, 1);
  AppendBigEndian(&xrefData, 5, 4);
  AppendBigEndian(&xrefData, 0, 2);
  AppendBigEndian(&xrefData, 2, 1);
  AppendBigEndian(&xrefData, 5, 4);
  AppendBigEndian(&xrefData, 1, 2);
  AppendBigEndian(&xrefData, 1, 1);
  AppendBigEndian(&xrefData, off3, 4);
  AppendBigEndian(&xrefData, 0, 2);
  AppendBigEndian(&xrefData, 1, 1);
  AppendBigEndian(&xrefData, off4, 4);
  AppendBigEndian(&xrefData, 0, 2);
  AppendBigEndian(&xrefData, 1, 1);
  AppendBigEndian(&xrefData, off5, 4);
  AppendBigEndian(&xrefData, 0, 2);
  AppendBigEndian(&xrefData, 1, 1);
  AppendBigEndian(&xrefData, off6, 4);
  AppendBigEndian(&xrefData, 0, 2);

  pdf += "6 0 obj\n" + MakeStreamObj("/Type /XRef /Size 7 /Root 1 0 R /W [1 4 2]", xrefData) +
         "\nendobj\nstartxref\n" + std::to_string(off6) + "\n%%EOF\n";
  return pdf;
}

std::string BuildHybridXrefPdf(std::string_view contentStream) {
  // Classic table marks compressed object 2 as free (f, 65535); /XRefStm overrides it with type 2.
  const std::string obj2 = "<< /Type /Pages /Count 1 /Kids [3 0 R] >>";
  const std::string objStmHeader = "2 0\n";
  const std::string objStmBody = objStmHeader + obj2;

  std::string pdf = "%PDF-1.6\n";
  const std::size_t off1 = pdf.size();
  pdf += "1 0 obj\n<< /Type /Catalog /Pages 2 0 R >>\nendobj\n";
  const std::size_t off3 = pdf.size();
  pdf +=
      "3 0 obj\n<< /Type /Page /Parent 2 0 R /MediaBox [0 0 120 60] /Contents 4 0 R >>\nendobj\n";
  const std::size_t off4 = pdf.size();
  pdf += "4 0 obj\n" + MakeStreamObj("", contentStream) + "\nendobj\n";
  const std::size_t off5 = pdf.size();
  pdf += "5 0 obj\n" +
         MakeStreamObj("/Type /ObjStm /N 1 /First " + std::to_string(objStmHeader.size()),
                       objStmBody) +
         "\nendobj\n";

  const std::size_t off6 = pdf.size();
  std::string xrefData;
  AppendBigEndian(&xrefData, 2, 1);
  AppendBigEndian(&xrefData, 5, 4);
  AppendBigEndian(&xrefData, 0, 2);
  pdf += "6 0 obj\n" + MakeStreamObj("/Type /XRef /Size 7 /Index [2 1] /W [1 4 2]", xrefData) +
         "\nendobj\n";

  const std::size_t xrefOffset = pdf.size();
  auto fmtOff = [](std::size_t off) {
    std::ostringstream line;
    line.width(10);
    line.fill('0');
    line << off << " 00000 n \n";
    return line.str();
  };
  pdf += "xref\n0 7\n0000000000 65535 f \n";
  pdf += fmtOff(off1);
  pdf += "0000000000 65535 f \n";
  pdf += fmtOff(off3);
  pdf += fmtOff(off4);
  pdf += fmtOff(off5);
  pdf += fmtOff(off6);
  pdf += "trailer\n<< /Size 7 /Root 1 0 R /XRefStm " + std::to_string(off6) + " >>\nstartxref\n" +
         std::to_string(xrefOffset) + "\n%%EOF\n";
  return pdf;
}

TEST(AiImportTest, RejectsEmptyNonPdfLegacyPsAndEncryptedInputs) {
  auto emptyRes = ConvertAiToSvg({});
  ASSERT_FALSE(emptyRes.has_value());
  EXPECT_EQ(emptyRes.error().code, AiImportErrorCode::EmptyInput);

  const auto psBytes = ToBytes("%!PS-Adobe-3.0\n%%Creator: Adobe Illustrator(R) 8.0\n%PDF-1.4\n");
  auto psRes = ConvertAiToSvg(psBytes);
  ASSERT_FALSE(psRes.has_value());
  EXPECT_EQ(psRes.error().code, AiImportErrorCode::LegacyPostScriptUnsupported);
  EXPECT_THAT(psRes.error().message, HasSubstr("PDF compatibility"));

  const auto junk = ToBytes("not a pdf or postscript file");
  auto junkRes = ConvertAiToSvg(junk);
  ASSERT_FALSE(junkRes.has_value());
  EXPECT_EQ(junkRes.error().code, AiImportErrorCode::NotPdfCompatible);

  const std::string encPdf = BuildClassicPdf(
      {
          "<< /Type /Catalog /Pages 2 0 R >>",
          "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
          "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] >>",
          "<< /Filter /Standard /V 2 /R 3 >>",
      },
      "/Encrypt 4 0 R");
  const auto encBytes = ToBytes(encPdf);
  auto encRes = ConvertAiToSvg(encBytes);
  ASSERT_FALSE(encRes.has_value());
  EXPECT_EQ(encRes.error().code, AiImportErrorCode::EncryptedPdfUnsupported);
}

TEST(AiImportTest, DoesNotEchoUntrustedFilterOrKeywordBytesInErrors) {
  const std::vector<StreamFilterSpec> badFilter = {StreamFilterSpec{.name = "\x1b[31mSECRET"}};
  std::size_t budget = 0u;
  auto filterRes = DecodeStreamFilterChain(ToBytes("x"), badFilter, AiImportLimits{}, &budget);
  ASSERT_FALSE(filterRes.has_value());
  EXPECT_EQ(filterRes.error().code, AiImportErrorCode::UnsupportedFilter);
  EXPECT_THAT(filterRes.error().message, Not(HasSubstr("SECRET")));

  std::size_t pos = 0u;
  auto kwRes = ParsePdfValueAt(ToBytes("BAD_SECRET_KEYWORD"), &pos, AiImportLimits{});
  ASSERT_FALSE(kwRes.has_value());
  EXPECT_THAT(kwRes.error().message, Not(HasSubstr("BAD_SECRET_KEYWORD")));
}

TEST(AiImportTest, DecodesStreamFiltersChainsAndPredictors) {
  const auto hex = DecodeAsciiHex(ToBytes("48 65 6c 6c 6f 2>"), 64u);
  ASSERT_TRUE(hex.has_value()) << hex.error();
  EXPECT_EQ(std::string(hex->begin(), hex->end()), "Hello ");

  const auto a85 = DecodeAscii85(ToBytes("87cURD]j7BEbo80~>"), 64u);
  ASSERT_TRUE(a85.has_value()) << a85.error();
  EXPECT_EQ(std::string(a85->begin(), a85->end()), "Hello world!");

  const auto a85Zero = DecodeAscii85(ToBytes("z~>"), 64u);
  ASSERT_TRUE(a85Zero.has_value()) << a85Zero.error();
  EXPECT_THAT(*a85Zero, ElementsAre(0, 0, 0, 0));

  const auto sample = ToBytes("ABCDABCDABCDABCD");
  const auto lzwEarly = DecodeLzw(LzwCompress9Bit(sample, true), 64u, 1);
  ASSERT_TRUE(lzwEarly.has_value()) << lzwEarly.error();
  EXPECT_THAT(*lzwEarly, ElementsAreArray(sample));

  const auto lzwLate = DecodeLzw(LzwCompress9Bit(sample, false), 64u, 0);
  ASSERT_TRUE(lzwLate.has_value()) << lzwLate.error();
  EXPECT_THAT(*lzwLate, ElementsAreArray(sample));

  const auto compressed = ZlibCompress(sample);
  const auto flated = DecodeFlate(compressed, 64u, 100u);
  ASSERT_TRUE(flated.has_value()) << flated.error();
  EXPECT_THAT(*flated, ElementsAreArray(sample));

  const std::string chainedStr = Ascii85Encode(compressed);
  std::size_t budget = 0u;
  const StreamFilterSpec chain[2] = {
      StreamFilterSpec{.name = "ASCII85Decode"},
      StreamFilterSpec{.name = "FlateDecode"},
  };
  const auto chained =
      DecodeStreamFilterChain(ToBytes(chainedStr), chain, AiImportLimits{}, &budget);
  ASSERT_TRUE(chained.has_value()) << chained.error();
  EXPECT_THAT(*chained, ElementsAreArray(sample));
  EXPECT_EQ(budget, compressed.size() + sample.size());

  const std::vector<uint8_t> subRows = {1, 10, 5, 5, 2, 1, 2, 3, 3, 1, 1, 1, 4, 2, 2, 2};
  PredictorParams pngParams{.predictor = 15, .colors = 1, .bitsPerComponent = 8, .columns = 3};
  const auto pngOut = ApplyPdfPredictor(subRows, pngParams, 64u);
  ASSERT_TRUE(pngOut.has_value()) << pngOut.error();
  EXPECT_THAT(*pngOut, ElementsAre(10, 15, 20, 11, 17, 23, 6, 12, 18, 8, 14, 20));

  PredictorParams tiff16{.predictor = 2, .colors = 1, .bitsPerComponent = 16, .columns = 2};
  const auto tiff16Out =
      ApplyPdfPredictor(std::vector<uint8_t>{0x01, 0x00, 0x00, 0x05}, tiff16, 64u);
  ASSERT_TRUE(tiff16Out.has_value()) << tiff16Out.error();
  EXPECT_THAT(*tiff16Out, ElementsAre(0x01, 0x00, 0x01, 0x05));
}

TEST(AiImportTest, EnforcesDecompressionAndExpansionLimits) {
  std::vector<uint8_t> zeros(256u * 1024u, 0u);
  const auto compressed = ZlibCompress(zeros);
  const auto flateBomb = DecodeFlate(compressed, 1024u * 1024u, 10u);
  ASSERT_FALSE(flateBomb.has_value());
  EXPECT_EQ(flateBomb.error().code, AiImportErrorCode::LimitExceeded);

  const auto lzwBomb = DecodeLzw(LzwZeroBomb(800), 1024u * 1024u, 1, 10u);
  ASSERT_FALSE(lzwBomb.has_value());
  EXPECT_EQ(lzwBomb.error().code, AiImportErrorCode::LimitExceeded);

  AiImportLimits smallChain;
  smallChain.maxExpansionRatio = 10u;
  std::size_t budget = 0u;
  const auto stage1 = ZlibCompress(zeros);
  const auto stage2 = ZlibCompress(stage1);
  const StreamFilterSpec twoFlates[2] = {
      StreamFilterSpec{.name = "FlateDecode"},
      StreamFilterSpec{.name = "FlateDecode"},
  };
  const auto chainBomb = DecodeStreamFilterChain(stage2, twoFlates, smallChain, &budget);
  ASSERT_FALSE(chainBomb.has_value());
  EXPECT_EQ(chainBomb.error().code, AiImportErrorCode::LimitExceeded);

  AiImportLimits inputLimit;
  inputLimit.maxInputBytes = 16u;
  auto res = ConvertAiToSvg(ToBytes("%PDF-1.6\n12345678901234567890"), inputLimit);
  ASSERT_FALSE(res.has_value());
  EXPECT_EQ(res.error().code, AiImportErrorCode::InputTooLarge);
}

TEST(AiImportTest, ConvertsVectorPathsStylesDistinctColorsAndCropBoxIntersection) {
  const std::string content =
      "q\n"
      "1 0 0 rg 0 0 1 RG 2 w 1 J 2 j 8 M [4 2] 1 d\n"
      "10 20 50 30 re B*\n"
      "Q\n"
      "q\n"
      "0.2 0.4 0.6 0.1 k\n"
      "10 10 m 30 10 l 40 20 50 20 v 60 10 70 10 y 70 30 60 40 50 40 c h f\n"
      "Q\n"
      "q\n"
      "0.5 G 3 w\n"
      "0 0 m 20 0 l S\n"
      "Q\n";
  // Intersect MediaBox [0 0 200 150] with CropBox [10 20 110 100] -> 100x80.
  const std::string pdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 150] /CropBox [10 20 110 100] /Contents 4 0 "
      "R >>",
      MakeStreamObj("", content),
  });
  const auto bytes = ToBytes(pdf);
  auto res = ConvertAiToSvg(bytes);
  ASSERT_TRUE(res.has_value()) << res.error();
  EXPECT_DOUBLE_EQ(res->width, 100.0);
  EXPECT_DOUBLE_EQ(res->height, 80.0);
  EXPECT_THAT(res->svg, HasSubstr("viewBox=\"0 0 100 80\""));
  EXPECT_THAT(res->svg, HasSubstr("fill=\"#ff0000\""));
  // CMYK (0.2, 0.4, 0.6, 0.1) -> RGB (0.72, 0.54, 0.36) -> #b88a5c.
  EXPECT_THAT(res->svg, HasSubstr("fill=\"#b88a5c\""));
  EXPECT_THAT(res->svg, HasSubstr("stroke=\"#0000ff\""));
  EXPECT_THAT(res->svg, HasSubstr("fill-rule=\"evenodd\""));
  EXPECT_THAT(res->svg, HasSubstr("stroke-linecap=\"round\""));
  EXPECT_THAT(res->svg, HasSubstr("stroke-linejoin=\"bevel\""));
  EXPECT_THAT(res->svg, HasSubstr("stroke-miterlimit=\"8\""));
  EXPECT_THAT(res->svg, HasSubstr("stroke-dasharray=\"4 2\""));
  EXPECT_THAT(res->svg, HasSubstr("stroke-dashoffset=\"1\""));
  EXPECT_THAT(res->svg, HasSubstr("stroke=\"#808080\""));
  EXPECT_THAT(res->svg, Not(HasSubstr("transform=\"matrix(")));
  auto parsed = xml::XMLParser::Parse(res->svg);
  ASSERT_FALSE(parsed.hasError()) << parsed.error().reason;
}

TEST(AiImportTest, SupportsXrefStreamsObjectStreamsAndHybridXrefStm) {
  const std::string content = "0.2 0.4 0.6 rg 10 20 30 40 re f\n";
  const auto bytes = ToBytes(BuildXrefStreamAndObjStmPdf(content));
  auto res = ConvertAiToSvg(bytes);
  ASSERT_TRUE(res.has_value()) << res.error();
  EXPECT_DOUBLE_EQ(res->width, 200.0);
  EXPECT_DOUBLE_EQ(res->height, 100.0);
  EXPECT_THAT(res->svg, HasSubstr("fill=\"#336699\""));

  const auto hybridBytes = ToBytes(BuildHybridXrefPdf("0.1 0.8 0.2 rg 0 0 10 10 re f\n"));
  auto hybridRes = ConvertAiToSvg(hybridBytes);
  ASSERT_TRUE(hybridRes.has_value()) << hybridRes.error();
  EXPECT_DOUBLE_EQ(hybridRes->width, 120.0);
  EXPECT_DOUBLE_EQ(hybridRes->height, 60.0);
  EXPECT_THAT(hybridRes->svg, HasSubstr("fill=\"#1acc33\""));
}

TEST(AiImportTest, SupportsAllColorSpacesAndFunctionTypes) {
  const std::string content =
      "/SpotA cs 1 scn 0 0 10 10 re f\n"
      "/SpotB cs 0.5 scn 10 0 10 10 re f\n"
      "/CG cs 0.25 sc 20 0 10 10 re f\n"
      "/CR cs 0.5 0.5 0.5 sc 30 0 10 10 re f\n"
      "/ICC cs 0 0 1 sc 40 0 10 10 re f\n"
      "/Idx cs 1 sc 50 0 10 10 re f\n"
      "/DevN cs 0.5 1 scn 60 0 10 10 re f\n"
      "/SpotC cs 0.25 scn 70 0 10 10 re f\n"
      "/SpotC cs 0.75 scn 80 0 10 10 re f\n";
  const auto compressed = ZlibCompress(ToBytes(content));
  const std::string compressedStr(compressed.begin(), compressed.end());

  const std::string type0Samples("\xff\x00\x00\x80\x80\x00\x00\xff\x00", 9u);
  const std::string pdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] "
      "/Resources << /ColorSpace << /SpotA 5 0 R /SpotB 6 0 R /CG 8 0 R /CR 9 0 R "
      "/ICC 10 0 R /Idx 11 0 R /DevN 12 0 R /SpotC 16 0 R >> >> /Contents 4 0 R >>",
      MakeStreamObj("/Filter /FlateDecode", compressedStr),
      "[/Separation /BrandRed /DeviceCMYK << /FunctionType 2 /Domain [0 1] "
      "/C0 [0 0 0 0] /C1 [0 1 1 0] /N 1 >>]",
      "[/Separation /BrandTint /DeviceCMYK 7 0 R]",
      MakeStreamObj("/FunctionType 4 /Domain [0 1] /Range [0 1 0 1 0 1 0 1]", "{ dup 0 exch 0 }"),
      "[/CalGray << /WhitePoint [1 1 1] /Gamma 2 >>]",
      "[/CalRGB << /WhitePoint [1 1 1] /Gamma [2 2 2] >>]",
      "[/ICCBased << /N 3 >>]",
      "[/Indexed /DeviceRGB 1 <000000ff8800>]",
      "[/DeviceN [/C1 /C2] /DeviceRGB 15 0 R]",
      "<< /FunctionType 3 /Domain [0 1] /Bounds [0.5] /Encode [0 1 0 1] "
      "/Functions [14 0 R << /FunctionType 2 /Domain [0 1] /C0 [0 1 0] /C1 [0 0 1] /N 1 >>] >>",
      MakeStreamObj("/FunctionType 0 /Domain [0 1] /Range [0 1 0 1 0 1] /Size [3] "
                    "/BitsPerSample 8",
                    type0Samples),
      MakeStreamObj("/FunctionType 4 /Domain [0 1 0 1] /Range [0 1 0 1 0 1]", "{ 0 }"),
      "[/Separation /Ramp /DeviceRGB 13 0 R]",
  });
  const auto bytes = ToBytes(pdf);
  auto res = ConvertAiToSvg(bytes);
  ASSERT_TRUE(res.has_value()) << res.error();
  EXPECT_THAT(res->svg, HasSubstr("fill=\"#ff0000\""));
  EXPECT_THAT(res->svg, HasSubstr("fill=\"#80ff80\""));
  EXPECT_THAT(res->svg, HasSubstr("fill=\"#474747\""));
  EXPECT_THAT(res->svg, HasSubstr("fill=\"#898989\""));
  EXPECT_THAT(res->svg, HasSubstr("fill=\"#0000ff\""));
  EXPECT_THAT(res->svg, HasSubstr("fill=\"#ff8800\""));
  EXPECT_THAT(res->svg, HasSubstr("fill=\"#80ff00\""));
  EXPECT_THAT(res->svg, HasSubstr("fill=\"#808000\""));
  EXPECT_THAT(res->svg, HasSubstr("fill=\"#008080\""));
}

TEST(AiImportTest, RejectsUnsafeType4OperandsWithoutUB) {
  const std::string pdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 10 10] >>",
      MakeStreamObj("/FunctionType 4 /Domain [0 1] /Range [0 1]",
                    "{ 1000000000000000000000000000000 2 roll }"),
  });
  const auto bytes = ToBytes(pdf);
  auto doc = PdfDocument::Parse(bytes);
  ASSERT_TRUE(doc.has_value()) << doc.error();
  auto fn = PdfFunction::Parse(*doc, PdfValue{.data = PdfRef{.objNum = 4u, .gen = 0u}});
  ASSERT_TRUE(fn.has_value()) << fn.error();
  const double input[1] = {0.5};
  EXPECT_THAT(fn->evaluate(input, doc->limits()), ElementsAre(0.0));

  const std::string sciPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 10 10] >>",
      MakeStreamObj("/FunctionType 4 /Domain [0 1] /Range [0 1]",
                    "{ pop 0.00000001 100000000 mul }"),
  });
  const auto sciBytes = ToBytes(sciPdf);
  auto sciDoc = PdfDocument::Parse(sciBytes);
  ASSERT_TRUE(sciDoc.has_value()) << sciDoc.error();
  auto sciFn = PdfFunction::Parse(*sciDoc, PdfValue{.data = PdfRef{.objNum = 4u, .gen = 0u}});
  ASSERT_TRUE(sciFn.has_value()) << sciFn.error();
  EXPECT_THAT(sciFn->evaluate(input, sciDoc->limits()), ElementsAre(1.0));
}

TEST(AiImportTest, PreservesTransformCompositionOrderFormCacheAndRotations) {
  const std::string content = "q 1 0 0 1 10 20 cm 2 0 0 3 0 0 cm 5 0 m 10 0 l 1 w S Q\n";
  const std::string pdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] /Contents 4 0 R >>",
      MakeStreamObj("", content),
  });
  auto res = ConvertAiToSvg(ToBytes(pdf));
  ASSERT_TRUE(res.has_value()) << res.error();
  EXPECT_THAT(res->svg, HasSubstr("transform=\"matrix(2, 0, 0, -3, 10, 80)\""));

  const std::string rotPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 50] /Rotate 90 /Contents 4 0 R >>",
      MakeStreamObj("", "0 0 m 10 20 l S\n"),
  });
  auto rotRes = ConvertAiToSvg(ToBytes(rotPdf));
  ASSERT_TRUE(rotRes.has_value()) << rotRes.error();
  EXPECT_DOUBLE_EQ(rotRes->width, 50.0);
  EXPECT_DOUBLE_EQ(rotRes->height, 100.0);
  EXPECT_THAT(rotRes->svg, HasSubstr("M0 0 L10 20"));
  EXPECT_THAT(rotRes->svg, HasSubstr("transform=\"matrix(0, 1, 1, 0, 0, 0)\""));

  const std::string multiPagePdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 2 /MediaBox [0 0 100 100] /Kids [3 0 R 4 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /Contents 5 0 R >>",
      "<< /Type /Page /Parent 2 0 R /Contents 6 0 R >>",
      MakeStreamObj("", "1 0 0 rg 0 0 5 5 re f\n"),
      MakeStreamObj("", "0 1 0 rg 0 0 5 5 re f\n"),
  });
  AiImportLimits page1Limits;
  page1Limits.pageIndex = 1u;
  auto page1Res = ConvertAiToSvg(ToBytes(multiPagePdf), page1Limits);
  ASSERT_TRUE(page1Res.has_value()) << page1Res.error();
  EXPECT_THAT(page1Res->svg, HasSubstr("fill=\"#00ff00\""));
}

TEST(AiImportTest, DetectsFormCyclesXrefCyclesAndRuntimeLimits) {
  const std::string cyclicPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] "
      "/Resources << /XObject << /Fm1 5 0 R >> >> /Contents 4 0 R >>",
      MakeStreamObj("", "/Fm1 Do\n"),
      MakeStreamObj("/Type /XObject /Subtype /Form /Resources << /XObject << /Fm1 5 0 R >> >>",
                    "/Fm1 Do\n"),
  });
  auto cyclicRes = ConvertAiToSvg(ToBytes(cyclicPdf));
  ASSERT_FALSE(cyclicRes.has_value());
  EXPECT_EQ(cyclicRes.error().code, AiImportErrorCode::MalformedPdf);

  std::string cycle = "%PDF-1.6\n";
  const std::size_t xrefPos = cycle.size();
  cycle += "xref\n0 1\n0000000000 65535 f \ntrailer\n<< /Size 1 /Prev " + std::to_string(xrefPos) +
           " >>\nstartxref\n" + std::to_string(xrefPos) + "\n%%EOF\n";
  auto xrefCycleRes = ConvertAiToSvg(ToBytes(cycle));
  ASSERT_FALSE(xrefCycleRes.has_value());
  EXPECT_EQ(xrefCycleRes.error().code, AiImportErrorCode::MalformedPdf);

  const std::string manyOpsPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] /Contents 4 0 R >>",
      MakeStreamObj("", "0 0 m 1 1 l S 0 0 m 1 1 l S 0 0 m 1 1 l S\n"),
  });
  AiImportLimits opLimits;
  opLimits.maxOperators = 4u;
  auto opRes = ConvertAiToSvg(ToBytes(manyOpsPdf), opLimits);
  ASSERT_FALSE(opRes.has_value());
  EXPECT_EQ(opRes.error().code, AiImportErrorCode::LimitExceeded);

  AiImportLimits elemLimits;
  elemLimits.maxElements = 2u;
  auto elemRes = ConvertAiToSvg(ToBytes(manyOpsPdf), elemLimits);
  ASSERT_FALSE(elemRes.has_value());
  EXPECT_EQ(elemRes.error().code, AiImportErrorCode::LimitExceeded);
}

TEST(AiImportTest, DefaultsMissingMediaBoxWithWarning) {
  const std::string pdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /Contents 4 0 R >>",
      MakeStreamObj("", "0 0 m 10 10 l S\n"),
  });
  auto res = ConvertAiToSvg(ToBytes(pdf));
  ASSERT_TRUE(res.has_value()) << res.error();
  EXPECT_DOUBLE_EQ(res->width, 612.0);
  EXPECT_DOUBLE_EQ(res->height, 792.0);
  EXPECT_THAT(res->warnings, Not(IsEmpty()));
}

TEST(AiImportTest, FixesType0InterpolationPsRoundMidPathCtmTextStateCsResetAndHairlines) {
  const std::string type0Samples("\x00\xff", 2u);
  const std::string interpPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 10 10] >>",
      MakeStreamObj("/FunctionType 0 /Domain [0 1] /Range [0 1] /Size [2] /BitsPerSample 8",
                    type0Samples),
      MakeStreamObj("/FunctionType 4 /Domain [0 1] /Range [0 1]", "{ pop -0.5 round 1 add }"),
  });
  const auto interpBytes = ToBytes(interpPdf);
  auto interpDoc = PdfDocument::Parse(interpBytes);
  ASSERT_TRUE(interpDoc.has_value()) << interpDoc.error();
  auto t0Fn = PdfFunction::Parse(*interpDoc, PdfValue{.data = PdfRef{.objNum = 4u, .gen = 0u}});
  ASSERT_TRUE(t0Fn.has_value()) << t0Fn.error();
  const double qIn[1] = {0.25};
  EXPECT_NEAR(t0Fn->evaluate(qIn, interpDoc->limits())[0], 0.25, 1e-6);

  auto roundFn = PdfFunction::Parse(*interpDoc, PdfValue{.data = PdfRef{.objNum = 5u, .gen = 0u}});
  ASSERT_TRUE(roundFn.has_value()) << roundFn.error();
  EXPECT_DOUBLE_EQ(roundFn->evaluate(qIn, interpDoc->limits())[0], 1.0);

  const std::string content =
      "q 0 0 m 10 0 l 1 0 0 1 20 0 cm 10 10 l 0 w S Q\n"
      "q 0 0 m 10 0 l 1 0 0 1 20 0 cm 5 5 10 10 v S Q\n"
      "1 0 0 rg /DeviceGray cs 0 0 10 10 re f\n"
      "BT 0 1 0 rg ET 10 0 10 10 re f\n";
  const std::string pdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] /Contents 4 0 R >>",
      MakeStreamObj("", content),
  });
  auto res = ConvertAiToSvg(ToBytes(pdf));
  ASSERT_TRUE(res.has_value()) << res.error();
  EXPECT_THAT(res->svg, HasSubstr("M0 100 L10 100 L30 90"));
  EXPECT_THAT(res->svg, HasSubstr("C10 100 25 95 30 90"));
  EXPECT_THAT(res->svg, HasSubstr("stroke-width=\"0.5\""));
  EXPECT_THAT(res->svg, HasSubstr("fill=\"#000000\""));
  EXPECT_THAT(res->svg, HasSubstr("fill=\"#00ff00\""));

  AiImportLimits segLimits;
  segLimits.maxPathSegments = 2u;
  auto segRes = ConvertAiToSvg(ToBytes(pdf), segLimits);
  ASSERT_FALSE(segRes.has_value());
  EXPECT_EQ(segRes.error().code, AiImportErrorCode::LimitExceeded);
}

TEST(AiImportTest, UsesPaintTimeCtmForStrokeConvertsCalRgbAndResolvesIndirectPredictor) {
  const std::string strokeContent =
      "q 1 w 0 0 m 10 0 l 2 0 0 2 0 0 cm S Q\n"
      "q 1 w 0 0 m 10 0 l 2 0 0 1 0 0 cm S Q\n"
      "/CR cs 1 0 0 sc 0 0 10 10 re f\n"
      "/CR cs 0 1 0 sc 10 0 10 10 re f\n";
  const std::string plainStream = "0 0 5 5 re f";
  std::vector<uint8_t> predicted;
  const std::size_t cols = 4u;
  for (std::size_t row = 0u; row < plainStream.size() / cols; ++row) {
    predicted.push_back(2u);
    for (std::size_t col = 0u; col < cols; ++col) {
      const uint8_t cur = static_cast<uint8_t>(plainStream[row * cols + col]);
      const uint8_t prev =
          row == 0u ? 0u : static_cast<uint8_t>(plainStream[(row - 1u) * cols + col]);
      predicted.push_back(static_cast<uint8_t>(cur - prev));
    }
  }
  const auto compressed = ZlibCompress(predicted);
  const std::string compressedStr(compressed.begin(), compressed.end());

  const std::string pdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] "
      "/Resources << /ColorSpace << /CR 5 0 R >> >> /Contents [4 0 R 8 0 R] >>",
      MakeStreamObj("", strokeContent),
      "[/CalRGB << /WhitePoint [0.95047 1.0 1.08883] /Gamma [2.2 2.2 2.2] "
      "/Matrix [0.35758 0.71516 0.11919 0.41246 0.21267 0.01933 0.18048 0.07217 0.95030] >>]",
      "12",
      "4",
      MakeStreamObj("/Filter /FlateDecode /DecodeParms << /Predictor 6 0 R /Columns 7 0 R "
                    "/Colors 1 /BitsPerComponent 8 >>",
                    compressedStr),
  });
  auto res = ConvertAiToSvg(ToBytes(pdf));
  ASSERT_TRUE(res.has_value()) << res.error();
  EXPECT_THAT(res->svg, HasSubstr("d=\"M0 100 L10 100\" fill=\"none\" stroke=\"#000000\" "
                                  "stroke-miterlimit=\"10\" stroke-width=\"2\""));
  EXPECT_THAT(res->svg, HasSubstr("d=\"M0 0 L5 0\" fill=\"none\" stroke=\"#000000\" "
                                  "stroke-miterlimit=\"10\" stroke-width=\"1\" "
                                  "transform=\"matrix(2, 0, 0, -1, 0, 100)\""));
  EXPECT_THAT(res->svg, HasSubstr("fill=\"#00ff00\""));
  EXPECT_THAT(res->svg, HasSubstr("fill=\"#ff0000\""));
  EXPECT_THAT(res->svg, HasSubstr("M0 100 L5 100 L5 95 L0 95 Z"));
}

TEST(AiImportTest, GuardsLengthCyclesNegType2DashBudgetNoneSeparationAndNullContents) {
  // Cyclic indirect /Length across two objects must fail cleanly instead of recursing forever.
  const std::string cyclicPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] /Contents 4 0 R >>",
      "<< /Length 5 0 R >>\nstream\n0 0 1 1 re f\nendstream",
      "<< /Length 4 0 R >>\nstream\n0 0 1 1 re f\nendstream",
  });
  auto cyclicRes = ConvertAiToSvg(ToBytes(cyclicPdf));
  ASSERT_FALSE(cyclicRes.has_value());

  // Type 2 function allows negative domain inputs for integer exponents without clamping to 0.
  const std::string type2Pdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 10 10] >>",
      "<< /FunctionType 2 /Domain [-1 1] /C0 [0] /C1 [1] /N 2 >>",
      "<< /FunctionType 2 /Domain [-1 1] /C0 [0] /C1 [1] /N 0.5 >>",
  });
  const auto type2Bytes = ToBytes(type2Pdf);
  auto type2Doc = PdfDocument::Parse(type2Bytes);
  ASSERT_TRUE(type2Doc.has_value()) << type2Doc.error();
  auto sqFn = PdfFunction::Parse(*type2Doc, PdfValue{.data = PdfRef{.objNum = 4u, .gen = 0u}});
  ASSERT_TRUE(sqFn.has_value()) << sqFn.error();
  const double negIn[1] = {-0.5};
  EXPECT_DOUBLE_EQ(sqFn->evaluate(negIn, type2Doc->limits())[0], 0.25);
  auto rootFn = PdfFunction::Parse(*type2Doc, PdfValue{.data = PdfRef{.objNum = 5u, .gen = 0u}});
  ASSERT_TRUE(rootFn.has_value()) << rootFn.error();
  EXPECT_TRUE(std::isfinite(rootFn->evaluate(negIn, type2Doc->limits())[0]));

  // /Separation /None suppresses fill and stroke regardless of alternate/tint transform.
  const std::string noneContent =
      "/NoInk cs 1 scn 0 0 10 10 re f\n"
      "/NoInk CS 1 SCN 0 0 10 10 re S\n";
  const std::string nonePdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] "
      "/Resources << /ColorSpace << /NoInk 5 0 R >> >> /Contents 4 0 R >>",
      MakeStreamObj("", noneContent),
      "[/Separation /None /DeviceRGB << /FunctionType 2 /Domain [0 1] "
      "/C0 [1 0 0] /C1 [1 0 0] /N 1 >>]",
  });
  auto noneRes = ConvertAiToSvg(ToBytes(nonePdf));
  ASSERT_TRUE(noneRes.has_value()) << noneRes.error();
  EXPECT_THAT(noneRes->svg, Not(HasSubstr("#ff0000")));
  EXPECT_THAT(noneRes->svg, Not(HasSubstr("<path")));

  // Explicit /Contents null (direct and indirect) represents an empty blank page.
  const std::string nullDirect = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 50 50] /Contents null >>",
  });
  auto nullDirectRes = ConvertAiToSvg(ToBytes(nullDirect));
  ASSERT_TRUE(nullDirectRes.has_value()) << nullDirectRes.error();
  EXPECT_THAT(nullDirectRes->svg, Not(HasSubstr("<path")));

  const std::string nullIndirect = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 50 50] /Contents 4 0 R >>",
      "null",
  });
  auto nullIndirectRes = ConvertAiToSvg(ToBytes(nullIndirect));
  ASSERT_TRUE(nullIndirectRes.has_value()) << nullIndirectRes.error();
  EXPECT_THAT(nullIndirectRes->svg, Not(HasSubstr("<path")));

  // Repeated dash array enforces maxSvgOutputBytes during emission.
  std::string dashContent = "[1 2 3 4 5 6 7 8 9 10] 0 d\n";
  for (int i = 0; i < 20; ++i) {
    dashContent += "0 0 m 10 10 l S\n";
  }
  const std::string dashPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] /Contents 4 0 R >>",
      MakeStreamObj("", dashContent),
  });
  AiImportLimits tightSvg;
  tightSvg.maxSvgOutputBytes = 400u;
  auto dashRes = ConvertAiToSvg(ToBytes(dashPdf), tightSvg);
  ASSERT_FALSE(dashRes.has_value());
  EXPECT_EQ(dashRes.error().code, AiImportErrorCode::LimitExceeded);
}

TEST(AiImportTest, ResetsDeviceCmykToBlackAcceptsNullFilterAndUsesSignedPsBitwise) {
  // /DeviceCMYK cs resets fill to [0 0 0 1] (black).
  const std::string cmykPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] /Contents 4 0 R >>",
      MakeStreamObj("/Filter null", "1 0 0 rg /DeviceCMYK cs 0 0 10 10 re f\n"),
  });
  auto cmykRes = ConvertAiToSvg(ToBytes(cmykPdf));
  ASSERT_TRUE(cmykRes.has_value()) << cmykRes.error();
  EXPECT_THAT(cmykRes->svg, HasSubstr("fill=\"#000000\""));
  EXPECT_THAT(cmykRes->svg, Not(HasSubstr("fill=\"#ffffff\"")));

  // Indirect /Filter resolving to null also decodes as unfiltered.
  const std::string nullFilterPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] /Contents 4 0 R >>",
      MakeStreamObj("/Filter 5 0 R", "0 0 10 10 re f\n"),
      "null",
  });
  auto nullFilterRes = ConvertAiToSvg(ToBytes(nullFilterPdf));
  ASSERT_TRUE(nullFilterRes.has_value()) << nullFilterRes.error();
  EXPECT_THAT(nullFilterRes->svg, HasSubstr("M0 100 L10 100 L10 90 L0 90 Z"));

  // Type 4 bitwise operators preserve signed 32-bit two's-complement semantics.
  const std::string bitPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 10 10] >>",
      MakeStreamObj("/FunctionType 4 /Domain [0 1] /Range [0 1]", "{ pop 0 not neg }"),
      MakeStreamObj("/FunctionType 4 /Domain [0 1] /Range [0 1]", "{ pop -1 1 and }"),
      MakeStreamObj("/FunctionType 4 /Domain [0 1] /Range [-1 1]", "{ pop -1 0 xor }"),
  });
  const auto bitBytes = ToBytes(bitPdf);
  auto bitDoc = PdfDocument::Parse(bitBytes);
  ASSERT_TRUE(bitDoc.has_value()) << bitDoc.error();
  const double in[1] = {0.5};
  auto notFn = PdfFunction::Parse(*bitDoc, PdfValue{.data = PdfRef{.objNum = 4u, .gen = 0u}});
  ASSERT_TRUE(notFn.has_value()) << notFn.error();
  EXPECT_DOUBLE_EQ(notFn->evaluate(in, bitDoc->limits())[0], 1.0);
  auto andFn = PdfFunction::Parse(*bitDoc, PdfValue{.data = PdfRef{.objNum = 5u, .gen = 0u}});
  ASSERT_TRUE(andFn.has_value()) << andFn.error();
  EXPECT_DOUBLE_EQ(andFn->evaluate(in, bitDoc->limits())[0], 1.0);
  auto xorFn = PdfFunction::Parse(*bitDoc, PdfValue{.data = PdfRef{.objNum = 6u, .gen = 0u}});
  ASSERT_TRUE(xorFn.has_value()) << xorFn.error();
  EXPECT_DOUBLE_EQ(xorFn->evaluate(in, bitDoc->limits())[0], -1.0);
}

TEST(AiImportTest, Supports12And24And32BitSampledFunctionsAndPreservesPointUnits) {
  const std::string s12("\x00\x0f\xff", 3u);
  const std::string s24("\x00\x00\x00\xff\xff\xff", 6u);
  const std::string s32("\x00\x00\x00\x00\xff\xff\xff\xff", 8u);
  const std::string pdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 72 72] >>",
      MakeStreamObj("/FunctionType 0 /Domain [0 1] /Range [0 1] /Size [2] /BitsPerSample 12", s12),
      MakeStreamObj("/FunctionType 0 /Domain [0 1] /Range [0 1] /Size [2] /BitsPerSample 24", s24),
      MakeStreamObj("/FunctionType 0 /Domain [0 1] /Range [0 1] /Size [2] /BitsPerSample 32", s32),
  });
  const auto bytes = ToBytes(pdf);
  auto doc = PdfDocument::Parse(bytes);
  ASSERT_TRUE(doc.has_value()) << doc.error();
  const double mid[1] = {0.5};
  for (std::uint32_t objNum = 4u; objNum <= 6u; ++objNum) {
    auto fn = PdfFunction::Parse(*doc, PdfValue{.data = PdfRef{.objNum = objNum, .gen = 0u}});
    ASSERT_TRUE(fn.has_value()) << fn.error();
    EXPECT_NEAR(fn->evaluate(mid, doc->limits())[0], 0.5, 1e-6);
  }

  auto svgRes = ConvertAiToSvg(bytes);
  ASSERT_TRUE(svgRes.has_value()) << svgRes.error();
  EXPECT_THAT(svgRes->svg, HasSubstr("width=\"72pt\""));
  EXPECT_THAT(svgRes->svg, HasSubstr("height=\"72pt\""));
  EXPECT_THAT(svgRes->svg, HasSubstr("viewBox=\"0 0 72 72\""));
}

TEST(AiImportTest, HonorsDefaultColorSpacesRejectsUnsupportedType4AndDecodesPackedTiff) {
  // /DefaultRGB CalRGB with swapped red/green columns substitutes both /DeviceRGB cs and rg.
  const std::string defPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] "
      "/Resources << /ColorSpace << /DefaultRGB 5 0 R >> >> /Contents 4 0 R >>",
      MakeStreamObj("",
                    "/DeviceRGB cs 1 0 0 sc 0 0 10 10 re f\n"
                    "1 0 0 rg 10 0 10 10 re f\n"),
      "[/CalRGB << /WhitePoint [0.95047 1.0 1.08883] /Gamma [2.2 2.2 2.2] "
      "/Matrix [0.35758 0.71516 0.11919 0.41246 0.21267 0.01933 0.18048 0.07217 0.95030] >>]",
  });
  auto defRes = ConvertAiToSvg(ToBytes(defPdf));
  ASSERT_TRUE(defRes.has_value()) << defRes.error();
  EXPECT_THAT(defRes->svg, HasSubstr("fill=\"#00ff00\""));
  EXPECT_THAT(defRes->svg, Not(HasSubstr("fill=\"#ff0000\"")));

  // Unsupported Type 4 keyword (`exp`) fails parsing instead of silently evaluating to zeros.
  const std::string badType4Pdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 10 10] >>",
      MakeStreamObj("/FunctionType 4 /Domain [0 1] /Range [0 1]", "{ 2 exp }"),
  });
  const auto badBytes = ToBytes(badType4Pdf);
  auto badDoc = PdfDocument::Parse(badBytes);
  ASSERT_TRUE(badDoc.has_value()) << badDoc.error();
  auto badFn = PdfFunction::Parse(*badDoc, PdfValue{.data = PdfRef{.objNum = 4u, .gen = 0u}});
  ASSERT_FALSE(badFn.has_value());
  EXPECT_EQ(badFn.error().code, AiImportErrorCode::MalformedPdf);

  // Packed 1-, 2-, and 4-bit TIFF Predictor 2 decoding.
  PredictorParams tiff1{.predictor = 2, .colors = 1, .bitsPerComponent = 1, .columns = 4};
  const auto out1 = ApplyPdfPredictor(std::vector<uint8_t>{0xE0}, tiff1, 64u);
  ASSERT_TRUE(out1.has_value()) << out1.error();
  EXPECT_THAT(*out1, ElementsAre(0xB0));

  PredictorParams tiff2{.predictor = 2, .colors = 1, .bitsPerComponent = 2, .columns = 4};
  const auto out2 = ApplyPdfPredictor(std::vector<uint8_t>{0x66}, tiff2, 64u);
  ASSERT_TRUE(out2.has_value()) << out2.error();
  EXPECT_THAT(*out2, ElementsAre(0x72));

  PredictorParams tiff4{.predictor = 2, .colors = 1, .bitsPerComponent = 4, .columns = 4};
  const auto out4 = ApplyPdfPredictor(std::vector<uint8_t>{0x23, 0xFB}, tiff4, 64u);
  ASSERT_TRUE(out4.has_value()) << out4.error();
  EXPECT_THAT(*out4, ElementsAre(0x25, 0x4F));
}

TEST(AiImportTest, ReplacesInheritedResourcesParsesPsSciNotationAndPropagatesFormErrors) {
  // Explicit page /Resources << >> replaces ancestor /DefaultRGB rather than merging it.
  const std::string inheritPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] "
      "/Resources << /ColorSpace << /DefaultRGB 5 0 R >> >> >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] /Resources << >> /Contents 4 0 R >>",
      MakeStreamObj("", "1 0 0 rg 0 0 10 10 re f\n"),
      "[/CalRGB << /WhitePoint [0.95047 1.0 1.08883] /Gamma [2.2 2.2 2.2] "
      "/Matrix [0.35758 0.71516 0.11919 0.41246 0.21267 0.01933 0.18048 0.07217 0.95030] >>]",
  });
  auto inheritRes = ConvertAiToSvg(ToBytes(inheritPdf));
  ASSERT_TRUE(inheritRes.has_value()) << inheritRes.error();
  EXPECT_THAT(inheritRes->svg, HasSubstr("fill=\"#ff0000\""));
  EXPECT_THAT(inheritRes->svg, Not(HasSubstr("fill=\"#00ff00\"")));

  // Type 4 scientific-notation literal `{ pop 1e-3 }` parses and evaluates cleanly.
  const std::string sciPsPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 10 10] >>",
      MakeStreamObj("/FunctionType 4 /Domain [0 1] /Range [0 1]", "{ pop 1e-3 }"),
  });
  const auto sciPsBytes = ToBytes(sciPsPdf);
  auto sciPsDoc = PdfDocument::Parse(sciPsBytes);
  ASSERT_TRUE(sciPsDoc.has_value()) << sciPsDoc.error();
  auto sciPsFn = PdfFunction::Parse(*sciPsDoc, PdfValue{.data = PdfRef{.objNum = 4u, .gen = 0u}});
  ASSERT_TRUE(sciPsFn.has_value()) << sciPsFn.error();
  const double in[1] = {0.5};
  EXPECT_NEAR(sciPsFn->evaluate(in, sciPsDoc->limits())[0], 0.001, 1e-9);

  // Oversized referenced Form XObject propagates LimitExceeded instead of silently disappearing.
  const std::string longForm(96u, ' ');
  const std::string formPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] "
      "/Resources << /XObject << /F1 5 0 R >> >> /Contents 4 0 R >>",
      MakeStreamObj("", "/F1 Do\n"),
      MakeStreamObj("/Type /XObject /Subtype /Form /BBox [0 0 10 10]", longForm),
  });
  AiImportLimits smallStream;
  smallStream.maxStreamCompressedBytes = 64u;
  auto formRes = ConvertAiToSvg(ToBytes(formPdf), smallStream);
  ASSERT_FALSE(formRes.has_value());
  EXPECT_EQ(formRes.error().code, AiImportErrorCode::LimitExceeded);
}

TEST(AiImportTest, ScalesUserUnitValidatesRefGenRejectsTruncatedLzwCapsAttrsAndKeepsPrecision) {
  // 1. /UserUnit scales physical pt dimensions while keeping viewBox in user units.
  const std::string uuPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 72 72] /UserUnit 10 /Contents 4 0 R >>",
      MakeStreamObj("", "0 0 10 10 re f\n"),
  });
  auto uuRes = ConvertAiToSvg(ToBytes(uuPdf));
  ASSERT_TRUE(uuRes.has_value()) << uuRes.error();
  EXPECT_DOUBLE_EQ(uuRes->width, 720.0);
  EXPECT_DOUBLE_EQ(uuRes->height, 720.0);
  EXPECT_THAT(uuRes->svg, HasSubstr("viewBox=\"0 0 72 72\""));
  EXPECT_THAT(uuRes->svg, HasSubstr("width=\"720pt\""));
  EXPECT_THAT(uuRes->svg, HasSubstr("height=\"720pt\""));

  // 2. Indirect reference generation must match the active xref entry generation.
  std::string genPdf = "%PDF-1.6\n";
  const std::size_t off1 = genPdf.size();
  genPdf += "1 0 obj\n<< /Type /Catalog /Pages 2 0 R >>\nendobj\n";
  const std::size_t off2 = genPdf.size();
  genPdf += "2 0 obj\n<< /Type /Pages /Count 1 /Kids [3 0 R] >>\nendobj\n";
  const std::size_t off3 = genPdf.size();
  genPdf += "3 0 obj\n<< /Type /Page /Parent 2 0 R /MediaBox [0 0 10 10] >>\nendobj\n";
  const std::size_t off4 = genPdf.size();
  genPdf += "4 1 obj\n42\nendobj\n";
  const std::size_t off5 = genPdf.size();
  genPdf += "5 1 obj\n<< /Key 1 >>\nendobj\n";
  const std::size_t off6 = genPdf.size();
  genPdf += "6 1 obj\n" + MakeStreamObj("", "0 0 1 1 re f") + "\nendobj\n";
  const std::size_t xrefPos = genPdf.size();
  auto fmtLine = [](std::size_t off, std::string_view gen) {
    std::ostringstream line;
    line.width(10);
    line.fill('0');
    line << off << " " << gen << " n \n";
    return line.str();
  };
  genPdf += "xref\n0 7\n0000000000 65535 f \n";
  genPdf += fmtLine(off1, "00000");
  genPdf += fmtLine(off2, "00000");
  genPdf += fmtLine(off3, "00000");
  genPdf += fmtLine(off4, "00001");
  genPdf += fmtLine(off5, "00001");
  genPdf += fmtLine(off6, "00001");
  genPdf +=
      "trailer\n<< /Size 7 /Root 1 0 R >>\nstartxref\n" + std::to_string(xrefPos) + "\n%%EOF\n";
  const auto genBytes = ToBytes(genPdf);
  auto genDoc = PdfDocument::Parse(genBytes);
  ASSERT_TRUE(genDoc.has_value()) << genDoc.error();
  auto staleVal = genDoc->resolve(PdfValue{.data = PdfRef{.objNum = 4u, .gen = 0u}});
  ASSERT_TRUE(staleVal.has_value()) << staleVal.error();
  EXPECT_TRUE(staleVal->isNull());
  auto liveVal = genDoc->resolve(PdfValue{.data = PdfRef{.objNum = 4u, .gen = 1u}});
  ASSERT_TRUE(liveVal.has_value()) << liveVal.error();
  ASSERT_TRUE(liveVal->asInt().has_value());
  EXPECT_EQ(*liveVal->asInt(), 42);
  auto staleDict = genDoc->resolveDict(PdfValue{.data = PdfRef{.objNum = 5u, .gen = 0u}});
  ASSERT_TRUE(staleDict.has_value()) << staleDict.error();
  EXPECT_EQ(*staleDict, nullptr);
  auto liveDict = genDoc->resolveDict(PdfValue{.data = PdfRef{.objNum = 5u, .gen = 1u}});
  ASSERT_TRUE(liveDict.has_value()) << liveDict.error();
  EXPECT_NE(*liveDict, nullptr);
  auto staleStm = genDoc->resolveStream(PdfValue{.data = PdfRef{.objNum = 6u, .gen = 0u}});
  ASSERT_TRUE(staleStm.has_value()) << staleStm.error();
  EXPECT_EQ(*staleStm, nullptr);
  auto liveStm = genDoc->resolveStream(PdfValue{.data = PdfRef{.objNum = 6u, .gen = 1u}});
  ASSERT_TRUE(liveStm.has_value()) << liveStm.error();
  EXPECT_NE(*liveStm, nullptr);

  // Compressed object in ObjStm must reject non-zero generation references.
  const auto objStmBytes = ToBytes(BuildXrefStreamAndObjStmPdf("0 0 1 1 re f\n"));
  auto objStmDoc = PdfDocument::Parse(objStmBytes);
  ASSERT_TRUE(objStmDoc.has_value()) << objStmDoc.error();
  auto badCompressedGen = objStmDoc->resolve(PdfValue{.data = PdfRef{.objNum = 1u, .gen = 1u}});
  ASSERT_TRUE(badCompressedGen.has_value()) << badCompressedGen.error();
  EXPECT_TRUE(badCompressedGen->isNull());

  // 3. Truncated LZW stream without EOD code returns DecompressionFailed.
  auto truncatedLzw = LzwCompress9Bit(ToBytes("ABCD"), true);
  truncatedLzw.resize(truncatedLzw.size() - 2u);
  auto lzwRes = DecodeLzw(truncatedLzw, 64u, 1);
  ASSERT_FALSE(lzwRes.has_value());
  EXPECT_EQ(lzwRes.error().code, AiImportErrorCode::DecompressionFailed);

  // 4. Attribute count stays bounded to XMLParser::Options::kDefaultMaximumTotalAttributes.
  std::string attrContent = "1 J 1 j [1 2] 1 d\n";
  for (int i = 0; i < 11'200; ++i) {
    attrContent += "0 0 m 1 1 l S\n";
  }
  const std::string attrPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] /Contents 4 0 R >>",
      MakeStreamObj("", attrContent),
  });
  auto attrRes = ConvertAiToSvg(ToBytes(attrPdf));
  ASSERT_FALSE(attrRes.has_value());
  EXPECT_EQ(attrRes.error().code, AiImportErrorCode::LimitExceeded);
  EXPECT_THAT(attrRes.error().message, HasSubstr("attribute"));

  // 5. Large coordinates preserve precision instead of collapsing to 6 significant digits.
  const std::string precPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] /Contents 4 0 R >>",
      MakeStreamObj("", "2 0 0 1 -2000000 0 cm 1000000 0 m 1000001 10 l S\n"),
  });
  auto precRes = ConvertAiToSvg(ToBytes(precPdf));
  ASSERT_TRUE(precRes.has_value()) << precRes.error();
  EXPECT_THAT(precRes->svg, HasSubstr("M1000000 0 L1000001 10"));
}

TEST(AiImportTest, MapsOptionalContentGroupsAndHiddenLayers) {
  const std::string content =
      "/OC /L1 BDC /Artifact BMC 0 0 10 10 re f EMC EMC\n"
      "/OC /L2 BDC 20 0 10 10 re f EMC\n";
  const std::string pdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R /OCProperties << /OCGs [5 0 R 6 0 R] "
      "/D << /OFF [6 0 R] >> >> >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] "
      "/Resources << /Properties << /L1 5 0 R /L2 6 0 R >> >> /Contents 4 0 R >>",
      MakeStreamObj("", content),
      "<< /Type /OCG /Name (Background) >>",
      "<< /Type /OCG /Name (Guide Layer) >>",
  });
  auto res = ConvertAiToSvg(ToBytes(pdf));
  ASSERT_TRUE(res.has_value()) << res.error();
  EXPECT_THAT(res->svg, HasSubstr("<g id=\"Background\">"));
  EXPECT_THAT(res->svg, HasSubstr("<g display=\"none\" id=\"Guide_Layer\">"));
  auto parsed = xml::XMLParser::Parse(res->svg);
  ASSERT_FALSE(parsed.hasError()) << parsed.error().reason;
}

TEST(AiImportTest, ConvertsAxialAndRadialShadingsAndClipPaths) {
  const std::string content =
      "q 0 0 50 50 re W n /Sh1 sh Q\n"
      "q 10 10 40 40 re W* n /Sh2 sh Q\n";
  const std::string pdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] "
      "/Resources << /Shading << /Sh1 5 0 R /Sh2 6 0 R >> >> /Contents 4 0 R >>",
      MakeStreamObj("", content),
      "<< /ShadingType 2 /ColorSpace /DeviceRGB /Coords [0 0 100 0] "
      "/Function << /FunctionType 2 /Domain [0 1] /C0 [1 0 0] /C1 [0 0 1] /N 1 >> >>",
      "<< /ShadingType 3 /ColorSpace /DeviceRGB /Coords [50 50 0 50 50 40] "
      "/Function << /FunctionType 2 /Domain [0 1] /C0 [0 1 0] /C1 [1 1 0] /N 1 >> >>",
  });
  auto res = ConvertAiToSvg(ToBytes(pdf));
  ASSERT_TRUE(res.has_value()) << res.error();
  EXPECT_THAT(res->svg, HasSubstr("<clipPath id=\"clip1\">"));
  EXPECT_THAT(res->svg, HasSubstr("clip-rule=\"evenodd\""));
  EXPECT_THAT(res->svg, HasSubstr("clip-path=\"url(#clip1)\""));
  EXPECT_THAT(res->svg, HasSubstr("<linearGradient"));
  EXPECT_THAT(res->svg, HasSubstr("<radialGradient"));
  EXPECT_THAT(res->svg, HasSubstr("gradientUnits=\"userSpaceOnUse\""));
  EXPECT_THAT(res->svg, HasSubstr("stop-color=\"#ff0000\""));
  EXPECT_THAT(res->svg, HasSubstr("stop-color=\"#0000ff\""));
  auto parsed = xml::XMLParser::Parse(res->svg);
  ASSERT_FALSE(parsed.hasError()) << parsed.error().reason;

  const std::string deepClipsPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] "
      "/Resources << /Properties << /L1 5 0 R >> >> /Contents 4 0 R >>",
      MakeStreamObj("", "/OC /L1 BDC 0 0 10 10 re W n 0 0 10 10 re W n 0 0 10 10 re W n EMC\n"),
      "<< /Type /OCG /Name (clip1) >>",
  });
  auto idCollisionRes = ConvertAiToSvg(ToBytes(deepClipsPdf));
  ASSERT_TRUE(idCollisionRes.has_value()) << idCollisionRes.error();
  EXPECT_THAT(idCollisionRes->svg, HasSubstr("<g id=\"clip1\"/>"));
  EXPECT_THAT(idCollisionRes->svg, HasSubstr("<clipPath id=\"clip2\">"));

  AiImportLimits clipDepthLimit;
  clipDepthLimit.maxNestingDepth = 3u;
  auto blockedClip = ConvertAiToSvg(ToBytes(deepClipsPdf), clipDepthLimit);
  ASSERT_FALSE(blockedClip.has_value());
  EXPECT_EQ(blockedClip.error().code, AiImportErrorCode::LimitExceeded);
}

TEST(AiImportTest, AppliesExtGStateOpacityAndBlendModes) {
  const std::string content =
      "/GS1 gs 1 0 0 rg 0 0 1 RG 0 0 20 20 re B\n"
      "/GS2 gs 20 0 20 20 re f\n";
  const std::string pdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] "
      "/Resources << /ExtGState << /GS1 5 0 R /GS2 6 0 R >> >> /Contents 4 0 R >>",
      MakeStreamObj("", content),
      "<< /Type /ExtGState /ca 0.5 /CA 0.25 /BM /Multiply /LW 3 >>",
      "<< /Type /ExtGState /ca 1 /BM /Normal >>",
  });
  auto res = ConvertAiToSvg(ToBytes(pdf));
  ASSERT_TRUE(res.has_value()) << res.error();
  EXPECT_THAT(res->svg, HasSubstr("fill-opacity=\"0.5\""));
  EXPECT_THAT(res->svg, HasSubstr("stroke-opacity=\"0.25\""));
  EXPECT_THAT(res->svg, HasSubstr("style=\"mix-blend-mode: multiply\""));
  EXPECT_THAT(res->svg, HasSubstr("stroke-width=\"3\""));
  const std::size_t secondPath = res->svg.find("<path", res->svg.find("<path") + 5u);
  ASSERT_NE(secondPath, std::string::npos);
  const std::string_view secondElem = std::string_view(res->svg).substr(secondPath);
  EXPECT_THAT(secondElem, Not(HasSubstr("mix-blend-mode")));
  EXPECT_THAT(secondElem, Not(HasSubstr("fill-opacity")));
  auto parsed = xml::XMLParser::Parse(res->svg);
  ASSERT_FALSE(parsed.hasError()) << parsed.error().reason;
}

TEST(AiImportTest, ExtractsBasicTextWithEncodingsAndToUnicodeCMap) {
  EXPECT_EQ(DecodePdfTextString(std::string("\xFE\xFF\x00H\x00\x01\x00i", 8u)), "Hi");
  EXPECT_EQ(DecodePdfTextString(std::string("\xEF\xBB\xBF\x41\xFF\xEF\xBF\xBE\x42", 9u)), "AB");
  const std::string cmap =
      "/CIDInit /ProcSet findresource begin\n"
      "1 beginbfchar\n<0001> <005A>\nendbfchar\n"
      "1 beginbfrange\n<0002> <0004> <0041>\nendbfrange\n";
  const std::string content =
      "BT /F1 16 Tf 10 20 Td (Hello <World>) Tj\n"
      "0 -20 Td [(A) -200 (B)] TJ\n"
      "/F2 12 Tf 0 -20 Td <0001000200030004> Tj ET\n";
  const std::string pdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 100] "
      "/Resources << /Font << /F1 5 0 R /F2 6 0 R >> >> /Contents 4 0 R >>",
      MakeStreamObj("", content),
      "<< /Type /Font /Subtype /Type1 /BaseFont /ABCDEF+Helvetica /Encoding /WinAnsiEncoding >>",
      "<< /Type /Font /Subtype /Type0 /BaseFont /CustomFont /ToUnicode 7 0 R >>",
      MakeStreamObj("", cmap),
  });
  auto res = ConvertAiToSvg(ToBytes(pdf));
  ASSERT_TRUE(res.has_value()) << res.error();
  EXPECT_THAT(res->svg, HasSubstr("font-family=\"Helvetica\""));
  EXPECT_THAT(res->svg, HasSubstr("Hello &lt;World&gt;"));
  EXPECT_THAT(res->svg, HasSubstr(">A</text>"));
  EXPECT_THAT(res->svg, HasSubstr(">B</text>"));
  EXPECT_THAT(res->svg, HasSubstr("transform=\"translate(21.2, 100)\""));
  EXPECT_THAT(res->svg, HasSubstr(">ZABC</text>"));
  auto parsed = xml::XMLParser::Parse(res->svg);
  ASSERT_FALSE(parsed.hasError()) << parsed.error().reason;
}

TEST(AiImportTest, EmbedsJpegAndRawPngImageXObjectsAndEnforcesLimits) {
  const std::vector<uint8_t> rgbPixels = {255, 0, 0, 0, 255, 0, 0, 0, 255, 255, 255, 0};
  const auto flateRgb = ZlibCompress(rgbPixels);
  const std::string flateRgbStr(flateRgb.begin(), flateRgb.end());
  const std::string fakeJpeg("\xFF\xD8\xFF\xE0\x00\x10JFIF", 10u);
  const std::string a85Jpeg = Ascii85Encode(ToBytes(fakeJpeg));
  const std::string cmykPixel("\x00\xFF\xFF\x00", 4u);
  const std::string content =
      "q 20 0 0 20 10 10 cm /ImPng Do Q\n"
      "q 10 0 0 10 40 10 cm /ImJpg Do Q\n"
      "q 10 0 0 10 60 10 cm /ImCmyk Do Q\n"
      "q 10 0 0 10 80 10 cm /ImBad Do Q\n";
  const std::string pdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] "
      "/Resources << /XObject << /ImPng 5 0 R /ImJpg 6 0 R /ImCmyk 7 0 R /ImBad 8 0 R >> >> "
      "/Contents 4 0 R >>",
      MakeStreamObj("", content),
      MakeStreamObj("/Type /XObject /Subtype /Image /Width 2 /Height 2 /BitsPerComponent 8 "
                    "/ColorSpace /DeviceRGB /Filter /FlateDecode",
                    flateRgbStr),
      MakeStreamObj("/Type /XObject /Subtype /Image /Width 2 /Height 2 /BitsPerComponent 8 "
                    "/ColorSpace /DeviceRGB /Filter [/ASCII85Decode /DCTDecode]",
                    a85Jpeg),
      MakeStreamObj("/Type /XObject /Subtype /Image /Width 1 /Height 1 /BitsPerComponent 8 "
                    "/ColorSpace /DeviceCMYK",
                    cmykPixel),
      MakeStreamObj("/Type /XObject /Subtype /Image /Width 1 /Height 1 /BitsPerComponent 8 "
                    "/ColorSpace /DeviceRGB /Filter /JPXDecode",
                    "raw"),
  });
  auto res = ConvertAiToSvg(ToBytes(pdf));
  ASSERT_TRUE(res.has_value()) << res.error();
  EXPECT_THAT(res->svg, HasSubstr("data:image/png;base64,iVBORw0KGgo"));
  EXPECT_THAT(res->svg, HasSubstr("data:image/jpeg;base64,/9j/4AAQ"));
  EXPECT_THAT(res->warnings, Not(IsEmpty()));
  auto parsed = xml::XMLParser::Parse(res->svg);
  ASSERT_FALSE(parsed.hasError()) << parsed.error().reason;

  AiImportLimits tinyImg;
  tinyImg.maxImageDimension = 1u;
  auto blocked = ConvertAiToSvg(ToBytes(pdf), tinyImg);
  ASSERT_FALSE(blocked.has_value());
  EXPECT_EQ(blocked.error().code, AiImportErrorCode::LimitExceeded);
}

TEST(AiImportTest,
     FixesFormClipScopeClipOrderTextAdvanceImageOpacityShadingExtendSurrogateAndDecode) {
  // 1 & 2. Form XObject balanced q/Q preserves caller clip; W S paints before clipping.
  const std::string clipFormPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] "
      "/Resources << /XObject << /Fm 5 0 R >> >> /Contents 4 0 R >>",
      MakeStreamObj("", "q 0 0 20 20 re W S /Fm Do 30 30 10 10 re f Q\n"),
      MakeStreamObj("/Type /XObject /Subtype /Form /BBox [0 0 100 100]", "q 0 0 5 5 re f Q\n"),
  });
  auto clipFormRes = ConvertAiToSvg(ToBytes(clipFormPdf));
  ASSERT_TRUE(clipFormRes.has_value()) << clipFormRes.error();
  const std::size_t strokePathPos = clipFormRes->svg.find("<path");
  const std::size_t clipGroupPos = clipFormRes->svg.find("<g clip-path=\"url(#clip1)\">");
  const std::size_t clipGroupClosePos = clipFormRes->svg.find("</g>", clipGroupPos);
  const std::size_t formRectPos = clipFormRes->svg.find("M0 100 L5 100");
  const std::size_t afterFormRectPos = clipFormRes->svg.find("M30 70 L40 70");
  ASSERT_NE(strokePathPos, std::string::npos);
  ASSERT_NE(clipGroupPos, std::string::npos);
  ASSERT_NE(clipGroupClosePos, std::string::npos);
  ASSERT_NE(formRectPos, std::string::npos);
  ASSERT_NE(afterFormRectPos, std::string::npos);
  EXPECT_LT(strokePathPos, clipGroupPos);
  EXPECT_LT(clipGroupPos, formRectPos);
  EXPECT_LT(formRectPos, afterFormRectPos);
  EXPECT_LT(afterFormRectPos, clipGroupClosePos);

  // 3. Consecutive text-showing operators advance textMatrix instead of overlapping.
  const std::string advPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 100] /Contents 4 0 R >>",
      MakeStreamObj("", "BT /F1 10 Tf 10 20 Td (Hello) Tj (World) Tj ET\n"),
  });
  auto advRes = ConvertAiToSvg(ToBytes(advPdf));
  ASSERT_TRUE(advRes.has_value()) << advRes.error();
  EXPECT_THAT(advRes->svg, HasSubstr("transform=\"translate(10, 80)\""));
  EXPECT_THAT(advRes->svg, HasSubstr("transform=\"translate(35, 80)\""));

  // 4. Image /ca maps to SVG opacity (not fill-opacity).
  const std::string grayZero("\x00", 1u);
  const std::string imgOpPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] "
      "/Resources << /ExtGState << /G1 5 0 R >> /XObject << /Im 6 0 R >> >> /Contents 4 0 R >>",
      MakeStreamObj("", "q /G1 gs 10 0 0 10 0 0 cm /Im Do Q\n"),
      "<< /Type /ExtGState /ca 0.25 >>",
      MakeStreamObj("/Type /XObject /Subtype /Image /Width 1 /Height 1 /BitsPerComponent 8 "
                    "/ColorSpace /DeviceGray /Decode [1 0]",
                    grayZero),
  });
  auto imgOpRes = ConvertAiToSvg(ToBytes(imgOpPdf));
  ASSERT_TRUE(imgOpRes.has_value()) << imgOpRes.error();
  EXPECT_THAT(imgOpRes->svg, HasSubstr("opacity=\"0.25\""));
  EXPECT_THAT(imgOpRes->svg, Not(HasSubstr("fill-opacity")));
  // 7. Gray sample 0 with /Decode [1 0] encodes white (0xFF) instead of black (0x00).
  const std::string whiteGray("\xFF", 1u);
  const std::string whiteRefPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] "
      "/Resources << /XObject << /Im 5 0 R >> >> /Contents 4 0 R >>",
      MakeStreamObj("", "q 10 0 0 10 0 0 cm /Im Do Q\n"),
      MakeStreamObj("/Type /XObject /Subtype /Image /Width 1 /Height 1 /BitsPerComponent 8 "
                    "/ColorSpace /DeviceGray",
                    whiteGray),
  });
  auto whiteRefRes = ConvertAiToSvg(ToBytes(whiteRefPdf));
  ASSERT_TRUE(whiteRefRes.has_value()) << whiteRefRes.error();
  const auto extractHref = [](std::string_view svg) {
    const std::size_t start = svg.find("data:image/png;base64,");
    if (start == std::string_view::npos) {
      return std::string();
    }
    const std::size_t end = svg.find('"', start);
    return std::string(svg.substr(start, end - start));
  };
  EXPECT_EQ(extractHref(imgOpRes->svg), extractHref(whiteRefRes->svg));

  // 5. Shading without /Extend [true true] bounds painting instead of filling the page rect.
  const std::string shPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] "
      "/Resources << /Shading << /S1 5 0 R /S2 6 0 R >> >> /Contents 4 0 R >>",
      MakeStreamObj("", "/S1 sh /S2 sh\n"),
      "<< /ShadingType 2 /ColorSpace /DeviceRGB /Coords [20 0 80 0] "
      "/Function << /FunctionType 2 /Domain [0 1] /C0 [1 0 0] /C1 [0 0 1] /N 1 >> >>",
      "<< /ShadingType 2 /ColorSpace /DeviceRGB /Coords [20 0 80 0] /Extend [true true] "
      "/Function << /FunctionType 2 /Domain [0 1] /C0 [1 0 0] /C1 [0 0 1] /N 1 >> >>",
  });
  auto shRes = ConvertAiToSvg(ToBytes(shPdf));
  ASSERT_TRUE(shRes.has_value()) << shRes.error();
  EXPECT_THAT(shRes->svg,
              HasSubstr("<path d=\"M20 0 L80 0 L80 100 L20 100 Z\" fill=\"url(#grad1)\""));
  EXPECT_THAT(shRes->svg, HasSubstr("<rect fill=\"url(#grad2)\""));

  // 6. Scalar beginbfrange destination decodes UTF-16BE surrogate pairs cleanly.
  const std::string surrCmap =
      "/CIDInit /ProcSet findresource begin\n"
      "1 beginbfrange\n<0001> <0002> <D83DDE00>\nendbfrange\n";
  const std::string surrPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] "
      "/Resources << /Font << /F1 5 0 R >> >> /Contents 4 0 R >>",
      MakeStreamObj("", "BT /F1 12 Tf 0 0 Td <00010002> Tj ET\n"),
      "<< /Type /Font /Subtype /Type0 /BaseFont /EmojiFont /ToUnicode 6 0 R >>",
      MakeStreamObj("", surrCmap),
  });
  auto surrRes = ConvertAiToSvg(ToBytes(surrPdf));
  ASSERT_TRUE(surrRes.has_value()) << surrRes.error();
  EXPECT_THAT(surrRes->svg, HasSubstr("\xF0\x9F\x98\x80\xF0\x9F\x98\x81"));
}

TEST(AiImportTest, PreservesClipAcrossEmcLayerAcrossQTextSpacesAndSkipsSMask) {
  // 1. Clip established inside a layer stays active after EMC closes the layer.
  const std::string clipAfterEmcPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] "
      "/Resources << /Properties << /L1 5 0 R >> >> /Contents 4 0 R >>",
      MakeStreamObj("", "q /OC /L1 BDC 0 0 20 20 re W n EMC 0 0 100 100 re f Q\n"),
      "<< /Type /OCG /Name (Layer1) >>",
  });
  auto clipAfterEmcRes = ConvertAiToSvg(ToBytes(clipAfterEmcPdf));
  ASSERT_TRUE(clipAfterEmcRes.has_value()) << clipAfterEmcRes.error();
  const std::size_t layerClosePos = clipAfterEmcRes->svg.find("<g id=\"Layer1\"/>");
  const std::size_t clipGroupPos = clipAfterEmcRes->svg.find("<g clip-path=\"url(#clip1)\">");
  const std::size_t outerRectPos = clipAfterEmcRes->svg.find("M0 100 L100 100");
  const std::size_t clipClosePos = clipAfterEmcRes->svg.find("</g>", clipGroupPos);
  ASSERT_NE(layerClosePos, std::string::npos);
  ASSERT_NE(clipGroupPos, std::string::npos);
  ASSERT_NE(outerRectPos, std::string::npos);
  ASSERT_NE(clipClosePos, std::string::npos);
  EXPECT_LT(layerClosePos, clipGroupPos);
  EXPECT_LT(clipGroupPos, outerRectPos);
  EXPECT_LT(outerRectPos, clipClosePos);
  auto clipAfterEmcParsed = xml::XMLParser::Parse(clipAfterEmcRes->svg);
  ASSERT_FALSE(clipAfterEmcParsed.hasError()) << clipAfterEmcParsed.error().reason;

  // 2. Optional-content layer opened inside q stays open across Q until EMC, while clip unwinds.
  const std::string layerAcrossQPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R /OCProperties << /D << /OFF [5 0 R] >> >> >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] "
      "/Resources << /Properties << /Hidden 5 0 R >> >> /Contents 4 0 R >>",
      MakeStreamObj("",
                    "q /OC /Hidden BDC 0 0 20 20 re W n 5 5 10 10 re f Q 20 0 10 10 re f EMC\n"),
      "<< /Type /OCG /Name (Hidden) >>",
  });
  auto layerAcrossQRes = ConvertAiToSvg(ToBytes(layerAcrossQPdf));
  ASSERT_TRUE(layerAcrossQRes.has_value()) << layerAcrossQRes.error();
  const std::size_t hiddenOpenPos = layerAcrossQRes->svg.find("<g display=\"none\" id=\"Hidden\">");
  const std::size_t innerClipPos =
      layerAcrossQRes->svg.find("<g clip-path=\"url(#clip1)\">", hiddenOpenPos);
  const std::size_t clippedRectPos = layerAcrossQRes->svg.find("M5 95 L15 95");
  const std::size_t innerClipClosePos = layerAcrossQRes->svg.find("</g>", innerClipPos);
  const std::size_t unclippedRectPos = layerAcrossQRes->svg.find("M20 100 L30 100");
  const std::size_t hiddenClosePos = layerAcrossQRes->svg.find("</g>", unclippedRectPos);
  ASSERT_NE(hiddenOpenPos, std::string::npos);
  ASSERT_NE(innerClipPos, std::string::npos);
  ASSERT_NE(clippedRectPos, std::string::npos);
  ASSERT_NE(innerClipClosePos, std::string::npos);
  ASSERT_NE(unclippedRectPos, std::string::npos);
  ASSERT_NE(hiddenClosePos, std::string::npos);
  EXPECT_LT(hiddenOpenPos, innerClipPos);
  EXPECT_LT(innerClipPos, clippedRectPos);
  EXPECT_LT(clippedRectPos, innerClipClosePos);
  EXPECT_LT(innerClipClosePos, unclippedRectPos);
  EXPECT_LT(unclippedRectPos, hiddenClosePos);
  auto layerAcrossQParsed = xml::XMLParser::Parse(layerAcrossQRes->svg);
  ASSERT_FALSE(layerAcrossQParsed.hasError()) << layerAcrossQParsed.error().reason;

  // 3. Imported text preserves leading and repeated spaces via xml:space="preserve".
  const std::string spacePdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] /Contents 4 0 R >>",
      MakeStreamObj("", "BT /F1 12 Tf 0 0 Td (  A  B) Tj ET\n"),
  });
  auto spaceRes = ConvertAiToSvg(ToBytes(spacePdf));
  ASSERT_TRUE(spaceRes.has_value()) << spaceRes.error();
  EXPECT_THAT(spaceRes->svg, HasSubstr("xml:space=\"preserve\""));
  EXPECT_THAT(spaceRes->svg, HasSubstr(">  A  B</text>"));
  auto spaceParsed = xml::XMLParser::Parse(spaceRes->svg);
  ASSERT_FALSE(spaceParsed.hasError()) << spaceParsed.error().reason;

  // 4. Image XObjects with /SMask are skipped with a warning; /SMask /None still imports.
  const std::string grayPixel("\x80", 1u);
  const std::string smaskPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] "
      "/Resources << /XObject << /ImMasked 5 0 R >> >> /Contents 4 0 R >>",
      MakeStreamObj("", "q 10 0 0 10 0 0 cm /ImMasked Do Q\n"),
      MakeStreamObj("/Type /XObject /Subtype /Image /Width 1 /Height 1 /BitsPerComponent 8 "
                    "/ColorSpace /DeviceGray /SMask 6 0 R",
                    grayPixel),
      MakeStreamObj("/Type /XObject /Subtype /Image /Width 1 /Height 1 /BitsPerComponent 8 "
                    "/ColorSpace /DeviceGray",
                    std::string("\x00", 1u)),
  });
  auto smaskRes = ConvertAiToSvg(ToBytes(smaskPdf));
  ASSERT_TRUE(smaskRes.has_value()) << smaskRes.error();
  EXPECT_THAT(smaskRes->svg, Not(HasSubstr("<image")));
  ASSERT_EQ(smaskRes->warnings.size(), 1u);
  EXPECT_THAT(smaskRes->warnings[0].message, HasSubstr("/SMask"));

  const std::string smaskNonePdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] "
      "/Resources << /XObject << /ImNone 5 0 R >> >> /Contents 4 0 R >>",
      MakeStreamObj("", "q 10 0 0 10 0 0 cm /ImNone Do Q\n"),
      MakeStreamObj("/Type /XObject /Subtype /Image /Width 1 /Height 1 /BitsPerComponent 8 "
                    "/ColorSpace /DeviceGray /SMask /None",
                    grayPixel),
  });
  auto smaskNoneRes = ConvertAiToSvg(ToBytes(smaskNonePdf));
  ASSERT_TRUE(smaskNoneRes.has_value()) << smaskNoneRes.error();
  EXPECT_THAT(smaskNoneRes->svg, HasSubstr("<image"));
  EXPECT_THAT(smaskNoneRes->warnings, IsEmpty());
}

TEST(AiImportTest, BoundsCMapExpansionHandlesMixedWidthsBaseStateOffCalRgbImagesAndShadingArrays) {
  // 1. ToUnicode CMap expansion is bounded before appending (Tj and TJ paths).
  std::string longUtf16Hex;
  for (int i = 0; i < 64; ++i) {
    longUtf16Hex += "0041";
  }
  const std::string expandCmap = "/CIDInit /ProcSet findresource begin\n1 beginbfchar\n<01> <" +
                                 longUtf16Hex + ">\nendbfchar\n";
  const std::string expandTjPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] "
      "/Resources << /Font << /F1 5 0 R >> >> /Contents 4 0 R >>",
      MakeStreamObj("", "BT /F1 12 Tf 0 0 Td <0101010101010101> Tj ET\n"),
      "<< /Type /Font /Subtype /Type0 /BaseFont /Exp /ToUnicode 6 0 R >>",
      MakeStreamObj("", expandCmap),
  });
  AiImportLimits tightOut;
  tightOut.maxSvgOutputBytes = 400u;
  auto expandTjRes = ConvertAiToSvg(ToBytes(expandTjPdf), tightOut);
  ASSERT_FALSE(expandTjRes.has_value());
  EXPECT_EQ(expandTjRes.error().code, AiImportErrorCode::LimitExceeded);

  const std::string expandArrayPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] "
      "/Resources << /Font << /F1 5 0 R >> >> /Contents 4 0 R >>",
      MakeStreamObj("", "BT /F1 12 Tf 0 0 Td [<01010101> -200 <01010101>] TJ ET\n"),
      "<< /Type /Font /Subtype /Type0 /BaseFont /Exp /ToUnicode 6 0 R >>",
      MakeStreamObj("", expandCmap),
  });
  auto expandArrayRes = ConvertAiToSvg(ToBytes(expandArrayPdf), tightOut);
  ASSERT_FALSE(expandArrayRes.has_value());
  EXPECT_EQ(expandArrayRes.error().code, AiImportErrorCode::LimitExceeded);

  // 2. Variable-width CMap codespace ranges decode mixed 1-, 2-, and 3-byte codes.
  const std::string mixedCmap =
      "/CIDInit /ProcSet findresource begin\n"
      "3 begincodespacerange\n<00> <7F>\n<8100> <9FFF>\n<E00000> <E0FFFF>\nendcodespacerange\n"
      "3 beginbfchar\n<41> <0041>\n<8101> <0042>\n<E00102> <0043>\nendbfchar\n";
  const std::string mixedPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] "
      "/Resources << /Font << /F1 5 0 R >> >> /Contents 4 0 R >>",
      MakeStreamObj("", "BT /F1 12 Tf 0 0 Td <418101E00102> Tj ET\n"),
      "<< /Type /Font /Subtype /Type0 /BaseFont /Mixed /ToUnicode 6 0 R >>",
      MakeStreamObj("", mixedCmap),
  });
  auto mixedRes = ConvertAiToSvg(ToBytes(mixedPdf));
  ASSERT_TRUE(mixedRes.has_value()) << mixedRes.error();
  EXPECT_THAT(mixedRes->svg, HasSubstr(">ABC</text>"));

  const std::string noRangeMixedCmap =
      "/CIDInit /ProcSet findresource begin\n"
      "2 beginbfchar\n<41> <0041>\n<8101> <0042>\nendbfchar\n";
  const std::string noRangeMixedPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] "
      "/Resources << /Font << /F1 5 0 R >> >> /Contents 4 0 R >>",
      MakeStreamObj("", "BT /F1 12 Tf 0 0 Td <418101> Tj ET\n"),
      "<< /Type /Font /Subtype /Type0 /BaseFont /MixedNoCs /ToUnicode 6 0 R >>",
      MakeStreamObj("", noRangeMixedCmap),
  });
  auto noRangeMixedRes = ConvertAiToSvg(ToBytes(noRangeMixedPdf));
  ASSERT_TRUE(noRangeMixedRes.has_value()) << noRangeMixedRes.error();
  EXPECT_THAT(noRangeMixedRes->svg, HasSubstr(">AB</text>"));

  // 3. Optional-content /BaseState /OFF hides unlisted layers while /ON re-enables overrides.
  const std::string baseOffPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R /OCProperties << /D << /BaseState /OFF /ON [6 0 R] >> >> >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] "
      "/Resources << /Properties << /Hidden 5 0 R /Shown 6 0 R >> >> /Contents 4 0 R >>",
      MakeStreamObj("", "/OC /Hidden BDC 0 0 10 10 re f EMC /OC /Shown BDC 20 0 10 10 re f EMC\n"),
      "<< /Type /OCG /Name (Hidden) >>",
      "<< /Type /OCG /Name (Shown) >>",
  });
  auto baseOffRes = ConvertAiToSvg(ToBytes(baseOffPdf));
  ASSERT_TRUE(baseOffRes.has_value()) << baseOffRes.error();
  EXPECT_THAT(baseOffRes->svg, HasSubstr("<g display=\"none\" id=\"Hidden\">"));
  EXPECT_THAT(baseOffRes->svg, HasSubstr("<g id=\"Shown\">"));
  EXPECT_THAT(baseOffRes->svg, Not(HasSubstr("<g display=\"none\" id=\"Shown\">")));

  // 4. CalRGB raster images convert through EvaluateColor instead of copying raw RGB bytes.
  const std::string redPixel("\xFF\x00\x00", 3u);
  const std::string greenPixel("\x00\xFF\x00", 3u);
  const std::string calRgbImgPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] "
      "/Resources << /ColorSpace << /CS1 [/CalRGB << /WhitePoint [0.95047 1.0 1.08883] "
      "/Gamma [2.2 2.2 2.2] "
      "/Matrix [0.35758 0.71516 0.11919 0.41246 0.21267 0.01933 0.18048 0.07217 0.95030] >>] >> "
      "/XObject << /Im 5 0 R >> >> /Contents 4 0 R >>",
      MakeStreamObj("", "q 10 0 0 10 0 0 cm /Im Do Q\n"),
      MakeStreamObj("/Type /XObject /Subtype /Image /Width 1 /Height 1 /BitsPerComponent 8 "
                    "/ColorSpace /CS1",
                    redPixel),
  });
  const std::string refGreenImgPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] "
      "/Resources << /XObject << /Im 5 0 R >> >> /Contents 4 0 R >>",
      MakeStreamObj("", "q 10 0 0 10 0 0 cm /Im Do Q\n"),
      MakeStreamObj("/Type /XObject /Subtype /Image /Width 1 /Height 1 /BitsPerComponent 8 "
                    "/ColorSpace /DeviceRGB",
                    greenPixel),
  });
  auto calRgbImgRes = ConvertAiToSvg(ToBytes(calRgbImgPdf));
  auto refGreenImgRes = ConvertAiToSvg(ToBytes(refGreenImgPdf));
  ASSERT_TRUE(calRgbImgRes.has_value()) << calRgbImgRes.error();
  ASSERT_TRUE(refGreenImgRes.has_value()) << refGreenImgRes.error();
  const auto extractHref = [](std::string_view svg) {
    const std::size_t start = svg.find("data:image/png;base64,");
    if (start == std::string_view::npos) {
      return std::string();
    }
    const std::size_t end = svg.find('"', start);
    return std::string(svg.substr(start, end - start));
  };
  EXPECT_EQ(extractHref(calRgbImgRes->svg), extractHref(refGreenImgRes->svg));

  // 5. Shading /Function array of scalar functions evaluates each color component.
  const std::string fnArrShadingPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] "
      "/Resources << /Shading << /S1 5 0 R /SBad 6 0 R >> >> /Contents 4 0 R >>",
      MakeStreamObj("", "/S1 sh /SBad sh\n"),
      "<< /ShadingType 2 /ColorSpace /DeviceRGB /Coords [0 0 100 0] /Extend [true true] "
      "/Function ["
      "<< /FunctionType 2 /Domain [0 1] /C0 [1] /C1 [0] /N 1 >> "
      "<< /FunctionType 2 /Domain [0 1] /C0 [0] /C1 [0] /N 1 >> "
      "<< /FunctionType 2 /Domain [0 1] /C0 [0] /C1 [1] /N 1 >>"
      "] >>",
      "<< /ShadingType 2 /ColorSpace /DeviceRGB /Coords [0 0 100 0] /Extend [true true] "
      "/Function [<< /FunctionType 2 /Domain [0 1] /C0 [1] /C1 [0] /N 1 >>] >>",
  });
  auto fnArrRes = ConvertAiToSvg(ToBytes(fnArrShadingPdf));
  ASSERT_TRUE(fnArrRes.has_value()) << fnArrRes.error();
  EXPECT_THAT(fnArrRes->svg, HasSubstr("<linearGradient"));
  EXPECT_THAT(fnArrRes->svg, HasSubstr("stop-color=\"#ff0000\""));
  EXPECT_THAT(fnArrRes->svg, HasSubstr("stop-color=\"#0000ff\""));
  EXPECT_THAT(fnArrRes->warnings, Not(IsEmpty()));
  auto fnArrParsed = xml::XMLParser::Parse(fnArrRes->svg);
  ASSERT_FALSE(fnArrParsed.hasError()) << fnArrParsed.error().reason;
}

TEST(AiImportTest, AppliesTjShiftsNormalizesShrinkingRadialAndPaintsTextClipModes) {
  // 1. TJ numeric adjustment shifts the following run before emitting it.
  const std::string tjPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] /Contents 4 0 R >>",
      MakeStreamObj("", "BT /F1 12 Tf 20 20 Td [1000 (A)] TJ ET\n"),
  });
  auto tjRes = ConvertAiToSvg(ToBytes(tjPdf));
  ASSERT_TRUE(tjRes.has_value()) << tjRes.error();
  EXPECT_THAT(tjRes->svg, HasSubstr("transform=\"translate(8, 80)\""));
  EXPECT_THAT(tjRes->svg, HasSubstr(">A</text>"));

  // 2. Shrinking radial shading swaps circles, reverses stops, and swaps /Extend flags.
  const std::string shrinkPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] "
      "/Resources << /Shading << /SR 5 0 R /SRClamp 6 0 R >> >> /Contents 4 0 R >>",
      MakeStreamObj("", "/SR sh /SRClamp sh\n"),
      "<< /ShadingType 3 /ColorSpace /DeviceRGB /Coords [50 50 40 50 50 0] "
      "/Extend [true false] "
      "/Function << /FunctionType 2 /Domain [0 1] /C0 [1 0 0] /C1 [0 0 1] /N 1 >> >>",
      "<< /ShadingType 3 /ColorSpace /DeviceRGB /Coords [50 50 40 50 50 0] "
      "/Extend [false true] "
      "/Function << /FunctionType 2 /Domain [0 1] /C0 [1 0 0] /C1 [0 0 1] /N 1 >> >>",
  });
  auto shrinkRes = ConvertAiToSvg(ToBytes(shrinkPdf));
  ASSERT_TRUE(shrinkRes.has_value()) << shrinkRes.error();
  EXPECT_THAT(shrinkRes->svg, HasSubstr("r=\"40\""));
  EXPECT_THAT(shrinkRes->svg, Not(HasSubstr("fr=")));
  EXPECT_THAT(shrinkRes->svg, HasSubstr("offset=\"0\" stop-color=\"#0000ff\""));
  EXPECT_THAT(shrinkRes->svg, HasSubstr("offset=\"1\" stop-color=\"#ff0000\""));
  EXPECT_THAT(shrinkRes->svg,
              HasSubstr("<path d=\"M0 100 L100 100 L100 0 L0 0 Z\" fill=\"url(#grad1)\""));
  EXPECT_THAT(shrinkRes->svg, HasSubstr("M10 50 A40 40 0 1 0 90 50"));
  EXPECT_THAT(shrinkRes->svg, HasSubstr("fill=\"url(#grad2)\""));

  // 3. Text render modes 4-6 preserve fill/stroke paint and warn once about skipped clipping.
  const std::string trPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 100] /Contents 4 0 R >>",
      MakeStreamObj("",
                    "BT /F1 12 Tf 1 0 0 rg 0 0 1 RG "
                    "4 Tr (Fill) Tj 5 Tr (Stroke) Tj 6 Tr (Both) Tj 7 Tr (ClipOnly) Tj ET\n"),
  });
  auto trRes = ConvertAiToSvg(ToBytes(trPdf));
  ASSERT_TRUE(trRes.has_value()) << trRes.error();
  EXPECT_THAT(trRes->svg, HasSubstr("fill=\"#ff0000\""));
  EXPECT_THAT(trRes->svg, HasSubstr("stroke=\"#0000ff\""));
  EXPECT_THAT(trRes->svg, HasSubstr(">Fill</text>"));
  EXPECT_THAT(trRes->svg, HasSubstr(">Stroke</text>"));
  EXPECT_THAT(trRes->svg, HasSubstr(">Both</text>"));
  EXPECT_THAT(trRes->svg, Not(HasSubstr(">ClipOnly</text>")));
  ASSERT_EQ(trRes->warnings.size(), 1u);
  EXPECT_THAT(trRes->warnings[0].message, HasSubstr("Text clipping mode"));
}

TEST(AiImportTest,
     SkipsImageMaskHonorsShadingBBoxDecodesGlyphsStandardEncodingSuffixCacheAndImageCache) {
  // 1. Explicit color-key /Mask is skipped with a warning rather than emitted opaque.
  const std::string maskPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] "
      "/Resources << /XObject << /Im 5 0 R >> >> /Contents 4 0 R >>",
      MakeStreamObj("", "q 10 0 0 10 0 0 cm /Im Do Q\n"),
      MakeStreamObj("/Type /XObject /Subtype /Image /Width 1 /Height 1 /BitsPerComponent 8 "
                    "/ColorSpace /DeviceGray /Mask [0 0]",
                    std::string("\x00", 1u)),
  });
  auto maskRes = ConvertAiToSvg(ToBytes(maskPdf));
  ASSERT_TRUE(maskRes.has_value()) << maskRes.error();
  EXPECT_THAT(maskRes->svg, Not(HasSubstr("<image")));
  ASSERT_EQ(maskRes->warnings.size(), 1u);
  EXPECT_THAT(maskRes->warnings[0].message, HasSubstr("/Mask"));

  // 2. Shading /BBox restricts both fully-extended and bounded shadings.
  const std::string bboxPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] "
      "/Resources << /Shading << /SExt 5 0 R /SBnd 6 0 R >> >> /Contents 4 0 R >>",
      MakeStreamObj("", "/SExt sh /SBnd sh\n"),
      "<< /ShadingType 2 /ColorSpace /DeviceRGB /Coords [0 0 100 0] /Extend [true true] "
      "/BBox [10 20 60 80] "
      "/Function << /FunctionType 2 /Domain [0 1] /C0 [1 0 0] /C1 [0 0 1] /N 1 >> >>",
      "<< /ShadingType 2 /ColorSpace /DeviceRGB /Coords [20 0 80 0] /Extend [false false] "
      "/BBox [10 20 60 80] "
      "/Function << /FunctionType 2 /Domain [0 1] /C0 [1 0 0] /C1 [0 0 1] /N 1 >> >>",
  });
  auto bboxRes = ConvertAiToSvg(ToBytes(bboxPdf));
  ASSERT_TRUE(bboxRes.has_value()) << bboxRes.error();
  EXPECT_THAT(bboxRes->svg,
              HasSubstr("<path d=\"M10 20 L60 20 L60 80 L10 80 Z\" fill=\"url(#grad1)\""));
  EXPECT_THAT(bboxRes->svg, HasSubstr("<clipPath id=\"clip1\">"));
  EXPECT_THAT(bboxRes->svg, HasSubstr("<g clip-path=\"url(#clip1)\"><path d=\"M20 0 L80 0"));
  auto bboxParsed = xml::XMLParser::Parse(bboxRes->svg);
  ASSERT_FALSE(bboxParsed.hasError()) << bboxParsed.error().reason;

  // 3. /Encoding /Differences resolves Adobe glyph names, uniXXXX/uXXXXX, and warns on unknown.
  const std::string diffPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] "
      "/Resources << /Font << /F1 5 0 R >> >> /Contents 4 0 R >>",
      MakeStreamObj("", "BT /F1 12 Tf 0 0 Td (ABCD) Tj ET\n"),
      "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /Encoding << /Type /Encoding "
      "/BaseEncoding /WinAnsiEncoding "
      "/Differences [65 /Aacute /uni00E9 /u1F600 /NoSuchGlyphName] >> >>",
  });
  auto diffRes = ConvertAiToSvg(ToBytes(diffPdf));
  ASSERT_TRUE(diffRes.has_value()) << diffRes.error();
  EXPECT_THAT(diffRes->svg, HasSubstr(">\xC3\x81\xC3\xA9\xF0\x9F\x98\x80</text>"));
  EXPECT_THAT(diffRes->svg, Not(HasSubstr("D</text>")));
  ASSERT_EQ(diffRes->warnings.size(), 1u);
  EXPECT_THAT(diffRes->warnings[0].message, HasSubstr("unsupported glyph name"));

  // 4. Type 1 font omitting /Encoding defaults to StandardEncoding.
  const std::string stdEncPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] "
      "/Resources << /Font << /F1 5 0 R >> >> /Contents 4 0 R >>",
      MakeStreamObj("", "BT /F1 12 Tf 0 0 Td <27AE> Tj ET\n"),
      "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>",
  });
  auto stdEncRes = ConvertAiToSvg(ToBytes(stdEncPdf));
  ASSERT_TRUE(stdEncRes.has_value()) << stdEncRes.error();
  EXPECT_THAT(stdEncRes->svg, HasSubstr(">\xE2\x80\x99\xEF\xAC\x81</text>"));

  // 5. Layer ID next-suffix cache avoids restarting from 2 on repeated layer names.
  std::unordered_set<std::string> usedIds{"Layer_3"};
  std::unordered_map<std::string, std::size_t> nextSuffix;
  EXPECT_EQ(SanitizeSvgLayerId("Layer", &usedIds, &nextSuffix), "Layer");
  EXPECT_EQ(SanitizeSvgLayerId("Layer", &usedIds, &nextSuffix), "Layer_2");
  EXPECT_EQ(SanitizeSvgLayerId("Layer", &usedIds, &nextSuffix), "Layer_4");
  EXPECT_EQ(nextSuffix["Layer"], 5u);

  // 6. Repeated image XObject placements reuse cached data URIs without draining decode budget.
  const std::string gray16x16(256u, '\x80');
  const std::string repeatImgPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] "
      "/Resources << /XObject << /Im 5 0 R >> >> /Contents 4 0 R >>",
      MakeStreamObj("",
                    "q 10 0 0 10 0 0 cm /Im Do Q "
                    "q 10 0 0 10 15 0 cm /Im Do Q "
                    "q 10 0 0 10 30 0 cm /Im Do Q "
                    "q 10 0 0 10 45 0 cm /Im Do Q "
                    "q 10 0 0 10 60 0 cm /Im Do Q\n"),
      MakeStreamObj("/Type /XObject /Subtype /Image /Width 16 /Height 16 /BitsPerComponent 8 "
                    "/ColorSpace /DeviceGray",
                    gray16x16),
  });
  AiImportLimits tightDecode;
  tightDecode.maxTotalDecodedBytes = 1024u;
  auto repeatImgRes = ConvertAiToSvg(ToBytes(repeatImgPdf), tightDecode);
  ASSERT_TRUE(repeatImgRes.has_value()) << repeatImgRes.error();
  EXPECT_THAT(repeatImgRes->warnings, IsEmpty());
  std::size_t imgCount = 0u;
  std::size_t searchPos = 0u;
  while ((searchPos = repeatImgRes->svg.find("<image ", searchPos)) != std::string::npos) {
    ++imgCount;
    searchPos += 7u;
  }
  EXPECT_EQ(imgCount, 5u);
}

TEST(AiImportTest,
     CoversNonNestedRadialNoneTextSeparationDataNodeBudgetTextStrokeScaleAndCMapIndex) {
  // 1. Non-nested radial shading preserves the swept hull (not just endpoint circle).
  const std::string nonNestedPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 100] "
      "/Resources << /Shading << /SR 5 0 R >> >> /Contents 4 0 R >>",
      MakeStreamObj("", "/SR sh\n"),
      "<< /ShadingType 3 /ColorSpace /DeviceRGB /Coords [0 50 0 100 50 20] "
      "/Function << /FunctionType 2 /Domain [0 1] /C0 [1 0 0] /C1 [0 0 1] /N 1 >> >>",
  });
  auto nonNestedRes = ConvertAiToSvg(ToBytes(nonNestedPdf));
  ASSERT_TRUE(nonNestedRes.has_value()) << nonNestedRes.error();
  EXPECT_THAT(nonNestedRes->svg, HasSubstr("M0 50 L"));
  EXPECT_THAT(nonNestedRes->svg, HasSubstr("M80 50 A20 20"));

  // 2. /Separation /None suppresses text fill/stroke while advancing textMatrix.
  const std::string noneTextPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 100] "
      "/Resources << /ColorSpace << /NoInk [/Separation /None /DeviceRGB "
      "<< /FunctionType 2 /Domain [0 1] /C0 [0 0 0] /C1 [1 1 1] /N 1 >>] >> >> /Contents 4 0 R >>",
      MakeStreamObj("", "BT /F1 10 Tf /NoInk cs 1 scn (Hide) Tj 0 g (Show) Tj ET\n"),
  });
  auto noneTextRes = ConvertAiToSvg(ToBytes(noneTextPdf));
  ASSERT_TRUE(noneTextRes.has_value()) << noneTextRes.error();
  EXPECT_THAT(noneTextRes->svg, Not(HasSubstr("Hide")));
  EXPECT_THAT(noneTextRes->svg, HasSubstr(">Show</text>"));
  EXPECT_THAT(noneTextRes->svg, HasSubstr("transform=\"translate(20, 100)\""));

  // 3. Text data nodes count against maxElements (element + data node = 2).
  const std::string textCapPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] /Contents 4 0 R >>",
      MakeStreamObj("", "BT /F1 10 Tf (A) Tj ET\n"),
  });
  AiImportLimits exactTextCap;
  exactTextCap.maxElements = 2u;
  auto blockedTextCap = ConvertAiToSvg(ToBytes(textCapPdf), exactTextCap);
  ASSERT_FALSE(blockedTextCap.has_value());
  EXPECT_EQ(blockedTextCap.error().code, AiImportErrorCode::LimitExceeded);

  // 4. Stroked text keeps stroke-width and dash metrics independent of textMatrix scale.
  const std::string strokeTextPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] /Contents 4 0 R >>",
      MakeStreamObj("", "1 w [4 2] 0 d BT /F1 12 Tf 2 0 0 2 10 20 Tm 1 Tr (A) Tj ET\n"),
  });
  auto strokeTextRes = ConvertAiToSvg(ToBytes(strokeTextPdf));
  ASSERT_TRUE(strokeTextRes.has_value()) << strokeTextRes.error();
  EXPECT_THAT(strokeTextRes->svg, HasSubstr("stroke-width=\"0.5\""));
  EXPECT_THAT(strokeTextRes->svg, HasSubstr("stroke-dasharray=\"2 1\""));

  // 5. Indexed CMap ranges + text input budget block repeated unmapped 1-byte Form Tj DoS.
  std::string manyRanges = "/CIDInit /ProcSet findresource begin\n256 begincodespacerange\n";
  for (int i = 0; i < 256; ++i) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "<%02X> <%02X>\n", i, i);
    manyRanges.append(buf);
  }
  manyRanges.append("endcodespacerange\n1 beginbfchar\n<41> <0041>\nendbfchar\n");
  const std::string repeatedTj =
      "/Fm Do /Fm Do /Fm Do /Fm Do /Fm Do /Fm Do /Fm Do /Fm Do /Fm Do /Fm Do\n";
  const std::string formBody = "BT /F1 12 Tf (" + std::string(300u, 'z') + ") Tj ET\n";
  const std::string dosPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] "
      "/Resources << /XObject << /Fm 5 0 R >> >> /Contents 4 0 R >>",
      MakeStreamObj("", repeatedTj),
      MakeStreamObj("/Type /XObject /Subtype /Form /BBox [0 0 100 100] "
                    "/Resources << /Font << /F1 6 0 R >> >>",
                    formBody),
      "<< /Type /Font /Subtype /Type0 /BaseFont /Idx /ToUnicode 7 0 R >>",
      MakeStreamObj("", manyRanges),
  });
  AiImportLimits tightTextInput;
  tightTextInput.maxSvgOutputBytes = 512u;
  auto dosRes = ConvertAiToSvg(ToBytes(dosPdf), tightTextInput);
  ASSERT_FALSE(dosRes.has_value());
  EXPECT_EQ(dosRes.error().code, AiImportErrorCode::LimitExceeded);
}

TEST(AiImportTest, CoversCMapEofNoneShadingInheritedFontFacePropsCMapBudgetAndShadingBudget) {
  // 1. CMap ending with a trailing comment (tokenizer hits Eof) still finalizes code-space index.
  const std::string cmapNoNewline =
      "/CIDInit /ProcSet findresource begin\n"
      "1 begincodespacerange\n<00> <7F>\nendcodespacerange\n"
      "1 beginbfchar\n<41> <0041>\nendbfchar\n% trailing comment";
  const std::string cmapEofPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] "
      "/Resources << /Font << /F1 5 0 R >> >> /Contents 4 0 R >>",
      MakeStreamObj("", "BT /F1 12 Tf (AB) Tj ET\n"),
      "<< /Type /Font /Subtype /Type1 /BaseFont /TestFont /ToUnicode 6 0 R >>",
      MakeStreamObj("", cmapNoNewline),
  });
  auto cmapEofRes = ConvertAiToSvg(ToBytes(cmapEofPdf));
  ASSERT_TRUE(cmapEofRes.has_value()) << cmapEofRes.error();
  EXPECT_THAT(cmapEofRes->svg, HasSubstr(">A</text>"));
  EXPECT_THAT(cmapEofRes->svg, Not(HasSubstr(">AB</text>")));

  // 2. Shading using /Separation /None paints nothing (no gradient or shape emitted).
  const std::string noneShadingPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] "
      "/Resources << /Shading << /SN 5 0 R >> >> /Contents 4 0 R >>",
      MakeStreamObj("", "/SN sh\n"),
      "<< /ShadingType 2 /ColorSpace [/Separation /None /DeviceRGB "
      "<< /FunctionType 2 /Domain [0 1] /C0 [1 0 0] /C1 [0 0 1] /N 1 >>] "
      "/Coords [0 0 100 0] /Extend [true true] "
      "/Function << /FunctionType 2 /Domain [0 1] /C0 [0] /C1 [1] /N 1 >> >>",
  });
  auto noneShadingRes = ConvertAiToSvg(ToBytes(noneShadingPdf));
  ASSERT_TRUE(noneShadingRes.has_value()) << noneShadingRes.error();
  EXPECT_THAT(noneShadingRes->svg, Not(HasSubstr("linearGradient")));
  EXPECT_THAT(noneShadingRes->svg, Not(HasSubstr("<rect")));

  // 3. Form XObject inherits the active font resolved at Tf even when Form rebinds /F1.
  const std::string inheritFontPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] "
      "/Resources << /Font << /F1 5 0 R >> /XObject << /Fm 7 0 R >> >> /Contents 4 0 R >>",
      MakeStreamObj("", "BT /F1 12 Tf ET /Fm Do\n"),
      "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica "
      "/Encoding << /Type /Encoding /Differences [65 /B] >> >>",
      "<< /Type /Font /Subtype /Type1 /BaseFont /Courier "
      "/Encoding << /Type /Encoding /Differences [65 /C] >> >>",
      MakeStreamObj("/Type /XObject /Subtype /Form /BBox [0 0 100 100] "
                    "/Resources << /Font << /F1 6 0 R >> >>",
                    "BT (A) Tj ET\n"),
  });
  auto inheritFontRes = ConvertAiToSvg(ToBytes(inheritFontPdf));
  ASSERT_TRUE(inheritFontRes.has_value()) << inheritFontRes.error();
  EXPECT_THAT(inheritFontRes->svg, HasSubstr(">B</text>"));
  EXPECT_THAT(inheritFontRes->svg, HasSubstr("font-family=\"Helvetica\""));
  EXPECT_THAT(inheritFontRes->svg, Not(HasSubstr(">C</text>")));

  // 4. Standard PDF face names map to CSS families, font-weight, and font-style.
  const std::string facePropsPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 100] "
      "/Resources << /Font << /F1 5 0 R /F2 6 0 R /F3 7 0 R /F4 8 0 R >> >> /Contents 4 0 R >>",
      MakeStreamObj("",
                    "BT /F1 12 Tf (B) Tj /F2 12 Tf (I) Tj /F3 12 Tf (R) Tj /F4 12 Tf (O) Tj ET\n"),
      "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica-Bold >>",
      "<< /Type /Font /Subtype /Type1 /BaseFont /Times-Italic >>",
      "<< /Type /Font /Subtype /Type1 /BaseFont /Times-Roman >>",
      "<< /Type /Font /Subtype /Type1 /BaseFont /Courier-Oblique >>",
  });
  auto facePropsRes = ConvertAiToSvg(ToBytes(facePropsPdf));
  ASSERT_TRUE(facePropsRes.has_value()) << facePropsRes.error();
  EXPECT_THAT(facePropsRes->svg, HasSubstr("font-family=\"Helvetica\""));
  EXPECT_THAT(facePropsRes->svg, HasSubstr("font-weight=\"bold\""));
  EXPECT_THAT(facePropsRes->svg, HasSubstr("font-family=\"Times\""));
  EXPECT_THAT(facePropsRes->svg, HasSubstr("font-style=\"italic\""));
  EXPECT_THAT(facePropsRes->svg, HasSubstr("font-family=\"Courier\""));
  EXPECT_THAT(facePropsRes->svg, HasSubstr("font-style=\"oblique\""));
  EXPECT_THAT(facePropsRes->svg, Not(HasSubstr("Helvetica-Bold")));
  EXPECT_THAT(facePropsRes->svg, Not(HasSubstr("Times-Roman")));

  // 5. Document-wide CMap budget rejects multi-font cache exhaustion even on empty Tj.
  const std::string cmap4Entries =
      "/CIDInit /ProcSet findresource begin\n"
      "1 beginbfrange\n<0001> <0004> <0041>\nendbfrange\n";
  const std::string cmapBudgetPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] "
      "/Resources << /Font << /F1 5 0 R /F2 6 0 R >> >> /Contents 4 0 R >>",
      MakeStreamObj("", "BT /F1 12 Tf () Tj /F2 12 Tf () Tj ET\n"),
      "<< /Type /Font /Subtype /Type0 /BaseFont /A /ToUnicode 7 0 R >>",
      "<< /Type /Font /Subtype /Type0 /BaseFont /B /ToUnicode 7 0 R >>",
      MakeStreamObj("", cmap4Entries),
  });
  AiImportLimits tightCmapLimits;
  tightCmapLimits.maxCmapEntries = 6u;
  auto cmapBudgetRes = ConvertAiToSvg(ToBytes(cmapBudgetPdf), tightCmapLimits);
  ASSERT_FALSE(cmapBudgetRes.has_value());
  EXPECT_EQ(cmapBudgetRes.error().code, AiImportErrorCode::LimitExceeded);

  // 6. Shading /BBox [0 0 0 0] skips before parsing functions, and direct shading function parsing
  //    is capped by the document-wide budget while indirect shadings are cached across repeats.
  auto repeatOp = [](const char* op, int count) {
    std::string out;
    for (int i = 0; i < count; ++i) {
      out.append(op);
      out.push_back(' ');
    }
    return out;
  };
  AiImportLimits tightFnLimits;
  tightFnLimits.maxArrayElements = 8u;
  const std::string emptyBboxDirectPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] "
      "/Resources << /Shading << /SE << /ShadingType 2 /ColorSpace /DeviceRGB "
      "/Coords [0 0 10 0] /BBox [0 0 0 0] "
      "/Function << /FunctionType 2 /Domain [0 1] /C0 [0 0 0] /C1 [1 1 1] /N 1 >> >> >> >> "
      "/Contents 4 0 R >>",
      MakeStreamObj("", repeatOp("/SE sh", 400)),
  });
  auto emptyBboxDirectRes = ConvertAiToSvg(ToBytes(emptyBboxDirectPdf), tightFnLimits);
  ASSERT_TRUE(emptyBboxDirectRes.has_value()) << emptyBboxDirectRes.error();
  EXPECT_THAT(emptyBboxDirectRes->svg, Not(HasSubstr("linearGradient")));

  const std::string directShadingDosPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] "
      "/Resources << /Shading << /SD << /ShadingType 2 /ColorSpace /DeviceRGB "
      "/Coords [0 0 10 0] "
      "/Function << /FunctionType 2 /Domain [0 1] /C0 [0 0 0] /C1 [1 1 1] /N 1 >> >> >> >> "
      "/Contents 4 0 R >>",
      MakeStreamObj("", repeatOp("/SD sh", 400)),
  });
  auto directShadingDosRes = ConvertAiToSvg(ToBytes(directShadingDosPdf), tightFnLimits);
  ASSERT_FALSE(directShadingDosRes.has_value());
  EXPECT_EQ(directShadingDosRes.error().code, AiImportErrorCode::LimitExceeded);

  const std::string indirectCachedShadingPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] "
      "/Resources << /Shading << /SI 5 0 R >> >> /Contents 4 0 R >>",
      MakeStreamObj("", repeatOp("/SI sh", 400)),
      "<< /ShadingType 2 /ColorSpace /DeviceRGB /Coords [0 0 10 0] "
      "/Function << /FunctionType 2 /Domain [0 1] /C0 [0 0 0] /C1 [1 1 1] /N 1 >> >>",
  });
  auto indirectCachedRes = ConvertAiToSvg(ToBytes(indirectCachedShadingPdf), tightFnLimits);
  ASSERT_TRUE(indirectCachedRes.has_value()) << indirectCachedRes.error();
  EXPECT_THAT(indirectCachedRes->svg, HasSubstr("linearGradient"));
}

TEST(AiImportTest, CoversGlyphWidthAdvanceEmptyClipImageCacheResourceScopeAndExtGStateDash) {
  // 1. Text advance uses PDF /Widths (and source-code count for multi-char ToUnicode ligatures).
  const std::string widthsPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] "
      "/Resources << /Font << /F1 5 0 R /F2 6 0 R >> >> /Contents 4 0 R >>",
      MakeStreamObj("",
                    "BT /F1 10 Tf (A) Tj (B) Tj "
                    "0 20 Td /F2 10 Tf (L) Tj (X) Tj ET\n"),
      "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica "
      "/FirstChar 65 /LastChar 66 /Widths [1000 300] >>",
      "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /ToUnicode 7 0 R "
      "/FirstChar 76 /LastChar 88 /Widths [600 0 0 0 0 0 0 0 0 0 0 0 400] >>",
      MakeStreamObj("",
                    "/CIDInit /ProcSet findresource begin\n"
                    "1 beginbfchar\n<4C> <00660069>\n<58> <0058>\nendbfchar\n"),
  });
  auto widthsRes = ConvertAiToSvg(ToBytes(widthsPdf));
  ASSERT_TRUE(widthsRes.has_value()) << widthsRes.error();
  EXPECT_THAT(widthsRes->svg, HasSubstr(">B</text>"));
  EXPECT_THAT(widthsRes->svg, HasSubstr("transform=\"translate(10, 100)\""));
  EXPECT_THAT(widthsRes->svg, HasSubstr(">fi</text>"));
  EXPECT_THAT(widthsRes->svg, HasSubstr(">X</text>"));
  EXPECT_THAT(widthsRes->svg, HasSubstr("transform=\"translate(6, 80)\""));

  // 2. W/W* on an empty current path installs an empty clip until the matching Q.
  const std::string emptyClipPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] /Contents 4 0 R >>",
      MakeStreamObj("",
                    "q W n 0 0 10 10 re f Q "
                    "20 20 15 15 re f\n"),
  });
  auto emptyClipRes = ConvertAiToSvg(ToBytes(emptyClipPdf));
  ASSERT_TRUE(emptyClipRes.has_value()) << emptyClipRes.error();
  EXPECT_THAT(emptyClipRes->svg, Not(HasSubstr("M0 100")));
  EXPECT_THAT(emptyClipRes->svg, HasSubstr("M20 80"));

  // 3. Same image XObject placed from two forms with different named /ColorSpace palettes must
  //    produce two distinct encoded PNG payloads rather than reusing the first form's palette.
  const std::string singlePx(1u, '\x00');
  const std::string twoPaletteImgPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] "
      "/Resources << /XObject << /Fm1 6 0 R /Fm2 7 0 R >> >> /Contents 4 0 R >>",
      MakeStreamObj("", "/Fm1 Do /Fm2 Do\n"),
      MakeStreamObj("/Type /XObject /Subtype /Image /Width 1 /Height 1 /BitsPerComponent 8 "
                    "/ColorSpace /CS",
                    singlePx),
      MakeStreamObj("/Type /XObject /Subtype /Form /BBox [0 0 10 10] "
                    "/Resources << /ColorSpace << /CS [/Indexed /DeviceRGB 0 <FF0000>] >> "
                    "/XObject << /Im 5 0 R >> >>",
                    "q 10 0 0 10 0 0 cm /Im Do Q\n"),
      MakeStreamObj("/Type /XObject /Subtype /Form /BBox [0 0 10 10] "
                    "/Resources << /ColorSpace << /CS [/Indexed /DeviceRGB 0 <0000FF>] >> "
                    "/XObject << /Im 5 0 R >> >>",
                    "q 10 0 0 10 20 0 cm /Im Do Q\n"),
  });
  auto twoPaletteRes = ConvertAiToSvg(ToBytes(twoPaletteImgPdf));
  ASSERT_TRUE(twoPaletteRes.has_value()) << twoPaletteRes.error();
  const std::size_t firstHref = twoPaletteRes->svg.find("href=\"data:image/png;base64,");
  ASSERT_NE(firstHref, std::string::npos);
  const std::size_t firstEnd = twoPaletteRes->svg.find('"', firstHref + 6u);
  const std::string firstUri = twoPaletteRes->svg.substr(firstHref, firstEnd - firstHref);
  const std::size_t secondHref = twoPaletteRes->svg.find("href=\"data:image/png;base64,", firstEnd);
  ASSERT_NE(secondHref, std::string::npos);
  const std::size_t secondEnd = twoPaletteRes->svg.find('"', secondHref + 6u);
  const std::string secondUri = twoPaletteRes->svg.substr(secondHref, secondEnd - secondHref);
  EXPECT_NE(firstUri, secondUri);

  // 4. ExtGState /D sets and clears stroke dashArray and dashPhase.
  const std::string extDashPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] "
      "/Resources << /ExtGState << /GS1 << /D [[3 2] 1] >> /GS2 << /D [[] 0] >> >> >> "
      "/Contents 4 0 R >>",
      MakeStreamObj("",
                    "/GS1 gs 0 0 10 10 re S "
                    "/GS2 gs 20 20 10 10 re S\n"),
  });
  auto extDashRes = ConvertAiToSvg(ToBytes(extDashPdf));
  ASSERT_TRUE(extDashRes.has_value()) << extDashRes.error();
  EXPECT_THAT(extDashRes->svg, HasSubstr("stroke-dasharray=\"3 2\""));
  EXPECT_THAT(extDashRes->svg, HasSubstr("stroke-dashoffset=\"1\""));
  const std::size_t secondPath = extDashRes->svg.find("M20 80");
  ASSERT_NE(secondPath, std::string::npos);
  const std::size_t secondPathEnd = extDashRes->svg.find("/>", secondPath);
  ASSERT_NE(secondPathEnd, std::string::npos);
  EXPECT_THAT(extDashRes->svg.substr(secondPath, secondPathEnd - secondPath),
              Not(HasSubstr("stroke-dasharray")));

  // 5. Indirect OCG names are cached/sanitized once, and direct OCG names charge a budget.
  const std::string punctName(256u, '!');
  std::string repeatedOcg;
  for (int i = 0; i < 6; ++i) {
    repeatedOcg.append("/OC /L1 BDC EMC ");
  }
  const std::string cachedOcgPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R /OCProperties << /OCGs [5 0 R] /D << /ON [5 0 R] >> >> >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] "
      "/Resources << /Properties << /L1 5 0 R >> >> /Contents 4 0 R >>",
      MakeStreamObj("", repeatedOcg),
      "<< /Type /OCG /Name (" + punctName + ") >>",
  });
  AiImportLimits tightOcgLimits;
  tightOcgLimits.maxSvgOutputBytes = 512u;
  auto cachedOcgRes = ConvertAiToSvg(ToBytes(cachedOcgPdf), tightOcgLimits);
  ASSERT_TRUE(cachedOcgRes.has_value()) << cachedOcgRes.error();
  EXPECT_THAT(cachedOcgRes->svg, HasSubstr("id=\"layer_\""));

  const std::string directOcgPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] "
      "/Resources << /Properties << /L1 << /Type /OCG /Name (" +
          punctName + ") >> >> >> /Contents 4 0 R >>",
      MakeStreamObj("", repeatedOcg),
  });
  auto directOcgRes = ConvertAiToSvg(ToBytes(directOcgPdf), tightOcgLimits);
  ASSERT_FALSE(directOcgRes.has_value());
  EXPECT_EQ(directOcgRes.error().code, AiImportErrorCode::LimitExceeded);
}

TEST(AiImportTest, CoversIndexedLutCalBudgetAndBfRangeWraparound) {
  // 1. /Indexed over a /Separation Type 4 tint transform evaluates via the 256-entry LUT.
  const std::string indexedPixels(64u, '\x00');
  const std::string indexedTintPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] "
      "/Resources << /XObject << /Im 5 0 R >> >> /Contents 4 0 R >>",
      MakeStreamObj("", "q 10 0 0 10 0 0 cm /Im Do Q\n"),
      MakeStreamObj("/Type /XObject /Subtype /Image /Width 8 /Height 8 /BitsPerComponent 8 "
                    "/ColorSpace [/Indexed [/Separation /Spot /DeviceRGB 6 0 R] 1 <00FF>]",
                    indexedPixels),
      MakeStreamObj("/FunctionType 4 /Domain [0 1] /Range [0 1 0 1 0 1]",
                    "{ dup 0.5 mul exch 1 exch sub 0.25 }"),
  });
  auto indexedTintRes = ConvertAiToSvg(ToBytes(indexedTintPdf));
  ASSERT_TRUE(indexedTintRes.has_value()) << indexedTintRes.error();
  EXPECT_THAT(indexedTintRes->svg, HasSubstr("data:image/png;base64,"));

  // 2. Repeated CalRGB /WhitePoint /Matrix /Gamma reads charge remainingFunctionValues_.
  std::string repeatSh;
  for (int i = 0; i < 400; ++i) {
    repeatSh.append("/SC sh ");
  }
  const std::string calBudgetPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] "
      "/Resources << /Shading << /SC << /ShadingType 2 "
      "/ColorSpace [/CalRGB << /WhitePoint [0.95047 1 1.08883] "
      "/Matrix [1 0 0 0 1 0 0 0 1] /Gamma [1 1 1] >>] "
      "/Coords [0 0 10 0] "
      "/Function << /FunctionType 2 /Domain [0 1] /C0 [0 0 0] /C1 [1 1 1] /N 1 >> >> >> >> "
      "/Contents 4 0 R >>",
      MakeStreamObj("", repeatSh),
  });
  AiImportLimits tightCalLimits;
  tightCalLimits.maxArrayElements = 8u;
  auto calBudgetRes = ConvertAiToSvg(ToBytes(calBudgetPdf), tightCalLimits);
  ASSERT_FALSE(calBudgetRes.has_value());
  EXPECT_EQ(calBudgetRes.error().code, AiImportErrorCode::LimitExceeded);

  // 3. beginbfrange ending at 0xFFFFFFFF does not wrap uint32_t and overwrite code 0.
  const std::string wrapCmap =
      "/CIDInit /ProcSet findresource begin\n"
      "1 beginbfchar\n<00000000> <005A>\nendbfchar\n"
      "1 beginbfrange\n<FFFFFFFF> <FFFFFFFF> [<0041> <0042>]\nendbfrange\n";
  const std::string wrapPdf = BuildClassicPdf({
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] "
      "/Resources << /Font << /F1 5 0 R >> >> /Contents 4 0 R >>",
      MakeStreamObj("", "BT /F1 12 Tf <00000000> Tj ET\n"),
      "<< /Type /Font /Subtype /Type0 /BaseFont /WrapTest /ToUnicode 6 0 R >>",
      MakeStreamObj("", wrapCmap),
  });
  auto wrapRes = ConvertAiToSvg(ToBytes(wrapPdf));
  ASSERT_TRUE(wrapRes.has_value()) << wrapRes.error();
  EXPECT_THAT(wrapRes->svg, HasSubstr(">Z</text>"));
  EXPECT_THAT(wrapRes->svg, Not(HasSubstr(">B</text>")));
}

}  // namespace
}  // namespace donner::editor::ai_import
