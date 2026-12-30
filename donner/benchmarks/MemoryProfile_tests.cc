/// @file
/// Unit tests and pipeline allocation/RSS ceilings using the isolated memory profiler.
///
/// This target links `//donner/benchmarks:memory_profile_tracker`, which replaces global
/// `operator new`/`operator delete`. It lives in `//tools/ci:sanitizer_allocator_exclusions`.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include "donner/base/ParseWarningSink.h"
#include "donner/base/tests/ParseResultTestUtils.h"
#include "donner/base/xml/XMLParser.h"
#include "donner/benchmarks/MemoryProfileTracker.h"
#include "donner/css/CSS.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGSVGElement.h"
#include "donner/svg/parser/SVGParser.h"
#include "donner/svg/renderer/RendererTinySkia.h"

namespace donner::benchmarks::memory_profile {
namespace {

using testing::AllOf;
using testing::Eq;
using testing::Ge;
using testing::Gt;
using testing::HasSubstr;
using testing::Le;
using testing::Optional;

struct StageBudget {
  std::uint64_t maxCalls = 0;
  std::uint64_t maxBytes = 0;
  std::uint64_t maxPeakLiveBytes = 0;
};

constexpr StageBudget kXmlParseBudget{
    .maxCalls = 25'000,
    .maxBytes = 12'000'000,
    .maxPeakLiveBytes = 10'000'000,
};

constexpr StageBudget kCssParseBudget{
    .maxCalls = 25'000,
    .maxBytes = 8'000'000,
    .maxPeakLiveBytes = 6'000'000,
};

constexpr StageBudget kSplashParseBudget{
    .maxCalls = 26'500,
    .maxBytes = 10'850'000,
    .maxPeakLiveBytes = 9'900'000,
};

constexpr StageBudget kSplashFirstDrawBudget{
    .maxCalls = 200'000,
    .maxBytes = 120'000'000,
    .maxPeakLiveBytes = 64'000'000,
};

constexpr StageBudget kSplashRerenderNoOpBudget{
    .maxCalls = 10'000,
    .maxBytes = 32'000'000,
    .maxPeakLiveBytes = 16'000'000,
};

std::optional<std::string> ReadRunfile(std::string_view path) {
  std::ifstream file(std::string(path), std::ios::binary);
  if (!file) {
    return std::nullopt;
  }
  std::ostringstream contents;
  contents << file.rdbuf();
  return contents.str();
}

std::string MakeRepeatedAttributesSvg() {
  std::string source = R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 256 256">)";
  for (int i = 0; i < 256; ++i) {
    source +=
        R"(<rect data-repeated-long-attribute="the-same-long-attribute-value-for-every-rect" )";
    source += "id=\"rect-" + std::to_string(i) + "\" x=\"1\" y=\"2\" width=\"3\" height=\"4\"/>";
  }
  source += "</svg>";
  return source;
}

std::string MakeHeavyCssStylesheet() {
  std::string css;
  for (int i = 0; i < 256; ++i) {
    css += ".c" + std::to_string(i) + " { fill: #123456; stroke: #654321; stroke-width: 1.5px; }\n";
  }
  return css;
}

std::string MakeMultiFeatureSvg() {
  return R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="128" height="128" viewBox="0 0 128 128">
    <defs>
      <style>.s { fill: url(#grad); stroke: #222; stroke-width: 2; }</style>
      <linearGradient id="grad" x1="0" y1="0" x2="1" y2="1">
        <stop offset="0%" stop-color="#ff6600"/>
        <stop offset="100%" stop-color="#0066ff"/>
      </linearGradient>
      <filter id="f"><feGaussianBlur stdDeviation="1"/></filter>
      <g id="sym"><circle cx="10" cy="10" r="8"/></g>
    </defs>
    <rect class="s" x="4" y="4" width="60" height="40" rx="6" filter="url(#f)"/>
    <use href="#sym" x="70" y="10"/>
    <use href="#sym" x="90" y="20"/>
    <path d="M10 80 C 30 50, 70 110, 110 70 Z" fill="url(#grad)"/>
    <text x="12" y="110" font-size="14"><tspan>Hello </tspan><tspan dx="2">Donner</tspan></text>
  </svg>)svg";
}

void EmitReport(std::string_view label, const MemoryProfileSnapshot& snapshot) {
  const std::string report = FormatMemoryProfileReport(label, snapshot);
  std::fwrite(report.data(), 1, report.size(), stderr);
}

void ExpectStageWithinBudget(const StageAllocationStats& stats, const StageBudget& budget) {
  EXPECT_THAT(stats.allocCount, Le(budget.maxCalls));
  EXPECT_THAT(stats.requestedBytes, Le(budget.maxBytes));
  EXPECT_THAT(stats.peakLiveBytes, Le(budget.maxPeakLiveBytes));
  EXPECT_THAT(stats.peakLiveBytes, Ge(stats.liveBytes));
}

TEST(MemoryProfileTypesTest, MapsSizesToPowerOfTwoBuckets) {
  EXPECT_THAT(BucketForAllocationSize(0), Eq(0u));
  EXPECT_THAT(BucketForAllocationSize(1), Eq(0u));
  EXPECT_THAT(BucketForAllocationSize(2), Eq(1u));
  EXPECT_THAT(BucketForAllocationSize(3), Eq(1u));
  EXPECT_THAT(BucketForAllocationSize(4), Eq(2u));
  EXPECT_THAT(BucketForAllocationSize(15), Eq(3u));
  EXPECT_THAT(BucketForAllocationSize(16), Eq(4u));
  EXPECT_THAT(BucketForAllocationSize(17), Eq(4u));
  EXPECT_THAT(BucketForAllocationSize(1024), Eq(10u));
  EXPECT_THAT(BucketForAllocationSize(std::size_t{1} << 31), Eq(kSizeHistogramBuckets - 1));
  EXPECT_THAT(BucketLowerBoundBytes(0), Eq(0u));
  EXPECT_THAT(BucketLowerBoundBytes(4), Eq(16u));
  EXPECT_THAT(BucketLowerBoundBytes(10), Eq(1024u));
}

TEST(MemoryProfileTrackerTest, RecordsTotalsHistogramAndLargestAllocation) {
  MemoryProfileScope scope;
  void* small = ::operator new(16);
  void* medium = ::operator new(200);
  void* array = ::operator new[](512);
  ::operator delete(medium);
  const MemoryProfileSnapshot snapshot = scope.stop();
  ::operator delete(small);
  ::operator delete[](array);

  EXPECT_THAT(snapshot.allocationCalls, Eq(3u));
  EXPECT_THAT(snapshot.allocationBytes, Eq(728u));
  EXPECT_THAT(snapshot.freeCalls, Eq(1u));
  EXPECT_THAT(snapshot.liveBytes, Eq(528u));
  EXPECT_THAT(snapshot.peakLiveBytes, Eq(728u));
  EXPECT_THAT(snapshot.largestAllocationBytes, Eq(512u));
  EXPECT_THAT(snapshot.histogram[BucketForAllocationSize(16)].allocCount, Eq(1u));
  EXPECT_THAT(snapshot.histogram[BucketForAllocationSize(16)].liveBytes, Eq(16u));
  EXPECT_THAT(snapshot.histogram[BucketForAllocationSize(200)].allocCount, Eq(1u));
  EXPECT_THAT(snapshot.histogram[BucketForAllocationSize(200)].liveBytes, Eq(0u));
  EXPECT_THAT(snapshot.histogram[BucketForAllocationSize(200)].peakLiveBytes, Eq(200u));
  EXPECT_THAT(snapshot.histogram[BucketForAllocationSize(512)].allocCount, Eq(1u));
}

TEST(MemoryProfileTrackerTest, AttributesNestedStagesAndCrossStageFrees) {
  MemoryProfileScope scope;
  void* xmlOwned = nullptr;
  void* cssOwned = nullptr;
  {
    PipelineStageScope xmlScope(PipelineStage::XmlParse);
    xmlOwned = ::operator new(64);
    {
      PipelineStageScope cssScope(PipelineStage::CssParse);
      cssOwned = ::operator new(128);
    }
    ::operator delete(cssOwned);
  }
  {
    PipelineStageScope styleScope(PipelineStage::Style);
    ::operator delete(xmlOwned);
  }
  const MemoryProfileSnapshot snapshot = scope.stop();

  const auto& xml = snapshot.stages[static_cast<std::size_t>(PipelineStage::XmlParse)];
  const auto& css = snapshot.stages[static_cast<std::size_t>(PipelineStage::CssParse)];
  const auto& style = snapshot.stages[static_cast<std::size_t>(PipelineStage::Style)];

  EXPECT_THAT(xml.entryCount, Eq(1u));
  EXPECT_THAT(xml.allocCount, Eq(1u));
  EXPECT_THAT(xml.freeCount, Eq(1u));
  EXPECT_THAT(xml.requestedBytes, Eq(64u));
  EXPECT_THAT(xml.liveBytes, Eq(0u));
  EXPECT_THAT(xml.peakLiveBytes, Eq(64u));

  EXPECT_THAT(css.entryCount, Eq(1u));
  EXPECT_THAT(css.allocCount, Eq(1u));
  EXPECT_THAT(css.freeCount, Eq(1u));
  EXPECT_THAT(css.requestedBytes, Eq(128u));
  EXPECT_THAT(css.liveBytes, Eq(0u));

  EXPECT_THAT(style.entryCount, Eq(1u));
  EXPECT_THAT(style.allocCount, Eq(0u));
  EXPECT_THAT(style.freeCount, Eq(0u));
  EXPECT_THAT(style.liveBytes, Eq(0u));

  std::uint64_t stageCallSum = 0;
  std::uint64_t stageByteSum = 0;
  for (const StageAllocationStats& stage : snapshot.stages) {
    stageCallSum += stage.allocCount;
    stageByteSum += stage.requestedBytes;
  }
  EXPECT_THAT(stageCallSum, Eq(snapshot.allocationCalls));
  EXPECT_THAT(stageByteSum, Eq(snapshot.allocationBytes));
}

TEST(MemoryProfileTrackerTest, IgnoresPriorGenerationAndUntrackedFrees) {
  void* untracked = ::operator new(8);
  void* prior = nullptr;
  {
    MemoryProfileScope first;
    prior = ::operator new(24);
    EXPECT_THAT(first.stop().liveBytes, Eq(24u));
  }

  MemoryProfileScope second;
  void* current = ::operator new(32);
  ::operator delete(untracked);
  ::operator delete(prior);
  const MemoryProfileSnapshot snapshot = second.stop();
  ::operator delete(current);

  EXPECT_THAT(snapshot.allocationCalls, Eq(1u));
  EXPECT_THAT(snapshot.allocationBytes, Eq(32u));
  EXPECT_THAT(snapshot.freeCalls, Eq(0u));
  EXPECT_THAT(snapshot.ignoredFrees, Eq(2u));
  EXPECT_THAT(snapshot.liveBytes, Eq(32u));
}

TEST(MemoryProfileTrackerTest, HandlesAlignedZeroSizedAndConcurrentAllocations) {
  constexpr std::size_t kThreads = 4;
  constexpr std::size_t kPerThread = 64;
  std::atomic<bool> go{false};
  std::array<std::thread, kThreads> threads;
  for (std::thread& thread : threads) {
    thread = std::thread([&go] {
      while (!go.load(std::memory_order_acquire)) {
        std::this_thread::yield();
      }
      for (std::size_t i = 0; i < kPerThread; ++i) {
        void* ptr = ::operator new(48);
        ::operator delete(ptr);
      }
    });
  }

  MemoryProfileScope scope;
  void* aligned = ::operator new(33, std::align_val_t(64));
  EXPECT_THAT(reinterpret_cast<std::uintptr_t>(aligned) % 64u, Eq(0u));
  void* zeroSized = ::operator new(0, std::nothrow);
  ASSERT_NE(zeroSized, nullptr);
  ::operator delete(aligned, std::align_val_t(64));
  ::operator delete(zeroSized, std::nothrow);

  go.store(true, std::memory_order_release);
  for (std::thread& thread : threads) {
    thread.join();
  }

  const MemoryProfileSnapshot snapshot = scope.stop();
  EXPECT_THAT(snapshot.allocationCalls, Eq(2u + kThreads * kPerThread));
  EXPECT_THAT(snapshot.allocationBytes, Eq(33u + kThreads * kPerThread * 48u));
  EXPECT_THAT(snapshot.freeCalls, Eq(2u + kThreads * kPerThread));
  EXPECT_THAT(snapshot.liveBytes, Eq(0u));
}

TEST(MemoryProfileTrackerTest, ClampsStageStackOverflow) {
  MemoryProfileScope scope;
  {
    std::array<std::optional<PipelineStageScope>, kMaxStageStackDepth + 2> nested;
    for (std::size_t i = 0; i < nested.size(); ++i) {
      nested[i].emplace(PipelineStage::Layout);
    }
    void* ptr = ::operator new(16);
    ::operator delete(ptr);
  }
  const MemoryProfileSnapshot snapshot = scope.stop();
  EXPECT_THAT(snapshot.stageStackOverflows, Eq(2u));
  EXPECT_THAT(snapshot.stages[static_cast<std::size_t>(PipelineStage::Layout)].allocCount, Eq(1u));
}

TEST(MemoryProfileTrackerTest, RejectsOverlappingRootScopes) {
  EXPECT_DEATH(
      {
        MemoryProfileScope first;
        MemoryProfileScope second;
      },
      "");
}

TEST(MemoryProfileTypesTest, SamplesProcessMemoryAndFormatsReport) {
  const ProcessMemoryStats stats = SampleProcessMemory();
#if defined(__linux__) || defined(__APPLE__)
  EXPECT_TRUE(stats.available);
  EXPECT_THAT(stats.rssBytes, Gt(0u));
  EXPECT_THAT(stats.vmHwmBytes, Ge(stats.rssBytes));
#endif

  MemoryProfileSnapshot snapshot;
  snapshot.allocationCalls = 1;
  snapshot.allocationBytes = 64;
  snapshot.peakLiveBytes = 64;
  snapshot.processEnd = stats;
  snapshot.stages[static_cast<std::size_t>(PipelineStage::XmlParse)].allocCount = 1;
  snapshot.stages[static_cast<std::size_t>(PipelineStage::XmlParse)].entryCount = 1;
  snapshot.stages[static_cast<std::size_t>(PipelineStage::XmlParse)].requestedBytes = 64;
  snapshot.histogram[BucketForAllocationSize(64)].allocCount = 1;
  snapshot.histogram[BucketForAllocationSize(64)].requestedBytes = 64;

  const std::string report = FormatMemoryProfileReport("unit", snapshot);
  EXPECT_THAT(report, AllOf(HasSubstr("MEM_PROFILE label=unit"), HasSubstr("stage=xml_parse"),
                            HasSubstr("MEM_BUCKET label=unit bucket=6 min_bytes=64")));
}

TEST(PipelineMemoryCeilingTest, XmlAndCssStandaloneParse) {
  const std::string xmlSource = MakeRepeatedAttributesSvg();
  const std::string cssSource = MakeHeavyCssStylesheet();
  ParseWarningSink warnings = ParseWarningSink::Disabled();

  MemoryProfileScope scope;
  {
    PipelineStageScope xmlScope(PipelineStage::XmlParse);
    auto parsed = xml::XMLParser::Parse(xmlSource);
    ASSERT_THAT(parsed, NoParseError());
  }
  {
    PipelineStageScope cssScope(PipelineStage::CssParse);
    auto stylesheet = css::CSS::ParseStylesheet(cssSource, warnings);
    EXPECT_THAT(stylesheet.rules().size(), Eq(256u));
  }
  const MemoryProfileSnapshot snapshot = scope.stop();
  EmitReport("standalone_xml_css", snapshot);

  ExpectStageWithinBudget(snapshot.stages[static_cast<std::size_t>(PipelineStage::XmlParse)],
                          kXmlParseBudget);
  ExpectStageWithinBudget(snapshot.stages[static_cast<std::size_t>(PipelineStage::CssParse)],
                          kCssParseBudget);
}

TEST(PipelineMemoryCeilingTest, MultiFeatureParseDrawAndSteadyStateRerender) {
  const std::string source = MakeMultiFeatureSvg();
  ParseWarningSink warnings = ParseWarningSink::Disabled();

  MemoryProfileScope scope;
  svg::SVGDocument document;
  {
    PipelineStageScope parseScope(PipelineStage::SvgDom);
    auto parsed = svg::parser::SVGParser::ParseSVG(source, warnings);
    ASSERT_THAT(parsed, NoParseError());
    document = std::move(parsed.result());
  }

  svg::RendererTinySkia renderer;
  {
    PipelineStageScope drawScope(PipelineStage::RendererDraw);
    renderer.draw(document);
  }
  {
    PipelineStageScope noopScope(PipelineStage::RerenderNoOp);
    renderer.draw(document);
  }
  {
    PipelineStageScope mutateScope(PipelineStage::RerenderMutate);
    document.svgElement().setTransform(Transform2d::Translate({1.0, 0.0}));
    renderer.draw(document);
  }
  const MemoryProfileSnapshot snapshot = scope.stop();
  EmitReport("multi_feature_pipeline", snapshot);

  EXPECT_THAT(snapshot.stages[static_cast<std::size_t>(PipelineStage::SvgDom)].allocCount, Gt(0u));
  EXPECT_THAT(snapshot.stages[static_cast<std::size_t>(PipelineStage::RendererDraw)].allocCount,
              Gt(0u));
  ExpectStageWithinBudget(snapshot.stages[static_cast<std::size_t>(PipelineStage::RerenderNoOp)],
                          kSplashRerenderNoOpBudget);
}

TEST(PipelineMemoryCeilingTest, DonnerSplashParseDrawAndSteadyStateRerender) {
  const std::optional<std::string> source = ReadRunfile("donner_splash.svg");
  ASSERT_THAT(source, Optional(testing::Not(testing::IsEmpty())));
  ParseWarningSink warnings = ParseWarningSink::Disabled();

  MemoryProfileScope scope;
  svg::SVGDocument document;
  {
    PipelineStageScope parseScope(PipelineStage::SvgDom);
    auto parsed = svg::parser::SVGParser::ParseSVG(*source, warnings);
    ASSERT_THAT(parsed, NoParseError());
    document = std::move(parsed.result());
  }

  svg::RendererTinySkia renderer;
  {
    PipelineStageScope drawScope(PipelineStage::RendererDraw);
    renderer.draw(document);
  }
  {
    PipelineStageScope noopScope(PipelineStage::RerenderNoOp);
    renderer.draw(document);
  }
  {
    PipelineStageScope mutateScope(PipelineStage::RerenderMutate);
    document.svgElement().setTransform(Transform2d::Translate({1.0, 0.0}));
    renderer.draw(document);
  }
  const MemoryProfileSnapshot snapshot = scope.stop();
  EmitReport("donner_splash_pipeline", snapshot);

  ExpectStageWithinBudget(snapshot.stages[static_cast<std::size_t>(PipelineStage::SvgDom)],
                          kSplashParseBudget);
  ExpectStageWithinBudget(snapshot.stages[static_cast<std::size_t>(PipelineStage::RendererDraw)],
                          kSplashFirstDrawBudget);
  ExpectStageWithinBudget(snapshot.stages[static_cast<std::size_t>(PipelineStage::RerenderNoOp)],
                          kSplashRerenderNoOpBudget);
}

}  // namespace
}  // namespace donner::benchmarks::memory_profile
