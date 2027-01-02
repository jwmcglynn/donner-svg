#pragma once
/// @file
/// Bounded JSON scene loader and PNG writer for \ref donner::engine::render3d.

#include <filesystem>
#include <string_view>

#include "donner/engine/render3d/Scene3D.h"

namespace donner::engine::render3d {

/// Result of parsing a JSON scene file: scene data plus output frame settings.
struct LoadedScene {
  Scene3D scene;        //!< Parsed 3D scene.
  FrameSettings frame;  //!< Output image dimensions and multisampling.
};

/**
 * Parses a JSON scene string under strict size and count limits.
 *
 * @param jsonText UTF-8 JSON source.
 * @param baseDir Optional directory used to resolve relative `svgFile` references (paths
 *   escaping \p baseDir are refused). Empty disables external file loading.
 * @param limits Caps on meshes, instances, cards, decals, and image sizes.
 */
Expected<LoadedScene, Render3DError> LoadSceneJson(std::string_view jsonText,
                                                   const std::filesystem::path& baseDir = {},
                                                   const Render3DLimits& limits = {});

/**
 * Reads and parses a JSON scene file from disk.
 *
 * @param path Path to the `.json` scene file.
 * @param limits Caps enforced during loading.
 */
Expected<LoadedScene, Render3DError> LoadSceneJsonFile(const std::filesystem::path& path,
                                                       const Render3DLimits& limits = {});

/**
 * Writes an \ref RgbaImage to disk as an 8-bit RGBA PNG.
 *
 * @param path Destination PNG file path.
 * @param image Image to encode.
 */
Expected<void, Render3DError> WriteRgbaPngFile(const std::filesystem::path& path,
                                               const RgbaImage& image);

}  // namespace donner::engine::render3d
