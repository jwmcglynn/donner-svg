#pragma once
/// @file
/// Self-contained demo project generator (tiles, one glTF prop, two SVGs, prefab, and a
/// walking character \ref GameModule) for the Donner Engine editor example application.

#include <filesystem>
#include <memory>

#include "donner/engine/editor/GameModule.h"

namespace donner::engine {

/**
 * Populates \p projectDir with a ready-to-open demo project containing:
 * - A built-in tile set (`tilesets/stage.tileset.json`),
 * - One valid glTF 2.0 3D prop (`models/crate.gltf`),
 * - Two vector SVG assets (`art/explorer.svg` and `art/signpost.svg`),
 * - One prefab (`prefabs/crate.prefab.json`),
 * - A starter stage scene (`scenes/demo_stage.scene.json`).
 *
 * @param projectDir Destination directory (created if missing).
 */
EditorStatus CreateDemoProject(const std::filesystem::path& projectDir);

/// Demo \ref GameModule that registers `WalkerController` and lets a character walk across the
/// tiled stage during Play Mode.
class DemoWalkerGameModule final : public GameModule {
public:
  std::string_view name() const override { return "DemoWalker"; }
  void registerComponents(ComponentRegistry& registry) override;
  void createSystems(SystemScheduler& scheduler) override;
  void start(World& world, const EditorScene& clonedScene) override;
  void stop(World& world) override;
};

}  // namespace donner::engine
