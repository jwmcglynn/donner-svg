/// @file
/// Regression coverage for the offscreen (surface-less) arm of the editor's
/// WebGPU frame path.
///
/// `EditorWindow::endFrameImpl` renders into one of two targets: the
/// presentable window surface, or - when there is no surface - an offscreen
/// texture.
/// `EditorWindowOptions::forceOffscreenRenderTarget` makes that arm reachable
/// on every platform, so both the macOS and Linux lanes exercise it.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <thread>

#include "donner/base/tests/EnvironmentCapabilityGate.h"
#include "donner/editor/gui/EditorWindow.h"
#include "donner/gpu/tests/GpuTestUtils.h"
#include "donner/svg/renderer/geode/GeodeDevice.h"
#include "donner/svg/renderer/geode/GeodeGpuWait.h"
#if defined(__APPLE__)
#include "donner/gpu/metal/MetalDevice.h"
#include "donner/svg/renderer/geode/GeodeNativeRoot.h"
#endif
#include "donner/svg/renderer/tests/RgbaTestMatchers.h"

namespace donner::editor::gui {
namespace {

using svg::test::Near;
using svg::test::Rgba;

std::array<std::uint8_t, 4> PixelAt(const svg::RendererBitmap& bitmap, int x, int y) {
  const std::size_t offset =
      static_cast<std::size_t>(y) * bitmap.rowBytes + static_cast<std::size_t>(x) * 4u;
  return {bitmap.pixels[offset], bitmap.pixels[offset + 1], bitmap.pixels[offset + 2],
          bitmap.pixels[offset + 3]};
}

/// Options of a small hidden window whose frames read back.
EditorWindowOptions ReadbackWindowOptions() {
  return EditorWindowOptions{
      .title = "Frame Readback Limit Test",
      .initialWidth = 64,
      .initialHeight = 48,
      .visible = false,
      .forceOffscreenRenderTarget = true,
      .enableFramebufferReadback = true,
  };
}

}  // namespace

// Guards the default so the option cannot silently start forcing offscreen
// rendering in the shipped editor.
TEST(EditorWindowOffscreenTargetTest, ForceOffscreenRenderTargetDefaultsOff) {
  EXPECT_FALSE(EditorWindowOptions{}.forceOffscreenRenderTarget);
}

// A hidden replay window must keep the size it asked for, whatever the host
// display can show. macOS constrains a titled window's frame to the display it
// lands on, so a replay window recorded at 1600x900 came back at 1024x645 on a
// runner with a small virtual display: the dock layout reflowed, the render
// pane moved, and every capture test that crops device pixels or injects a
// canvas-relative click compared the wrong region while the replay still
// reported success.
//
// The constraint depends on where the window lands, not on size alone. The
// first window in a process is centered and escapes it on a large display, so
// reaching the clamp here takes a second, cascaded window that is larger than
// the screen. That is also why only part of the replay suite failed in CI.
//
// Assert on the logical window size rather than the framebuffer: points are
// what AppKit constrains, and the comparison then holds at any backing scale
// instead of assuming the host is 1x.
TEST(EditorWindowOffscreenTargetTest, HiddenWindowsKeepTheirRequestedSize) {
  constexpr Vector2i kFirstRequested(1600, 900);
  constexpr Vector2i kOversizedRequested(4000, 2400);

  // Returned by value: C++17 guaranteed copy elision constructs into the
  // caller's storage, so EditorWindow needs neither a copy nor a move ctor.
  const auto openHidden = [](Vector2i requested) {
    return EditorWindow(EditorWindowOptions{
        .title = "Hidden Window Size Test",
        .initialWidth = requested.x,
        .initialHeight = requested.y,
        .visible = false,
        .offscreen = true,
    });
  };

  {
    EditorWindow first = openHidden(kFirstRequested);
#if defined(__linux__)
    DONNER_REQUIRE_ENVIRONMENT_CAPABILITY(
        first.glUnavailable() ? std::string("the hidden editor window got no GPU context")
                              : std::string(),
        "Vulkan");
    ASSERT_TRUE(first.valid());
#else
    if (!first.valid()) {
      GTEST_SKIP() << "editor window is unavailable on this host";
    }
#endif
    EXPECT_EQ(first.windowSize(), kFirstRequested);
  }

  EditorWindow oversized = openHidden(kOversizedRequested);
  ASSERT_TRUE(oversized.valid());
  EXPECT_EQ(oversized.windowSize(), kOversizedRequested)
      << "the host constrained the hidden replay window to its display";
}

TEST(EditorWindowOffscreenTargetTest, ForcedOffscreenTargetRendersAndReadsBackOnEveryPlatform) {
  EditorWindow window(EditorWindowOptions{
      .title = "Forced Offscreen WGPU Readback Test",
      .initialWidth = 64,
      .initialHeight = 48,
      .visible = false,
      .forceOffscreenRenderTarget = true,
      .clearColor = {0.0f, 0.0f, 1.0f, 1.0f},
      .enableFramebufferReadback = true,
  });
#if defined(__linux__)
  // Linux always has a software Vulkan adapter (lavapipe) available, so an
  // unusable window here is a real regression, not a host capability gap.
  ASSERT_TRUE(window.valid());
#else
  if (!window.valid()) {
    GTEST_SKIP() << "WebGPU editor window is unavailable on this host";
  }
#endif
  ASSERT_NE(window.geodeFramebufferDevice(), nullptr);

  // The window is backed by an offscreen texture rather than a presentable
  // surface, which is exactly the configuration the offscreen arm handles.
  ASSERT_TRUE(window.usingOffscreenRenderTarget());

  const Vector2i framebufferSize = window.framebufferSize();
  ASSERT_GT(framebufferSize.x, 0);
  ASSERT_GT(framebufferSize.y, 0);

  window.beginFrame();
  const svg::RendererBitmap frame = window.endFrameAndReadPixels();

  // A frame that bailed out before the render pass reads back empty.
  ASSERT_FALSE(frame.empty())
      << "endFrameImpl produced no offscreen frame; the offscreen render target was most likely "
         "rejected before the render pass";
  EXPECT_EQ(frame.dimensions, framebufferSize);
  EXPECT_EQ(frame.rowBytes, static_cast<std::size_t>(framebufferSize.x) * 4u);

  // Opaque blue, the configured clear color, proves the frame was cleared and
  // copied out of the offscreen texture rather than left zero-initialized.
  EXPECT_THAT(PixelAt(frame, 8, 8),
              Rgba(testing::Le(3), testing::Le(3), Near(255, 3), testing::Eq(255)));
  EXPECT_THAT(PixelAt(frame, framebufferSize.x - 1, framebufferSize.y - 1),
              Rgba(testing::Le(3), testing::Le(3), Near(255, 3), testing::Eq(255)));
}

// Two consecutive frames from the same window: the offscreen arm must keep
// rendering into the texture it already created rather than dropping the
// target after the first present-less frame.
TEST(EditorWindowOffscreenTargetTest, ForcedOffscreenTargetKeepsRenderingAcrossFrames) {
  EditorWindow window(EditorWindowOptions{
      .title = "Forced Offscreen WGPU Repeat Frame Test",
      .initialWidth = 64,
      .initialHeight = 48,
      .visible = false,
      .forceOffscreenRenderTarget = true,
      .clearColor = {0.0f, 1.0f, 0.0f, 1.0f},
      .enableFramebufferReadback = true,
  });
#if defined(__linux__)
  ASSERT_TRUE(window.valid());
#else
  if (!window.valid()) {
    GTEST_SKIP() << "WebGPU editor window is unavailable on this host";
  }
#endif
  ASSERT_TRUE(window.usingOffscreenRenderTarget());

  window.beginFrame();
  const svg::RendererBitmap first = window.endFrameAndReadPixels();
  ASSERT_FALSE(first.empty());

  window.beginFrame();
  const svg::RendererBitmap second = window.endFrameAndReadPixels();
  ASSERT_FALSE(second.empty()) << "the offscreen target did not survive the first frame";
  EXPECT_EQ(second.dimensions, first.dimensions);
  EXPECT_TRUE(window.usingOffscreenRenderTarget());
  EXPECT_THAT(PixelAt(second, second.dimensions.x - 1, second.dimensions.y - 1),
              Rgba(testing::Le(3), Near(255, 3), testing::Le(3), testing::Eq(255)));
}

// This target does not link the library that replaces wait limits, so its windows have the limit
// that users get.
TEST(EditorWindowOffscreenTargetTest, AFrameReadbackUsesTheLimitOfItsDevice) {
  EditorWindow window(ReadbackWindowOptions());
#if defined(__linux__)
  ASSERT_TRUE(window.valid());
#else
  if (!window.valid()) {
    GTEST_SKIP() << "WebGPU editor window is unavailable on this host";
  }
#endif
  EXPECT_THAT(window.geodeFramebufferDevice()->defaultQueueIdleStallBound(),
              testing::Eq(geode::kDefaultGpuWaitTimeout));

  window.beginFrame();
  static std::atomic<int> uses{0};
  static std::atomic<std::chrono::milliseconds> productLimit{std::chrono::milliseconds(0)};
  geode::GeodeDevice::SetWaitLimitForTesting([](std::chrono::milliseconds limit) {
    ++uses;
    productLimit = limit;
    return 6 * limit;
  });
  const svg::RendererBitmap frame = window.endFrameAndReadPixels();
  geode::GeodeDevice::SetWaitLimitForTesting(nullptr);

  EXPECT_THAT(frame.empty(), testing::IsFalse());
  EXPECT_THAT(uses.load(), testing::Ge(1)) << "the readback did not ask its device for a limit";
  EXPECT_THAT(productLimit.load(), testing::Eq(geode::kDefaultGpuWaitTimeout));
}

#if defined(__APPLE__)
/// A readback waits out slow work that the limit allows. Work that never completes ends it at the
/// limit, and the window declares the device lost and says why.
TEST(EditorWindowOffscreenTargetTest, AFrameReadbackWaitsForSlowWorkAndFailsAtItsLimit) {
  const gpu::Result<geode::GpuBackendKind> backend = geode::ProcessDefaultGpuBackendKind();
  ASSERT_THAT(backend, gpu::HasResult());
  if (backend.result() != geode::GpuBackendKind::NativeMetal) {
    GTEST_SKIP() << "This test holds the submitted work of a native Metal device";
  }
  EditorWindow window(ReadbackWindowOptions());
  if (!window.valid()) {
    GTEST_SKIP() << "WebGPU editor window is unavailable on this host";
  }
  geode::GeodeDevice& device = *window.geodeFramebufferDevice();
  auto& metal = static_cast<gpu::metal::MetalDevice&>(device.runtimeDevice());
  static constexpr std::chrono::milliseconds kShortLimit(100);

  ASSERT_THAT(metal.pauseSubmissionsForTest(), gpu::IsOk());
  device.setDefaultQueueIdleStallBoundForTesting(6 * geode::kDefaultGpuWaitTimeout);
  std::thread releaser([&metal] {
    std::this_thread::sleep_for(2 * kShortLimit);
    metal.releasePausedCommandBuffersForTest(std::numeric_limits<uint64_t>::max());
  });
  window.beginFrame();
  const svg::RendererBitmap slow = window.endFrameAndReadPixels();
  releaser.join();
  metal.resumeSubmissionsForTest();
  EXPECT_THAT(slow.empty(), testing::IsFalse());
  ASSERT_THAT(device.isDeviceLost(), testing::IsFalse());

  ASSERT_THAT(metal.pauseSubmissionsForTest(), gpu::IsOk());
  device.setDefaultQueueIdleStallBoundForTesting(kShortLimit);
  testing::internal::CaptureStderr();
  window.beginFrame();
  const svg::RendererBitmap stuck = window.endFrameAndReadPixels();
  const std::string log = testing::internal::GetCapturedStderr();
  metal.resumeSubmissionsForTest();
  EXPECT_THAT(stuck.empty(), testing::IsTrue());
  EXPECT_THAT(device.isDeviceLost(), testing::IsTrue());
  EXPECT_THAT(log,
              testing::HasSubstr("editor surface readback map made no progress within the bound"));
}
#endif

}  // namespace donner::editor::gui
