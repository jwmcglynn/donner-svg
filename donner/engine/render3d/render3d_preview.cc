/// @file
/// Windowless preview tool: `render3d_preview scene.json out.png`.

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <memory>

#include "donner/engine/render3d/HeadlessDevice.h"
#include "donner/engine/render3d/Renderer3D.h"
#include "donner/engine/render3d/SceneJson.h"

int main(int argc, char* argv[]) {
  if (const char* bwd = std::getenv("BUILD_WORKING_DIRECTORY")) {
    std::filesystem::current_path(bwd);
  }

  if (argc != 3) {
    std::cerr << "Usage: render3d_preview <scene.json> <out.png>\n";
    return 2;
  }

  using namespace donner::engine::render3d;

  auto loaded = LoadSceneJsonFile(argv[1]);
  if (!loaded.has_value()) {
    std::cerr << "Failed to load scene: " << loaded.error() << "\n";
    return 1;
  }

  auto deviceRes = CreateHeadlessDevice();
  if (!deviceRes.has_value()) {
    std::cerr << "Failed to initialize GPU device: " << deviceRes.error() << "\n";
    return 1;
  }

  Renderer3D renderer(*deviceRes.value());
  auto imgRes = renderer.render(loaded->scene, loaded->frame);
  if (!imgRes.has_value()) {
    std::cerr << "Render failed: " << imgRes.error() << "\n";
    return 1;
  }

  auto writeRes = WriteRgbaPngFile(argv[2], imgRes.value());
  if (!writeRes.has_value()) {
    std::cerr << "Failed to write PNG: " << writeRes.error() << "\n";
    return 1;
  }

  const FrameStats& stats = renderer.lastFrameStats();
  const SvgCacheStats svgStats = renderer.svgCache().stats();
  std::cout << "Rendered " << imgRes->width << "x" << imgRes->height << " (" << stats.instancesDrawn
            << " instances, " << stats.cardsDrawn << " cards, " << stats.decalsDrawn << " decals, "
            << stats.trianglesSubmitted << " tris, " << svgStats.misses << " SVG renders) -> "
            << argv[2] << "\n";
  return 0;
}
