#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>

#include "donner/base/Box.h"
#include "donner/base/Transform.h"
#include "donner/lottie/LottieAnimation.h"
#include "donner/lottie/LottieLimits.h"
#include "donner/lottie/LottiePlayer.h"
#include "donner/svg/renderer/RendererInterface.h"

namespace donner::lottie {
namespace {

class NullRenderer final : public svg::RendererInterface {
public:
  void draw(svg::SVGDocument&) override {}
  void draw(svg::SVGDocument&, ParseWarningSink&) override {}
  [[nodiscard]] int width() const override { return 64; }
  [[nodiscard]] int height() const override { return 64; }
  void beginFrame(const svg::RenderViewport&) override {}
  void endFrame() override {}
  void setTransform(const Transform2d&) override {}
  void pushTransform(const Transform2d&) override {}
  void popTransform() override {}
  void pushClip(const svg::ResolvedClip&) override {}
  void popClip() override {}
  void pushIsolatedLayer(double, svg::MixBlendMode) override {}
  void popIsolatedLayer() override {}
  void pushFilterLayer(const svg::components::FilterGraph&, const std::optional<Box2d>&) override {}
  void popFilterLayer() override {}
  void pushMask(const std::optional<Box2d>&) override {}
  void transitionMaskToContent() override {}
  void popMask() override {}
  bool beginPatternTile(const Box2d&, const Transform2d&) override { return false; }
  bool beginPatternWindow(const Box2d&, const Transform2d&, const Vector2i&) override {
    return false;
  }
  void endPatternTile(bool, std::optional<std::uint64_t>) override {}
  void setPaint(const svg::PaintParams&) override {}
  void drawPath(const svg::PathShape&, const svg::StrokeParams&) override {}
  void drawRect(const Box2d&, const svg::StrokeParams&) override {}
  void drawEllipse(const Box2d&, const svg::StrokeParams&) override {}
  void drawImage(const svg::ImageResource&, const svg::ImageParams&) override {}
  void drawText(Registry&, const svg::components::ComputedTextComponent&,
                const svg::TextParams&) override {}
  [[nodiscard]] svg::RendererBitmap takeSnapshot() const override { return {}; }
  [[nodiscard]] std::unique_ptr<svg::RendererInterface> createOffscreenInstance() const override {
    return nullptr;
  }
};

}  // namespace
}  // namespace donner::lottie

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  donner::lottie::LottieLimits limits;
  limits.maxInputBytes = 256u * 1024u;
  limits.maxUncompressedBytes = 512u * 1024u;
  limits.maxJsonNodes = 8192u;
  limits.maxLayers = 64u;
  limits.maxShapesPerLayer = 64u;
  limits.maxTotalShapes = 256u;
  limits.maxVerticesPerShape = 256u;
  limits.maxTotalVertices = 2048u;
  limits.maxDrawCallsPerFrame = 256u;

  const std::span<const std::uint8_t> bytes(data, size);
  const auto parsed = donner::lottie::Animation::FromBytes(bytes, limits);
  if (const auto* animation = std::get_if<donner::lottie::Animation>(&parsed)) {
    donner::lottie::Player player(*animation);
    donner::lottie::NullRenderer renderer;
    player.setTimeSeconds(0.0);
    (void)player.render(renderer, donner::Box2d::WithSize(donner::Vector2d(64.0, 64.0)));
    player.setTimeSeconds(animation->durationSeconds() * 0.5);
    (void)player.render(renderer, donner::Box2d::WithSize(donner::Vector2d(64.0, 64.0)));
  }
  return 0;
}
