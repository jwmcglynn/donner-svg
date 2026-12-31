/// @file
/// Benchmark comparing direct rendering vs compositor modes across scene complexity, canvas sizes,
/// interaction workloads, and both TinySkia and Geode backends.

#include <algorithm>
#include <chrono>
#include <cinttypes>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "donner/base/ParseWarningSink.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGGraphicsElement.h"
#include "donner/svg/compositor/CompositorController.h"
#include "donner/svg/compositor/MandatoryHintDetector.h"
#include "donner/svg/parser/SVGParser.h"
#include "donner/svg/renderer/RendererDriver.h"
#include "donner/svg/renderer/RendererGeode.h"
#include "donner/svg/renderer/RendererTinySkia.h"
#include "donner/svg/renderer/geode/GeodeDevice.h"

namespace {

using Clock = std::chrono::steady_clock;
using donner::Transform2d;
using donner::Vector2d;
using donner::Vector2i;
using donner::svg::RendererBitmap;
using donner::svg::RendererDriver;
using donner::svg::RendererGeode;
using donner::svg::RendererInterface;
using donner::svg::RendererReadbackStats;
using donner::svg::RendererResourceStats;
using donner::svg::RendererTinySkia;
using donner::svg::RenderViewport;
using donner::svg::SVGDocument;
using donner::svg::SVGGraphicsElement;
using donner::svg::compositor::CompositorConfig;
using donner::svg::compositor::CompositorController;
using donner::svg::compositor::InteractionHint;
using donner::svg::compositor::MandatoryHintScope;

struct BenchConfig {
  std::string backend = "all";
  std::string scene = "all";
  std::string mode = "all";
  std::string size = "all";
  std::string workload = "all";
  int iterations = 15;
  int warmup = 3;
};

struct BenchSize {
  const char* name;
  int width;
  int height;
};

double ToMs(Clock::duration duration) {
  return std::chrono::duration<double, std::milli>(duration).count();
}

double Percentile(std::vector<double> values, double p) {
  if (values.empty()) {
    return 0.0;
  }
  std::sort(values.begin(), values.end());
  const double rank = p * static_cast<double>(values.size() - 1);
  const std::size_t lo = static_cast<std::size_t>(std::floor(rank));
  const std::size_t hi = std::min(values.size() - 1, lo + 1);
  const double frac = rank - static_cast<double>(lo);
  return values[lo] * (1.0 - frac) + values[hi] * frac;
}

bool MatchesFilter(std::string_view filter, std::string_view value) {
  return filter == "all" || filter == value;
}

std::string ReadFile(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    return {};
  }
  return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
}

std::string MakeSimpleScene(int width, int height) {
  std::ostringstream out;
  out << R"(<svg xmlns="http://www.w3.org/2000/svg" width=")" << width << R"(" height=")" << height
      << R"(" viewBox="0 0 1280 720">)";
  out << R"(<g id="panRoot">)";
  out << R"(<rect x="0" y="0" width="1280" height="720" fill="#181c24"/>)";
  for (int i = 0; i < 8; ++i) {
    const int x = 60 + i * 140;
    const int y = 120 + (i % 3) * 140;
    out << R"svg(<rect x=")svg" << x << R"svg(" y=")svg" << y
        << R"svg(" width="110" height="90" rx="10" fill="hsl()svg" << (i * 41) % 360
        << R"svg(, 65%, 52%)"/>)svg";
  }
  out << R"(<g id="animGroup" opacity="0.65">)";
  out << R"(<circle cx="420" cy="360" r="85" fill="#4cc9f0"/>)";
  out << R"(<circle cx="510" cy="360" r="85" fill="#f72585"/>)";
  out << R"(</g>)";
  out << R"(<rect id="dragTarget" x="780" y="290" width="120" height="120" rx="14" fill="#fee440"/>)";
  out << R"(</g></svg>)";
  return out.str();
}

std::string MakeMediumScene(int width, int height) {
  std::ostringstream out;
  out << R"(<svg xmlns="http://www.w3.org/2000/svg" width=")" << width << R"(" height=")" << height
      << R"(" viewBox="0 0 1280 720">)";
  out << R"(<defs>)";
  out << R"(<linearGradient id="bgGrad" x1="0" y1="0" x2="1" y2="1">)"
      << R"(<stop offset="0" stop-color="#141824"/><stop offset="1" stop-color="#28354f"/>)"
      << R"(</linearGradient>)";
  out << R"(<radialGradient id="glowGrad" cx="0.5" cy="0.5" r="0.5">)"
      << R"(<stop offset="0" stop-color="#48cae4"/><stop offset="1" stop-color="#023e8a"/>)"
      << R"(</radialGradient>)";
  out << R"(<clipPath id="cardClip"><rect x="40" y="40" width="1200" height="640" rx="20"/></clipPath>)";
  out << R"(</defs>)";
  out << R"(<g id="panRoot">)";
  out << R"svg(<rect x="0" y="0" width="1280" height="720" fill="url(#bgGrad)"/>)svg";
  out << R"svg(<g clip-path="url(#cardClip)">)svg";
  for (int g = 0; g < 4; ++g) {
    out << R"svg(<g id="bucket)svg" << g << R"svg(" opacity=")svg" << (g % 2 == 0 ? "0.85" : "0.7")
        << R"svg(">)svg";
    for (int i = 0; i < 44; ++i) {
      const int idx = g * 44 + i;
      const double x = 55.0 + (idx % 22) * 53.0;
      const double y = 60.0 + (idx / 22) * 76.0;
      if (idx % 5 == 0) {
        out << R"svg(<circle cx=")svg" << (x + 22.0) << R"svg(" cy=")svg" << (y + 22.0)
            << R"svg(" r="20" fill="url(#glowGrad)"/>)svg";
      } else {
        out << R"svg(<path d="M)svg" << x << " " << y
            << R"svg( h40 l6 24 l-6 24 h-40 l-6 -24 z" fill="hsl()svg" << (idx * 17) % 360
            << R"svg(, 62%, 52%)" stroke="#0e1116" stroke-width="1"/>)svg";
      }
    }
    out << R"(</g>)";
  }
  out << R"(</g>)";
  out << R"(<g id="animGroup" opacity="0.8">)";
  out << R"(<rect x="520" y="240" width="160" height="120" rx="18" fill="#f72585"/>)";
  out << R"(</g>)";
  out << R"(<rect id="dragTarget" x="780" y="300" width="130" height="130" rx="16" fill="#ffd166" stroke="#111" stroke-width="2"/>)";
  out << R"(</g></svg>)";
  return out.str();
}

std::string MakeHeavyVectorScene(int width, int height) {
  std::ostringstream out;
  out << R"(<svg xmlns="http://www.w3.org/2000/svg" width=")" << width << R"(" height=")" << height
      << R"(" viewBox="0 0 1280 720">)";
  out << R"(<g id="panRoot">)";
  out << R"(<rect x="0" y="0" width="1280" height="720" fill="#10131a"/>)";
  constexpr int kGroups = 8;
  constexpr int kPerGroup = 250;
  for (int g = 0; g < kGroups; ++g) {
    out << R"(<g id="vecGroup)" << g << R"(">)";
    for (int i = 0; i < kPerGroup; ++i) {
      const int idx = g * kPerGroup + i;
      const int col = idx % 50;
      const int row = idx / 50;
      const double x = 16.0 + col * 24.8;
      const double y = 14.0 + row * 17.2;
      out << R"svg(<path d="M)svg" << x << " " << y
          << R"svg( h20 v12 c-4 2 -16 2 -20 0 z" fill="hsl()svg" << (idx * 11) % 360
          << R"svg(, 60%, 50%)"/>)svg";
    }
    out << R"(</g>)";
  }
  out << R"(<g id="animGroup">)";
  out << R"(<rect x="200" y="200" width="90" height="90" rx="12" fill="#06d6a0"/>)";
  out << R"(</g>)";
  out << R"(<rect id="dragTarget" x="620" y="340" width="110" height="90" rx="12" fill="#ef476f" stroke="#fff" stroke-width="2"/>)";
  out << R"(</g></svg>)";
  return out.str();
}

std::string MakeHeavyFilterScene(int width, int height) {
  std::ostringstream out;
  out << R"(<svg xmlns="http://www.w3.org/2000/svg" width=")" << width << R"(" height=")" << height
      << R"(" viewBox="0 0 1280 720">)";
  out << R"(<defs>)";
  for (int f = 0; f < 4; ++f) {
    out << R"(<filter id="blur)" << f << R"(" x="-30%" y="-30%" width="160%" height="160%">)"
        << R"(<feGaussianBlur in="SourceAlpha" stdDeviation=")" << (6 + f * 3)
        << R"(" result="b"/>)"
        << R"(<feOffset in="b" dx="8" dy="10" result="o"/>)"
        << R"(<feFlood flood-color="#000000" flood-opacity="0.55" result="c"/>)"
        << R"(<feComposite in="c" in2="o" operator="in" result="s"/>)"
        << R"(<feMerge><feMergeNode in="s"/><feMergeNode in="SourceGraphic"/></feMerge>)"
        << R"(</filter>)";
  }
  out << R"(</defs>)";
  out << R"(<g id="panRoot">)";
  out << R"(<rect x="0" y="0" width="1280" height="720" fill="#171b24"/>)";
  for (int i = 0; i < 120; ++i) {
    const int col = i % 15;
    const int row = i / 15;
    const double x = 24.0 + col * 82.0;
    const double y = 24.0 + row * 84.0;
    out << R"svg(<rect x=")svg" << x << R"svg(" y=")svg" << y
        << R"svg(" width="66" height="62" rx="8" fill="hsl()svg" << (i * 23) % 360
        << R"svg(, 58%, 48%)"/>)svg";
  }
  for (int f = 0; f < 4; ++f) {
    out << R"svg(<g filter="url(#blur)svg" << f << R"svg()">)svg";
    out << R"svg(<rect x=")svg" << (100 + f * 260) << R"svg(" y=")svg" << (160 + (f % 2) * 160)
        << R"svg(" width="220" height="170" rx="22" fill="hsl()svg" << (f * 80 + 20)
        << R"svg(, 70%, 56%)"/>)svg";
    out << R"(<circle cx=")" << (210 + f * 260) << R"(" cy=")" << (245 + (f % 2) * 160)
        << R"(" r="52" fill="#f8f9fa" opacity="0.85"/>)";
    out << R"(</g>)";
  }
  out << R"(<g id="animGroup" opacity="0.9">)";
  out << R"(<circle cx="640" cy="360" r="64" fill="#4cc9f0"/>)";
  out << R"(</g>)";
  out << R"(<rect id="dragTarget" x="920" y="420" width="120" height="100" rx="14" fill="#ffd166"/>)";
  out << R"(</g></svg>)";
  return out.str();
}

std::string LoadScene(std::string_view sceneName, int width, int height) {
  if (sceneName == "simple") {
    return MakeSimpleScene(width, height);
  }
  if (sceneName == "medium") {
    return MakeMediumScene(width, height);
  }
  if (sceneName == "heavy_vector") {
    return MakeHeavyVectorScene(width, height);
  }
  if (sceneName == "heavy_filter") {
    return MakeHeavyFilterScene(width, height);
  }
  if (sceneName == "splash") {
    return ReadFile("donner_splash.svg");
  }
  return {};
}

bool ParseDocument(std::string_view source, SVGDocument& document, int width, int height) {
  donner::ParseWarningSink warnings = donner::ParseWarningSink::Disabled();
  donner::svg::parser::SVGParser::Options options;
  options.maximumTreeNodes = 16 * 1024;
  auto parsed = donner::svg::parser::SVGParser::ParseSVG(source, warnings, options);
  if (parsed.hasError()) {
    std::fprintf(stderr, "parse error: %s\n", std::string(parsed.error().reason).c_str());
    return false;
  }
  document = std::move(parsed.result());
  document.setCanvasSize(width, height);
  return true;
}

uint64_t HashBitmap(const RendererBitmap& bitmap) {
  uint64_t hash = 14695981039346656037ull;
  const std::size_t rowBytes = static_cast<std::size_t>(bitmap.dimensions.x) * 4u;
  for (int y = 0; y < bitmap.dimensions.y; ++y) {
    const uint8_t* row = bitmap.pixels.data() + static_cast<std::size_t>(y) * bitmap.rowBytes;
    for (std::size_t x = 0; x < rowBytes; ++x) {
      hash ^= row[x];
      hash *= 1099511628211ull;
    }
  }
  return hash;
}

std::optional<CompositorConfig> MakeCompositorConfig(std::string_view mode) {
  if (mode == "direct") {
    return std::nullopt;
  }
  CompositorConfig config;
  config.deferFirstFrameWarmup = false;
  if (mode == "auto" || mode == "auto-payloadless") {
    config.promotionPolicy = donner::svg::compositor::PromotionPolicy::DirectFirst;
    config.mandatoryHintScope = MandatoryHintScope::FilterOnly;
    config.autoPromoteAnimations = false;
    config.complexityBucketing = true;
    // INVARIANT: Mirror RenderWorker's Auto policy; auto-payloadless measures standalone default.
    config.preserveCompleteTileSet = (mode == "auto");
    return config;
  }
  if (mode == "filter-only") {
    config.mandatoryHintScope = MandatoryHintScope::FilterOnly;
    config.autoPromoteAnimations = false;
    config.complexityBucketing = false;
    return config;
  }
  if (mode == "all") {
    config.mandatoryHintScope = MandatoryHintScope::All;
    config.autoPromoteAnimations = true;
    config.complexityBucketing = true;
    return config;
  }
  return std::nullopt;
}

std::unique_ptr<RendererInterface> CreateRenderer(
    std::string_view backend, const std::shared_ptr<donner::geode::GeodeDevice>& device) {
  if (backend == "geode") {
    return std::make_unique<RendererGeode>(device, /*verbose=*/false);
  }
  return std::make_unique<RendererTinySkia>(/*verbose=*/false);
}

struct BenchTargets {
  std::optional<donner::svg::SVGElement> pan;
  std::optional<donner::svg::SVGElement> drag;
  std::optional<donner::svg::SVGElement> anim;
};

BenchTargets SelectBenchTargets(SVGDocument& document) {
  BenchTargets targets;
  targets.pan = document.querySelector("#panRoot");
  targets.drag = document.querySelector("#dragTarget");
  if (!targets.drag.has_value()) {
    targets.drag = document.querySelector("#Donner");
  }
  targets.anim = document.querySelector("#animGroup");
  if (!targets.anim.has_value()) {
    targets.anim = document.querySelector("#Sparks");
  }
  if (!targets.anim.has_value()) {
    targets.anim = targets.drag;
  }
  return targets;
}

Transform2d ApplyWorkloadStep(std::string_view workload, BenchTargets& targets, int step) {
  if (workload == "drag" && targets.drag.has_value()) {
    targets.drag->cast<SVGGraphicsElement>().setTransform(
        Transform2d::Translate((step % 25) * 4.0, (step % 17) * 3.0));
    return Transform2d();
  }
  if (workload == "pan") {
    const double tx = (step % 25) * 5.0;
    const double ty = (step % 15) * 3.0;
    if (targets.pan.has_value()) {
      const Transform2d parentFromPan = Transform2d::Translate(tx, ty);
      targets.pan->cast<SVGGraphicsElement>().setTransform(parentFromPan);
      return Transform2d();
    }
    const Transform2d surfaceFromCanvas = Transform2d::Translate(tx, ty);
    return surfaceFromCanvas;
  }
  if (workload == "zoom") {
    const double scale = 0.75 + 0.08 * static_cast<double>(step % 10);
    return Transform2d::Scale(scale, scale);
  }
  if (workload == "anim" && targets.anim.has_value()) {
    targets.anim->cast<SVGGraphicsElement>().setTransform(
        Transform2d::Translate(std::sin(step * 0.4) * 30.0, std::cos(step * 0.4) * 20.0));
    targets.anim->setAttribute("opacity",
                               std::to_string(0.4 + 0.5 * std::abs(std::sin(step * 0.3))));
  }
  return Transform2d();
}

bool WaitForGpuIdle(const std::shared_ptr<donner::geode::GeodeDevice>& device) {
  if (device == nullptr) {
    return true;
  }
  const donner::geode::GpuWaitResult result = device->waitForQueueIdle();
  if (result != donner::geode::GpuWaitResult::Complete) {
    std::fprintf(stderr, "GeodeDevice::waitForQueueIdle failed (result=%d)\n",
                 static_cast<int>(result));
    return false;
  }
  return true;
}

bool RenderBenchFrame(CompositorController* compositor, RendererInterface& renderer,
                      SVGDocument& document, const RenderViewport& viewport,
                      const Transform2d& surfaceFromCanvas,
                      const std::shared_ptr<donner::geode::GeodeDevice>& device) {
  if (compositor != nullptr) {
    compositor->renderFrame(viewport, surfaceFromCanvas);
  } else {
    RendererDriver driver(renderer);
    driver.draw(document, viewport, surfaceFromCanvas);
  }
  return WaitForGpuIdle(device);
}

uint64_t CaptureIdlePixelHash(RendererInterface& renderer, const BenchSize& size,
                              std::string_view workload) {
  // INVARIANT: Hash outside the timed window so readback never perturbs frame times or ordinary
  // stats.
  if (size.width > 1280 || workload != "idle") {
    return 0;
  }
  const RendererBitmap snapshot = renderer.takeSnapshot();
  return snapshot.empty() ? 0 : HashBitmap(snapshot);
}

void PrintBenchRow(std::string_view backend, std::string_view sceneName, const BenchSize& size,
                   std::string_view mode, std::string_view workload, const BenchConfig& config,
                   double firstMs, const std::vector<double>& samplesMs, size_t peakRetainedBytes,
                   uint64_t peakSurfaceBytes, RendererInterface& renderer,
                   const CompositorController* compositor) {
  const RendererResourceStats stats = renderer.resourceStats();
  const RendererReadbackStats readbacks = renderer.consumeReadbackStats();
  const CompositorController::BitmapMemoryBreakdown mem =
      compositor != nullptr ? compositor->bitmapMemoryBreakdown()
                            : CompositorController::BitmapMemoryBreakdown{};
  const size_t retainedBytes = mem.segmentBitmapBytes + mem.segmentTextureBytes +
                               mem.layerBitmapBytes + mem.layerTextureBytes;
  const int overBudget = static_cast<int>(
      std::count_if(samplesMs.begin(), samplesMs.end(), [](double ms) { return ms > 8.33; }));
  const uint64_t pixelsHash = CaptureIdlePixelHash(renderer, size, workload);
  const size_t layers = compositor != nullptr ? compositor->layerCount() : 0u;
  std::printf(
      "BENCH backend=%.*s scene=%.*s size=%s mode=%.*s workload=%.*s "
      "first_ms=%.3f p50_ms=%.3f p95_ms=%.3f p99_ms=%.3f max_ms=%.3f over_8_33=%d/%d "
      "retained_bytes=%zu seg_bytes=%zu layer_bytes=%zu peak_retained_bytes=%zu "
      "tiles=%zu layers=%zu surface_bytes=%" PRIu64 " surface_peak_bytes=%" PRIu64
      " readback_count=%d shared_tail_bytes=%" PRIu64 " pixels_hash=%016" PRIx64 "\n",
      static_cast<int>(backend.size()), backend.data(), static_cast<int>(sceneName.size()),
      sceneName.data(), size.name, static_cast<int>(mode.size()), mode.data(),
      static_cast<int>(workload.size()), workload.data(), firstMs, Percentile(samplesMs, 0.50),
      Percentile(samplesMs, 0.95), Percentile(samplesMs, 0.99), Percentile(samplesMs, 1.0),
      overBudget, config.iterations, retainedBytes,
      mem.segmentBitmapBytes + mem.segmentTextureBytes,
      mem.layerBitmapBytes + mem.layerTextureBytes, peakRetainedBytes,
      mem.segmentCount + mem.layerCount, layers, stats.surfaceBytes, peakSurfaceBytes,
      readbacks.count, readbacks.sharedTextureTailBytes, pixelsHash);
}

std::optional<double> WarmupBenchCase(const BenchConfig& config, std::string_view workload,
                                      BenchTargets& targets, CompositorController* compositor,
                                      RendererInterface& renderer, SVGDocument& document,
                                      const RenderViewport& viewport,
                                      const std::shared_ptr<donner::geode::GeodeDevice>& device) {
  (void)renderer.consumeReadbackStats();
  const auto firstStart = Clock::now();
  if (!RenderBenchFrame(compositor, renderer, document, viewport, Transform2d(), device)) {
    return std::nullopt;
  }
  const double firstMs = ToMs(Clock::now() - firstStart);
  if (compositor != nullptr && workload == "drag" && targets.drag.has_value()) {
    static_cast<void>(compositor->promoteEntity(targets.drag->unsafeEntityHandle().entity(),
                                                InteractionHint::ActiveDrag));
    if (!RenderBenchFrame(compositor, renderer, document, viewport, Transform2d(), device)) {
      return std::nullopt;
    }
  }
  for (int i = 0; i < config.warmup; ++i) {
    if (!RenderBenchFrame(compositor, renderer, document, viewport,
                          ApplyWorkloadStep(workload, targets, i), device)) {
      return std::nullopt;
    }
  }
  return firstMs;
}

bool RunCase(const BenchConfig& config, std::string_view backend, std::string_view sceneName,
             const BenchSize& size, std::string_view mode, std::string_view workload,
             const std::shared_ptr<donner::geode::GeodeDevice>& device) {
  const std::string source = LoadScene(sceneName, size.width, size.height);
  if (source.empty()) {
    std::fprintf(stderr, "empty scene: %.*s\n", static_cast<int>(sceneName.size()),
                 sceneName.data());
    return false;
  }
  SVGDocument document;
  if (!ParseDocument(source, document, size.width, size.height)) {
    return false;
  }
  std::unique_ptr<RendererInterface> renderer = CreateRenderer(backend, device);
  const std::optional<CompositorConfig> compositorConfig = MakeCompositorConfig(mode);
  std::unique_ptr<CompositorController> compositor =
      compositorConfig.has_value()
          ? std::make_unique<CompositorController>(document, *renderer, *compositorConfig)
          : nullptr;
  const RenderViewport viewport{.size = Vector2d(size.width, size.height), .devicePixelRatio = 1.0};
  BenchTargets targets = SelectBenchTargets(document);
  const std::optional<double> firstMs = WarmupBenchCase(config, workload, targets, compositor.get(),
                                                        *renderer, document, viewport, device);
  if (!firstMs.has_value()) {
    return false;
  }

  std::vector<double> samplesMs;
  samplesMs.reserve(static_cast<std::size_t>(config.iterations));
  size_t peakRetainedBytes = compositor != nullptr ? compositor->peakRetainedMemoryBytes() : 0u;
  uint64_t peakSurfaceBytes = renderer->resourceStats().surfacePeakBytes;
  for (int i = 0; i < config.iterations; ++i) {
    const Transform2d surfaceFromCanvas = ApplyWorkloadStep(workload, targets, config.warmup + i);
    const auto start = Clock::now();
    if (!RenderBenchFrame(compositor.get(), *renderer, document, viewport, surfaceFromCanvas,
                          device)) {
      return false;
    }
    samplesMs.push_back(ToMs(Clock::now() - start));
    peakRetainedBytes = std::max(
        peakRetainedBytes, compositor != nullptr ? compositor->peakRetainedMemoryBytes() : 0u);
    peakSurfaceBytes = std::max(peakSurfaceBytes, renderer->resourceStats().surfacePeakBytes);
  }

  PrintBenchRow(backend, sceneName, size, mode, workload, config, *firstMs, samplesMs,
                peakRetainedBytes, peakSurfaceBytes, *renderer, compositor.get());
  return true;
}

bool RunBenchModesAndWorkloads(const BenchConfig& config, std::string_view backend,
                               std::string_view scene, const BenchSize& size,
                               const std::shared_ptr<donner::geode::GeodeDevice>& device) {
  const std::vector<std::string_view> modes = {"direct", "auto", "auto-payloadless", "filter-only",
                                               "all"};
  const std::vector<std::string_view> workloads = {"idle", "drag", "pan", "zoom", "anim"};
  for (const std::string_view mode : modes) {
    if (!MatchesFilter(config.mode, mode)) {
      continue;
    }
    for (const std::string_view workload : workloads) {
      if (MatchesFilter(config.workload, workload) &&
          !RunCase(config, backend, scene, size, mode, workload, device)) {
        return false;
      }
    }
  }
  return true;
}

bool RunBenchMatrix(const BenchConfig& config,
                    const std::shared_ptr<donner::geode::GeodeDevice>& device) {
  const std::vector<std::string_view> backends = {"geode", "tiny-skia"};
  const std::vector<std::string_view> scenes = {"simple", "medium", "heavy_vector", "heavy_filter",
                                                "splash"};
  const std::vector<BenchSize> sizes = {
      {"1280x720", 1280, 720},
      {"3840x2160", 3840, 2160},
      {"5120x2880", 5120, 2880},
  };
  for (const std::string_view backend : backends) {
    if (!MatchesFilter(config.backend, backend)) {
      continue;
    }
    const auto backendDevice = backend == "geode" ? device : nullptr;
    for (const std::string_view scene : scenes) {
      if (!MatchesFilter(config.scene, scene)) {
        continue;
      }
      for (const BenchSize& size : sizes) {
        if (MatchesFilter(config.size, size.name) &&
            !RunBenchModesAndWorkloads(config, backend, scene, size, backendDevice)) {
          return false;
        }
      }
    }
  }
  return true;
}

BenchConfig ParseArgs(int argc, char* argv[]) {
  BenchConfig config;
  for (int i = 1; i < argc; ++i) {
    const std::string_view arg(argv[i]);
    if (arg.starts_with("--backend=")) {
      config.backend = arg.substr(10);
    } else if (arg.starts_with("--scene=")) {
      config.scene = arg.substr(8);
    } else if (arg.starts_with("--mode=")) {
      config.mode = arg.substr(7);
    } else if (arg.starts_with("--size=")) {
      config.size = arg.substr(7);
    } else if (arg.starts_with("--workload=")) {
      config.workload = arg.substr(11);
    } else if (arg.starts_with("--iterations=")) {
      config.iterations = std::max(1, std::atoi(arg.substr(13).data()));
    } else if (arg.starts_with("--warmup=")) {
      config.warmup = std::max(0, std::atoi(arg.substr(9).data()));
    }
  }
  return config;
}

}  // namespace

int main(int argc, char* argv[]) {
  const BenchConfig config = ParseArgs(argc, argv);
  std::shared_ptr<donner::geode::GeodeDevice> device;
  if (MatchesFilter(config.backend, "geode")) {
    device = donner::geode::GeodeDevice::CreateHeadless();
    if (!device) {
      std::fprintf(stderr, "unable to create headless GeodeDevice\n");
      return 1;
    }
  }
  return RunBenchMatrix(config, device) ? 0 : 1;
}
