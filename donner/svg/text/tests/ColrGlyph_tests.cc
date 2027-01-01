#include "donner/svg/text/ColrGlyph.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <vector>

#include "donner/base/EcsRegistry.h"
#include "donner/svg/resources/FontManager.h"
#include "donner/svg/text/tests/SfntTableTestUtils.h"

namespace donner::svg {
namespace {

using ::testing::DoubleNear;
using ::testing::Eq;
using ::testing::Optional;
using ::testing::SizeIs;

std::vector<std::uint8_t> BaseFontBytes() {
  Registry registry;
  FontManager manager(registry);
  const FontHandle fallback = manager.fallbackFont();
  const auto data = manager.fontData(fallback);
  return std::vector<std::uint8_t>(data.begin(), data.end());
}

std::vector<std::uint8_t> BuildCpalTable(const std::vector<css::RGBA>& colors) {
  std::vector<std::uint8_t> table;
  tests::AppendBe16(table, 0u);                                         // version
  tests::AppendBe16(table, static_cast<std::uint16_t>(colors.size()));  // numPaletteEntries
  tests::AppendBe16(table, 1u);                                         // numPalettes
  tests::AppendBe16(table, static_cast<std::uint16_t>(colors.size()));  // numColorRecords
  tests::AppendBe32(table, 14u);                                        // colorRecordsArrayOffset
  tests::AppendBe16(table, 0u);                                         // colorRecordIndices[0]
  for (const css::RGBA& c : colors) {
    table.push_back(c.b);
    table.push_back(c.g);
    table.push_back(c.r);
    table.push_back(c.a);
  }
  return table;
}

std::vector<std::uint8_t> BuildColrV0Table(
    std::uint16_t baseGlyph, const std::vector<std::pair<std::uint16_t, std::uint16_t>>& layers) {
  std::vector<std::uint8_t> table;
  tests::AppendBe16(table, 0u);                                         // version 0
  tests::AppendBe16(table, 1u);                                         // numBaseGlyphRecords
  tests::AppendBe32(table, 14u);                                        // baseGlyphRecordsOffset
  tests::AppendBe32(table, 20u);                                        // layerRecordsOffset
  tests::AppendBe16(table, static_cast<std::uint16_t>(layers.size()));  // numLayerRecords

  // BaseGlyphRecord (6 bytes)
  tests::AppendBe16(table, baseGlyph);
  tests::AppendBe16(table, 0u);
  tests::AppendBe16(table, static_cast<std::uint16_t>(layers.size()));

  // LayerRecords (4 bytes each)
  for (const auto& [layerGlyph, paletteIndex] : layers) {
    tests::AppendBe16(table, layerGlyph);
    tests::AppendBe16(table, paletteIndex);
  }
  return table;
}

void AppendBe24(std::vector<std::uint8_t>& out, std::uint32_t value) {
  out.push_back(static_cast<std::uint8_t>((value >> 16u) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((value >> 8u) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>(value & 0xFFu));
}

TEST(ColrGlyphTest, ResolvesColrV0LayersAndForegroundColor) {
  std::vector<std::uint8_t> fontBytes = BaseFontBytes();
  ASSERT_FALSE(fontBytes.empty());

  const std::vector<std::uint8_t> cpal = BuildCpalTable({
      css::RGBA(0xFF, 0x00, 0x00, 0xFF),
      css::RGBA(0x00, 0x80, 0xFF, 0xCC),
  });
  const std::vector<std::uint8_t> colr = BuildColrV0Table(1u, {{2u, 0u}, {3u, 0xFFFFu}, {4u, 1u}});
  fontBytes = tests::WithSfntTable(fontBytes, "CPAL", cpal);
  fontBytes = tests::WithSfntTable(fontBytes, "COLR", colr);

  Registry registry;
  FontManager manager(registry);
  const FontHandle font = manager.loadFontData(fontBytes, FontDataTrust::Untrusted);
  ASSERT_TRUE(static_cast<bool>(font));

  const auto layers = QueryColrGlyphLayers(manager, font, 1);
  ASSERT_TRUE(layers.has_value());
  ASSERT_THAT(*layers, SizeIs(3u));
  EXPECT_EQ((*layers)[0].glyphIndex, 2);
  EXPECT_THAT((*layers)[0].color, Optional(Eq(css::RGBA(0xFF, 0x00, 0x00, 0xFF))));
  EXPECT_EQ((*layers)[1].glyphIndex, 3);
  EXPECT_EQ((*layers)[1].color, std::nullopt);
  EXPECT_EQ((*layers)[2].glyphIndex, 4);
  EXPECT_THAT((*layers)[2].color, Optional(Eq(css::RGBA(0x00, 0x80, 0xFF, 0xCC))));

  // Non-COLR glyph returns nullopt.
  EXPECT_EQ(QueryColrGlyphLayers(manager, font, 2), std::nullopt);
}

TEST(ColrGlyphTest, ResolvesColrV1TranslatedSolidLayer) {
  std::vector<std::uint8_t> fontBytes = BaseFontBytes();
  ASSERT_FALSE(fontBytes.empty());

  const std::vector<std::uint8_t> cpal = BuildCpalTable({css::RGBA(0x10, 0xA0, 0x20, 0xFF)});
  // COLR v1 header (34 bytes) + BaseGlyphList at 34 + PaintTranslate at 44 + PaintGlyph at 52 +
  // PaintSolid at 58.
  std::vector<std::uint8_t> colr;
  tests::AppendBe16(colr, 1u);   // version 1
  tests::AppendBe16(colr, 0u);   // numBaseGlyphRecords
  tests::AppendBe32(colr, 0u);   // baseGlyphRecordsOffset
  tests::AppendBe32(colr, 0u);   // layerRecordsOffset
  tests::AppendBe16(colr, 0u);   // numLayerRecords
  tests::AppendBe32(colr, 34u);  // baseGlyphListOffset
  tests::AppendBe32(colr, 0u);   // layerListOffset
  tests::AppendBe32(colr, 0u);   // clipListOffset
  tests::AppendBe32(colr, 0u);   // varIdxMapOffset
  tests::AppendBe32(colr, 0u);   // itemVariationStoreOffset
  ASSERT_EQ(colr.size(), 34u);

  // BaseGlyphList (10 bytes: numRecords=1, glyphID=1, paintOffset=10 -> absolute 44)
  tests::AppendBe32(colr, 1u);
  tests::AppendBe16(colr, 1u);
  tests::AppendBe32(colr, 10u);
  ASSERT_EQ(colr.size(), 44u);

  // PaintTranslate (format 14, 8 bytes): relOffset=8 -> PaintGlyph at 52, dx=100, dy=-50
  colr.push_back(14u);
  AppendBe24(colr, 8u);
  tests::AppendBe16(colr, 100u);
  tests::AppendBe16(colr, static_cast<std::uint16_t>(-50));
  ASSERT_EQ(colr.size(), 52u);

  // PaintGlyph (format 10, 6 bytes): relOffset=6 -> PaintSolid at 58, glyphID=2
  colr.push_back(10u);
  AppendBe24(colr, 6u);
  tests::AppendBe16(colr, 2u);
  ASSERT_EQ(colr.size(), 58u);

  // PaintSolid (format 2, 5 bytes): paletteIndex=0, alpha=0x4000 (1.0 in F2DOT14)
  colr.push_back(2u);
  tests::AppendBe16(colr, 0u);
  tests::AppendBe16(colr, 0x4000u);

  fontBytes = tests::WithSfntTable(fontBytes, "CPAL", cpal);
  fontBytes = tests::WithSfntTable(fontBytes, "COLR", colr);

  Registry registry;
  FontManager manager(registry);
  const FontHandle font = manager.loadFontData(fontBytes, FontDataTrust::Untrusted);
  ASSERT_TRUE(static_cast<bool>(font));

  const auto layers = QueryColrGlyphLayers(manager, font, 1);
  ASSERT_TRUE(layers.has_value());
  ASSERT_THAT(*layers, SizeIs(1u));
  EXPECT_EQ((*layers)[0].glyphIndex, 2);
  EXPECT_THAT((*layers)[0].color, Optional(Eq(css::RGBA(0x10, 0xA0, 0x20, 0xFF))));
  EXPECT_DOUBLE_EQ((*layers)[0].glyphFromLayer.data[4], 100.0);
  EXPECT_DOUBLE_EQ((*layers)[0].glyphFromLayer.data[5], -50.0);
}

TEST(ColrGlyphTest, RejectsOutOfRangePaletteIndex) {
  std::vector<std::uint8_t> fontBytes = BaseFontBytes();
  ASSERT_FALSE(fontBytes.empty());

  const std::vector<std::uint8_t> cpal = BuildCpalTable({css::RGBA(0xFF, 0x00, 0x00, 0xFF)});
  const std::vector<std::uint8_t> colr = BuildColrV0Table(1u, {{2u, 5u}});
  fontBytes = tests::WithSfntTable(fontBytes, "CPAL", cpal);
  fontBytes = tests::WithSfntTable(fontBytes, "COLR", colr);

  Registry registry;
  FontManager manager(registry);
  const FontHandle font = manager.loadFontData(fontBytes, FontDataTrust::Untrusted);
  ASSERT_TRUE(static_cast<bool>(font));
  EXPECT_EQ(QueryColrGlyphLayers(manager, font, 1), std::nullopt);
}

std::vector<std::uint8_t> BuildColrV1Header(std::uint32_t baseGlyphListOffset,
                                            std::uint32_t layerListOffset) {
  std::vector<std::uint8_t> colr;
  tests::AppendBe16(colr, 1u);
  tests::AppendBe16(colr, 0u);
  tests::AppendBe32(colr, 0u);
  tests::AppendBe32(colr, 0u);
  tests::AppendBe16(colr, 0u);
  tests::AppendBe32(colr, baseGlyphListOffset);
  tests::AppendBe32(colr, layerListOffset);
  tests::AppendBe32(colr, 0u);
  tests::AppendBe32(colr, 0u);
  tests::AppendBe32(colr, 0u);
  return colr;
}

TEST(ColrGlyphTest, RejectsCyclicPaintColrGlyph) {
  std::vector<std::uint8_t> fontBytes = BaseFontBytes();
  ASSERT_FALSE(fontBytes.empty());
  const std::vector<std::uint8_t> cpal = BuildCpalTable({css::RGBA(0xFF, 0x00, 0x00, 0xFF)});
  std::vector<std::uint8_t> colr = BuildColrV1Header(34u, 0u);
  // BaseGlyphList: 1 record for glyph 1 -> PaintColrGlyph(1) at offset 44.
  tests::AppendBe32(colr, 1u);
  tests::AppendBe16(colr, 1u);
  tests::AppendBe32(colr, 10u);
  colr.push_back(11u);
  tests::AppendBe16(colr, 1u);
  fontBytes = tests::WithSfntTable(fontBytes, "CPAL", cpal);
  fontBytes = tests::WithSfntTable(fontBytes, "COLR", colr);
  Registry registry;
  FontManager manager(registry);
  const FontHandle font = manager.loadFontData(fontBytes, FontDataTrust::Untrusted);
  ASSERT_TRUE(static_cast<bool>(font));
  EXPECT_EQ(QueryColrGlyphLayers(manager, font, 1), std::nullopt);
}

TEST(ColrGlyphTest, RejectsCyclicPaintTransform) {
  std::vector<std::uint8_t> fontBytes = BaseFontBytes();
  ASSERT_FALSE(fontBytes.empty());
  const std::vector<std::uint8_t> cpal = BuildCpalTable({css::RGBA(0xFF, 0x00, 0x00, 0xFF)});
  std::vector<std::uint8_t> colr = BuildColrV1Header(34u, 0u);
  tests::AppendBe32(colr, 1u);
  tests::AppendBe16(colr, 1u);
  tests::AppendBe32(colr, 10u);
  // PaintTransform (format 12): self-loop rel=0, affine at +7 (identity).
  colr.push_back(12u);
  AppendBe24(colr, 0u);
  AppendBe24(colr, 7u);
  tests::AppendBe32(colr, 0x00010000u);
  tests::AppendBe32(colr, 0u);
  tests::AppendBe32(colr, 0u);
  tests::AppendBe32(colr, 0x00010000u);
  tests::AppendBe32(colr, 0u);
  tests::AppendBe32(colr, 0u);
  fontBytes = tests::WithSfntTable(fontBytes, "CPAL", cpal);
  fontBytes = tests::WithSfntTable(fontBytes, "COLR", colr);
  Registry registry;
  FontManager manager(registry);
  const FontHandle font = manager.loadFontData(fontBytes, FontDataTrust::Untrusted);
  ASSERT_TRUE(static_cast<bool>(font));
  EXPECT_EQ(QueryColrGlyphLayers(manager, font, 1), std::nullopt);
}

TEST(ColrGlyphTest, RejectsExponentialPaintLayersDagAndZeroCount) {
  std::vector<std::uint8_t> fontBytes = BaseFontBytes();
  ASSERT_FALSE(fontBytes.empty());
  const std::vector<std::uint8_t> cpal = BuildCpalTable({css::RGBA(0xFF, 0x00, 0x00, 0xFF)});
  // Layout: header(34) + BaseGlyphList(10) + LayerList.
  // LayerList has 2 + 13*2 + 1 = 29 entries:
  //   [0]: valid PaintGlyph(2) -> PaintSolid(0, 1.0)
  //   [1]: root of binary diamond DAG (depth 13, 2^14-1 = 16383 visits ending at numLayers=0)
  //   [2*k, 2*k+1]: both point to level k+1 node; level 13 has numLayers=0.
  constexpr std::uint32_t kLevels = 13u;
  constexpr std::uint32_t kLayerListOff = 44u;
  constexpr std::uint32_t kNumLayerEntries = 2u + kLevels * 2u;
  std::vector<std::uint8_t> colr = BuildColrV1Header(34u, kLayerListOff);
  // BaseGlyphList: glyph 1 -> PaintColrLayers(numLayers=2, firstLayer=0) placed after LayerList.
  const std::uint32_t kPayloadStart = kLayerListOff + 4u + kNumLayerEntries * 4u;
  tests::AppendBe32(colr, 1u);
  tests::AppendBe16(colr, 1u);
  tests::AppendBe32(colr, kPayloadStart - 34u);
  ASSERT_EQ(colr.size(), kLayerListOff);

  std::vector<std::uint8_t> payload;
  auto emitLayersNode = [&](std::uint8_t count, std::uint32_t first) {
    const std::uint32_t rel =
        kPayloadStart - kLayerListOff + static_cast<std::uint32_t>(payload.size());
    payload.push_back(1u);
    payload.push_back(count);
    tests::AppendBe32(payload, first);
    return rel;
  };
  const std::uint32_t solidRel =
      kPayloadStart - kLayerListOff + static_cast<std::uint32_t>(payload.size());
  payload.push_back(10u);
  AppendBe24(payload, 6u);
  tests::AppendBe16(payload, 2u);
  payload.push_back(2u);
  tests::AppendBe16(payload, 0u);
  tests::AppendBe16(payload, 0x4000u);

  std::vector<std::uint32_t> levelRels(kLevels + 1u);
  for (std::uint32_t lvl = 0; lvl < kLevels; ++lvl) {
    levelRels[lvl] = emitLayersNode(2u, 2u + lvl * 2u);
  }
  levelRels[kLevels] = emitLayersNode(0u, 0u);

  tests::AppendBe32(colr, kNumLayerEntries);
  tests::AppendBe32(colr, solidRel);
  tests::AppendBe32(colr, levelRels[0]);
  for (std::uint32_t lvl = 0; lvl < kLevels; ++lvl) {
    tests::AppendBe32(colr, levelRels[lvl + 1u]);
    tests::AppendBe32(colr, levelRels[lvl + 1u]);
  }
  ASSERT_EQ(colr.size(), kPayloadStart);
  const std::uint32_t rootRel = static_cast<std::uint32_t>(colr.size() + payload.size()) - 34u;
  colr[34u + 6u] = static_cast<std::uint8_t>((rootRel >> 24u) & 0xFFu);
  colr[34u + 7u] = static_cast<std::uint8_t>((rootRel >> 16u) & 0xFFu);
  colr[34u + 8u] = static_cast<std::uint8_t>((rootRel >> 8u) & 0xFFu);
  colr[34u + 9u] = static_cast<std::uint8_t>(rootRel & 0xFFu);
  colr.insert(colr.end(), payload.begin(), payload.end());
  colr.push_back(1u);
  colr.push_back(2u);
  tests::AppendBe32(colr, 0u);

  fontBytes = tests::WithSfntTable(fontBytes, "CPAL", cpal);
  fontBytes = tests::WithSfntTable(fontBytes, "COLR", colr);
  Registry registry;
  FontManager manager(registry);
  const FontHandle font = manager.loadFontData(fontBytes, FontDataTrust::Untrusted);
  ASSERT_TRUE(static_cast<bool>(font));
  EXPECT_EQ(QueryColrGlyphLayers(manager, font, 1), std::nullopt);
}

TEST(ColrGlyphTest, RejectsPaintColrLayersFirstLayerOverflow) {
  std::vector<std::uint8_t> fontBytes = BaseFontBytes();
  ASSERT_FALSE(fontBytes.empty());
  const std::vector<std::uint8_t> cpal = BuildCpalTable({css::RGBA(0xFF, 0x00, 0x00, 0xFF)});
  std::vector<std::uint8_t> colr = BuildColrV1Header(34u, 44u);
  tests::AppendBe32(colr, 1u);
  tests::AppendBe16(colr, 1u);
  tests::AppendBe32(colr, 18u);  // root at 52
  // LayerList at 44: numLayers = 1, entry[0] = 0.
  tests::AppendBe32(colr, 1u);
  tests::AppendBe32(colr, 0u);
  // PaintColrLayers at 52: numLayers = 1, firstLayer = 0xFFFFFFFFu (wraps 32-bit addition).
  colr.push_back(1u);
  colr.push_back(1u);
  tests::AppendBe32(colr, 0xFFFFFFFFu);
  fontBytes = tests::WithSfntTable(fontBytes, "CPAL", cpal);
  fontBytes = tests::WithSfntTable(fontBytes, "COLR", colr);
  Registry registry;
  FontManager manager(registry);
  const FontHandle font = manager.loadFontData(fontBytes, FontDataTrust::Untrusted);
  ASSERT_TRUE(static_cast<bool>(font));
  EXPECT_EQ(QueryColrGlyphLayers(manager, font, 1), std::nullopt);
}

TEST(ColrGlyphTest, RejectsExcessivePaintDepth) {
  std::vector<std::uint8_t> fontBytes = BaseFontBytes();
  ASSERT_FALSE(fontBytes.empty());
  const std::vector<std::uint8_t> cpal = BuildCpalTable({css::RGBA(0xFF, 0x00, 0x00, 0xFF)});
  std::vector<std::uint8_t> colr = BuildColrV1Header(34u, 0u);
  tests::AppendBe32(colr, 1u);
  tests::AppendBe16(colr, 1u);
  tests::AppendBe32(colr, 10u);
  for (int i = 0; i < 17; ++i) {
    colr.push_back(14u);  // PaintTranslate (8 bytes)
    AppendBe24(colr, 8u);
    tests::AppendBe16(colr, 1u);
    tests::AppendBe16(colr, 0u);
  }
  colr.push_back(10u);
  AppendBe24(colr, 6u);
  tests::AppendBe16(colr, 2u);
  colr.push_back(2u);
  tests::AppendBe16(colr, 0u);
  tests::AppendBe16(colr, 0x4000u);
  fontBytes = tests::WithSfntTable(fontBytes, "CPAL", cpal);
  fontBytes = tests::WithSfntTable(fontBytes, "COLR", colr);
  Registry registry;
  FontManager manager(registry);
  const FontHandle font = manager.loadFontData(fontBytes, FontDataTrust::Untrusted);
  ASSERT_TRUE(static_cast<bool>(font));
  EXPECT_EQ(QueryColrGlyphLayers(manager, font, 1), std::nullopt);
}

TEST(ColrGlyphTest, RejectsExcessiveLayerCount) {
  std::vector<std::uint8_t> fontBytes = BaseFontBytes();
  ASSERT_FALSE(fontBytes.empty());
  const std::vector<std::uint8_t> cpal = BuildCpalTable({css::RGBA(0xFF, 0x00, 0x00, 0xFF)});
  std::vector<std::pair<std::uint16_t, std::uint16_t>> tooMany(1025u, {2u, 0u});
  const std::vector<std::uint8_t> colr = BuildColrV0Table(1u, tooMany);
  fontBytes = tests::WithSfntTable(fontBytes, "CPAL", cpal);
  fontBytes = tests::WithSfntTable(fontBytes, "COLR", colr);
  Registry registry;
  FontManager manager(registry);
  const FontHandle font = manager.loadFontData(fontBytes, FontDataTrust::Untrusted);
  ASSERT_TRUE(static_cast<bool>(font));
  EXPECT_EQ(QueryColrGlyphLayers(manager, font, 1), std::nullopt);
}

TEST(ColrGlyphTest, RejectsHugeWidthDiamondDagWithinBudget) {
  std::vector<std::uint8_t> fontBytes = BaseFontBytes();
  ASSERT_FALSE(fontBytes.empty());
  const std::vector<std::uint8_t> cpal = BuildCpalTable({css::RGBA(0xFF, 0x00, 0x00, 0xFF)});
  // 15 levels of PaintColrLayers(numLayers=255) ending at a PaintSolid leaf (255^15 paths).
  // The total visit cap (4096) must terminate immediately and return nullopt.
  constexpr std::uint32_t kLevels = 15u;
  constexpr std::uint32_t kFanout = 255u;
  constexpr std::uint32_t kLayerListOff = 44u;
  constexpr std::uint32_t kNumLayerEntries = kLevels * kFanout;
  std::vector<std::uint8_t> colr = BuildColrV1Header(34u, kLayerListOff);
  const std::uint32_t kPayloadStart = kLayerListOff + 4u + kNumLayerEntries * 4u;
  std::vector<std::uint8_t> payload;
  std::vector<std::uint32_t> levelRels(kLevels + 1u);
  for (std::uint32_t lvl = 0; lvl < kLevels; ++lvl) {
    levelRels[lvl] = kPayloadStart - kLayerListOff + static_cast<std::uint32_t>(payload.size());
    payload.push_back(1u);
    payload.push_back(static_cast<std::uint8_t>(kFanout));
    tests::AppendBe32(payload, lvl * kFanout);
  }
  levelRels[kLevels] = kPayloadStart - kLayerListOff + static_cast<std::uint32_t>(payload.size());
  payload.push_back(10u);
  AppendBe24(payload, 6u);
  tests::AppendBe16(payload, 2u);
  payload.push_back(2u);
  tests::AppendBe16(payload, 0u);
  tests::AppendBe16(payload, 0x4000u);

  const std::uint32_t rootRel = levelRels[0] + kLayerListOff - 34u;
  tests::AppendBe32(colr, 1u);
  tests::AppendBe16(colr, 1u);
  tests::AppendBe32(colr, rootRel);
  tests::AppendBe32(colr, kNumLayerEntries);
  for (std::uint32_t lvl = 0; lvl < kLevels; ++lvl) {
    for (std::uint32_t i = 0; i < kFanout; ++i) {
      tests::AppendBe32(colr, levelRels[lvl + 1u]);
    }
  }
  colr.insert(colr.end(), payload.begin(), payload.end());
  fontBytes = tests::WithSfntTable(fontBytes, "CPAL", cpal);
  fontBytes = tests::WithSfntTable(fontBytes, "COLR", colr);
  Registry registry;
  FontManager manager(registry);
  const FontHandle font = manager.loadFontData(fontBytes, FontDataTrust::Untrusted);
  ASSERT_TRUE(static_cast<bool>(font));
  EXPECT_EQ(QueryColrGlyphLayers(manager, font, 1), std::nullopt);
}

TEST(ColrGlyphTest, AppliesForegroundAlphaOnPaletteIndex0xFFFF) {
  std::vector<std::uint8_t> fontBytes = BaseFontBytes();
  ASSERT_FALSE(fontBytes.empty());
  const std::vector<std::uint8_t> cpal = BuildCpalTable({css::RGBA(0xFF, 0x00, 0x00, 0xFF)});
  std::vector<std::uint8_t> colr = BuildColrV1Header(34u, 0u);
  tests::AppendBe32(colr, 1u);
  tests::AppendBe16(colr, 1u);
  tests::AppendBe32(colr, 10u);
  colr.push_back(10u);
  AppendBe24(colr, 6u);
  tests::AppendBe16(colr, 2u);
  colr.push_back(2u);
  tests::AppendBe16(colr, 0xFFFFu);
  tests::AppendBe16(colr, 0x2000u);  // 0.5 in F2DOT14
  fontBytes = tests::WithSfntTable(fontBytes, "CPAL", cpal);
  fontBytes = tests::WithSfntTable(fontBytes, "COLR", colr);
  Registry registry;
  FontManager manager(registry);
  const FontHandle font = manager.loadFontData(fontBytes, FontDataTrust::Untrusted);
  ASSERT_TRUE(static_cast<bool>(font));
  const auto layers = QueryColrGlyphLayers(manager, font, 1);
  ASSERT_TRUE(layers.has_value());
  ASSERT_THAT(*layers, SizeIs(1u));
  EXPECT_EQ((*layers)[0].color, std::nullopt);
  EXPECT_DOUBLE_EQ((*layers)[0].foregroundAlpha, 0.5);
}

TEST(ColrGlyphTest, TransformInsidePaintGlyphLeavesOneColorAlone) {
  std::vector<std::uint8_t> fontBytes = BaseFontBytes();
  ASSERT_FALSE(fontBytes.empty());
  const std::vector<std::uint8_t> cpal = BuildCpalTable({css::RGBA(0x10, 0xA0, 0x20, 0xFF)});
  std::vector<std::uint8_t> colr = BuildColrV1Header(34u, 0u);
  tests::AppendBe32(colr, 1u);
  tests::AppendBe16(colr, 1u);
  tests::AppendBe32(colr, 10u);
  // PaintGlyph (6 bytes) -> PaintTranslate (8 bytes) -> PaintSolid (5 bytes): paint-only transform.
  colr.push_back(10u);
  AppendBe24(colr, 6u);
  tests::AppendBe16(colr, 2u);
  colr.push_back(14u);
  AppendBe24(colr, 8u);
  tests::AppendBe16(colr, 100u);
  tests::AppendBe16(colr, 0u);
  colr.push_back(2u);
  tests::AppendBe16(colr, 0u);
  tests::AppendBe16(colr, 0x4000u);
  fontBytes = tests::WithSfntTable(fontBytes, "CPAL", cpal);
  fontBytes = tests::WithSfntTable(fontBytes, "COLR", colr);
  Registry registry;
  FontManager manager(registry);
  const FontHandle font = manager.loadFontData(fontBytes, FontDataTrust::Untrusted);
  ASSERT_TRUE(static_cast<bool>(font));
  const auto layers = QueryColrGlyphLayers(manager, font, 1);
  ASSERT_THAT(layers, Optional(SizeIs(1u)));
  EXPECT_THAT(layers->front().glyphFromLayer.isIdentity(), testing::IsTrue())
      << "The transform is for the paint, not for the outline";
  EXPECT_THAT(layers->front().color, Optional(css::RGBA(0x10, 0xA0, 0x20, 0xFF)));
}

/// Query glyph 1 of a font in which glyphs 1 and 3 are glyph 2 in one color, with a clip list.
/// @param clipList Content of the `ClipList` table.
/// @param glyphIndex Glyph to query.
std::optional<std::vector<ColrGlyphLayer>> QueryWithClipList(
    const std::vector<std::uint8_t>& clipList, int glyphIndex = 1) {
  std::vector<std::uint8_t> colr = BuildColrV1Header(34u, 0u);
  // The base glyph list takes 16 bytes, PaintGlyph 6 and PaintSolid 5, so the clip list is at 61.
  colr[25u] = 61u;
  tests::AppendBe32(colr, 2u);
  for (const std::uint16_t glyph : {1u, 3u}) {
    tests::AppendBe16(colr, glyph);
    tests::AppendBe32(colr, 16u);
  }
  colr.push_back(10u);
  AppendBe24(colr, 6u);
  tests::AppendBe16(colr, 2u);
  colr.push_back(2u);
  tests::AppendBe16(colr, 0u);
  tests::AppendBe16(colr, 0x4000u);
  EXPECT_THAT(colr, SizeIs(61u));
  colr.insert(colr.end(), clipList.begin(), clipList.end());

  std::vector<std::uint8_t> fontBytes = tests::WithSfntTable(
      BaseFontBytes(), "CPAL", BuildCpalTable({css::RGBA(0x10, 0xA0, 0x20, 0xFF)}));
  fontBytes = tests::WithSfntTable(fontBytes, "COLR", colr);
  Registry registry;
  FontManager manager(registry);
  const FontHandle font = manager.loadFontData(fontBytes, FontDataTrust::Untrusted);
  EXPECT_THAT(static_cast<bool>(font), testing::IsTrue());
  return QueryColrGlyphLayers(manager, font, glyphIndex);
}

/// Build a clip list with one box.
/// @param firstGlyph First glyph that the box belongs to.
/// @param lastGlyph Last glyph that the box belongs to.
/// @param box Left, bottom, right and top side.
/// @param boxFormat Format of the `ClipBox` table.
std::vector<std::uint8_t> BuildClipList(std::uint16_t firstGlyph, std::uint16_t lastGlyph,
                                        const std::array<std::int16_t, 4>& box,
                                        std::uint8_t boxFormat = 1u) {
  std::vector<std::uint8_t> clipList = {1u};
  tests::AppendBe32(clipList, 1u);
  tests::AppendBe16(clipList, firstGlyph);
  tests::AppendBe16(clipList, lastGlyph);
  AppendBe24(clipList, 12u);
  clipList.push_back(boxFormat);
  for (const std::int16_t side : box) {
    tests::AppendBe16(clipList, static_cast<std::uint16_t>(side));
  }
  return clipList;
}

/// Matches the layers of a color glyph with one layer that has the given clip box.
MATCHER_P(HasOneLayerWithClipBox, box, "") {
  std::vector<ColrClipBox> boxes;
  if (box) {
    boxes.push_back(ColrClipBox{*box, Transform2d()});
  }
  return arg.has_value() && arg->size() == 1u && (*arg)[0].glyphIndex == 2 &&
         (*arg)[0].clipBoxes == boxes;
}

TEST(ColrGlyphTest, ReadsClipBoxOfTheGlyph) {
  const std::optional<Box2d> box = Box2d(Vector2d(-10, -20), Vector2d(300, 400));
  const std::array<std::int16_t, 4> sides = {-10, -20, 300, 400};
  EXPECT_THAT(QueryWithClipList(BuildClipList(1u, 1u, sides)), HasOneLayerWithClipBox(box));
  EXPECT_THAT(QueryWithClipList(BuildClipList(0u, 5u, sides)), HasOneLayerWithClipBox(box));
  EXPECT_THAT(QueryWithClipList(BuildClipList(2u, 5u, sides)),
              HasOneLayerWithClipBox(std::optional<Box2d>()))
      << "The list has no box for glyph 1";
  EXPECT_THAT(QueryWithClipList({1u, 0u, 0u, 0u, 0u}),
              HasOneLayerWithClipBox(std::optional<Box2d>()))
      << "The list is empty";
}

TEST(ColrGlyphTest, FindsClipBoxAmongManyRecords) {
  std::vector<std::uint8_t> clipList = {1u};
  tests::AppendBe32(clipList, 4u);
  for (const std::uint16_t glyph : {0u, 1u, 3u, 7u}) {
    tests::AppendBe16(clipList, glyph);
    tests::AppendBe16(clipList, glyph);
    AppendBe24(clipList, 33u + 9u * glyph);
  }
  for (std::uint16_t glyph = 0; glyph < 8u; ++glyph) {
    clipList.push_back(1u);
    for (const std::uint16_t side : {0u, 0u, 100u + glyph, 200u}) {
      tests::AppendBe16(clipList, side);
    }
  }
  EXPECT_THAT(QueryWithClipList(clipList, 1),
              HasOneLayerWithClipBox(std::optional(Box2d(Vector2d(0, 0), Vector2d(101, 200)))));
  EXPECT_THAT(QueryWithClipList(clipList, 3),
              HasOneLayerWithClipBox(std::optional(Box2d(Vector2d(0, 0), Vector2d(103, 200)))));
}

TEST(ColrGlyphTest, RejectsMalformedClipLists) {
  const std::array<std::int16_t, 4> sides = {0, 0, 300, 400};
  const std::vector<std::uint8_t> valid = BuildClipList(1u, 1u, sides);
  ASSERT_THAT(QueryWithClipList(valid), testing::Ne(std::nullopt));
  for (std::size_t size = 0; size < valid.size(); ++size) {
    EXPECT_THAT(
        QueryWithClipList({valid.begin(), valid.begin() + static_cast<std::ptrdiff_t>(size)}),
        Eq(std::nullopt))
        << "Cut after " << size << " bytes";
  }

  std::vector<std::uint8_t> unknownFormat = valid;
  unknownFormat[0] = 2u;
  EXPECT_THAT(QueryWithClipList(unknownFormat), Eq(std::nullopt));
  std::vector<std::uint8_t> tooManyRecords = valid;
  std::fill_n(tooManyRecords.begin() + 1, 4, std::uint8_t{0xffu});
  EXPECT_THAT(QueryWithClipList(tooManyRecords), Eq(std::nullopt));
  EXPECT_THAT(QueryWithClipList(BuildClipList(1u, 1u, {300, 0, 0, 400})), Eq(std::nullopt));
  EXPECT_THAT(QueryWithClipList(BuildClipList(1u, 1u, {0, 400, 300, 0})), Eq(std::nullopt));
  EXPECT_THAT(QueryWithClipList(BuildClipList(1u, 1u, sides, /*boxFormat=*/2u)), Eq(std::nullopt))
      << "The box varies with the axes of the font";
}

/// Values of a `ColorStop` record: offset and alpha in units of 1/16384, and the palette index.
struct TestStop {
  std::int16_t offset = 0;
  std::uint16_t paletteIndex = 0;
  std::int16_t alpha = 0x4000;
};

constexpr css::RGBA kGreen(0x10, 0xA0, 0x20, 0xFF);
constexpr css::RGBA kBlue(0x20, 0x30, 0xF0, 0xFF);

/// Query a color glyph that is the outline of glyph 2 with a gradient.
/// @param format Format of the gradient table: 4 for linear, 6 for radial.
/// @param geometry Points and radii of the gradient table.
/// @param stops Color stops, whose palette is \ref kGreen and \ref kBlue.
/// @param extend Extend mode of the color line.
/// @param translate Offset of a `PaintTranslate` between the outline and the gradient.
/// @param[in,out] paintsRead Passed on to \ref QueryColrGlyphLayers.
std::optional<std::vector<ColrGlyphLayer>> QueryGradient(
    std::uint8_t format, const std::array<std::int16_t, 6>& geometry,
    const std::vector<TestStop>& stops, std::uint8_t extend = 0u,
    std::optional<std::array<std::int16_t, 2>> translate = std::nullopt,
    std::size_t* paintsRead = nullptr) {
  std::vector<std::uint8_t> colr = BuildColrV1Header(34u, 0u);
  tests::AppendBe32(colr, 1u);
  tests::AppendBe16(colr, 1u);
  tests::AppendBe32(colr, 10u);
  colr.push_back(10u);
  AppendBe24(colr, 6u);
  tests::AppendBe16(colr, 2u);
  if (translate) {
    colr.push_back(14u);
    AppendBe24(colr, 8u);
    tests::AppendBe16(colr, static_cast<std::uint16_t>((*translate)[0]));
    tests::AppendBe16(colr, static_cast<std::uint16_t>((*translate)[1]));
  }
  colr.push_back(format);
  AppendBe24(colr, 16u);
  for (const std::int16_t value : geometry) {
    tests::AppendBe16(colr, static_cast<std::uint16_t>(value));
  }
  colr.push_back(extend);
  tests::AppendBe16(colr, static_cast<std::uint16_t>(stops.size()));
  for (const TestStop& stop : stops) {
    tests::AppendBe16(colr, static_cast<std::uint16_t>(stop.offset));
    tests::AppendBe16(colr, stop.paletteIndex);
    tests::AppendBe16(colr, static_cast<std::uint16_t>(stop.alpha));
  }

  std::vector<std::uint8_t> fontBytes =
      tests::WithSfntTable(BaseFontBytes(), "CPAL", BuildCpalTable({kGreen, kBlue}));
  fontBytes = tests::WithSfntTable(fontBytes, "COLR", colr);
  Registry registry;
  FontManager manager(registry);
  const FontHandle font = manager.loadFontData(fontBytes, FontDataTrust::Untrusted);
  EXPECT_THAT(static_cast<bool>(font), testing::IsTrue());
  return QueryColrGlyphLayers(manager, font, 1, paintsRead);
}

/// The gradient of the only layer, or an empty gradient with a test failure.
InlineGradient OnlyGradient(const std::optional<std::vector<ColrGlyphLayer>>& layers) {
  if (!layers || layers->size() != 1u || !layers->front().gradient) {
    ADD_FAILURE() << "Expected one layer with a gradient";
    return {};
  }
  EXPECT_THAT(layers->front().glyphIndex, Eq(2));
  return *layers->front().gradient;
}

/// Matches a stop with an offset, a color and an opacity.
MATCHER_P3(StopIs, offset, color, opacity, "") {
  return std::abs(arg.offset - static_cast<float>(offset)) < 1e-6f && arg.color == color &&
         std::abs(arg.opacity - static_cast<float>(opacity)) < 1e-4f;
}

const std::vector<TestStop> kTwoStops = {{0, 0u}, {0x4000, 1u}};
constexpr std::array<std::int16_t, 6> kLinear = {0, 0, 100, 0, 0, 100};

/// Matches the result for a color glyph that paints nothing.
MATCHER(PaintsNothing, "") {
  return arg.has_value() && arg->empty();
}

TEST(ColrGlyphTest, ReadsLinearGradient) {
  const InlineGradient gradient =
      OnlyGradient(QueryGradient(4u, {10, 20, 110, 20, 10, 80}, kTwoStops));
  EXPECT_THAT(gradient.type, Eq(InlineGradient::Type::Linear));
  EXPECT_THAT(gradient.start, Eq(Vector2d(10, 20)));
  EXPECT_THAT(gradient.end, Eq(Vector2d(110, 20)));
  EXPECT_THAT(gradient.spreadMethod, Eq(GradientSpreadMethod::Pad));
  EXPECT_THAT(gradient.stops, testing::ElementsAre(StopIs(0.0, css::Color(kGreen), 1.0),
                                                   StopIs(1.0, css::Color(kBlue), 1.0)));
}

TEST(ColrGlyphTest, LinearGradientRunsAcrossItsThirdPoint) {
  // Lines of one color are parallel to the line from p0 to p2, which is at 45 degrees.
  const InlineGradient gradient =
      OnlyGradient(QueryGradient(4u, {0, 0, 100, 0, 50, 50}, kTwoStops));
  EXPECT_THAT(gradient.start, Eq(Vector2d(0, 0)));
  EXPECT_THAT(gradient.end.x, testing::DoubleNear(50, 1e-9));
  EXPECT_THAT(gradient.end.y, testing::DoubleNear(-50, 1e-9));
}

TEST(ColrGlyphTest, GradientStopsAreSortedAndScaled) {
  const InlineGradient gradient = OnlyGradient(
      QueryGradient(4u, kLinear, {{0x6000, 1u}, {0x2000, 0u}, {0x4000, 0xFFFFu, 0x2000}}, 1u));
  // The offsets are 0.5, 1 and 1.5, and the interval between them is what repeats.
  EXPECT_THAT(gradient.start, Eq(Vector2d(50, 0)));
  EXPECT_THAT(gradient.end, Eq(Vector2d(150, 0)));
  EXPECT_THAT(gradient.spreadMethod, Eq(GradientSpreadMethod::Repeat));
  EXPECT_THAT(gradient.stops,
              testing::ElementsAre(StopIs(0.0, css::Color(kGreen), 1.0),
                                   StopIs(0.5, css::Color(css::Color::CurrentColor()), 0.5),
                                   StopIs(1.0, css::Color(kBlue), 1.0)));
}

TEST(ColrGlyphTest, GradientWithOneStopHasOneColor) {
  const InlineGradient gradient = OnlyGradient(QueryGradient(4u, kLinear, {{0x2000, 1u}}, 2u));
  EXPECT_THAT(gradient.spreadMethod, Eq(GradientSpreadMethod::Pad));
  EXPECT_THAT(gradient.stops, testing::ElementsAre(StopIs(0.0, css::Color(kBlue), 1.0),
                                                   StopIs(1.0, css::Color(kBlue), 1.0)));
}

TEST(ColrGlyphTest, GradientStopsAtOneOffsetMakeAnEdge) {
  const std::vector<TestStop> stops = {{0x2000, 0u}, {0x2000, 1u}};
  const InlineGradient gradient = OnlyGradient(QueryGradient(4u, kLinear, stops));
  EXPECT_THAT(gradient.start, Eq(Vector2d(0, 0)));
  EXPECT_THAT(gradient.end, Eq(Vector2d(100, 0)));
  EXPECT_THAT(gradient.stops, testing::ElementsAre(StopIs(0.0, css::Color(kGreen), 1.0),
                                                   StopIs(0.5, css::Color(kGreen), 1.0),
                                                   StopIs(0.5, css::Color(kBlue), 1.0),
                                                   StopIs(1.0, css::Color(kBlue), 1.0)));

  // An edge outside 0 to 1 makes the gradient longer.
  const InlineGradient after =
      OnlyGradient(QueryGradient(4u, kLinear, {{0x6000, 0u}, {0x6000, 1u}}));
  EXPECT_THAT(after.start, Eq(Vector2d(0, 0)));
  EXPECT_THAT(after.end, Eq(Vector2d(150, 0)));
  ASSERT_THAT(after.stops, SizeIs(testing::Ge(3u)));
  EXPECT_THAT(after.stops[2], StopIs(1.0, css::Color(kBlue), 1.0));
  const InlineGradient before =
      OnlyGradient(QueryGradient(4u, kLinear, {{-0x4000, 0u}, {-0x4000, 1u}}));
  EXPECT_THAT(before.start, Eq(Vector2d(-100, 0)));
  EXPECT_THAT(before.end, Eq(Vector2d(100, 0)));
  ASSERT_THAT(before.stops, SizeIs(testing::Ge(2u)));
  EXPECT_THAT(before.stops[1], StopIs(0.0, css::Color(kGreen), 1.0));

  // The circles of a radial gradient stay as the font gives them.
  const InlineGradient radial = OnlyGradient(QueryGradient(6u, {0, 0, 0, 0, 0, 100}, stops));
  EXPECT_THAT(radial.focalRadius, Eq(0.0));
  EXPECT_THAT(radial.radius, Eq(100.0));
  ASSERT_THAT(radial.stops, SizeIs(testing::Ge(3u)));
  EXPECT_THAT(radial.stops[2], StopIs(0.5, css::Color(kBlue), 1.0));

  EXPECT_THAT(QueryGradient(4u, kLinear, stops, 1u), PaintsNothing());
  EXPECT_THAT(QueryGradient(4u, kLinear, stops, 2u), PaintsNothing());
}

TEST(ColrGlyphTest, ReadsRadialGradient) {
  const InlineGradient gradient = OnlyGradient(
      QueryGradient(6u, {10, 20, 30, 110, 120, 230}, {{0x2000, 0u}, {0x4000, 1u}}, 2u));
  EXPECT_THAT(gradient.type, Eq(InlineGradient::Type::Radial));
  EXPECT_THAT(gradient.focal, Eq(Vector2d(60, 70)));
  EXPECT_THAT(gradient.focalRadius, testing::DoubleNear(130, 1e-9));
  EXPECT_THAT(gradient.start, Eq(Vector2d(110, 120)));
  EXPECT_THAT(gradient.radius, testing::DoubleNear(230, 1e-9));
  EXPECT_THAT(gradient.spreadMethod, Eq(GradientSpreadMethod::Reflect));
}

TEST(ColrGlyphTest, RadialGradientCanEndInAPoint) {
  const InlineGradient gradient = OnlyGradient(QueryGradient(6u, {0, 0, 100, 0, 0, 0}, kTwoStops));
  EXPECT_THAT(gradient.focalRadius, Eq(100.0));
  EXPECT_THAT(gradient.radius, testing::AllOf(testing::Gt(0.0), testing::Lt(0.1)))
      << "A radius of zero is one color in SVG";
}

TEST(ColrGlyphTest, IllFormedGradientsPaintNothing) {
  EXPECT_THAT(QueryGradient(4u, {5, 5, 5, 5, 9, 9}, kTwoStops), PaintsNothing()) << "p1 is p0";
  EXPECT_THAT(QueryGradient(4u, {5, 5, 9, 9, 5, 5}, kTwoStops), PaintsNothing()) << "p2 is p0";
  EXPECT_THAT(QueryGradient(4u, {0, 0, 10, 10, -20, -20}, kTwoStops), PaintsNothing())
      << "The lines to p1 and p2 are parallel";
  EXPECT_THAT(QueryGradient(6u, {5, 5, 7, 5, 5, 7}, kTwoStops), PaintsNothing()) << "Same circles";
  EXPECT_THAT(QueryGradient(6u, {0, 0, 0, 9, 9, 0}, kTwoStops), PaintsNothing()) << "No radius";
  EXPECT_THAT(QueryGradient(4u, kLinear, {}), PaintsNothing()) << "No stops";
}

TEST(ColrGlyphTest, RejectsGradientsThatCannotBeDrawnAsAsked) {
  EXPECT_THAT(QueryGradient(6u, {0, 0, 0, 0, 0, 100}, {{-0x4000, 0u}, {0x4000, 1u}}),
              Eq(std::nullopt))
      << "The first stop has a negative radius";
  EXPECT_THAT(QueryGradient(4u, kLinear, {{0, 0u}, {0x4000, 2u}}), Eq(std::nullopt))
      << "The palette has two colors";
  EXPECT_THAT(QueryGradient(4u, kLinear, std::vector<TestStop>(4097u)), Eq(std::nullopt))
      << "Too many stops";
}

TEST(ColrGlyphTest, CountsTheColorStopsThatItReads) {
  std::size_t paintsRead = 0;
  EXPECT_THAT(QueryGradient(4u, kLinear, {{0, 0u}, {0x2000, 1u}, {0x4000, 0u}}, 0u, std::nullopt,
                            &paintsRead),
              Optional(SizeIs(1)));
  EXPECT_THAT(paintsRead, Eq(5u)) << "PaintGlyph, the gradient and three stops";
  paintsRead = 0;
  EXPECT_THAT(QueryGradient(4u, kLinear, {{0, 0u}, {0x2000, 1u}, {0x3000, 0u}, {0x4000, 2u}}, 0u,
                            std::nullopt, &paintsRead),
              Eq(std::nullopt))
      << "The last stop is not in the palette";
  EXPECT_THAT(paintsRead, Eq(6u)) << "Stops of a refused gradient must count";
}

TEST(ColrGlyphTest, TransformBelowTheOutlineMovesOnlyTheGradient) {
  const auto layers =
      QueryGradient(4u, kLinear, kTwoStops, 0u, std::array<std::int16_t, 2>{30, -40});
  ASSERT_THAT(OnlyGradient(layers).end, Eq(Vector2d(100, 0)));
  EXPECT_THAT(layers->front().glyphFromLayer.isIdentity(), testing::IsTrue());
  EXPECT_THAT(layers->front().glyphFromGradient.transformPosition(Vector2d(1, 2)),
              Eq(Vector2d(31, -38)));
}

TEST(ColrGlyphTest, GradientStopsGetTheColorOfTheText) {
  InlineGradient gradient;
  gradient.stops = {{0.0f, css::Color(css::RGBA(10, 20, 30, 200)), 1.0f},
                    {1.0f, css::Color(css::Color::CurrentColor()), 0.5f}};
  EXPECT_THAT(ResolveColrGradientColors(gradient, css::RGBA(1, 2, 3, 100), 0.5).stops,
              testing::ElementsAre(StopIs(0.0, css::Color(css::RGBA(10, 20, 30, 100)), 1.0),
                                   StopIs(1.0, css::Color(css::RGBA(1, 2, 3, 50)), 1.0)));
  EXPECT_THAT(ResolveColrGradientColors(gradient, std::nullopt, 1.0).stops.back(),
              StopIs(1.0, css::Color(css::RGBA(0, 0, 0, 0)), 1.0));
}

TEST(ColrGlyphTest, ReadsClipBoxesOfNestedGlyphs) {
  // Glyph 1 is glyph 3, moved by 100 units to the right and 50 down. Glyph 3 is glyph 2 in color.
  std::vector<std::uint8_t> colr = BuildColrV1Header(34u, 0u);
  colr[25u] = 72u;
  tests::AppendBe32(colr, 2u);
  tests::AppendBe16(colr, 1u);
  tests::AppendBe32(colr, 16u);
  tests::AppendBe16(colr, 3u);
  tests::AppendBe32(colr, 27u);
  const std::vector<std::uint8_t> paints = {
      14, 0, 0, 8,    0, 100, 0xFF, 0xCE,  // PaintTranslate, at 16.
      11, 0, 3,                            // PaintColrGlyph: glyph 3.
      10, 0, 0, 6,    0, 2,                // PaintGlyph: outline of glyph 2, at 27.
      2,  0, 0, 0x40, 0};                  // PaintSolid: color 0.
  colr.insert(colr.end(), paints.begin(), paints.end());
  ASSERT_THAT(colr, SizeIs(72u));
  const std::vector<std::uint8_t> clipList = {1, 0, 0,  0, 2,                  // Two records.
                                              0, 1, 0,  1, 0,  0, 19,          // Glyph 1.
                                              0, 3, 0,  3, 0,  0, 28,          // Glyph 3.
                                              1, 0, 0,  0, 0,  1, 0,  2, 0,    // 256 by 512 units.
                                              1, 0, 10, 0, 20, 0, 30, 0, 40};  // From (10, 20).
  colr.insert(colr.end(), clipList.begin(), clipList.end());

  std::vector<std::uint8_t> fontBytes = tests::WithSfntTable(
      BaseFontBytes(), "CPAL", BuildCpalTable({css::RGBA(0x10, 0xA0, 0x20, 0xFF)}));
  fontBytes = tests::WithSfntTable(fontBytes, "COLR", colr);
  Registry registry;
  FontManager manager(registry);
  const FontHandle font = manager.loadFontData(fontBytes, FontDataTrust::Untrusted);
  const ColrClipBox inner{Box2d(Vector2d(10, 20), Vector2d(30, 40)), {}};

  const auto nested = QueryColrGlyphLayers(manager, font, 1);
  ASSERT_THAT(nested, testing::Optional(SizeIs(1)));
  EXPECT_THAT(nested->front().clipBoxes,
              testing::ElementsAre(ColrClipBox{Box2d(Vector2d(0, 0), Vector2d(256, 512)), {}},
                                   ColrClipBox{inner.box, Transform2d::Translate(100, -50)}));

  const auto direct = QueryColrGlyphLayers(manager, font, 3);
  ASSERT_THAT(direct, testing::Optional(SizeIs(1)));
  EXPECT_THAT(direct->front().clipBoxes, testing::ElementsAre(inner));
}

TEST(ColrGlyphTest, LayerBesideANestedGlyphIsNotInTheBoxOfThatGlyph) {
  // Glyph 1 has two layers: glyph 3, which is glyph 2 in color, and then glyph 2.
  std::vector<std::uint8_t> colr = BuildColrV1Header(34u, 67u);
  colr[25u] = 93u;
  tests::AppendBe32(colr, 2u);
  tests::AppendBe16(colr, 1u);
  tests::AppendBe32(colr, 16u);
  tests::AppendBe16(colr, 3u);
  tests::AppendBe32(colr, 22u);
  const std::vector<std::uint8_t> paints = {
      1,  2, 0, 0, 0, 0,                         // PaintColrLayers: two from the first.
      10, 0, 0, 6, 0, 2, 2, 0,  0, 0x40, 0,      // PaintGlyph and PaintSolid, at 22.
      0,  0, 0, 2, 0, 0, 0, 12, 0, 0,    0, 15,  // Layer list, at 67.
      11, 0, 3,                                  // PaintColrGlyph: glyph 3.
      10, 0, 0, 6, 0, 2, 2, 0,  0, 0x40, 0};     // PaintGlyph and PaintSolid.
  colr.insert(colr.end(), paints.begin(), paints.end());
  ASSERT_THAT(colr, SizeIs(93u));
  const std::vector<std::uint8_t> clipList = {1, 0, 0,  0, 2,                  // Two records.
                                              0, 1, 0,  1, 0,  0, 19,          // Glyph 1.
                                              0, 3, 0,  3, 0,  0, 28,          // Glyph 3.
                                              1, 0, 0,  0, 0,  1, 0,  2, 0,    // 256 by 512 units.
                                              1, 0, 10, 0, 20, 0, 30, 0, 40};  // From (10, 20).
  colr.insert(colr.end(), clipList.begin(), clipList.end());

  std::vector<std::uint8_t> fontBytes = tests::WithSfntTable(
      BaseFontBytes(), "CPAL", BuildCpalTable({css::RGBA(0x10, 0xA0, 0x20, 0xFF)}));
  fontBytes = tests::WithSfntTable(fontBytes, "COLR", colr);
  Registry registry;
  FontManager manager(registry);
  const FontHandle font = manager.loadFontData(fontBytes, FontDataTrust::Untrusted);
  const ColrClipBox outer{Box2d(Vector2d(0, 0), Vector2d(256, 512)), {}};
  const ColrClipBox inner{Box2d(Vector2d(10, 20), Vector2d(30, 40)), {}};

  const auto layers = QueryColrGlyphLayers(manager, font, 1);
  ASSERT_THAT(layers, testing::Optional(SizeIs(2)));
  EXPECT_THAT(layers->front().clipBoxes, testing::ElementsAre(outer, inner));
  EXPECT_THAT(layers->back().clipBoxes, testing::ElementsAre(outer));
}

TEST(ColrGlyphTest, PlacesLayerBeforeTheClipBox) {
  // The layer moves its outline by 100 units to the right and 50 up, at half a pixel per unit.
  const ColrGlyphLayer layer{.glyphFromLayer = Transform2d::Translate(100, 50),
                             .clipBoxes = {{Box2d(Vector2d(0, 60), Vector2d(120, 500)), {}}}};
  const Path outline = PathBuilder().addRect(Box2d(Vector2d(0, -40), Vector2d(20, 0))).build();
  EXPECT_THAT(PlaceColrLayerOutline(outline, layer, 0.5).bounds(),
              Eq(Box2d(Vector2d(50, -65), Vector2d(60, -30))));

  ColrGlyphLayer outside = layer;
  outside.clipBoxes = {{Box2d(Vector2d(-100, 0), Vector2d(-50, 500)), {}}};
  EXPECT_THAT(PlaceColrLayerOutline(outline, outside, 0.5).empty(), testing::IsTrue());
}

TEST(ColrGlyphTest, AppliesTheClipBoxOfANestedGlyphInItsOwnSpace) {
  // The nested glyph is turned by a right angle, so its x axis points up and its y axis left.
  const Transform2d glyphFromBox = Transform2d::Rotate(MathConstants<double>::kPi / 2.0);
  ColrGlyphLayer layer{.clipBoxes = {{Box2d(Vector2d(-90, 0), Vector2d(1000, 1000)), {}},
                                     {Box2d(Vector2d(20, -50), Vector2d(60, 100)), glyphFromBox}}};
  const Path outline =
      PathBuilder().addRect(Box2d(Vector2d(-200, -200), Vector2d(200, 200))).build();
  const Box2d bounds = PlaceColrLayerOutline(outline, layer, 0.5).bounds();
  EXPECT_THAT(bounds.topLeft.x, testing::DoubleNear(-45.0, 1e-9));
  EXPECT_THAT(bounds.topLeft.y, testing::DoubleNear(-30.0, 1e-9));
  EXPECT_THAT(bounds.bottomRight.x, testing::DoubleNear(25.0, 1e-9));
  EXPECT_THAT(bounds.bottomRight.y, testing::DoubleNear(-10.0, 1e-9));

  layer.clipBoxes[1].glyphFromBox = Transform2d::Scale(Vector2d(0.0, 1.0));
  EXPECT_THAT(PlaceColrLayerOutline(outline, layer, 0.5).empty(), testing::IsTrue());
}

std::optional<std::vector<ColrGlyphLayer>> QuerySingleTransformV1(
    const std::vector<std::uint8_t>& transformPayload) {
  std::vector<std::uint8_t> fontBytes = BaseFontBytes();
  if (fontBytes.empty()) {
    return std::nullopt;
  }
  const std::vector<std::uint8_t> cpal = BuildCpalTable({css::RGBA(0x10, 0xA0, 0x20, 0xFF)});
  std::vector<std::uint8_t> colr = BuildColrV1Header(34u, 0u);
  // BaseGlyphList (10 bytes): glyph 1 -> transform node at offset 44.
  tests::AppendBe32(colr, 1u);
  tests::AppendBe16(colr, 1u);
  tests::AppendBe32(colr, 10u);

  // Transform node pointing immediately past itself to PaintGlyph(2) -> PaintSolid(0, 1.0).
  colr.push_back(transformPayload[0]);
  AppendBe24(colr, static_cast<std::uint32_t>(transformPayload.size() + 3u));
  colr.insert(colr.end(), transformPayload.begin() + 1, transformPayload.end());

  colr.push_back(10u);
  AppendBe24(colr, 6u);
  tests::AppendBe16(colr, 2u);
  colr.push_back(2u);
  tests::AppendBe16(colr, 0u);
  tests::AppendBe16(colr, 0x4000u);

  fontBytes = tests::WithSfntTable(fontBytes, "CPAL", cpal);
  fontBytes = tests::WithSfntTable(fontBytes, "COLR", colr);

  Registry registry;
  FontManager manager(registry);
  const FontHandle font = manager.loadFontData(fontBytes, FontDataTrust::Untrusted);
  if (!static_cast<bool>(font)) {
    return std::nullopt;
  }
  return QueryColrGlyphLayers(manager, font, 1);
}

std::optional<std::vector<ColrGlyphLayer>> QueryTruncatedTransformV1(
    const std::vector<std::uint8_t>& transformNode) {
  std::vector<std::uint8_t> fontBytes = BaseFontBytes();
  if (fontBytes.empty()) {
    return std::nullopt;
  }
  const std::vector<std::uint8_t> cpal = BuildCpalTable({css::RGBA(0x10, 0xA0, 0x20, 0xFF)});
  std::vector<std::uint8_t> colr = BuildColrV1Header(34u, 0u);
  tests::AppendBe32(colr, 1u);
  tests::AppendBe16(colr, 1u);
  tests::AppendBe32(colr, 10u);
  colr.insert(colr.end(), transformNode.begin(), transformNode.end());

  fontBytes = tests::WithSfntTable(fontBytes, "CPAL", cpal);
  fontBytes = tests::WithSfntTable(fontBytes, "COLR", colr);

  Registry registry;
  FontManager manager(registry);
  const FontHandle font = manager.loadFontData(fontBytes, FontDataTrust::Untrusted);
  if (!static_cast<bool>(font)) {
    return std::nullopt;
  }
  return QueryColrGlyphLayers(manager, font, 1);
}

std::vector<std::uint8_t> MakePayload(std::uint8_t format,
                                      const std::vector<std::uint16_t>& words) {
  std::vector<std::uint8_t> payload{format};
  for (const std::uint16_t word : words) {
    tests::AppendBe16(payload, word);
  }
  return payload;
}

TEST(ColrGlyphTest, ResolvesColrV1ScaleAroundCenter) {
  // Format 18: scaleX=1.5 (0x6000), scaleY=0.5 (0x2000), center=(100, 40).
  const auto layers = QuerySingleTransformV1(MakePayload(18u, {0x6000u, 0x2000u, 100u, 40u}));
  ASSERT_TRUE(layers.has_value());
  ASSERT_THAT(*layers, SizeIs(1u));
  const Transform2d& glyphFromLayer = (*layers)[0].glyphFromLayer;
  EXPECT_THAT(glyphFromLayer.data[0], DoubleNear(1.5, 1e-6));
  EXPECT_THAT(glyphFromLayer.data[1], DoubleNear(0.0, 1e-6));
  EXPECT_THAT(glyphFromLayer.data[2], DoubleNear(0.0, 1e-6));
  EXPECT_THAT(glyphFromLayer.data[3], DoubleNear(0.5, 1e-6));
  const Vector2d fixed = glyphFromLayer.transformPosition(Vector2d(100.0, 40.0));
  EXPECT_THAT(fixed.x, DoubleNear(100.0, 1e-6));
  EXPECT_THAT(fixed.y, DoubleNear(40.0, 1e-6));
  const Vector2d moved = glyphFromLayer.transformPosition(Vector2d(110.0, 60.0));
  EXPECT_THAT(moved.x, DoubleNear(115.0, 1e-6));
  EXPECT_THAT(moved.y, DoubleNear(50.0, 1e-6));
}

TEST(ColrGlyphTest, ResolvesColrV1ScaleUniformAndAroundCenter) {
  // Format 20: scale=0.75 (0x3000 in F2DOT14).
  const auto uniform = QuerySingleTransformV1(MakePayload(20u, {0x3000u}));
  ASSERT_TRUE(uniform.has_value());
  ASSERT_THAT(*uniform, SizeIs(1u));
  EXPECT_THAT((*uniform)[0].glyphFromLayer.data[0], DoubleNear(0.75, 1e-6));
  EXPECT_THAT((*uniform)[0].glyphFromLayer.data[3], DoubleNear(0.75, 1e-6));
  EXPECT_THAT((*uniform)[0].glyphFromLayer.data[4], DoubleNear(0.0, 1e-6));
  EXPECT_THAT((*uniform)[0].glyphFromLayer.data[5], DoubleNear(0.0, 1e-6));

  // Format 22: scale=-0.5 (0xE000 in F2DOT14), center=(80, -20).
  const auto centered =
      QuerySingleTransformV1(MakePayload(22u, {0xE000u, 80u, static_cast<std::uint16_t>(-20)}));
  ASSERT_TRUE(centered.has_value());
  ASSERT_THAT(*centered, SizeIs(1u));
  const Transform2d& glyphFromLayer = (*centered)[0].glyphFromLayer;
  EXPECT_THAT(glyphFromLayer.data[0], DoubleNear(-0.5, 1e-6));
  EXPECT_THAT(glyphFromLayer.data[3], DoubleNear(-0.5, 1e-6));
  const Vector2d fixed = glyphFromLayer.transformPosition(Vector2d(80.0, -20.0));
  EXPECT_THAT(fixed.x, DoubleNear(80.0, 1e-6));
  EXPECT_THAT(fixed.y, DoubleNear(-20.0, 1e-6));
  const Vector2d moved = glyphFromLayer.transformPosition(Vector2d(100.0, 0.0));
  EXPECT_THAT(moved.x, DoubleNear(70.0, 1e-6));
  EXPECT_THAT(moved.y, DoubleNear(-30.0, 1e-6));
}

TEST(ColrGlyphTest, ResolvesColrV1RotateAroundCenter) {
  // Format 26: angle=0.5 (+90 degrees CCW in Y-up font space), center=(100, 40).
  const auto layers = QuerySingleTransformV1(MakePayload(26u, {0x2000u, 100u, 40u}));
  ASSERT_TRUE(layers.has_value());
  ASSERT_THAT(*layers, SizeIs(1u));
  const Transform2d& glyphFromLayer = (*layers)[0].glyphFromLayer;
  const Vector2d fixed = glyphFromLayer.transformPosition(Vector2d(100.0, 40.0));
  EXPECT_THAT(fixed.x, DoubleNear(100.0, 1e-6));
  EXPECT_THAT(fixed.y, DoubleNear(40.0, 1e-6));
  const Vector2d moved = glyphFromLayer.transformPosition(Vector2d(110.0, 40.0));
  EXPECT_THAT(moved.x, DoubleNear(100.0, 1e-6));
  EXPECT_THAT(moved.y, DoubleNear(50.0, 1e-6));
}

TEST(ColrGlyphTest, ResolvesColrV1SkewAndSkewAroundCenter) {
  // Format 28: xSkew=0.25 (45 deg, tan=1), ySkew=-0.25 (-45 deg, tan=-1).
  const auto skew = QuerySingleTransformV1(MakePayload(28u, {0x1000u, 0xF000u}));
  ASSERT_TRUE(skew.has_value());
  ASSERT_THAT(*skew, SizeIs(1u));
  const Transform2d& glyphFromLayer = (*skew)[0].glyphFromLayer;
  EXPECT_THAT(glyphFromLayer.data[0], DoubleNear(1.0, 1e-6));
  EXPECT_THAT(glyphFromLayer.data[1], DoubleNear(-1.0, 1e-6));
  EXPECT_THAT(glyphFromLayer.data[2], DoubleNear(-1.0, 1e-6));
  EXPECT_THAT(glyphFromLayer.data[3], DoubleNear(1.0, 1e-6));
  EXPECT_THAT(glyphFromLayer.data[4], DoubleNear(0.0, 1e-6));
  EXPECT_THAT(glyphFromLayer.data[5], DoubleNear(0.0, 1e-6));

  // Format 30: xSkew=0.25 (45 deg), ySkew=0, center=(50, 20).
  const auto centered = QuerySingleTransformV1(MakePayload(30u, {0x1000u, 0x0000u, 50u, 20u}));
  ASSERT_TRUE(centered.has_value());
  ASSERT_THAT(*centered, SizeIs(1u));
  const Transform2d& centeredGlyphFromLayer = (*centered)[0].glyphFromLayer;
  const Vector2d fixed = centeredGlyphFromLayer.transformPosition(Vector2d(50.0, 20.0));
  EXPECT_THAT(fixed.x, DoubleNear(50.0, 1e-6));
  EXPECT_THAT(fixed.y, DoubleNear(20.0, 1e-6));
  const Vector2d moved = centeredGlyphFromLayer.transformPosition(Vector2d(50.0, 30.0));
  EXPECT_THAT(moved.x, DoubleNear(40.0, 1e-6));
  EXPECT_THAT(moved.y, DoubleNear(30.0, 1e-6));
}

TEST(ColrGlyphTest, RejectsSingularColrV1SkewAngles) {
  // Exact +/-90 and +/-270 degrees (0.5, -0.5, 1.5, -1.5 half-turns in F2DOT14).
  static constexpr std::uint16_t kSingularAngles[] = {0x2000u, 0xE000u, 0x6000u, 0xA000u};
  for (const std::uint16_t angle : kSingularAngles) {
    EXPECT_THAT(QuerySingleTransformV1(MakePayload(28u, {angle, 0u})), Eq(std::nullopt));
    EXPECT_THAT(QuerySingleTransformV1(MakePayload(28u, {0u, angle})), Eq(std::nullopt));
    EXPECT_THAT(QuerySingleTransformV1(MakePayload(30u, {angle, 0u, 10u, 20u})), Eq(std::nullopt));
  }
}

TEST(ColrGlyphTest, RejectsTruncatedColrV1TransformFormats) {
  // Build each format with relOffset=4 so the offset check passes and the field reader rejects
  // the missing trailing byte.
  const std::vector<std::pair<std::uint8_t, std::size_t>> kFormats = {
      {18u, 12u}, {20u, 6u}, {22u, 10u}, {26u, 10u}, {28u, 8u}, {30u, 12u},
  };
  for (const auto& [format, fullSize] : kFormats) {
    std::vector<std::uint8_t> node(fullSize - 1u, 0u);
    node[0] = format;
    node[3] = 4u;
    EXPECT_THAT(QueryTruncatedTransformV1(node), Eq(std::nullopt))
        << "format " << static_cast<int>(format);
  }
}

TEST(ColrGlyphTest, RejectsVariableColrV1TransformFormats) {
  // Odd formats 15..31 are PaintVar* and remain unsupported.
  for (std::uint8_t format = 15u; format <= 31u; format = static_cast<std::uint8_t>(format + 2u)) {
    EXPECT_THAT(QuerySingleTransformV1(MakePayload(format, {0u, 0u, 0u, 0u, 0u})), Eq(std::nullopt))
        << "format " << static_cast<int>(format);
  }
}

TEST(ColrGlyphTest, OnlyBoxesThatCutAskForPermission) {
  const Path outline = PathBuilder().addRect(Box2d({0, -100}, {100, 0})).build();
  std::vector<std::size_t> work;
  const auto admit = [&work](std::size_t clipWork) {
    work.push_back(clipWork);
    return true;
  };
  ColrGlyphLayer layer;
  layer.clipBoxes = {{Box2d({0, 0}, {100, 100}), {}},
                     {Box2d({-10, -10}, {200, 200}), Transform2d::Rotate(0.1)}};
  EXPECT_THAT(PlaceColrLayerOutline(outline, layer, 1.0, admit), testing::Eq(outline));
  EXPECT_THAT(work, testing::IsEmpty());

  // The second cut starts with the path that the first one leaves.
  layer.clipBoxes = {{Box2d({10, 10}, {90, 90}), Transform2d::Rotate(0.1)},
                     {Box2d({20, 20}, {80, 80}), {}}};
  EXPECT_THAT(PlaceColrLayerOutline(outline, layer, 1.0, admit).empty(), testing::IsFalse());
  ASSERT_THAT(work, testing::SizeIs(2));
  EXPECT_THAT(work[0], testing::Ge(outline.points().size()));
  EXPECT_THAT(work[1], testing::Gt(work[0]));

  const auto refuse = [](std::size_t) { return false; };
  EXPECT_THAT(PlaceColrLayerOutline(outline, layer, 1.0, refuse).empty(), testing::IsTrue());
}

/// A color font made of the test font, one palette color and a `COLR` table.
struct ColrFont {
  explicit ColrFont(const std::vector<std::uint8_t>& colr) {
    const std::vector<std::uint8_t> withPalette = tests::WithSfntTable(
        BaseFontBytes(), "CPAL", BuildCpalTable({css::RGBA(0x10, 0xA0, 0x20, 0xFF)}));
    font = manager.loadFontData(tests::WithSfntTable(withPalette, "COLR", colr),
                                FontDataTrust::Untrusted);
    EXPECT_THAT(static_cast<bool>(font), testing::IsTrue());
  }

  Registry registry;
  FontManager manager{registry};
  FontHandle font;
};

/// Build a version 1 table. Glyph 1 has one layer, which takes two paints. Glyph 3 has one paint,
/// which draws glyph 3 again, so it is refused at the second paint.
/// @param clipList Content of the `ClipList` table, or empty if there is none.
std::vector<std::uint8_t> BuildGoodAndRefusedGlyph(const std::vector<std::uint8_t>& clipList) {
  std::vector<std::uint8_t> colr = BuildColrV1Header(34u, 0u);
  colr[25u] = clipList.empty() ? 0u : 64u;
  tests::AppendBe32(colr, 2u);
  tests::AppendBe16(colr, 1u);
  tests::AppendBe32(colr, 16u);
  tests::AppendBe16(colr, 3u);
  tests::AppendBe32(colr, 27u);
  colr.push_back(10u);  // PaintGlyph of glyph 2.
  AppendBe24(colr, 6u);
  tests::AppendBe16(colr, 2u);
  colr.push_back(2u);  // PaintSolid.
  tests::AppendBe16(colr, 0u);
  tests::AppendBe16(colr, 0x4000u);
  colr.push_back(11u);  // PaintColrGlyph of glyph 3.
  tests::AppendBe16(colr, 3u);
  EXPECT_THAT(colr, SizeIs(64u));
  colr.insert(colr.end(), clipList.begin(), clipList.end());
  return colr;
}

TEST(ColrGlyphTest, CountsThePaintsThatItReads) {
  const ColrFont font(BuildGoodAndRefusedGlyph({}));
  std::size_t paintsRead = 0;
  EXPECT_THAT(QueryColrGlyphLayers(font.manager, font.font, 1, &paintsRead), Optional(SizeIs(1)));
  EXPECT_THAT(paintsRead, Eq(2u));
  EXPECT_THAT(QueryColrGlyphLayers(font.manager, font.font, 3, &paintsRead), Eq(std::nullopt));
  EXPECT_THAT(paintsRead, Eq(4u)) << "A refused glyph must count, and the sum must go on";
  EXPECT_THAT(QueryColrGlyphLayers(font.manager, font.font, 2, &paintsRead), Eq(std::nullopt));
  EXPECT_THAT(paintsRead, Eq(4u)) << "Glyph 2 has no paints";

  const ColrFont version0(BuildColrV0Table(1u, {{2u, 0u}, {3u, 0u}, {2u, 0u}}));
  paintsRead = 0;
  EXPECT_THAT(QueryColrGlyphLayers(version0.manager, version0.font, 1, &paintsRead),
              Optional(SizeIs(3)));
  EXPECT_THAT(paintsRead, Eq(3u));
}

TEST(ColrGlyphTest, FindsABoxWithoutThePaints) {
  const ColrFont plain(BuildGoodAndRefusedGlyph({}));
  const std::optional<Box2d> fontBounds = QueryFontBounds(plain.manager, plain.font);
  ASSERT_THAT(fontBounds, testing::Ne(std::nullopt));
  EXPECT_THAT(QueryColrGlyphBox(plain.manager, plain.font, 1), Eq(fontBounds));
  EXPECT_THAT(QueryColrGlyphBox(plain.manager, plain.font, 2), Eq(std::nullopt))
      << "Glyph 2 has no color record";
  EXPECT_THAT(QueryColrGlyphBox(plain.manager, plain.font, 3), Eq(fontBounds))
      << "Nothing tells yet that the paints are refused";

  const ColrFont clipped(
      BuildGoodAndRefusedGlyph(BuildClipList(1u, 1u, {-30000, -30000, 30000, 30000})));
  EXPECT_THAT(QueryColrGlyphBox(clipped.manager, clipped.font, 1),
              Optional(Box2d({-30000, -30000}, {30000, 30000})));
  EXPECT_THAT(QueryColrGlyphBox(clipped.manager, clipped.font, 3), Eq(fontBounds));
  const ColrFont smallBox(BuildGoodAndRefusedGlyph(BuildClipList(1u, 1u, {0, 0, 1, 1})));
  EXPECT_THAT(QueryColrGlyphBox(smallBox.manager, smallBox.font, 1), Eq(fontBounds))
      << "The outline that is drawn if the paints are refused is not clipped";
  const ColrFont unreadable(
      BuildGoodAndRefusedGlyph(BuildClipList(1u, 1u, {0, 0, 1, 1}, /*boxFormat=*/2u)));
  EXPECT_THAT(QueryColrGlyphBox(unreadable.manager, unreadable.font, 1), Eq(fontBounds));

  const ColrFont version0(BuildColrV0Table(1u, {{2u, 0u}}));
  EXPECT_THAT(QueryColrGlyphBox(version0.manager, version0.font, 1), Eq(fontBounds));
  EXPECT_THAT(QueryColrGlyphBox(version0.manager, version0.font, 2), Eq(std::nullopt));
}

TEST(ColrGlyphTest, FindsARecordWithoutThePaints) {
  const ColrFont version1(BuildGoodAndRefusedGlyph({}));
  EXPECT_THAT(HasColrGlyphRecord(version1.manager, version1.font, 1), testing::IsTrue());
  EXPECT_THAT(HasColrGlyphRecord(version1.manager, version1.font, 2), testing::IsFalse());
  EXPECT_THAT(HasColrGlyphRecord(version1.manager, version1.font, 3), testing::IsTrue());

  const ColrFont version0(BuildColrV0Table(1u, {{2u, 0u}}));
  EXPECT_THAT(HasColrGlyphRecord(version0.manager, version0.font, 1), testing::IsTrue());
  EXPECT_THAT(HasColrGlyphRecord(version0.manager, version0.font, 2), testing::IsFalse());
}

TEST(ColrGlyphTest, BoundsOfLayersUseTheOutermostClipBoxOrTheFont) {
  const std::optional<Box2d> font = Box2d({-1, -2}, {3, 4});
  ColrGlyphLayer plain;
  plain.glyphFromLayer = Transform2d::Translate(10, 20);
  EXPECT_THAT(ColrLayersBounds({}, font), testing::Eq(std::nullopt));
  EXPECT_THAT(ColrLayersBounds(std::array{plain}, std::nullopt), testing::Eq(std::nullopt));
  EXPECT_THAT(ColrLayersBounds(std::array{plain}, font),
              testing::Optional(Box2d({9, 18}, {13, 24})));

  ColrGlyphLayer nested;
  nested.clipBoxes = {{Box2d({0, 0}, {10, 10}), Transform2d::Translate(5, 0)},
                      {Box2d({-100, -100}, {100, 100}), {}}};
  ColrGlyphLayer other;
  other.clipBoxes = {{Box2d({20, -5}, {30, 5}), {}}};
  EXPECT_THAT(ColrLayersBounds(std::array{nested, other}, font),
              testing::Optional(Box2d({5, -5}, {30, 10})));
  // A layer without a box next to one with a box must also be inside.
  EXPECT_THAT(ColrLayersBounds(std::array{plain, nested, other}, font),
              testing::Optional(Box2d({5, -5}, {30, 24})));
}

}  // namespace
}  // namespace donner::svg
