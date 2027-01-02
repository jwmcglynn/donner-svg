#include <gtest/gtest.h>

#include <array>
#include <csignal>
#include <cstdint>
#include <ostream>
#include <span>
#include <string>

#include "tiny_skia/Blitter.h"
#include "tiny_skia/Geom.h"

namespace {

struct BlitterCall {
  std::string name;
  void (*call)(tiny_skia::Blitter& blitter);
};

void PrintTo(const BlitterCall& call, std::ostream* os) { *os << call.name; }

const tiny_skia::ScreenIntRect kRect = tiny_skia::ScreenIntRect::fromXYWH(1, 2, 3, 4).value();

class BlitterDeathTest : public testing::TestWithParam<BlitterCall> {};

TEST_P(BlitterDeathTest, DefaultImplementationAborts) {
  tiny_skia::Blitter blitter;
  EXPECT_EXIT(GetParam().call(blitter), testing::KilledBySignal(SIGABRT), "");
}

INSTANTIATE_TEST_SUITE_P(
    EachMethod, BlitterDeathTest,
    testing::Values(
        BlitterCall{"blitH", [](tiny_skia::Blitter& blitter) { blitter.blitH(1, 2, 3); }},
        BlitterCall{"blitAntiH",
                    [](tiny_skia::Blitter& blitter) {
                      std::array<std::uint8_t, 2> alpha{};
                      std::array<tiny_skia::AlphaRun, 2> runs{};
                      blitter.blitAntiH(4, 5, std::span{alpha}, std::span{runs});
                    }},
        BlitterCall{"blitV", [](tiny_skia::Blitter& blitter) { blitter.blitV(6, 7, 8, 9); }},
        BlitterCall{"blitAntiH2",
                    [](tiny_skia::Blitter& blitter) { blitter.blitAntiH2(10, 11, 12, 13); }},
        BlitterCall{"blitAntiV2",
                    [](tiny_skia::Blitter& blitter) { blitter.blitAntiV2(14, 15, 16, 17); }},
        BlitterCall{"blitRect", [](tiny_skia::Blitter& blitter) { blitter.blitRect(kRect); }},
        BlitterCall{
            "blitMask",
            [](tiny_skia::Blitter& blitter) { blitter.blitMask(tiny_skia::Mask{}, kRect); }}),
    [](const testing::TestParamInfo<BlitterCall>& info) { return info.param.name; });

}  // namespace
