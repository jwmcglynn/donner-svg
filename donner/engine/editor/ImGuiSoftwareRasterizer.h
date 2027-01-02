#pragma once
/// @file
/// Deterministic CPU rasterizer for Dear ImGui `ImDrawData` used by headless scripted screenshot
/// runs without requiring an OS window or GPU driver.

#include <cstdint>
#include <filesystem>
#include <map>
#include <vector>

#include "donner/editor/ImGuiIncludes.h"
#include "donner/engine/editor/SceneViewport.h"

namespace donner::engine {

/// Rasterizes Dear ImGui draw lists and registered RGBA8 textures into an RGBA8 image buffer.
class ImGuiSoftwareRasterizer {
public:
  /// Registers or updates the RGBA8 pixel buffer associated with an \ref ImTextureID.
  ImTextureID registerTexture(ImTextureID existingId, RgbaImageView image);

  /// Registers ImGui's font atlas RGBA32 pixels and assigns its `TexID` on \p atlas.
  ImTextureID bindFontAtlas(ImFontAtlas& atlas);

  /// Clears all registered textures (except the font atlas if re-bound).
  void clearTextures();

  /// Rasterizes \p drawData into an RGBA8 image of size `width x height`.
  std::vector<uint8_t> rasterize(const ImDrawData& drawData, int width, int height) const;

  /// Rasterizes \p drawData and writes the resulting image as a PNG to \p outputPath.
  EditorStatus writePng(const ImDrawData& drawData, int width, int height,
                        const std::filesystem::path& outputPath) const;

private:
  struct StoredTexture {
    int width = 0;
    int height = 0;
    std::vector<uint8_t> pixels;
  };

  std::map<uintptr_t, StoredTexture> textures_;
  uintptr_t nextTextureId_ = 1;
};

}  // namespace donner::engine
