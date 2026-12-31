#include "donner/editor/EditorImportDispatch.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace donner::editor {
namespace {

using ::testing::ElementsAre;
using ::testing::HasSubstr;

std::vector<uint8_t> ToBytes(std::string_view text) {
  return std::vector<uint8_t>(text.begin(), text.end());
}

std::vector<uint8_t> MakeMinimalRgbPsd2x2() {
  std::vector<uint8_t> out;
  auto pushU16 = [&out](uint16_t v) {
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFU));
    out.push_back(static_cast<uint8_t>(v & 0xFFU));
  };
  auto pushU32 = [&out](uint32_t v) {
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFFU));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFFU));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFU));
    out.push_back(static_cast<uint8_t>(v & 0xFFU));
  };
  out.insert(out.end(), {'8', 'B', 'P', 'S'});
  pushU16(1);
  for (int i = 0; i < 6; ++i) {
    out.push_back(0);
  }
  pushU16(3);
  pushU32(2);
  pushU32(2);
  pushU16(8);
  pushU16(3);
  pushU32(0);
  pushU32(0);
  pushU32(0);
  pushU16(0);
  const std::array<uint8_t, 4> reds = {255, 0, 0, 255};
  const std::array<uint8_t, 4> greens = {0, 255, 0, 255};
  const std::array<uint8_t, 4> blues = {0, 0, 255, 0};
  out.insert(out.end(), reds.begin(), reds.end());
  out.insert(out.end(), greens.begin(), greens.end());
  out.insert(out.end(), blues.begin(), blues.end());
  return out;
}

TEST(EditorImportDispatchTest, DetectsFormatByMagicAndExtension) {
  const std::vector<uint8_t> psd = MakeMinimalRgbPsd2x2();
  EXPECT_EQ(EditorImportDispatch::detectFormat(psd, "renamed.svg"), EditorImportFormat::Psd);

  const std::vector<uint8_t> pdf = ToBytes("%PDF-1.7\n");
  EXPECT_EQ(EditorImportDispatch::detectFormat(pdf, "drawing.bin"), EditorImportFormat::Ai);

  EXPECT_EQ(EditorImportDispatch::detectFormat(ToBytes("<svg/>"), "art.SVG"),
            EditorImportFormat::Svg);
  EXPECT_EQ(EditorImportDispatch::detectFormat(ToBytes("{}"), "anim.lottie"),
            EditorImportFormat::Lottie);
  EXPECT_EQ(EditorImportDispatch::detectFormat(ToBytes("{}"), "anim.json"),
            EditorImportFormat::Lottie);
  EXPECT_EQ(EditorImportDispatch::detectFormat(ToBytes("junk"), "file.psd"),
            EditorImportFormat::Psd);
  EXPECT_EQ(EditorImportDispatch::detectFormat(ToBytes("junk"), "file.ai"), EditorImportFormat::Ai);
}

TEST(EditorImportDispatchTest, SvgPassThroughAdoptsSaveTarget) {
  const EditorImportDispatch dispatch;
  const std::vector<uint8_t> svg = ToBytes("<svg xmlns=\"http://www.w3.org/2000/svg\"/>");
  const auto result = dispatch.importBytes(svg, "sample.svg");
  ASSERT_TRUE(result.has_value()) << result.error().message;
  EXPECT_EQ(result->format, EditorImportFormat::Svg);
  EXPECT_TRUE(result->adoptsSaveTarget);
  EXPECT_EQ(result->svg, "<svg xmlns=\"http://www.w3.org/2000/svg\"/>");
}

TEST(EditorImportDispatchTest, UnregisteredNonSvgFormatsFailClosedWithoutSvgFallback) {
  const EditorImportDispatch dispatch;
  for (const auto& [name, expectedFormat] :
       std::array<std::pair<std::string_view, EditorImportFormat>, 3>{{
           {"art.psd", EditorImportFormat::Psd},
           {"art.ai", EditorImportFormat::Ai},
           {"anim.lottie", EditorImportFormat::Lottie},
       }}) {
    const auto result = dispatch.importBytes(ToBytes("<svg/>"), name);
    ASSERT_FALSE(result.has_value());
    EXPECT_EQ(result.error().format, expectedFormat);
    EXPECT_THAT(result.error().message, HasSubstr("not enabled"));
  }
}

std::vector<uint8_t> MakeMinimalAiPdf(std::string_view extraTrailer = "") {
  const std::string content = "/OC /L1 BDC /Sh1 sh 0 0 10 10 re f EMC\n";
  const std::vector<std::string> objects = {
      "<< /Type /Catalog /Pages 2 0 R /OCProperties << /OCGs [5 0 R] >> >>",
      "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] "
      "/Resources << /Properties << /L1 5 0 R >> /Shading << /Sh1 6 0 R >> >> /Contents 4 0 R >>",
      "<< /Length " + std::to_string(content.size()) + " >>\nstream\n" + content + "\nendstream",
      "<< /Type /OCG /Name (Artwork) >>",
      "<< /ShadingType 2 /ColorSpace /DeviceRGB /Coords [0 0 100 0] "
      "/Function << /FunctionType 2 /Domain [0 1] /C0 [1 0 0] /C1 [0 0 1] /N 1 >> >>",
  };
  std::string pdf = "%PDF-1.6\n";
  std::vector<std::size_t> offsets = {0u};
  for (std::size_t i = 0u; i < objects.size(); ++i) {
    offsets.push_back(pdf.size());
    pdf += std::to_string(i + 1u) + " 0 obj\n" + objects[i] + "\nendobj\n";
  }
  const std::size_t xrefOffset = pdf.size();
  pdf += "xref\n0 " + std::to_string(objects.size() + 1u) + "\n0000000000 65535 f \n";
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
  return ToBytes(pdf);
}

TEST(EditorImportDispatchTest, DefaultDispatchImportsAiWithoutAdoptingSaveTarget) {
  const std::vector<uint8_t> ai = MakeMinimalAiPdf();
  const auto result = DefaultEditorImportDispatch().importBytes(ai, "logo.ai");
  ASSERT_TRUE(result.has_value()) << result.error().message;
  EXPECT_EQ(result->format, EditorImportFormat::Ai);
  EXPECT_FALSE(result->adoptsSaveTarget);
  EXPECT_THAT(result->svg, HasSubstr("<svg "));
  EXPECT_THAT(result->svg, HasSubstr("id=\"Artwork\""));
  EXPECT_THAT(result->svg, HasSubstr("<linearGradient"));
}

TEST(EditorImportDispatchTest, DefaultDispatchRejectsLegacyPsAndEncryptedAiWithoutSvgFallback) {
  const std::vector<uint8_t> ps = ToBytes("%!PS-Adobe-3.0\n%%Creator: Adobe Illustrator(R) 8.0\n");
  const auto psResult = DefaultEditorImportDispatch().importBytes(ps, "legacy.ai");
  ASSERT_FALSE(psResult.has_value());
  EXPECT_EQ(psResult.error().format, EditorImportFormat::Ai);
  EXPECT_THAT(psResult.error().message, HasSubstr("PDF compatibility"));

  const std::vector<uint8_t> encrypted = MakeMinimalAiPdf("/Encrypt 1 0 R");
  const auto encResult = DefaultEditorImportDispatch().importBytes(encrypted, "locked.ai");
  ASSERT_FALSE(encResult.has_value());
  EXPECT_EQ(encResult.error().format, EditorImportFormat::Ai);
  EXPECT_THAT(encResult.error().message, HasSubstr("Encrypted"));
}

TEST(EditorImportDispatchTest, LargeDocumentPsbFilesGetAClearError) {
  std::vector<uint8_t> psb = MakeMinimalRgbPsd2x2();
  psb[5] = 2;
  const auto result = DefaultEditorImportDispatch().importBytes(psb, "art.psb");
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().format, EditorImportFormat::Psd);
  EXPECT_THAT(result.error().message, testing::HasSubstr("PSB"));
}

TEST(EditorImportDispatchTest, DefaultDispatchImportsPsdWithoutAdoptingSaveTarget) {
  const std::vector<uint8_t> psd = MakeMinimalRgbPsd2x2();
  const auto result = DefaultEditorImportDispatch().importBytes(psd, "canvas.psd");
  ASSERT_TRUE(result.has_value()) << result.error().message;
  EXPECT_EQ(result->format, EditorImportFormat::Psd);
  EXPECT_FALSE(result->adoptsSaveTarget);
  EXPECT_THAT(result->svg, HasSubstr("<svg "));
  EXPECT_THAT(result->svg, HasSubstr("data:image/png;base64,"));
}

TEST(EditorImportDispatchTest, CustomNonSvgHandlerCannotAdoptSaveTarget) {
  EditorImportDispatch dispatch;
  dispatch.registerHandler(
      EditorImportFormat::Ai,
      [](std::span<const uint8_t>,
         std::string_view) -> Expected<EditorImportedDocument, EditorImportError> {
        return EditorImportedDocument{
            .format = EditorImportFormat::Svg,
            .svg = "<svg/>",
            .warnings = {"minor note"},
            .adoptsSaveTarget = true,
        };
      });
  EXPECT_TRUE(dispatch.hasHandler(EditorImportFormat::Ai));
  const auto result = dispatch.importBytes(ToBytes("%PDF-1.7"), "logo.ai");
  ASSERT_TRUE(result.has_value()) << result.error().message;
  EXPECT_EQ(result->format, EditorImportFormat::Ai);
  EXPECT_FALSE(result->adoptsSaveTarget);
  EXPECT_THAT(result->warnings, ElementsAre("minor note"));
}

TEST(EditorImportDispatchTest, RejectsOversizedConvertedSvgFromHandler) {
  EditorImportDispatch dispatch;
  dispatch.registerHandler(
      EditorImportFormat::Ai,
      [](std::span<const uint8_t>,
         std::string_view) -> Expected<EditorImportedDocument, EditorImportError> {
        return EditorImportedDocument{
            .format = EditorImportFormat::Ai,
            .svg = std::string(17ULL * 1024 * 1024, 'a'),
        };
      });
  const auto result = dispatch.importBytes(ToBytes("%PDF-1.7"), "huge.ai");
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().format, EditorImportFormat::Ai);
  EXPECT_THAT(result.error().message, HasSubstr("maximum supported size"));
}

TEST(EditorImportDispatchTest, FormatImportWarningsSummaryHandlesEmptySingularAndTruncation) {
  EXPECT_TRUE(FormatImportWarningsSummary({}).empty());

  const std::vector<std::string> single = {"only"};
  EXPECT_EQ(FormatImportWarningsSummary(single), "Imported with 1 warning:\n- only");

  const std::vector<std::string> warnings = {"w1", "w2", "w3"};
  const std::string summary = FormatImportWarningsSummary(warnings, 2);
  EXPECT_THAT(summary, HasSubstr("3 warnings:"));
  EXPECT_THAT(summary, HasSubstr("- w1"));
  EXPECT_THAT(summary, HasSubstr("- w2"));
  EXPECT_THAT(summary, HasSubstr("... and 1 more."));
}

}  // namespace
}  // namespace donner::editor
