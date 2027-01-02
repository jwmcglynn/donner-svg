#pragma once
/// @file
/// Loading, saving, prefab resolution and world instantiation for 2D SVG and 3D JSON scenes.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

#include "donner/base/ParseResult.h"
#include "donner/base/Utils.h"
#include "donner/base/json/JsonValue.h"
#include "donner/engine/core/Transforms.h"
#include "donner/engine/core/World.h"

namespace donner::engine {

/// XML namespace URI for engine attributes and elements inside an SVG scene.
inline constexpr std::string_view kEngineNamespaceUri = "https://donner.dev/ns/engine/1";

/// Current schema version for both SVG and JSON scenes.
inline constexpr uint32_t kSceneSchemaVersion = 1;

/// Serialization format of a \ref Scene.
enum class SceneFormat : uint8_t {
  Svg,     //!< SVG document using the versioned engine XML namespace.
  Json3d,  //!< Structured JSON document for 3D (or data-only) scenes.
};

/// Output as the enumerator name.
std::ostream& operator<<(std::ostream& os, SceneFormat format);

/// Resource limits enforced while loading, saving or resolving a scene.
struct SceneLimits {
  size_t maxBytes = 16u * 1024u * 1024u;       //!< Maximum input size in bytes.
  size_t maxEntities = 65536u;                 //!< Maximum entities in one scene.
  size_t maxDepth = 128u;                      //!< Maximum entity nesting depth.
  size_t maxComponentsPerEntity = 64u;         //!< Maximum components on one entity.
  size_t maxPropertiesPerComponent = 128u;     //!< Maximum properties on one component.
  size_t maxSvgAttributesPerEntity = 128u;     //!< Maximum preserved SVG attributes per entity.
  size_t maxPrefabDepth = 16u;                 //!< Maximum nested prefab expansion depth.
  size_t maxPrefabOverrides = 256u;            //!< Maximum overrides on one prefab instance.
  size_t maxNameLength = 256u;                 //!< Maximum length of names and keys.
  size_t maxStringBytes = 1u * 1024u * 1024u;  //!< Maximum length of one string value.
};

/// Sorted property map for one component attached to a scene entity.
using PropertyMap = std::map<std::string, json::JsonValue>;

/// One property or component override applied on top of a prefab instance.
struct PrefabOverride {
  /// Relative path to the entity inside the prefab: empty for the prefab root, `"child"` or
  /// `"a/b"` for a named descendant, or `"#N"` for original stable ID `N` inside the prefab.
  std::string target;
  /// Component name, or built-in field `"@name"`, `"@transform2d"`, `"@transform3d"`.
  std::string component;
  /// Property name within \ref component (empty to remove an entire component, or for `"@name"`
  /// / whole-transform overrides).
  std::string property;
  /// Replacement value when \ref remove is false.
  json::JsonValue value;
  /// True to remove \ref property from \ref component (or the whole component if \ref property is
  /// empty).
  bool remove = false;

  /// Equality.
  bool operator==(const PrefabOverride&) const = default;
};

/// Reference to a prefab scene with per-instance overrides.
struct PrefabRef {
  std::string source;                     //!< Relative asset path or asset ID of the prefab.
  std::vector<PrefabOverride> overrides;  //!< Overrides applied after expanding the prefab.

  /// Equality.
  bool operator==(const PrefabRef&) const = default;
};

/// One entity in a serialized \ref Scene.
struct SceneEntity {
  StableId id;                                    //!< Unique non-zero stable ID within the scene.
  std::string name;                               //!< Optional entity name.
  std::optional<StableId> parent;                 //!< Optional parent entity ID.
  std::optional<Transform2D> transform2d;         //!< Optional 2D local transform.
  std::optional<Transform3D> transform3d;         //!< Optional 3D local transform.
  std::map<std::string, PropertyMap> components;  //!< Components keyed by type name.
  std::optional<PrefabRef> prefab;                //!< Optional prefab instantiated on this entity.

  std::string svgTag = "g";                          //!< SVG element tag for SVG scenes.
  std::string svgId;                                 //!< Optional SVG `id` attribute.
  std::map<std::string, std::string> svgAttributes;  //!< Preserved non-engine SVG attributes.

  /// Equality.
  bool operator==(const SceneEntity&) const = default;
};

/// Generic component data carried from a \ref Scene onto an entity in a \ref World.
struct SceneComponents {
  std::map<std::string, PropertyMap> components;  //!< Components keyed by type name.

  /// Equality.
  bool operator==(const SceneComponents&) const = default;
};

/**
 * Authored scene data: a tree of entities with stable IDs, transforms, typed component properties
 * and optional prefab references.
 *
 * ```
 * ParseResult<Scene> loaded = LoadScene(sourceText);
 * if (!loaded.hasError()) {
 *   ParseResult<std::string> saved = SaveScene(loaded.result());
 * }
 * ```
 */
struct Scene {
  SceneFormat format = SceneFormat::Svg;                 //!< Serialization format.
  uint32_t version = kSceneSchemaVersion;                //!< Schema version.
  std::string name;                                      //!< Optional scene name.
  std::map<std::string, std::string> svgRootAttributes;  //!< Non-engine attributes on `<svg>`.
  std::vector<SceneEntity> entities;                     //!< Entities belonging to the scene.

  /// Finds an entity by stable ID.
  SceneEntity* find(StableId id) UTILS_LIFETIME_BOUND;
  /// Finds an entity by stable ID (const).
  const SceneEntity* find(StableId id) const UTILS_LIFETIME_BOUND;

  /// Finds the first entity with the given name.
  SceneEntity* findByName(std::string_view entityName) UTILS_LIFETIME_BOUND;
  /// Finds the first entity with the given name (const).
  const SceneEntity* findByName(std::string_view entityName) const UTILS_LIFETIME_BOUND;

  /// Returns the next unused stable ID (one greater than the highest existing ID).
  StableId nextStableId() const;

  /// Equality.
  bool operator==(const Scene&) const = default;
};

/// Callback that loads a prefab scene given its \ref PrefabRef::source string.
using PrefabResolver = std::function<ParseResult<Scene>(std::string_view source)>;

/**
 * Parses an SVG scene file using the versioned engine XML namespace.
 *
 * Fails closed on malformed XML, unknown engine namespace URI or version, missing or duplicate
 * entity IDs, bad values, or limit violations. Every error includes line and column information.
 *
 * @param svgSource UTF-8 SVG document text.
 * @param limits Resource limits.
 */
ParseResult<Scene> LoadSvgScene(std::string_view svgSource, const SceneLimits& limits = {});

/**
 * Parses a 3D JSON scene file.
 *
 * Fails closed on malformed JSON, duplicate keys, unknown fields, unsupported versions, bad
 * references, or limit violations. Every error includes line and column information.
 *
 * @param jsonSource UTF-8 JSON document text.
 * @param limits Resource limits.
 */
ParseResult<Scene> LoadJsonScene(std::string_view jsonSource, const SceneLimits& limits = {});

/**
 * Parses either an SVG scene or a JSON scene, detected from the first non-whitespace character.
 *
 * @param source UTF-8 SVG or JSON scene text.
 * @param limits Resource limits.
 */
ParseResult<Scene> LoadScene(std::string_view source, const SceneLimits& limits = {});

/**
 * Serializes \p scene to canonical bytes in its \ref Scene::format.
 *
 * Saving the same logical scene always produces byte-for-byte identical output. Refuses invalid
 * scenes (duplicate IDs, dangling parents, cycles, non-finite numbers or limit violations).
 *
 * @param scene Scene to serialize.
 * @param limits Resource limits.
 */
ParseResult<std::string> SaveScene(const Scene& scene, const SceneLimits& limits = {});

/**
 * Expands all prefab references in \p scene, applying each instance's overrides.
 *
 * Detects prefab cycles and enforces \ref SceneLimits::maxPrefabDepth and
 * \ref SceneLimits::maxEntities. The returned scene has no remaining \ref SceneEntity::prefab
 * entries.
 *
 * @param scene Source scene.
 * @param resolver Loads referenced prefab scenes by source path or ID.
 * @param limits Resource limits.
 */
ParseResult<Scene> ResolvePrefabs(const Scene& scene, const PrefabResolver& resolver,
                                  const SceneLimits& limits = {});

/**
 * Instantiates \p scene into a new \ref World.
 *
 * Creates entities with their stable IDs, parents, 2D/3D transforms and \ref SceneComponents,
 * registers a deterministic state hasher for \ref SceneComponents, and updates world transforms.
 * Call \ref ResolvePrefabs first if the scene contains prefab references.
 *
 * @param scene Scene to instantiate.
 * @param limits Resource limits.
 */
ParseResult<World> InstantiateScene(const Scene& scene, const SceneLimits& limits = {});

/// Adds a deterministic hash of \p components to \p hasher.
void HashSceneComponents(const SceneComponents& components, StateHasher& hasher);

}  // namespace donner::engine
