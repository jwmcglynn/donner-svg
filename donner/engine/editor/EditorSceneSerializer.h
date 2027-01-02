#pragma once
/// @file
/// Deterministic, bounded JSON serialization and validation for \ref EditorScene and
/// \ref TileSetAsset.

#include <string>
#include <string_view>

#include "donner/engine/editor/EditorTypes.h"

namespace donner::engine {

/**
 * Validates that \p scene obeys all structural invariants and \p limits:
 * non-zero unique entity IDs, existing parents, no parent cycles, bounded nesting depth,
 * finite transform coordinates, and bounded component/tile/override counts.
 *
 * @param scene Scene to validate.
 * @param limits Resource limits.
 */
[[nodiscard]] EditorStatus ValidateEditorScene(const EditorScene& scene,
                                               const EditorSceneLimits& limits = {});

/**
 * Serializes \p scene to canonical sorted-key JSON.
 *
 * Saving two equal scenes always produces byte-for-byte identical output. Refuses invalid scenes.
 *
 * @param scene Scene to serialize.
 * @param limits Resource limits.
 */
[[nodiscard]] EditorResult<std::string> SaveEditorSceneJson(const EditorScene& scene,
                                                            const EditorSceneLimits& limits = {});

/**
 * Parses an \ref EditorScene from untrusted UTF-8 JSON under strict limits.
 *
 * Enforces size, depth, duplicate-key, and entity/tile count caps before taking memory and
 * refuses malformed data instead of repairing it.
 *
 * @param jsonSource UTF-8 JSON text.
 * @param limits Resource limits.
 */
[[nodiscard]] EditorResult<EditorScene> LoadEditorSceneJson(std::string_view jsonSource,
                                                            const EditorSceneLimits& limits = {});

/**
 * Serializes \p tileSet to canonical JSON.
 *
 * @param tileSet Tile set definition to serialize.
 * @param limits Resource limits.
 */
[[nodiscard]] EditorResult<std::string> SaveTileSetJson(const TileSetAsset& tileSet,
                                                        const EditorSceneLimits& limits = {});

/**
 * Parses a \ref TileSetAsset from untrusted UTF-8 JSON under strict limits.
 *
 * @param jsonSource UTF-8 JSON text.
 * @param limits Resource limits.
 */
[[nodiscard]] EditorResult<TileSetAsset> LoadTileSetJson(std::string_view jsonSource,
                                                         const EditorSceneLimits& limits = {});

}  // namespace donner::engine
